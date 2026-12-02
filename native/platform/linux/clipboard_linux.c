// clipboard.h 的 Linux 实现：用 GdkClipboard 写文字和文件列表。
// 读剪贴板走 GdkDrop（粘贴）而不是 COM 数据对象，所以 clipboard_get_data 在 Linux 上不用。
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "clipboard.h"

#include <gdk/gdk.h>
#include <string.h>

static GdkClipboard *system_clipboard(void)
{
    GdkDisplay *display = gdk_display_get_default();
    return display ? gdk_display_get_clipboard(display) : NULL;
}

bool clipboard_set_text(const wchar_t *text)
{
    GdkClipboard *clipboard = system_clipboard();
    if (!clipboard) return false;
    size_t length = 0;
    char *utf8 = utf8_from_wide(text ? text : L"", &length);
    if (!utf8) return false;
    gdk_clipboard_set_text(clipboard, utf8);
    free(utf8);
    return true;
}

// 剪贴板源不回应时最多等这么久，不能让界面一直卡在嵌套主循环里。
#define CLIPBOARD_READ_TIMEOUT_MILLISECONDS 1500

typedef struct TextRead
{
    GMainLoop *loop;
    GCancellable *cancel;
    guint timeout;
    char *text;
    bool done;                  // 回调已经回来（个别实现会同步完成，这时不用再跑主循环）
    bool abandoned;             // 等超时了，回调晚到就自己收尾
} TextRead;

static void text_ready(GObject *source, GAsyncResult *result, gpointer data)
{
    TextRead *read = data;
    char *text = gdk_clipboard_read_text_finish(GDK_CLIPBOARD(source), result, NULL);
    if (read->abandoned)
    {
        // 调用方已经等超时走了，TextRead 交给回调释放。
        g_free(text);
        g_object_unref(read->cancel);
        g_free(read);
        return;
    }
    read->text = text;
    read->done = true;
    g_main_loop_quit(read->loop);
}

static gboolean text_read_timeout(gpointer data)
{
    TextRead *read = data;
    // 这个源马上自己就没了，调用方不要再按这个 id 去删（会报 GLib critical）。
    read->timeout = 0;
    read->abandoned = true;
    if (read->cancel) g_cancellable_cancel(read->cancel);
    g_main_loop_quit(read->loop);
    return G_SOURCE_REMOVE;
}

wchar_t *clipboard_get_text(void)
{
    GdkClipboard *clipboard = system_clipboard();
    if (!clipboard) return NULL;
    TextRead *read = g_new0(TextRead, 1);
    read->loop = g_main_loop_new(NULL, FALSE);
    read->cancel = g_cancellable_new();
    gdk_clipboard_read_text_async(clipboard, read->cancel, text_ready, read);
    if (!read->done)
    {
        read->timeout = g_timeout_add(CLIPBOARD_READ_TIMEOUT_MILLISECONDS, text_read_timeout, read);
        g_main_loop_run(read->loop);
    }
    if (read->timeout) g_source_remove(read->timeout);
    g_main_loop_unref(read->loop);
    read->loop = NULL;
    if (read->abandoned) return NULL;
    g_object_unref(read->cancel);
    if (!read->text)
    {
        g_free(read);
        return NULL;
    }
    wchar_t *wide = wide_from_utf8(read->text, strlen(read->text));
    g_free(read->text);
    g_free(read);
    return wide;
}

bool clipboard_set_files(const StrList *paths)
{
    GdkClipboard *clipboard = system_clipboard();
    if (!clipboard || !paths || paths->count == 0) return false;
    GFile **files = g_new0(GFile *, (gsize)paths->count);
    int file_count = 0;
    char *text = NULL;
    size_t text_length = 0;
    WStr joined = {0};
    for (int index = 0; index < paths->count; index++)
    {
        size_t length = 0;
        char *utf8 = utf8_from_wide(paths->items[index], &length);
        if (!utf8) continue;
        // 转换失败的路径不占位置：文件列表里不能留 NULL，文字里也不留多余的分隔行。
        files[file_count++] = g_file_new_for_path(utf8);
        free(utf8);
        if (file_count > 1) wstr_append(&joined, L"\r\n");
        wstr_append(&joined, paths->items[index]);
    }
    text = utf8_from_wide(joined.data ? joined.data : L"", &text_length);
    wstr_free(&joined);
    GdkFileList *list = file_count > 0 ? gdk_file_list_new_from_array(files, (gsize)file_count) : NULL;
    for (int index = 0; index < file_count; index++) g_object_unref(files[index]);
    g_free(files);
    GdkContentProvider *providers[2];
    int count = 0;
    if (list)
    {
        providers[count++] = gdk_content_provider_new_typed(GDK_TYPE_FILE_LIST, list);
        // GdkFileList 不是 GObject，用 g_boxed_free 释放（GValue 里已经复制了一份）。
        g_boxed_free(GDK_TYPE_FILE_LIST, list);
    }
    if (text && text_length > 0) providers[count++] = gdk_content_provider_new_typed(G_TYPE_STRING, text);
    if (count == 0)
    {
        free(text);
        return false;
    }
    // gdk_content_provider_new_union 接管（transfer full）传进去的每个 provider，
    // 之后不能再自己 unref，否则剪贴板用到时已经是释放过的内存。
    GdkContentProvider *provider = count > 1 ? gdk_content_provider_new_union(providers, (gsize)count) : providers[0];
    gdk_clipboard_set_content(clipboard, provider);
    g_object_unref(provider);
    free(text);
    return true;
}

IDataObject *clipboard_get_data(void)
{
    return NULL;
}
