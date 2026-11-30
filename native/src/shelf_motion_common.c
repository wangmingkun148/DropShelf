// 置物架动画的共享基础设施：时钟、补间调度、窗口缩放/滑动、堆叠移除与通用逐帧更新。
#include "look_variant.h"
#include "shelf_window_internal.h"
#include "task.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define REMOVE_DURATION 0.160
#define CLOSE_UP_DURATION 0.220

/* 时钟与姿态插值 */

bool clock_tick(MotionClock *clock, double time)
{
    // 同一帧或回退的时间戳不推进，避免窗口消息现画时倒退。
    if (clock->has_last && time <= clock->last) return false;
    if (clock->has_last) clock->elapsed += frame_clock_step(time - clock->last, &clock->lag);
    clock->last = time;
    clock->has_last = true;
    return true;
}

CardPose shelf_motion_lerp_pose(CardPose from, CardPose to, float t)
{
    return (CardPose){
        from.x + (to.x - from.x) * t,
        from.y + (to.y - from.y) * t,
        from.angle + (to.angle - from.angle) * t,
        from.scale + (to.scale - from.scale) * t,
        from.opacity + (to.opacity - from.opacity) * t
    };
}

// 落下路径：沿二次贝塞尔曲线划弧，缩放途中略超原尺寸，开头快速淡入。
CardPose shelf_motion_arc_pose(CardPose from, CardPose to, float control_x, float control_y, float t)
{
    float u = 1 - t;
    return (CardPose){
        u * u * from.x + 2 * u * t * control_x + t * t * to.x,
        u * u * from.y + 2 * u * t * control_y + t * t * to.y,
        from.angle + (to.angle - from.angle) * t,
        from.scale + (to.scale - from.scale) * t + 0.06f * sinf(3.14159265f * t),
        fminf(1, t / 0.15f)
    };
}

/* 逐帧补间 */

void shelf_motion_request_frame(ShelfWindow *shelf)
{
    if (shelf->ui) ui_window_request_frame(shelf->ui);
}

void shelf_motion_start_tween(ShelfWindow *shelf, Tween tween)
{
    if (!shelf->motion_running)
    {
        shelf_motion_clock_reset(&shelf->motion_clock);
        shelf->motion_running = true;
    }
    tween.start = shelf->motion_clock.elapsed;
    if (tween.item) shelf_item_retain(tween.item);
    if (tween.apply) tween.apply(shelf, &tween, 0);
    if (shelf->tween_count == shelf->tween_capacity)
    {
        shelf->tween_capacity = shelf->tween_capacity ? shelf->tween_capacity * 2 : 16;
        shelf->tweens = xrealloc(shelf->tweens, (size_t)shelf->tween_capacity * sizeof(Tween));
    }
    shelf->tweens[shelf->tween_count++] = tween;
    shelf_motion_request_frame(shelf);
}

Tween shelf_motion_make_tween(double delay, double duration, TweenApply apply)
{
    Tween tween = {0};
    tween.delay = delay;
    tween.duration = duration;
    tween.apply = apply;
    tween.card = -1;
    return tween;
}

static void finish_completed(ShelfWindow *shelf, Tween *tween, float t)
{
    (void)tween;
    (void)t;
    shelf_finish_motion(shelf);
}

void shelf_finish_after(ShelfWindow *shelf, double end)
{
    Tween tween = shelf_motion_make_tween(0, end, NULL);
    tween.completed = finish_completed;
    shelf_motion_start_tween(shelf, tween);
}

void shelf_stop_motion(ShelfWindow *shelf)
{
    // 先摘下列表再释放引用，防止收尾回调重入时访问已释放数组。
    int count = shelf->tween_count;
    Tween *tweens = shelf->tweens;
    shelf->tweens = NULL;
    shelf->tween_count = 0;
    shelf->tween_capacity = 0;
    for (int index = 0; index < count; index++) shelf_item_release(tweens[index].item);
    free(tweens);
    shelf->motion_running = false;
}

void shelf_motion_update_tweens(ShelfWindow *shelf, double time)
{
    if (!shelf->motion_running || !clock_tick(&shelf->motion_clock, time)) return;
    double now = shelf->motion_clock.elapsed;
    for (int index = 0; index < shelf->tween_count; index++)
    {
        Tween *tween = &shelf->tweens[index];
        double elapsed = now - tween->start - tween->delay;
        if (elapsed < 0) continue;
        double progress = tween->duration <= 0 ? 1 : fmin(elapsed / tween->duration, 1);
        float eased = (float)ease_apply(EASE_OF(EASE_CUBIC_OUT), progress);
        if (tween->apply) tween->apply(shelf, tween, eased);
        if (progress < 1) continue;
        Tween done = *tween;
        memmove(&shelf->tweens[index], &shelf->tweens[index + 1],
            (size_t)(shelf->tween_count - index - 1) * sizeof(Tween));
        shelf->tween_count--;
        index--;
        if (done.completed) done.completed(shelf, &done, 1);
        shelf_item_release(done.item);
    }
    if (shelf->tween_count == 0) shelf_stop_motion(shelf);
}

/* 牌与标记补间回调 */

void shelf_motion_apply_card_lerp(ShelfWindow *shelf, Tween *tween, float t)
{
    shelf->card_posed[tween->card] = true;
    shelf->card_pose[tween->card] = shelf_motion_lerp_pose(tween->from, tween->to, t);
}

void shelf_motion_apply_card_arc(ShelfWindow *shelf, Tween *tween, float t)
{
    shelf->card_posed[tween->card] = true;
    shelf->card_pose[tween->card] = shelf_motion_arc_pose(tween->from, tween->to,
        tween->control_x, tween->control_y, t);
}

void shelf_motion_apply_mark_fade(ShelfWindow *shelf, Tween *tween, float t)
{
    shelf->mark_opacity = tween->flag ? 1 - t : t;
}

static void apply_card_leave(ShelfWindow *shelf, Tween *tween, float t)
{
    CardPose home = tween->from;
    float side = tween->flag ? 1.0f : -1.0f;
    shelf->card_posed[tween->card] = true;
    shelf->card_pose[tween->card] = (CardPose){
        home.x, home.y + 10 * t, home.angle + side * 6 * t, 1 - 0.3f * t, tween->b * (1 - t)
    };
}

/* 动画收尾与堆叠补位 */

typedef struct RisePlan
{
    ShelfWindow *shelf;
    ShelfItem *shown[3];
} RisePlan;

static void rise_stack(void *data)
{
    RisePlan *plan = data;
    ShelfWindow *shelf = plan->shelf;
    if (!shelf->closing && !shelf->closed && shelf_window_is_visible(shelf) && !shelf->model->expanded)
    {
        shelf_finish_motion(shelf);
        bool moved = false;
        for (int card = 0; card < 3; card++)
        {
            ShelfItem *item = shelf_model_from_end(shelf->model, card + 1);
            if (!item) continue;
            int then = -1;
            for (int at = 0; at < 3 && then < 0; at++)
            {
                if (plan->shown[at] == item) then = at;
            }
            if (then == card) continue;
            CardPose from = then > card ? shelf_card_home(then) : shelf_card_home(2);
            if (then <= card)
            {
                from.y += 6;
                from.scale = 0.94f;
                from.opacity = 0;
            }
            Tween tween = shelf_motion_make_tween(0, CLOSE_UP_DURATION, shelf_motion_apply_card_lerp);
            tween.card = card;
            tween.from = from;
            tween.to = shelf_card_home(card);
            shelf_motion_start_tween(shelf, tween);
            moved = true;
        }
        if (moved)
        {
            shelf->cleanup |= CLEANUP_REST_CARDS;
            shelf_finish_after(shelf, CLOSE_UP_DURATION);
        }
    }
    for (int card = 0; card < 3; card++) shelf_item_release(plan->shown[card]);
    shelf_window_release(shelf);
    free(plan);
}

static void rest_cards(ShelfWindow *shelf)
{
    for (int card = 0; card < 3; card++) shelf->card_posed[card] = false;
}

static void reset_item_motion(ShelfWindow *shelf)
{
    for (int index = 0; index < shelf->model->count; index++)
        shelf_item_motion_reset(shelf->model->items[index]);
}

void shelf_finish_motion(ShelfWindow *shelf)
{
    shelf_stop_motion(shelf);
    unsigned cleanup = shelf->cleanup;
    shelf->cleanup = 0;
    if (!cleanup) return;
    if (cleanup & CLEANUP_ITEM_MOTION) reset_item_motion(shelf);
    if (cleanup & CLEANUP_REST_CARDS) rest_cards(shelf);
#ifdef LOOK_VARIANT_CARDS
    if (cleanup & CLEANUP_FAN) shelf->fan_held = false;
#endif
    if (cleanup & CLEANUP_STACK_MARK)
    {
#ifdef LOOK_VARIANT_CARDS
        shelf->rank_hidden = false;
#else
        shelf->mark_override = false;
#endif
        shelf->mark_opacity = 1;
    }
    if (cleanup & CLEANUP_UNPIN)
    {
        shelf->stack_pinned = false;
        shelf->list_pinned = false;
    }
    if (cleanup & CLEANUP_UPDATE_VIEWS) shelf->switching = false;
    if (cleanup & CLEANUP_REMOVE)
    {
        ShelfItem **items = shelf->removing;
        int count = shelf->removing_count;
        shelf->removing = NULL;
        shelf->removing_count = 0;
        bool remains = shelf->remove_remains;
        bool expanded = shelf->remove_expanded;
#ifndef LOOK_VARIANT_CARDS
        shelf->hold_size = remains && expanded;
#endif
        RisePlan *rise = NULL;
        if (remains && !expanded)
        {
            rise = xcalloc(1, sizeof(RisePlan));
            rise->shelf = shelf_window_retain(shelf);
            for (int card = 0; card < 3; card++)
                rise->shown[card] = shelf_item_retain(shelf->shown_before[card]);
        }
        for (int card = 0; card < 3; card++)
        {
            shelf_item_release(shelf->shown_before[card]);
            shelf->shown_before[card] = NULL;
        }
        shelf_perform_remove(shelf, items, count, shelf->remove_kind, shelf->remove_expanded_before);
        for (int index = 0; index < count; index++) shelf_item_release(items[index]);
        free(items);
        if (remains && expanded) shelf_motion_close_up_expanded(shelf);
        if (rise) task_post(rise_stack, rise);
    }
    if (cleanup & CLEANUP_WINDOW_SIZE) shelf_update_window_size(shelf);
    shelf_repaint(shelf);
}

/* 窗口大小过渡 */

static void apply_window_size(ShelfWindow *shelf, Tween *tween, float t)
{
    if (!shelf->handle) return;
    const int *from = tween->window_from;
    const int *to = tween->window_to;
    int x = (int)lroundf(from[0] + (to[0] - from[0]) * t);
    int y = (int)lroundf(from[1] + (to[1] - from[1]) * t);
    int width = (int)lroundf(from[2] + (to[2] - from[2]) * t);
    int height = (int)lroundf(from[3] + (to[3] - from[3]) * t);
    UINT flags = SWP_NOZORDER | SWP_NOACTIVATE;
    int *last = tween->window_last;
    // 滑入或牌面出场/离场期间只改尺寸，避免与位移动画冲突。
    bool block_move = shelf->sliding || (x == last[0] && y == last[1]);
#ifdef LOOK_VARIANT_CARDS
    if (shelf->card) block_move = true;
#endif
    if (block_move)
    {
        flags |= SWP_NOMOVE;
        x = last[0];
        y = last[1];
    }
    if (x == last[0] && y == last[1] && width == last[2] && height == last[3]) return;
    last[0] = x;
    last[1] = y;
    last[2] = width;
    last[3] = height;
    SetWindowPos(shelf->handle, NULL, x, y, width, height, flags);
}

static void window_size_done(ShelfWindow *shelf, Tween *tween, float t)
{
    (void)tween;
    (void)t;
    shelf_update_window_size(shelf);
}

void shelf_motion_tween_window_size(ShelfWindow *shelf, double delay, double duration)
{
    RECT rect;
    if (!shelf->handle || !GetWindowRect(shelf->handle, &rect))
    {
        shelf_update_window_size(shelf);
        return;
    }
    float width, height;
    shelf_target_size(shelf, shelf->model->expanded, &width, &height);
    float scale = shelf_scale(shelf);
    int to_width = (int)lroundf(width * scale);
    int to_height = (int)lroundf(height * scale);
    int to_left, to_top;
    shelf_fit_resized(rect, to_width, to_height, &to_left, &to_top);
    Tween tween = shelf_motion_make_tween(delay, duration, apply_window_size);
    int from[4] = { rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top };
    int to[4] = { to_left, to_top, to_width, to_height };
    memcpy(tween.window_from, from, sizeof(from));
    memcpy(tween.window_to, to, sizeof(to));
    memcpy(tween.window_last, from, sizeof(from));
    tween.completed = window_size_done;
    shelf_motion_start_tween(shelf, tween);
}

/* 移除与拖出变淡 */

static bool listed(ShelfItem **items, int count, const ShelfItem *item)
{
    for (int index = 0; index < count; index++)
    {
        if (items[index] == item) return true;
    }
    return false;
}

float shelf_motion_take_dimmed(ShelfWindow *shelf, ShelfItem *item)
{
    float now = (float)item->dim.value;
    for (int index = 0; index < shelf->dimmed_count; index++)
    {
        if (shelf->dimmed[index] != item) continue;
        shelf_item_release(item);
        shelf->dimmed[index] = shelf->dimmed[--shelf->dimmed_count];
        break;
    }
    anim_set(&item->dim, 1);
    return now;
}

void shelf_motion_remember_removal(ShelfWindow *shelf, ShelfItem **items, int count, RemoveKind kind, bool remains)
{
    shelf->removing = xalloc((size_t)count * sizeof(ShelfItem *));
    for (int index = 0; index < count; index++) shelf->removing[index] = shelf_item_retain(items[index]);
    shelf->removing_count = count;
    shelf->remove_kind = kind;
    shelf->remove_remains = remains;
    shelf->remove_expanded = shelf->model->expanded;
    shelf->cleanup |= CLEANUP_REMOVE;
}

static void remove_from_stack(ShelfWindow *shelf, ShelfItem **leaving, int count,
    RemoveKind kind, bool remains, bool expanded_before)
{
    int going = 0;
    for (int card = 0; card < 3; card++)
    {
        ShelfItem *item = shelf_model_from_end(shelf->model, card + 1);
        shelf->shown_before[card] = shelf_item_retain(item);
        if (item && listed(leaving, count, item)) going++;
    }
    if (going == 0)
    {
        for (int card = 0; card < 3; card++)
        {
            shelf_item_release(shelf->shown_before[card]);
            shelf->shown_before[card] = NULL;
        }
        shelf_perform_remove(shelf, leaving, count, kind, expanded_before);
        return;
    }
    shelf_motion_remember_removal(shelf, leaving, count, kind, remains);
    shelf->cleanup |= CLEANUP_REST_CARDS;
    int order = 0;
    for (int card = 0; card < 3; card++)
    {
        ShelfItem *item = shelf_model_from_end(shelf->model, card + 1);
        if (!item || !listed(leaving, count, item)) continue;
        Tween tween = shelf_motion_make_tween(0, REMOVE_DURATION, apply_card_leave);
        tween.card = card;
        tween.from = shelf_card_home(card);
        tween.b = shelf_motion_take_dimmed(shelf, item);
        tween.flag = order % 2 != 0;
        shelf_motion_start_tween(shelf, tween);
        order++;
    }
    shelf_finish_after(shelf, REMOVE_DURATION);
}

void shelf_remove_with_motion(ShelfWindow *shelf, ShelfItem **items, int count, RemoveKind kind, bool animate)
{
    shelf_finish_motion(shelf);
    bool expanded_before = shelf->model->expanded;
    ShelfItem **leaving = xalloc((size_t)(count ? count : 1) * sizeof(ShelfItem *));
    int leaving_count = 0;
    // 用 marked 去重并过滤不在模型里的项目，避免大批量移除时 O(n^2) 查找。
    ShelfModel *model = shelf->model;
    for (int index = 0; index < model->count; index++) model->items[index]->marked = true;
    for (int index = 0; index < count; index++)
    {
        if (!items[index]->marked) continue;
        items[index]->marked = false;
        leaving[leaving_count++] = items[index];
    }
    for (int index = 0; index < model->count; index++) model->items[index]->marked = false;

    if (!animate || !anim_enabled() || !shelf_window_is_visible(shelf) || leaving_count == 0)
    {
        shelf_perform_remove(shelf, leaving, leaving_count, kind, expanded_before);
    }
    else
    {
        bool remains = leaving_count < shelf->model->count;
        shelf->remove_expanded_before = expanded_before;
        if (shelf->model->expanded)
            shelf_motion_remove_expanded(shelf, leaving, leaving_count, kind, remains);
        else remove_from_stack(shelf, leaving, leaving_count, kind, remains, expanded_before);
    }
    free(leaving);
}

void shelf_dim_dragged(ShelfWindow *shelf, ShelfItem **items, int count)
{
    if (!anim_enabled()) return;
    for (int index = 0; index < count; index++)
    {
        ShelfItem *item = items[index];
        if (!shelf->model->expanded)
        {
            bool shown = false;
            for (int card = 1; card <= 3 && !shown; card++)
                shown = shelf_model_from_end(shelf->model, card) == item;
            if (!shown) continue;
        }
        anim_start(&item->dim, 0.4, 0.150, EASE_OF(EASE_CUBIC_OUT));
        shelf->dimmed = xrealloc(shelf->dimmed, (size_t)(shelf->dimmed_count + 1) * sizeof(ShelfItem *));
        shelf->dimmed[shelf->dimmed_count++] = shelf_item_retain(item);
    }
    shelf_motion_request_frame(shelf);
}

void shelf_restore_dimmed(ShelfWindow *shelf)
{
    for (int index = 0; index < shelf->dimmed_count; index++)
    {
        anim_start(&shelf->dimmed[index]->dim, 1, 0.150, EASE_OF(EASE_CUBIC_OUT));
        shelf_item_release(shelf->dimmed[index]);
    }
    shelf->dimmed_count = 0;
    shelf_motion_request_frame(shelf);
}

/* 窗口滑动与通用逐帧更新 */

static void move_window(ShelfWindow *shelf, int x, int y)
{
    SetWindowPos(shelf->handle, NULL, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

void shelf_stop_slide(ShelfWindow *shelf)
{
    shelf->sliding = false;
}

void shelf_stop_pop(ShelfWindow *shelf)
{
    shelf->popping = false;
}

void shelf_motion_slide_window(ShelfWindow *shelf, int from_x, int from_y, int to_x, int to_y,
    double duration, Ease ease, bool keep_in_work_area)
{
    shelf_stop_slide(shelf);
    if (!shelf->handle || (from_x == to_x && from_y == to_y))
    {
        if (keep_in_work_area) shelf_keep_in_work_area(shelf);
        return;
    }
    move_window(shelf, from_x, from_y);
    shelf->sliding = true;
    shelf_motion_clock_reset(&shelf->slide_clock);
    shelf->slide_from_x = from_x;
    shelf->slide_x = from_x;
    shelf->slide_from_y = from_y;
    shelf->slide_y = from_y;
    shelf->slide_to_x = to_x;
    shelf->slide_to_y = to_y;
    shelf->slide_duration = duration;
    shelf->slide_ease = ease;
    shelf->slide_keep_in_work_area = keep_in_work_area;
    shelf_motion_request_frame(shelf);
}

void shelf_motion_update_slide(ShelfWindow *shelf, double time)
{
    if (!shelf->sliding || !clock_tick(&shelf->slide_clock, time)) return;
    double progress = fmin(1, shelf->slide_clock.elapsed / shelf->slide_duration);
    double eased = ease_apply(shelf->slide_ease, progress);
    int x = (int)lround(shelf->slide_from_x + (shelf->slide_to_x - shelf->slide_from_x) * eased);
    int y = (int)lround(shelf->slide_from_y + (shelf->slide_to_y - shelf->slide_from_y) * eased);
    if (x != shelf->slide_x || y != shelf->slide_y) move_window(shelf, x, y);
    shelf->slide_x = x;
    shelf->slide_y = y;
    if (progress < 1) return;
    shelf->sliding = false;
    if (shelf->slide_keep_in_work_area) shelf_keep_in_work_area(shelf);
}

bool shelf_motion_update_common_anims(ShelfWindow *shelf, double time)
{
    bool running = false;
    running |= anim_update(&shelf->overlay_opacity, time);
    running |= anim_update(&shelf->body_opacity, time);
    running |= anim_update(&shelf->busy_opacity, time);
    running |= anim_update(&shelf->toast_opacity, time);
    running |= anim_update(&shelf->toast_offset, time);
    running |= anim_update(&shelf->tiles_height, time);
    running |= anim_update(&shelf->tiles_opacity, time);
    running |= anim_update(&shelf->bar_opacity, time);
    running |= anim_update(&shelf->frame_opacity, time);
    for (int index = 0; index < SHELF_MAX_ACTIONS; index++)
        running |= anim_update(&shelf->tile_highlight[index], time);
    running |= anim_update(&shelf->merge_dim, time);
    running |= anim_update(&shelf->merge_charge_opacity, time);
    running |= anim_update(&shelf->merge_charge_scale, time);
    running |= anim_update(&shelf->drop_label_opacity, time);
    running |= anim_update(&shelf->drop_zone_scale, time);
    shelf_update_merge_pulse(shelf);
    running |= shelf->drop_zone_scale.running;

    // 放置区域淡出后才收起并重置合并蓄力底色。
    if (!shelf->overlay_opacity.running && shelf->overlay_opacity.value <= 0 &&
        shelf->overlay_visible && !shelf->drag_inside && shelf->merge_hint == MERGE_HINT_NONE)
    {
        shelf->overlay_visible = false;
        shelf_reset_merge_charge(shelf);
    }
    for (int index = 0; index < shelf->model->count; index++)
    {
        ShelfItem *item = shelf->model->items[index];
        running |= anim_update(&item->dim, time);
#ifdef LOOK_VARIANT_CARDS
        running |= anim_update(&item->lift, time);
#endif
    }
    return running;
}
