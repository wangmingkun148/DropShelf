// task.h 的 Linux 实现：后台线程用 GLib 的线程池，做完回到默认主循环。
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "task.h"
#include "log.h"

#include <glib.h>
#include <stdlib.h>

typedef struct Task
{
    TaskWork work;
    TaskDone done;
    void *data;
} Task;

static GThreadPool *pool;
static GThreadPool *imaging_pool;
static GThreadPool *long_imaging_pool;
static gint shutting_down;
static void discard_delayed_posts(void);

static gboolean deliver(gpointer data)
{
    Task *task = data;
    if (!g_atomic_int_get(&shutting_down) && task->done) task->done(task->data);
    free(task);
    return G_SOURCE_REMOVE;
}

static void run_work(gpointer data, gpointer user_data)
{
    (void)user_data;
    Task *task = data;
    if (g_atomic_int_get(&shutting_down))
    {
        free(task);
        return;
    }
    if (task->work) task->work(task->data);
    g_idle_add(deliver, task);
}

static GThreadPool *make_pool(int threads)
{
    GError *error = NULL;
    GThreadPool *created = g_thread_pool_new_full(run_work, NULL, free, threads, FALSE, &error);
    if (!created)
    {
        if (error) g_error_free(error);
        return NULL;
    }
    return created;
}

bool task_initialize(void)
{
    if (pool) return true;
    g_atomic_int_set(&shutting_down, false);
    int processors = (int)g_get_num_processors();
    int threads = processors < 2 ? 2 : processors > 4 ? 4 : processors;
    pool = make_pool(threads);
    if (!pool) return false;
    imaging_pool = make_pool(1);
    long_imaging_pool = make_pool(1);
    return true;
}

void task_shutdown(void)
{
    g_atomic_int_set(&shutting_down, true);
    // 还没到点的 task_delay 连同数据一起收掉，退出后它们不会再有人处理。
    discard_delayed_posts();
    GThreadPool *pools[] = { pool, imaging_pool, long_imaging_pool };
    pool = imaging_pool = long_imaging_pool = NULL;
    for (size_t index = 0; index < sizeof(pools) / sizeof(pools[0]); index++)
    {
        if (!pools[index]) continue;
        g_thread_pool_free(pools[index], TRUE, TRUE);
    }
}

static void submit(GThreadPool *target, TaskWork work, TaskDone done, void *data)
{
    if (!target)
    {
        // 还没初始化（或者已经退出）：在界面线程上直接做完，至少不会把工作丢掉。
        if (work) work(data);
        if (done) done(data);
        return;
    }
    Task *task = xalloc(sizeof(Task));
    *task = (Task){ work, done, data };
    GError *error = NULL;
    // 起不了新线程时 GLib 仍把任务留在队列里，交给已有线程做，这里不能再释放或回调。
    if (!g_thread_pool_push(target, task, &error))
    {
        log_error(L"无法启动后台工作线程：%hs", error ? error->message : "");
        g_clear_error(&error);
    }
}

void task_run(TaskWork work, TaskDone done, void *data)
{
    submit(pool, work, done, data);
}

typedef struct Posted
{
    guint source;               // task_delay 的定时源；task_post 的是 0
    TaskDone done;
    void *data;
} Posted;

// 等着的 task_delay（只可能在主线程改动）。退出时按这份名单撤掉定时源并释放数据。
static GArray *delayed_posts;

static void forget_delayed_post(Posted *posted)
{
    if (!delayed_posts) return;
    for (guint index = 0; index < delayed_posts->len; index++)
    {
        if (g_array_index(delayed_posts, Posted *, index) != posted) continue;
        g_array_remove_index_fast(delayed_posts, index);
        return;
    }
}

static void discard_delayed_posts(void)
{
    if (!delayed_posts) return;
    for (guint index = 0; index < delayed_posts->len; index++)
    {
        Posted *posted = g_array_index(delayed_posts, Posted *, index);
        if (posted->source) g_source_remove(posted->source);
        free(posted);
    }
    g_array_free(delayed_posts, TRUE);
    delayed_posts = NULL;
}

static gboolean call_posted(gpointer data)
{
    Posted *posted = data;
    if (posted->source)
    {
        // 这个定时源马上自己就没了，从名单里去掉（调用方也不能再按 id 删）。
        posted->source = 0;
        forget_delayed_post(posted);
    }
    if (!g_atomic_int_get(&shutting_down)) posted->done(posted->data);
    free(posted);
    return G_SOURCE_REMOVE;
}

void task_post(TaskDone done, void *data)
{
    if (!done) return;
    Posted *posted = xalloc(sizeof(Posted));
    *posted = (Posted){ .done = done, .data = data };
    g_idle_add(call_posted, posted);
}

void task_delay(unsigned milliseconds, TaskDone done, void *data)
{
    if (!done || g_atomic_int_get(&shutting_down)) return;
    Posted *posted = xalloc(sizeof(Posted));
    *posted = (Posted){ .done = done, .data = data };
    posted->source = g_timeout_add(milliseconds ? milliseconds : 1, call_posted, posted);
    if (!posted->source)
    {
        // 加不上定时源（极少见）：这次延迟直接作废。
        free(posted);
        return;
    }
    if (!delayed_posts) delayed_posts = g_array_new(FALSE, FALSE, sizeof(Posted *));
    g_array_append_val(delayed_posts, posted);
}

void task_run_imaging(TaskWork work, TaskDone done, void *data)
{
    submit(imaging_pool, work, done, data);
}

void task_run_long_imaging(TaskWork work, TaskDone done, void *data)
{
    submit(long_imaging_pool, work, done, data);
}
