// 纸牌风格置物架的动画：拖入摊牌、堆叠/平铺落位、平铺移除补位、发牌切换与牌面离场。
#include "look_variant.h"
#include "shelf_window_internal.h"
#include "shelf_card.h"
#include "task.h"

#include <math.h>
#include <stdlib.h>

#define LAND_DURATION 0.380
#define LAND_STAGGER 0.080
#define PUSH_DELAY 0.120
#define PUSH_DURATION 0.300
#define FAN_CLOSE_DELAY 0.200
#define FAN_CLOSE_DURATION 0.260
#define FAN_DURATION 0.200
#define FLY_DURATION 0.260
#define DEAL_STAGGER 0.034
#define MAX_DEAL_GAPS 7.0
#define NAME_FADE_DURATION 0.190
#define FADE_OUT_DURATION 0.100
#define RESIZE_DURATION 0.170
#define REMOVE_DURATION 0.160
#define CLOSE_UP_DURATION 0.220
#define RANK_ROLL_DURATION 0.220

#define RISE_DURATION 0.300
#define RISE_FADE_DURATION 0.180
#define RISE_START_SCALE 0.94f
#define RISE_DISTANCE 12.0

/* 牌角滚动与拖入摊牌 */

void shelf_roll_rank(ShelfWindow *shelf)
{
    if (!anim_enabled() || !shelf_window_is_visible(shelf)) return;
    shelf->rank_rolling = true;
    shelf_motion_clock_reset(&shelf->rank_clock);
    shelf->rank_shift = 8;
    shelf->rank_opacity = 0;
    shelf_motion_request_frame(shelf);
}

static void card_landed(ShelfWindow *shelf, Tween *tween, float t)
{
    (void)t;
    if (tween->card != 0) return;
    shelf->rank_hidden = false;
    shelf_roll_rank(shelf);
}

CardPose shelf_fan_pose(int index, float progress)
{
    float center_x = 56 + SHELF_CARD_WIDTH / 2;
    float center_y = 10 + SHELF_CARD_HEIGHT / 2;
    if (index == 0)
        return (CardPose){ center_x - 34 * progress, center_y + 4 * progress, -13 * progress, 1, 1 };
    return (CardPose){ center_x + 11 + 23 * progress, center_y + 2 + 2 * progress, 7 + 5 * progress, 1, 1 };
}

void shelf_fan_out(ShelfWindow *shelf)
{
    anim_set(&shelf->fan, 0);
    anim_start(&shelf->fan, 1, FAN_DURATION, EASE_OF(EASE_CUBIC_OUT));
    shelf_motion_request_frame(shelf);
}

static bool fan_pose_in_stack(ShelfWindow *shelf, int index, CardPose *pose)
{
    if (!shelf->overlay_visible || !shelf_model_from_end(shelf->model, index + 1)) return false;
    const ShelfLayout *layout = &shelf->layout;
    CardPose fan = shelf_fan_pose(index, (float)shelf->fan.value);
    float x = layout->drop_canvas_x + fan.x * layout->drop_canvas_scale;
    float y = layout->drop_canvas_y + fan.y * layout->drop_canvas_scale;
    float cx, cy;
    shelf_to_canvas(shelf, x, y, &cx, &cy);
    float scale = layout->canvas_scale > 0 ? layout->drop_canvas_scale / layout->canvas_scale : layout->drop_canvas_scale;
    *pose = (CardPose){ cx, cy, fan.angle, scale, 1 };
    return true;
}

static CardPose fan_start(ShelfWindow *shelf, int card)
{
    if (card < 2 && shelf->fan_valid[card]) return shelf->fan_poses[card];
    CardPose home = shelf_card_home(card);
    home.opacity = 0;
    return home;
}

bool shelf_take_fan(ShelfWindow *shelf)
{
    shelf_layout(shelf);
    for (int index = 0; index < 2; index++)
        shelf->fan_valid[index] = fan_pose_in_stack(shelf, index, &shelf->fan_poses[index]);
    return shelf->fan_valid[0];
}

void shelf_hold_fan(ShelfWindow *shelf)
{
    if (!anim_enabled() || !shelf->fan_valid[0]) return;
    shelf_finish_motion(shelf);
    for (int card = 0; card < 3; card++)
    {
        shelf->card_posed[card] = true;
        shelf->card_pose[card] = fan_start(shelf, card);
    }
    shelf->rank_hidden = true;
    shelf->fan_held = true;
    shelf->cleanup |= CLEANUP_FAN | CLEANUP_REST_CARDS | CLEANUP_STACK_MARK;
    shelf_repaint(shelf);
}

void shelf_close_fan(ShelfWindow *shelf)
{
    if (!shelf->fan_held) return;
    shelf_stop_motion(shelf);
    shelf->fan_held = false;
    for (int card = 0; card < 3; card++)
    {
        Tween tween = shelf_motion_make_tween(0, FAN_CLOSE_DURATION, shelf_motion_apply_card_lerp);
        tween.card = card;
        tween.from = fan_start(shelf, card);
        tween.to = shelf_card_home(card);
        shelf_motion_start_tween(shelf, tween);
    }
    shelf->cleanup |= CLEANUP_REST_CARDS | CLEANUP_STACK_MARK;
    shelf_finish_after(shelf, FAN_CLOSE_DURATION);
}

bool shelf_play_landing(ShelfWindow *shelf, float x, float y, int added)
{
    bool fan = shelf->fan_held;
    shelf->fan_held = false;
    shelf_finish_motion(shelf);
    int shown = shelf->model->count < 3 ? shelf->model->count : 3;
    int incoming = added < shown ? added : shown;
    if (incoming <= 0) return false;
    shelf_layout(shelf);
    float start_x, start_y;
    shelf_to_canvas(shelf, x, y, &start_x, &start_y);
    shelf->rank_hidden = true;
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
            tween.completed = card_landed;
            shelf_motion_start_tween(shelf, tween);
            end = shelf_motion_max(end, delay + LAND_DURATION);
        }
        else
        {
            int above = card - incoming;
            double delay = fan ? LAND_STAGGER * (incoming - 1) + FAN_CLOSE_DELAY : PUSH_DELAY;
            double duration = fan ? FAN_CLOSE_DURATION : PUSH_DURATION;
            Tween tween = shelf_motion_make_tween(delay, duration, shelf_motion_apply_card_lerp);
            tween.card = card;
            tween.from = fan ? fan_start(shelf, above) : shelf_card_home(above);
            tween.to = home;
            shelf_motion_start_tween(shelf, tween);
            end = shelf_motion_max(end, delay + duration);
        }
    }
    shelf->cleanup |= CLEANUP_REST_CARDS | CLEANUP_STACK_MARK;
    shelf_finish_after(shelf, end);
    return true;
}

/* 平铺牌动画 */

static void set_tile_pose(ShelfItem *item, CardPose pose)
{
    ShelfItemMotion *motion = &item->motion;
    motion->dx = pose.x;
    motion->dy = pose.y;
    motion->angle = pose.angle;
    motion->scale = pose.scale;
    motion->opacity = pose.opacity;
}

static void apply_tile_arc(ShelfWindow *shelf, Tween *tween, float t)
{
    (void)shelf;
    set_tile_pose(tween->item, shelf_motion_arc_pose(tween->from, tween->to, tween->control_x, tween->control_y, t));
}

static void apply_tile_lerp(ShelfWindow *shelf, Tween *tween, float t)
{
    (void)shelf;
    CardPose pose = shelf_motion_lerp_pose(tween->from, tween->to, t);
    if (tween->flag) pose.scale += 0.04f * sinf(3.14159265f * t);
    set_tile_pose(tween->item, pose);
}

static void apply_tile_leave(ShelfWindow *shelf, Tween *tween, float t)
{
    (void)shelf;
    float k = tween->flag ? 1 - t : t;
    float opacity = tween->flag ? t : tween->b * (1 - t);
    set_tile_pose(tween->item, (CardPose){ 0, 10 * k, tween->a * 6 * k, 1 - 0.3f * k, opacity });
}

static void apply_tile_name(ShelfWindow *shelf, Tween *tween, float t)
{
    (void)shelf;
    tween->item->motion.name_opacity = tween->flag ? 1 - t : t;
}

bool shelf_play_grid_landing(ShelfWindow *shelf, float x, float y, int added)
{
    shelf_finish_motion(shelf);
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
        GfxRect card = shelf_tile_card_rect(shelf, index);
        float center_x = (card.left + card.right) / 2;
        float center_y = (card.top + card.bottom) / 2;
        double delay = LAND_STAGGER * (incoming - 1 - order);
        Tween fly = shelf_motion_make_tween(delay, LAND_DURATION, apply_tile_arc);
        fly.item = item;
        fly.from = (CardPose){ x - center_x, y - center_y, -8, 0.5f, 0 };
        fly.to = (CardPose){ 0, 0, 0, 1, 1 };
        fly.control_x = fly.from.x / 2;
        fly.control_y = fminf(fly.from.y, 0) - 20;
        shelf_motion_start_tween(shelf, fly);

        double name_delay = delay + LAND_DURATION / 2;
        Tween name = shelf_motion_make_tween(name_delay, NAME_FADE_DURATION, apply_tile_name);
        name.item = item;
        shelf_motion_start_tween(shelf, name);
        end = shelf_motion_max(end, name_delay + NAME_FADE_DURATION);
    }
    shelf->cleanup |= CLEANUP_ITEM_MOTION;
    shelf_finish_after(shelf, end);
    return true;
}

static bool tile_visible(ShelfWindow *shelf, int index, float height)
{
    GfxRect slot = shelf_tile_rect(shelf, index);
    float top = slot.top - shelf->layout.list.top - 1;
    return top + SHELF_SLOT_HEIGHT > 0 && top < height;
}

bool shelf_play_return(ShelfWindow *shelf, float x, float y, ShelfItem **items, int count)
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
    shelf_finish_motion(shelf);
    if (count == 0) return false;
    shelf_scroll_into_view(shelf, shelf_model_index_of(shelf->model, items[0]));
    shelf_layout(shelf);
    float height = shelf->layout.list.bottom - shelf->layout.list.top - 2;
    int order = 0;
    for (int index = 0; index < count; index++)
    {
        int at = shelf_model_index_of(shelf->model, items[index]);
        if (at < 0 || !tile_visible(shelf, at, height)) continue;
        Tween tween = shelf_motion_make_tween(0, CLOSE_UP_DURATION, apply_tile_leave);
        tween.item = items[index];
        tween.flag = true;
        tween.a = order % 2 == 0 ? -1.0f : 1.0f;
        shelf_motion_start_tween(shelf, tween);
        order++;
    }
    if (order == 0) return false;
    shelf->cleanup |= CLEANUP_ITEM_MOTION;
    shelf_finish_after(shelf, CLOSE_UP_DURATION);
    return true;
}

/* 平铺移除与补位 */

void shelf_motion_remove_expanded(ShelfWindow *shelf, ShelfItem **leaving, int count, RemoveKind kind, bool remains)
{
    shelf_layout(shelf);
    int first, last;
    shelf_visible_tiles(shelf, &first, &last);
    size_t capacity = last >= first ? (size_t)(last - first + 1) : 1;
    free(shelf->rows_before);
    free(shelf->rows_before_x);
    free(shelf->rows_before_y);
    shelf->rows_before = xalloc(capacity * sizeof(ShelfItem *));
    shelf->rows_before_x = xalloc(capacity * sizeof(float));
    shelf->rows_before_y = xalloc(capacity * sizeof(float));
    shelf->rows_before_count = 0;
    GfxRect list = shelf->layout.list;
    for (int index = 0; index < count; index++) leaving[index]->marked = true;
    for (int index = first; index <= last; index++)
    {
        ShelfItem *item = shelf->model->items[index];
        if (item->marked) continue;
        GfxRect slot = shelf_tile_rect(shelf, index);
        shelf->rows_before[shelf->rows_before_count] = item;
        shelf->rows_before_x[shelf->rows_before_count] = slot.left - list.left;
        shelf->rows_before_y[shelf->rows_before_count++] = slot.top - list.top;
    }
    for (int index = 0; index < count; index++) leaving[index]->marked = false;

    shelf_motion_remember_removal(shelf, leaving, count, kind, remains);
    shelf->cleanup |= CLEANUP_ITEM_MOTION;
    for (int index = first; index <= last; index++) shelf->model->items[index]->marked = true;
    int order = 0;
    for (int index = 0; index < count; index++)
    {
        if (!leaving[index]->marked) continue;
        Tween tween = shelf_motion_make_tween(0, REMOVE_DURATION, apply_tile_leave);
        tween.item = leaving[index];
        tween.a = order % 2 == 0 ? -1.0f : 1.0f;
        tween.b = shelf_motion_take_dimmed(shelf, leaving[index]);
        shelf_motion_start_tween(shelf, tween);
        order++;
    }
    for (int index = first; index <= last; index++) shelf->model->items[index]->marked = false;
    shelf_finish_after(shelf, REMOVE_DURATION);
}

static void close_up_tiles(void *data)
{
    ShelfWindow *shelf = data;
    if (shelf->closing || shelf->closed || !shelf_window_is_visible(shelf) || !shelf->model->expanded)
    {
        shelf->rows_before_count = 0;
        shelf_window_release(shelf);
        return;
    }
    shelf_finish_motion(shelf);
    shelf_layout(shelf);
    GfxRect list = shelf->layout.list;
    int first, last;
    shelf_visible_tiles(shelf, &first, &last);
    bool moved = false;
    for (int index = first; index <= last; index++)
    {
        ShelfItem *item = shelf->model->items[index];
        GfxRect slot = shelf_tile_rect(shelf, index);
        int before = -1;
        for (int at = 0; at < shelf->rows_before_count && before < 0; at++)
        {
            if (shelf->rows_before[at] == item) before = at;
        }
        CardPose from;
        if (before >= 0)
        {
            float dx = shelf->rows_before_x[before] - (slot.left - list.left);
            float dy = shelf->rows_before_y[before] - (slot.top - list.top);
            if (hypotf(dx, dy) < 0.5f) continue;
            from = (CardPose){ dx, dy, 0, 1, 1 };
        }
        else
        {
            from = (CardPose){ 0, 8, 0, 0.92f, 0 };
        }
        Tween tween = shelf_motion_make_tween(0, CLOSE_UP_DURATION, apply_tile_lerp);
        tween.item = item;
        tween.from = from;
        tween.to = (CardPose){ 0, 0, 0, 1, 1 };
        shelf_motion_start_tween(shelf, tween);
        moved = true;
    }
    shelf->rows_before_count = 0;
    if (moved)
    {
        shelf->cleanup |= CLEANUP_ITEM_MOTION;
        shelf_finish_after(shelf, CLOSE_UP_DURATION);
    }
    shelf_window_release(shelf);
}

void shelf_motion_close_up_expanded(ShelfWindow *shelf)
{
    task_post(close_up_tiles, shelf_window_retain(shelf));
}

/* 堆叠与平铺切换 */

void shelf_animate_view_switch(ShelfWindow *shelf)
{
    shelf_finish_motion(shelf);
    shelf_layout(shelf);
    ShelfModel *model = shelf->model;
    bool to_grid = model->expanded;
    float width, height;
    shelf_target_size(shelf, to_grid, &width, &height);
    GfxSize actual = ui_window_size(shelf->ui);
    GfxRect body = shelf->layout.body;
    GfxSize now = { body.right - body.left, body.bottom - body.top };
    GfxSize body_size = { now.width + width - actual.width, now.height + height - actual.height };

    shelf->switching = true;
    shelf->stack_pinned = true;
    shelf->list_pinned = true;
    shelf->stack_pin = to_grid ? now : body_size;
    shelf->list_pin = to_grid ? body_size : now;
    shelf_layout(shelf);
    if (to_grid && model->count > 0) shelf_scroll_into_view(shelf, model->count - 1);
    shelf_layout(shelf);
    const ShelfLayout *layout = &shelf->layout;

    // 切换期间隐藏静态堆叠，由平铺牌从堆叠位置发出或收回。
    int shown = model->count < 3 ? model->count : 3;
    int start_count = shown > 0 ? shown : 1;
    CardPose starts[3];
    for (int card = 0; card < 3; card++)
    {
        CardPose home = shelf_card_home(card);
        if (card < start_count)
        {
            starts[card] = (CardPose){
                layout->canvas_x + home.x * layout->canvas_scale,
                layout->canvas_y + home.y * layout->canvas_scale,
                home.angle, layout->canvas_scale, 1
            };
        }
        home.opacity = 0;
        shelf->card_posed[card] = true;
        shelf->card_pose[card] = home;
    }

    int first, last;
    shelf_visible_tiles(shelf, &first, &last);
    int *tiles = xalloc((size_t)(last >= first ? last - first + 1 : 1) * sizeof(int));
    int tile_count = 0;
    float grid_height = layout->list.bottom - layout->list.top;
    for (int index = first; index <= last; index++)
    {
        GfxRect slot = shelf_tile_rect(shelf, index);
        if (slot.bottom - layout->list.top > 0 && slot.top - layout->list.top < grid_height)
            tiles[tile_count++] = index;
    }

    double lead = to_grid ? RESIZE_DURATION : FADE_OUT_DURATION / 2;
    double stagger = DEAL_STAGGER * fmin(1, MAX_DEAL_GAPS / fmax(1, tile_count - 1));
    double end = 0;
    for (int order = 0; order < tile_count; order++)
    {
        int index = tiles[order];
        GfxRect card = shelf_tile_card_rect(shelf, index);
        float center_x = (card.left + card.right) / 2;
        float center_y = (card.top + card.bottom) / 2;
        int from_card = tile_count - 1 - order < start_count - 1 ? tile_count - 1 - order : start_count - 1;
        CardPose stack = starts[from_card];
        CardPose away = { stack.x - center_x, stack.y - center_y, stack.angle, stack.scale, 1 };
        CardPose home = { 0, 0, 0, 1, 1 };
        double delay = lead + stagger * (to_grid ? order : tile_count - 1 - order);
        Tween fly = shelf_motion_make_tween(delay, FLY_DURATION, apply_tile_lerp);
        fly.item = model->items[index];
        fly.from = to_grid ? away : home;
        fly.to = to_grid ? home : away;
        fly.flag = true;
        shelf_motion_start_tween(shelf, fly);
        end = shelf_motion_max(end, delay + FLY_DURATION);

        double name_delay = to_grid ? delay + FLY_DURATION * 0.6 : 0;
        Tween name = shelf_motion_make_tween(name_delay, to_grid ? NAME_FADE_DURATION : FADE_OUT_DURATION, apply_tile_name);
        name.item = model->items[index];
        name.flag = !to_grid;
        shelf_motion_start_tween(shelf, name);
        if (to_grid) end = shelf_motion_max(end, name_delay + NAME_FADE_DURATION);
    }
    free(tiles);

    double caption_delay = to_grid ? lead : shelf_motion_max(0, end - NAME_FADE_DURATION);
    double caption_duration = to_grid ? FADE_OUT_DURATION : NAME_FADE_DURATION;
    Tween mark = shelf_motion_make_tween(caption_delay, caption_duration, shelf_motion_apply_mark_fade);
    mark.flag = to_grid;
    shelf_motion_start_tween(shelf, mark);
    end = shelf_motion_max(end, caption_delay + caption_duration);

    shelf_motion_tween_window_size(shelf, to_grid ? 0 : end, RESIZE_DURATION);
    if (!to_grid) end += RESIZE_DURATION;
    shelf->cleanup |= CLEANUP_REST_CARDS | CLEANUP_ITEM_MOTION | CLEANUP_STACK_MARK |
        CLEANUP_UNPIN | CLEANUP_UPDATE_VIEWS | CLEANUP_WINDOW_SIZE;
    shelf_finish_after(shelf, end);
}

/* 出场与离场 */

void shelf_animate_in(ShelfWindow *shelf)
{
    shelf_stop_slide(shelf);
    shelf_stop_pop(shelf);
    shelf->surface_dx = 0;
    shelf->surface_dy = 0;
    shelf->surface_scale = 1;
    if (!anim_enabled())
    {
        shelf->surface_opacity = 1;
        shelf_repaint(shelf);
        return;
    }
    bool low = low_performance_enabled();
    RECT rect;
    if (!low && shelf->handle && GetWindowRect(shelf->handle, &rect))
    {
        int start_y = rect.top + (int)lround(RISE_DISTANCE * shelf_scale(shelf));
        shelf_motion_slide_window(shelf, rect.left, start_y, rect.left, rect.top,
            RISE_DURATION, EASE_OF(EASE_QUINTIC_OUT), true);
    }
    shelf->pop_shift_y = low ? (float)RISE_DISTANCE : 0;
    shelf->popping = true;
    shelf_motion_clock_reset(&shelf->pop_clock);
    shelf->surface_opacity = 0;
    shelf->surface_scale = RISE_START_SCALE;
    shelf->surface_dy = shelf->pop_shift_y;
    shelf_motion_request_frame(shelf);
}

static void update_pop(ShelfWindow *shelf, double time)
{
    if (!shelf->popping || !clock_tick(&shelf->pop_clock, time)) return;
    double elapsed = shelf->pop_clock.elapsed;
    double eased = ease_apply(EASE_OF(EASE_QUINTIC_OUT), fmin(1, elapsed / RISE_DURATION));
    shelf->surface_opacity = (float)ease_apply(EASE_OF(EASE_CUBIC_OUT), fmin(1, elapsed / RISE_FADE_DURATION));
    shelf->surface_scale = (float)(RISE_START_SCALE + (1 - RISE_START_SCALE) * eased);
    shelf->surface_dy = (float)(shelf->pop_shift_y * (1 - eased));
    if (elapsed < RISE_DURATION) return;
    shelf->popping = false;
    shelf->surface_opacity = 1;
    shelf->surface_scale = 1;
    shelf->surface_dx = 0;
    shelf->surface_dy = 0;
}

static RECT work_area_of(RECT rect)
{
    POINT center = { rect.left + (rect.right - rect.left) / 2, rect.top + (rect.bottom - rect.top) / 2 };
    MONITORINFO info = { .cbSize = sizeof(info) };
    GetMonitorInfoW(MonitorFromPoint(center, MONITOR_DEFAULTTONEAREST), &info);
    return info.rcWork;
}

static void exit_shown(void *context)
{
    ShelfWindow *shelf = context;
    window_set_cloaked(shelf->handle, true);
}

static void close_after_exit(void *data)
{
    ShelfWindow *shelf = data;
    shelf_window_close_now(shelf);
    shelf_window_release(shelf);
}

static void exit_finished(void *context)
{
    ShelfWindow *shelf = context;
    shelf->card = NULL;
    task_post(close_after_exit, shelf_window_retain(shelf));
}

bool shelf_play_exit(ShelfWindow *shelf)
{
    RECT rect = {0};
    GfxImage *face = shelf->handle && GetWindowRect(shelf->handle, &rect) ? ui_window_capture(shelf->ui) : NULL;
    ShelfCard *card = face ? shelf_card_rent() : NULL;
    if (!card)
    {
        gfx_image_release(face);
        return false;
    }
    double scale = shelf_scale(shelf);
    RECT work = work_area_of(rect);
    CardMotion motion = card_motion_exit(shelf->entrance == ENTRANCE_EDGE ? shelf->edge : EDGE_NONE,
        shelf->flipped_on_horizontal_axis, rect, work, scale);
    shelf->card = card;
    shelf_card_play(card, rect, work, scale, face, &motion, exit_shown, exit_finished, shelf);
    gfx_image_release(face);
    return true;
}

/* 逐帧更新 */

void shelf_animate(UiWindow *window, void *context, double time)
{
    (void)window;
    ShelfWindow *shelf = context;
    if (shelf->closed) return;
    shelf_motion_update_slide(shelf, time);
    update_pop(shelf, time);
    shelf_motion_update_tweens(shelf, time);
    bool running = shelf->sliding || shelf->popping || shelf->motion_running;

    if (shelf->rank_rolling && clock_tick(&shelf->rank_clock, time))
    {
        double progress = fmin(1, shelf->rank_clock.elapsed / RANK_ROLL_DURATION);
        float eased = (float)ease_apply(EASE_OF(EASE_CUBIC_OUT), progress);
        shelf->rank_shift = 8 * (1 - eased);
        shelf->rank_opacity = eased;
        if (progress >= 1) shelf->rank_rolling = false;
    }
    running |= shelf->rank_rolling;
    running |= anim_update(&shelf->fan, time);
    running |= shelf_motion_update_common_anims(shelf, time);
    if (running) shelf_motion_request_frame(shelf);
}
