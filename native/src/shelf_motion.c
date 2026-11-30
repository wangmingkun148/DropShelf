// 简洁风格置物架的动画：堆叠/列表落位、列表移除补位、视图切换、弹出与淡出关闭。
#include "look_variant.h"
#include "shelf_window_internal.h"
#include "task.h"

#include <math.h>
#include <stdlib.h>

#define LAND_DURATION 0.380
#define LAND_STAGGER 0.080
#define PUSH_DELAY 0.120
#define PUSH_DURATION 0.300
#define FLY_DURATION 0.280
#define FLY_STAGGER 0.024
#define ROW_FADE_DELAY 0.070
#define ROW_FADE_DURATION 0.200
#define ROW_STAGGER_LIMIT 5
#define FADE_OUT_DURATION 0.120
#define RESIZE_DURATION 0.160
#define REMOVE_DURATION 0.160
#define CLOSE_UP_DURATION 0.220
#define CLOSE_DURATION 0.170
#define CLOSE_SCALE 0.94f
#define BADGE_POP_DURATION 0.240

static float clampf(float value, float low, float high)
{
    if (value < low) return low;
    if (value > high) return high;
    return value;
}

/* 堆叠落位与角标 */

void shelf_card_landed_mark(ShelfWindow *shelf, int count)
{
    shelf->mark_override = true;
    shelf->mark_count = count;
    if (count < 2) return;
    shelf->badge_popping = true;
    shelf_motion_clock_reset(&shelf->badge_clock);
    shelf->badge_scale = 1.28f;
    shelf_motion_request_frame(shelf);
}

static void card_landed(ShelfWindow *shelf, Tween *tween, float t)
{
    (void)t;
    shelf_card_landed_mark(shelf, tween->number);
}

bool shelf_play_landing(ShelfWindow *shelf, float x, float y, int added)
{
    shelf_finish_motion(shelf);
    int shown = shelf->model->count < 3 ? shelf->model->count : 3;
    int incoming = added < shown ? added : shown;
    if (incoming <= 0) return false;
    shelf_layout(shelf);
    float start_x, start_y;
    shelf_to_canvas(shelf, x, y, &start_x, &start_y);
    int count = shelf->model->count;
    shelf->mark_override = true;
    shelf->mark_count = count - incoming;
    double end = 0;
    for (int card = 0; card < shown; card++)
    {
        CardPose home = shelf_card_home(card);
        if (card < incoming)
        {
            double delay = LAND_STAGGER * (incoming - 1 - card);
            Tween tween = shelf_motion_make_tween(delay, LAND_DURATION, shelf_motion_apply_card_arc);
            tween.card = card;
            tween.from = (CardPose){ start_x, start_y, -8, 0.5f, 0 };
            tween.to = home;
            tween.control_x = (tween.from.x + home.x) / 2;
            tween.control_y = fminf(tween.from.y, home.y) - 20;
            tween.number = count - card;
            tween.completed = card_landed;
            shelf_motion_start_tween(shelf, tween);
            end = shelf_motion_max(end, delay + LAND_DURATION);
        }
        else
        {
            Tween tween = shelf_motion_make_tween(PUSH_DELAY, PUSH_DURATION, shelf_motion_apply_card_lerp);
            tween.card = card;
            tween.from = shelf_card_home(card - incoming);
            tween.to = home;
            shelf_motion_start_tween(shelf, tween);
            end = shelf_motion_max(end, PUSH_DELAY + PUSH_DURATION);
        }
    }
    shelf->cleanup |= CLEANUP_REST_CARDS | CLEANUP_STACK_MARK;
    shelf_finish_after(shelf, end);
    return true;
}

/* 列表行动画 */

static void apply_thumb_arc(ShelfWindow *shelf, Tween *tween, float t)
{
    (void)shelf;
    CardPose pose = shelf_motion_arc_pose(tween->from, tween->to, tween->control_x, tween->control_y, t);
    ShelfItemMotion *motion = &tween->item->motion;
    motion->thumb_dx = pose.x;
    motion->thumb_dy = pose.y;
    motion->thumb_angle = pose.angle;
    motion->thumb_scale = pose.scale;
    motion->thumb_opacity = pose.opacity;
}

static void apply_text_in(ShelfWindow *shelf, Tween *tween, float t)
{
    (void)shelf;
    tween->item->motion.text_opacity = t;
    tween->item->motion.text_dx = tween->a * (1 - t);
}

static void apply_row_slide(ShelfWindow *shelf, Tween *tween, float t)
{
    (void)shelf;
    ShelfItemMotion *motion = &tween->item->motion;
    if (tween->flag)
    {
        motion->row_opacity = tween->b * (1 - t);
        motion->row_dx = tween->a * t;
    }
    else
    {
        motion->row_opacity = t;
        motion->row_dx = tween->a * (1 - t);
    }
}

static void apply_row_close_up(ShelfWindow *shelf, Tween *tween, float t)
{
    (void)shelf;
    tween->item->motion.row_dy = tween->a * (1 - t);
    if (tween->flag) tween->item->motion.row_opacity = t;
}

bool shelf_play_list_landing(ShelfWindow *shelf, float x, float y, int added, double lead)
{
    if (lead == 0) shelf_finish_motion(shelf);
    int count = shelf->model->count;
    int incoming = added < count ? added : count;
    if (incoming > 3) incoming = 3;
    if (incoming <= 0) return false;
    shelf_layout(shelf);
    shelf_scroll_into_view(shelf, count - 1);
    double end = 0;
    for (int order = 0; order < incoming; order++)
    {
        int index = count - 1 - order;
        ShelfItem *item = shelf->model->items[index];
        GfxRect thumb = shelf_row_thumb_rect(shelf, index);
        float center_x = (thumb.left + thumb.right) / 2;
        float center_y = (thumb.top + thumb.bottom) / 2;
        double delay = lead + LAND_STAGGER * (incoming - 1 - order);
        Tween fly = shelf_motion_make_tween(delay, LAND_DURATION, apply_thumb_arc);
        fly.item = item;
        fly.from = (CardPose){ x - center_x, y - center_y, -8, 1.5f, 0 };
        fly.to = (CardPose){ 0, 0, 0, 1, 1 };
        fly.control_x = fly.from.x / 2;
        fly.control_y = fminf(fly.from.y, 0) - 20;
        shelf_motion_start_tween(shelf, fly);

        double text_delay = delay + LAND_DURATION / 2;
        Tween text = shelf_motion_make_tween(text_delay, ROW_FADE_DURATION, apply_text_in);
        text.item = item;
        text.a = -10;
        shelf_motion_start_tween(shelf, text);
        end = shelf_motion_max(end, text_delay + ROW_FADE_DURATION);
    }
    shelf->cleanup |= CLEANUP_ITEM_MOTION;
    shelf_finish_after(shelf, shelf_motion_max(end, lead));
    return true;
}

bool shelf_play_return(ShelfWindow *shelf, float x, float y, ShelfItem **items, int count, double lead)
{
    if (!shelf->model->expanded)
    {
        int top = 0;
        while (top < 3 && top < shelf->model->count)
        {
            ShelfItem *item = shelf_model_from_end(shelf->model, top + 1);
            bool back = false;
            for (int index = 0; index < count && !back; index++) back = items[index] == item;
            if (!back) break;
            top++;
        }
        return top > 0 && shelf_play_landing(shelf, x, y, top);
    }
    if (lead == 0) shelf_finish_motion(shelf);
    if (count == 0) return false;
    shelf_scroll_into_view(shelf, shelf_model_index_of(shelf->model, items[0]));
    bool any = false;
    for (int index = 0; index < count; index++)
    {
        if (!shelf_model_contains(shelf->model, items[index])) continue;
        Tween tween = shelf_motion_make_tween(lead, ROW_FADE_DURATION, apply_row_slide);
        tween.item = items[index];
        tween.a = -12;
        shelf_motion_start_tween(shelf, tween);
        any = true;
    }
    if (!any) return false;
    shelf->cleanup |= CLEANUP_ITEM_MOTION;
    shelf_finish_after(shelf, lead + ROW_FADE_DURATION);
    return true;
}

double shelf_grow_for_rows(ShelfWindow *shelf)
{
    shelf_layout(shelf);
    float width, height;
    shelf_target_size(shelf, shelf->model->expanded, &width, &height);
    float actual = ui_window_size(shelf->ui).height;
    if (height <= actual + 0.5f || !shelf->handle) return 0;
    GfxRect list = shelf->layout.list;
    shelf->list_pinned = true;
    shelf->list_pin = (GfxSize){ list.right - list.left, list.bottom - list.top + height - actual };
    shelf_layout(shelf);
    shelf_motion_tween_window_size(shelf, 0, RESIZE_DURATION);
    shelf->cleanup |= CLEANUP_UNPIN | CLEANUP_WINDOW_SIZE;
    return RESIZE_DURATION;
}

/* 列表移除与补位 */

void shelf_motion_remove_expanded(ShelfWindow *shelf, ShelfItem **leaving, int count, RemoveKind kind, bool remains)
{
    shelf_layout(shelf);
    free(shelf->rows_before);
    free(shelf->rows_before_y);
    shelf->rows_before = xalloc((size_t)shelf->model->count * sizeof(ShelfItem *));
    shelf->rows_before_y = xalloc((size_t)shelf->model->count * sizeof(float));
    shelf->rows_before_count = 0;
    GfxRect list = shelf->layout.list;
    for (int index = 0; index < count; index++) leaving[index]->marked = true;
    for (int index = 0; index < shelf->model->count; index++)
    {
        ShelfItem *item = shelf->model->items[index];
        GfxRect row = shelf_row_rect(shelf, index);
        if (item->marked || row.bottom < list.top || row.top > list.bottom) continue;
        shelf->rows_before[shelf->rows_before_count] = item;
        shelf->rows_before_y[shelf->rows_before_count++] = row.top - list.top;
    }
    for (int index = 0; index < count; index++) leaving[index]->marked = false;

    shelf_motion_remember_removal(shelf, leaving, count, kind, remains);
    shelf->cleanup |= CLEANUP_ITEM_MOTION;
    for (int index = 0; index < count; index++)
    {
        Tween tween = shelf_motion_make_tween(0, REMOVE_DURATION, apply_row_slide);
        tween.item = leaving[index];
        tween.flag = true;
        tween.a = -12;
        tween.b = shelf_motion_take_dimmed(shelf, leaving[index]);
        shelf_motion_start_tween(shelf, tween);
    }
    shelf_finish_after(shelf, REMOVE_DURATION);
}

static void close_up_rows(void *data)
{
    ShelfWindow *shelf = data;
    shelf->hold_size = false;
    if (shelf->closing || shelf->closed || !shelf_window_is_visible(shelf) || !shelf->model->expanded)
    {
        if (!shelf->closing && !shelf->closed) shelf_update_window_size(shelf);
        shelf_window_release(shelf);
        return;
    }
    shelf_finish_motion(shelf);
    shelf_layout(shelf);
    GfxRect list = shelf->layout.list;
    bool moved = false;
    for (int index = 0; index < shelf->model->count; index++)
    {
        ShelfItem *item = shelf->model->items[index];
        GfxRect row = shelf_row_rect(shelf, index);
        if (row.bottom < list.top || row.top > list.bottom) continue;
        int before = -1;
        for (int at = 0; at < shelf->rows_before_count && before < 0; at++)
        {
            if (shelf->rows_before[at] == item) before = at;
        }
        bool appears = before < 0;
        float from = appears ? 8 : shelf->rows_before_y[before] - (row.top - list.top);
        if (fabsf(from) < 0.5f) continue;
        Tween tween = shelf_motion_make_tween(0, CLOSE_UP_DURATION, apply_row_close_up);
        tween.item = item;
        tween.a = from;
        tween.flag = appears;
        shelf_motion_start_tween(shelf, tween);
        moved = true;
    }
    shelf->rows_before_count = 0;
    double lead = moved ? CLOSE_UP_DURATION : 0;
    shelf_motion_tween_window_size(shelf, lead, RESIZE_DURATION);
    shelf->cleanup |= CLEANUP_ITEM_MOTION | CLEANUP_WINDOW_SIZE;
    shelf_finish_after(shelf, lead + RESIZE_DURATION);
    shelf_window_release(shelf);
}

void shelf_motion_close_up_expanded(ShelfWindow *shelf)
{
    task_post(close_up_rows, shelf_window_retain(shelf));
}

/* 堆叠与列表切换 */

static void apply_switch_card(ShelfWindow *shelf, Tween *tween, float t)
{
    CardPose pose = shelf_motion_lerp_pose(tween->from, tween->to, t);
    // 飞到行首时与行首图标交叉淡入淡出，掩盖尺寸差异。
    if (tween->flag && tween->item)
    {
        pose.opacity = clampf((1 - t) / 0.25f, 0, 1);
        tween->item->motion.thumb_opacity = 1 - pose.opacity;
    }
    shelf->card_posed[tween->card] = true;
    shelf->card_pose[tween->card] = pose;
}

void shelf_animate_view_switch(ShelfWindow *shelf)
{
    shelf_finish_motion(shelf);
    shelf_layout(shelf);
    ShelfModel *model = shelf->model;
    bool to_list = model->expanded;
    float width, height;
    shelf_target_size(shelf, to_list, &width, &height);
    GfxSize actual = ui_window_size(shelf->ui);
    GfxRect body = shelf->layout.body;
    GfxSize current_body = { body.right - body.left, body.bottom - body.top };
    GfxSize next_body = { current_body.width + width - actual.width, current_body.height + height - actual.height };
    GfxSize stack_size = to_list ? current_body : next_body;
    GfxSize list_size = to_list ? next_body : current_body;

    shelf->switching = true;
    shelf->stack_pinned = true;
    shelf->list_pinned = true;
    shelf->stack_pin = stack_size;
    shelf->list_pin = list_size;
    shelf_layout(shelf);
    if (to_list && model->count > 0) shelf_scroll_into_view(shelf, model->count - 1);
    shelf_layout(shelf);
    GfxRect list = shelf->layout.list;
    float list_height = list_size.height;

    double lead = to_list ? RESIZE_DURATION : 0;
    double end = 0;
    for (int card = 0; card < 3; card++)
    {
        ShelfItem *item = shelf_model_from_end(model, card + 1);
        if (!item) continue;
        int index = shelf_model_index_of(model, item);
        GfxRect thumb = shelf_row_thumb_rect(shelf, index);
        bool lands = thumb.top - list.top >= 0 && thumb.bottom - list.top <= list_height;
        CardPose target;
        if (lands)
        {
            float cx, cy;
            shelf_to_canvas(shelf, (thumb.left + thumb.right) / 2, (thumb.top + thumb.bottom) / 2, &cx, &cy);
            target = (CardPose){ cx, cy, 0, (32 / shelf->layout.canvas_scale) / SHELF_CARD_SIZE, 1 };
            item->motion.thumb_opacity = 0;
        }
        else
        {
            float ex, ey;
            shelf_to_canvas(shelf, list.left + 22, list.top + list_height, &ex, &ey);
            target = (CardPose){ ex, ey, 0, 0.3f, 0 };
        }
        double delay = lead + FLY_STAGGER * (to_list ? card : 2 - card);
        Tween tween = shelf_motion_make_tween(delay, FLY_DURATION, apply_switch_card);
        tween.card = card;
        tween.from = to_list ? shelf_card_home(card) : target;
        tween.to = to_list ? target : shelf_card_home(card);
        tween.flag = to_list && lands;
        if (tween.flag) tween.item = item;
        shelf_motion_start_tween(shelf, tween);
        end = shelf_motion_max(end, delay + FLY_DURATION);
    }

    int order = 0;
    for (int index = 0; index < model->count; index++)
    {
        GfxRect row = shelf_row_rect(shelf, index);
        float top = row.top - 1 - list.top;
        if (top + SHELF_ROW_PITCH <= 0 || top >= list_height) continue;
        int stagger = order < ROW_STAGGER_LIMIT ? order : ROW_STAGGER_LIMIT;
        order++;
        Tween tween;
        if (to_list)
        {
            double delay = lead + ROW_FADE_DELAY + FLY_STAGGER * stagger;
            tween = shelf_motion_make_tween(delay, ROW_FADE_DURATION, apply_row_slide);
            tween.a = -10;
            end = shelf_motion_max(end, delay + ROW_FADE_DURATION);
        }
        else
        {
            tween = shelf_motion_make_tween(0, FADE_OUT_DURATION, apply_row_slide);
            tween.flag = true;
            tween.a = -10;
            tween.b = 1;
        }
        tween.item = model->items[index];
        shelf_motion_start_tween(shelf, tween);
    }

    double fade_delay = to_list ? 0 : FLY_DURATION - FADE_OUT_DURATION;
    Tween mark = shelf_motion_make_tween(fade_delay, to_list ? FADE_OUT_DURATION : ROW_FADE_DURATION,
        shelf_motion_apply_mark_fade);
    mark.flag = to_list;
    shelf_motion_start_tween(shelf, mark);
    end = shelf_motion_max(end, fade_delay + ROW_FADE_DURATION);

    // 展开时先放大窗口再飞牌，收起时先飞牌再缩小窗口。
    shelf_motion_tween_window_size(shelf, to_list ? 0 : end, RESIZE_DURATION);
    if (!to_list) end += RESIZE_DURATION;
    shelf->cleanup |= CLEANUP_REST_CARDS | CLEANUP_ITEM_MOTION | CLEANUP_STACK_MARK |
        CLEANUP_UNPIN | CLEANUP_UPDATE_VIEWS | CLEANUP_WINDOW_SIZE;
    shelf_finish_after(shelf, end);
}

/* 出场与离场 */

static int pixels(double dip, double scale)
{
    return (int)lround(dip * scale);
}

static void toward(ScreenEdge edge, double distance, double scale, int *x, int *y)
{
    *x = 0;
    *y = 0;
    switch (edge)
    {
        case EDGE_LEFT: *x = -pixels(distance, scale); break;
        case EDGE_RIGHT: *x = pixels(distance, scale); break;
        case EDGE_TOP: *y = -pixels(distance, scale); break;
        default: *y = pixels(distance / 2, scale); break;
    }
}

static void open_offset(const ShelfWindow *shelf, double scale, int *x, int *y)
{
    if (shelf->entrance == ENTRANCE_EDGE)
    {
        toward(shelf->edge, 40, scale, x, y);
        return;
    }
    *x = 0;
    *y = pixels(shelf->entrance == ENTRANCE_SHAKE ? 16 : 12, scale);
}

static void close_offset(const ShelfWindow *shelf, double scale, int *x, int *y)
{
    if (shelf->entrance == ENTRANCE_EDGE)
    {
        toward(shelf->edge, 24, scale, x, y);
        return;
    }
    *x = 0;
    *y = pixels(10, scale);
}

void shelf_animate_in(ShelfWindow *shelf, POINT cursor)
{
    shelf_stop_slide(shelf);
    shelf_stop_pop(shelf);
    shelf->leaving = false;
    shelf->surface_dx = 0;
    shelf->surface_dy = 0;
    shelf->surface_scale = 1;
    if (!anim_enabled())
    {
        shelf->surface_opacity = 1;
        shelf_repaint(shelf);
        return;
    }
    switch (shelf->entrance)
    {
        case ENTRANCE_SHAKE:
            shelf->pop_duration = 0.420;
            shelf->pop_fade = 0.200;
            shelf->pop_start_scale = 0.82;
            shelf->pop_ease = EASE_BACK_OF(0.28);
            break;
        case ENTRANCE_EDGE:
            shelf->pop_duration = 0.380;
            shelf->pop_fade = 0.220;
            shelf->pop_start_scale = 0.96;
            shelf->pop_ease = EASE_OF(EASE_QUINTIC_OUT);
            break;
        default:
            shelf->pop_duration = 0.300;
            shelf->pop_fade = 0.180;
            shelf->pop_start_scale = 0.94;
            shelf->pop_ease = EASE_OF(EASE_QUINTIC_OUT);
            break;
    }
    RECT rect;
    bool low = low_performance_enabled();
    shelf->origin_x = 0.5f;
    shelf->origin_y = 0.4f;
    shelf->pop_shift_x = 0;
    shelf->pop_shift_y = 0;
    if (shelf->handle && GetWindowRect(shelf->handle, &rect))
    {
        int width = rect.right - rect.left;
        int height = rect.bottom - rect.top;
        if (shelf->entrance == ENTRANCE_SHAKE && width > 0 && height > 0)
        {
            shelf->origin_x = clampf((float)(cursor.x - rect.left) / width, 0.15f, 0.85f);
            shelf->origin_y = clampf((float)(cursor.y - rect.top) / height, 0.15f, 0.85f);
        }
        if (!low)
        {
            int dx, dy;
            open_offset(shelf, shelf_scale(shelf), &dx, &dy);
            shelf_motion_slide_window(shelf, rect.left + dx, rect.top + dy, rect.left, rect.top,
                shelf->pop_duration, EASE_OF(EASE_QUINTIC_OUT), true);
        }
    }
    if (low)
    {
        int dx, dy;
        open_offset(shelf, 1, &dx, &dy);
        shelf->pop_shift_x = (float)dx;
        shelf->pop_shift_y = (float)dy;
    }
    shelf->popping = true;
    shelf_motion_clock_reset(&shelf->pop_clock);
    shelf->surface_opacity = 0;
    shelf->surface_scale = (float)shelf->pop_start_scale;
    shelf->surface_dx = shelf->pop_shift_x;
    shelf->surface_dy = shelf->pop_shift_y;
    shelf_motion_request_frame(shelf);
}

static void update_pop(ShelfWindow *shelf, double time)
{
    if (!shelf->popping || !clock_tick(&shelf->pop_clock, time)) return;
    double elapsed = shelf->pop_clock.elapsed;
    shelf->surface_opacity = (float)ease_apply(EASE_OF(EASE_CUBIC_OUT), fmin(1, elapsed / shelf->pop_fade));
    double progress = fmin(1, elapsed / shelf->pop_duration);
    shelf->surface_scale = (float)(shelf->pop_start_scale + (1 - shelf->pop_start_scale) * ease_apply(shelf->pop_ease, progress));
    double rest = 1 - ease_apply(EASE_OF(EASE_QUINTIC_OUT), progress);
    shelf->surface_dx = (float)(shelf->pop_shift_x * rest);
    shelf->surface_dy = (float)(shelf->pop_shift_y * rest);
    if (progress < 1) return;
    shelf->popping = false;
    shelf->surface_opacity = 1;
    shelf->surface_scale = 1;
    shelf->surface_dx = 0;
    shelf->surface_dy = 0;
}

void shelf_start_leave(ShelfWindow *shelf)
{
    shelf_stop_pop(shelf);
    shelf->leaving = true;
    shelf_motion_clock_reset(&shelf->leave_clock);
    shelf->leave_from_opacity = shelf->surface_opacity;
    shelf->leave_from_scale = shelf->surface_scale;
    shelf->leave_from_dx = shelf->surface_dx;
    shelf->leave_from_dy = shelf->surface_dy;
    shelf->leave_shift_x = 0;
    shelf->leave_shift_y = 0;
    if (low_performance_enabled())
    {
        int dx, dy;
        close_offset(shelf, 1, &dx, &dy);
        shelf->leave_shift_x = (float)dx;
        shelf->leave_shift_y = (float)dy;
    }
    else
    {
        shelf->leave_shift_x = shelf->leave_from_dx;
        shelf->leave_shift_y = shelf->leave_from_dy;
        RECT rect;
        if (GetWindowRect(shelf->handle, &rect))
        {
            int dx, dy;
            close_offset(shelf, shelf_scale(shelf), &dx, &dy);
            shelf_motion_slide_window(shelf, rect.left, rect.top, rect.left + dx, rect.top + dy,
                CLOSE_DURATION, EASE_OF(EASE_CUBIC_IN), false);
        }
    }
    shelf_motion_request_frame(shelf);
}

static void close_after_leave(void *data)
{
    ShelfWindow *shelf = data;
    shelf_window_close_now(shelf);
    shelf_window_release(shelf);
}

static void update_leave(ShelfWindow *shelf, double time)
{
    if (!shelf->leaving || !clock_tick(&shelf->leave_clock, time)) return;
    double progress = fmin(1, shelf->leave_clock.elapsed / CLOSE_DURATION);
    float eased = (float)ease_apply(EASE_OF(EASE_CUBIC_IN), progress);
    shelf->surface_opacity = shelf->leave_from_opacity * (1 - eased);
    shelf->surface_scale = shelf->leave_from_scale + (CLOSE_SCALE - shelf->leave_from_scale) * eased;
    shelf->surface_dx = shelf->leave_from_dx + (shelf->leave_shift_x - shelf->leave_from_dx) * eased;
    shelf->surface_dy = shelf->leave_from_dy + (shelf->leave_shift_y - shelf->leave_from_dy) * eased;
    if (progress < 1) return;
    shelf->leaving = false;
    // 延迟到消息循环销毁窗口，避免在绘制帧回调中直接关闭。
    task_post(close_after_leave, shelf_window_retain(shelf));
}

/* 逐帧更新 */

void shelf_animate(UiWindow *window, void *context, double time)
{
    (void)window;
    ShelfWindow *shelf = context;
    if (shelf->closed) return;
    shelf_motion_update_slide(shelf, time);
    update_pop(shelf, time);
    update_leave(shelf, time);
    shelf_motion_update_tweens(shelf, time);
    bool running = shelf->sliding || shelf->popping || shelf->leaving || shelf->motion_running;

    if (shelf->badge_popping && clock_tick(&shelf->badge_clock, time))
    {
        double progress = fmin(1, shelf->badge_clock.elapsed / BADGE_POP_DURATION);
        shelf->badge_scale = (float)(1.28 + (1 - 1.28) * ease_apply(EASE_BACK_OF(0.5), progress));
        if (progress >= 1) shelf->badge_popping = false;
    }
    running |= shelf->badge_popping;
    running |= shelf_motion_update_common_anims(shelf, time);
    if (running) shelf_motion_request_frame(shelf);
}
