// 置物架的拖入、拖出与 X11 拖放适配（从 shelf_input.c 拆出），按风格各编译一遍（见 look_variant.h）。
#include "look_variant.h"
#include "shelf_window_internal.h"
#include "attachment_cache.h"
#ifdef _WIN32
#include "clipboard.h"
#else
#include "ui_linux.h"
#include "xdnd_linux.h"
#include <curl/curl.h>
#include <gdk/gdk.h>
#endif
#include "folder_watch.h"
#include "log.h"
#include "task.h"

#include <math.h>
#if defined(_WIN32) && defined(LOOK_VARIANT_CARDS)
#include <shellapi.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define OVERLAY_FADE_IN 0.120
#define OVERLAY_FADE_OUT 0.100
#define DRAG_OVER_INTERVAL 0.008        // 两次处理拖动悬停之间至少隔这么久（秒）
#define TILES_EXPAND_DURATION 0.180
#define TILES_COLLAPSE_DURATION 0.240
#define HOVER_DURATION 0.140

/* 拖入 */

#ifdef _WIN32
static DWORD preferred_effect(DWORD allowed)
{
    if (allowed & DROPEFFECT_COPY) return DROPEFFECT_COPY;
    if (allowed & DROPEFFECT_LINK) return DROPEFFECT_LINK;
    if (allowed & DROPEFFECT_MOVE) return DROPEFFECT_MOVE;
    return DROPEFFECT_COPY;
}

static void set_description(ShelfWindow *shelf, DropImageType type, const wchar_t *message)
{
    // 拖动途中系统不停地来问，说明没变时不用重新设置。
    if (shelf->has_last_description && shelf->last_description_type == type && wcs_equal(shelf->last_description, message))
        return;
    shelf->has_last_description = true;
    shelf->last_description_type = type;
    shelf->last_description = message;
    if (shelf->drag_data) drop_set_description(shelf->drag_data, type, message);
}
#endif

static void ease_to(Anim *anim, double to, double duration, bool animate)
{
    if (!animate || duration <= 0) anim_set(anim, to);
    else if (anim->value != to || anim->running) anim_start(anim, to, duration, EASE_OF(EASE_CUBIC_OUT));
}

// 展开时快速操作从按钮栏向上长高并淡入，按钮栏同时淡出。
static void apply_tiles(ShelfWindow *shelf, bool expanded, double duration)
{
    bool has_actions = shelf->actions.count > 0;
    double collapsed = has_actions ? SHELF_ACTION_BAR_HEIGHT : 0;
    // 卡片 94，上下外边距各 3，下面再留 7。
    double full = SHELF_ACTION_TILE_HEIGHT + 6 + 7;
    bool animate = duration > 0 && anim_enabled();
    ease_to(&shelf->tiles_height, expanded && has_actions ? full : collapsed, duration, animate);
    ease_to(&shelf->tiles_opacity, expanded ? 1 : 0, duration, animate);
    ease_to(&shelf->bar_opacity, expanded ? 0 : 1, duration, animate);
    shelf_request_frame(shelf);
    shelf_repaint(shelf);
}

void shelf_reset_tiles(ShelfWindow *shelf)
{
    shelf->tiles_expanded = false;
    apply_tiles(shelf, false, 0);
}

#ifdef _WIN32
static void set_tiles_expanded(ShelfWindow *shelf, bool expanded)
{
    if (expanded == shelf->tiles_expanded) return;
    shelf->tiles_expanded = expanded;
    apply_tiles(shelf, expanded, expanded ? TILES_EXPAND_DURATION : TILES_COLLAPSE_DURATION);
}
#endif

void shelf_set_hovered_action(ShelfWindow *shelf, int action, bool force)
{
    if (!force && action == shelf->hovered_action) return;
    shelf->hovered_action = action;
    bool animate = !force && anim_enabled();
    for (int index = 0; index < SHELF_MAX_ACTIONS; index++) ease_to(&shelf->tile_highlight[index], index == action ? 1 : 0, HOVER_DURATION, animate);
    ease_to(&shelf->frame_opacity, action < 0 ? 1 : 0.45, HOVER_DURATION, animate);
    shelf_request_frame(shelf);
    shelf_repaint(shelf);
}

#ifdef _WIN32
// 拖到哪张卡片上（四周多留 3）；卡片没展开时是 -1。
static int hit_test_tiles(ShelfWindow *shelf, float x, float y)
{
    if (!shelf->tiles_expanded) return -1;
    shelf_layout(shelf);
    for (int index = 0; index < shelf->actions.count; index++)
    {
        GfxRect tile = shelf->layout.tiles[index];
        if (x >= tile.left - 3 && y >= tile.top - 3 && x <= tile.right + 3 && y <= tile.bottom + 3)
            return index;
    }
    return -1;
}
#endif

static void prepare_drop_overlay(ShelfWindow *shelf)
{
    shelf_finish_motion(shelf);
    if (shelf->ui) ui_window_set_tooltip(shelf->ui, NULL);
    if (shelf->drag_from_shelf) shelf->drop_zone_text = STR_ReleaseToMoveHere;
    else if (shelf->model->count > 0) shelf->drop_zone_text = STR_ReleaseToAdd;
    else shelf->drop_zone_text = STR_ReleaseToHold;
}

static void show_drop_overlay_common(ShelfWindow *shelf)
{
    if (shelf->merge_hint == MERGE_HINT_NONE) shelf_reset_merge_charge(shelf);
    shelf_reset_tiles(shelf);
    shelf->overlay_hit = true;
    if (!shelf->overlay_visible) anim_set(&shelf->overlay_opacity, 0);
    shelf->overlay_visible = true;
    // 出场动画期间直接到位，避免与整体淡入叠加。
    if (shelf->popping)
    {
        anim_set(&shelf->overlay_opacity, 1);
        anim_set(&shelf->body_opacity, 0);
    }
    else
    {
        shelf_fade(&shelf->overlay_opacity, 1, OVERLAY_FADE_IN);
        shelf_fade(&shelf->body_opacity, 0, OVERLAY_FADE_OUT);
    }
    Color accent = theme_color(THEME_ACCENT);
    ui_window_set_border_color(shelf->ui, &accent);
    shelf_request_frame(shelf);
}

#ifdef LOOK_VARIANT_CARDS
#ifdef _WIN32
static int incoming_count(IDataObject *data)
{
    FORMATETC request = { CF_HDROP, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM medium = {0};
    if (IDataObject_GetData(data, &request, &medium) != S_OK) return 0;
    int count = 0;
    HDROP drop = (HDROP)GlobalLock(medium.hGlobal);
    if (drop)
    {
        count = (int)DragQueryFileW(drop, 0xFFFFFFFF, NULL, 0);
        GlobalUnlock(medium.hGlobal);
    }
    ReleaseStgMedium(&medium);
    return count;
}
#endif

void shelf_show_drop_overlay(ShelfWindow *shelf, IDataObject *data, int incoming)
{
    prepare_drop_overlay(shelf);
#ifdef _WIN32
    shelf->incoming = data ? incoming_count(data) : incoming;
#else
    (void)data;
    shelf->incoming = incoming;
#endif
    shelf_fan_out(shelf);
    show_drop_overlay_common(shelf);
}
#else
void shelf_show_drop_overlay(ShelfWindow *shelf)
{
    prepare_drop_overlay(shelf);
    show_drop_overlay_common(shelf);
}
#endif

static void end_drag(ShelfWindow *shelf, bool instant)
{
    if (shelf->handle) KillTimer(shelf->handle, SHELF_TIMER_LEAVE);
    shelf->drag_inside = false;
    shelf->drag_from_shelf = false;
    if (shelf->drag_data) IDataObject_Release(shelf->drag_data);
    shelf->drag_data = NULL;
    shelf->overlay_hit = false;
    shelf_set_hovered_action(shelf, -1, false);
    if (instant)
    {
        anim_set(&shelf->body_opacity, 1);
        anim_set(&shelf->overlay_opacity, 0);
    }
    else
    {
        shelf_fade(&shelf->body_opacity, 1, OVERLAY_FADE_IN);
        shelf_fade(&shelf->overlay_opacity, 0, OVERLAY_FADE_OUT);
    }
    shelf_reset_tiles(shelf);
    if (shelf->ui) ui_window_set_border_color(shelf->ui, NULL);
    shelf_request_frame(shelf);
}

void shelf_end_drag(ShelfWindow *shelf)
{
    end_drag(shelf, false);
}

#ifdef _WIN32
static ShelfWindow *target_shelf(IDropTarget *self)
{
    return ((struct ShelfDropTarget *)self)->shelf;
}

// 屏幕上的点换成窗口里的位置（DIP）。
static void client_point(ShelfWindow *shelf, POINTL point, float *x, float *y)
{
    POINT client = { point.x, point.y };
    ScreenToClient(shelf->handle, &client);
    float scale = shelf_scale(shelf);
    *x = client.x / scale;
    *y = client.y / scale;
}

static void apply_drag(ShelfWindow *shelf, POINTL point, DWORD *effect)
{
    ShelfModel *model = shelf->model;
    if (shelf->drag_from_self)
    {
        *effect = DROPEFFECT_NONE;
    }
    else if (shelf->drag_kind == DROP_NONE || model->busy)
    {
        *effect = DROPEFFECT_NONE;
        set_description(shelf, DROP_IMAGE_WARNING, S(model->busy ? STR_PleaseWait : STR_UnsupportedContent));
    }
    else
    {
        float x, y;
        client_point(shelf, point, &x, &y);
        // 拖到底部按钮区域时展开快速操作；展开后区域变高，移回上方的放置区域再收起。
        // 出场动画期间先不展开：晃动呼出时光标还在来回甩，播完后下一次移动再判断。
        if (shelf->actions.count > 0 && !shelf->popping)
        {
            shelf_layout(shelf);
            set_tiles_expanded(shelf, y >= shelf->layout.tiles_host.top);
        }
        int action = hit_test_tiles(shelf, x, y);
        shelf_set_hovered_action(shelf, action, false);
        if (action >= 0 && !drop_can_provide_files(shelf->drag_kind))
        {
            *effect = DROPEFFECT_NONE;
            set_description(shelf, DROP_IMAGE_WARNING, S(STR_FilesOnlyAction));
        }
        else
        {
            *effect = preferred_effect(*effect);
            // 在快速操作上时光标旁写操作名称；在放置区域上不写，放置区域里已经写着“松开以添加”等。
            if (action >= 0) set_description(shelf, DROP_IMAGE_LABEL, shelf->action_labels[action]);
            else set_description(shelf, DROP_IMAGE_INVALID, L"");
        }
    }
    drop_helper_over(shelf->drop_helper, *effect);
}

static void update_drag(ShelfWindow *shelf, POINTL point, DWORD *effect)
{
    apply_drag(shelf, point, effect);
    shelf->drag_effects = *effect;
    QueryPerformanceCounter(&shelf->drag_over_handled);
}

static HRESULT STDMETHODCALLTYPE target_query_interface(IDropTarget *self, REFIID id, void **object)
{
    if (IsEqualIID(id, &IID_IUnknown) || IsEqualIID(id, &IID_IDropTarget))
    {
        // 交出去的指针也要算一份引用：系统用完会 Release，不加的话置物架会被提前释放。
        *object = self;
        IDropTarget_AddRef(self);
        return S_OK;
    }
    *object = NULL;
    return E_NOINTERFACE;
}

// 拖放目标嵌在置物架里，系统持有它时也就持有置物架：登记时系统留一份（注销时放掉），拖动经过时拖放循环也会另留一份。
// 拖动进行中置物架关闭了，系统手上的那份直到拖动结束才放掉，这期间置物架还在，回调看到 closed 后什么都不做。
static ULONG STDMETHODCALLTYPE target_add_ref(IDropTarget *self)
{
    ShelfWindow *shelf = target_shelf(self);
    shelf_window_retain(shelf);
    return (ULONG)shelf->references;
}

static ULONG STDMETHODCALLTYPE target_release(IDropTarget *self)
{
    ShelfWindow *shelf = target_shelf(self);
    ULONG remaining = shelf->references > 1 ? (ULONG)shelf->references - 1 : 0;
    shelf_window_release(shelf);
    return remaining;
}

static HRESULT STDMETHODCALLTYPE target_drag_enter(IDropTarget *self, IDataObject *data, DWORD keys, POINTL point, DWORD *effect)
{
    (void)keys;
    ShelfWindow *shelf = target_shelf(self);
    if (shelf->closing || shelf->closed)
    {
        *effect = DROPEFFECT_NONE;
        return S_OK;
    }
    shelf->last_drag_over = GetTickCount64();
    bool fresh = !shelf->drag_inside;
    if (fresh)
    {
        shelf->drag_inside = true;
        if (shelf->drag_data) IDataObject_Release(shelf->drag_data);
        shelf->drag_data = data;
        IDataObject_AddRef(data);
        wchar_t *source = drop_source_shelf_id(data);
        shelf->drag_from_self = source && wcs_equal(source, shelf->model->id);
        free(source);
        // 另一个置物架上的项目：松手后由那个置物架交过来。
        shelf->drag_from_shelf = !shelf->drag_from_self && shelf_drag_session_from(data) != NULL;
        shelf->drag_kind = shelf->drag_from_self ? DROP_NONE : drop_classify(data);
#ifdef LOOK_VARIANT_CARDS
        if (!shelf->drag_from_self && shelf->drag_kind != DROP_NONE && !shelf->model->busy)
            shelf_show_drop_overlay(shelf, data, 0);
#else
        if (!shelf->drag_from_self && shelf->drag_kind != DROP_NONE && !shelf->model->busy)
            shelf_show_drop_overlay(shelf);
#endif
    }
    // 出场期间拖出窗口又回来时，拖入的状态还留着，只需要重新接上拖动图像和说明。
    if (fresh || shelf->image_left)
    {
        shelf->image_left = false;
        shelf->has_last_description = false;
        drop_helper_enter(shelf->drop_helper, shelf->handle, data, *effect & preferred_effect(*effect));
    }
    update_drag(shelf, point, effect);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE target_drag_over(IDropTarget *self, DWORD keys, POINTL point, DWORD *effect)
{
    (void)keys;
    ShelfWindow *shelf = target_shelf(self);
    if (shelf->closed)
    {
        *effect = DROPEFFECT_NONE;
        return S_OK;
    }
    shelf->last_drag_over = GetTickCount64();
    // 光标每动一下来源程序就问一次，间隔内的询问直接给出上次的结果。
    if (shelf_seconds_since(shelf->drag_over_handled) < DRAG_OVER_INTERVAL) *effect = shelf->drag_effects;
    else update_drag(shelf, point, effect);
    return S_OK;
}

static bool cursor_inside(ShelfWindow *shelf)
{
    RECT rect;
    POINT cursor;
    return shelf->handle && GetWindowRect(shelf->handle, &rect) && GetCursorPos(&cursor) && PtInRect(&rect, cursor);
}

static HRESULT STDMETHODCALLTYPE target_drag_leave(IDropTarget *self)
{
    ShelfWindow *shelf = target_shelf(self);
    if (shelf->closed) return S_OK;
    bool inside = cursor_inside(shelf);
    if (!inside)
    {
        drop_helper_leave(shelf->drop_helper);
        shelf->image_left = true;
    }
    // 出场动画期间真的拖出去了也先留着：晃动呼出时光标常常甩出窗口又回来；回来时接着用，没回来就由计时器收起。
    if (inside || shelf->popping) SetTimer(shelf->handle, SHELF_TIMER_LEAVE, 220, NULL);
    else shelf_end_drag(shelf);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE target_drop(IDropTarget *self, IDataObject *data, DWORD keys, POINTL point, DWORD *effect)
{
    (void)keys;
    ShelfWindow *shelf = target_shelf(self);
    if (shelf->closed)
    {
        *effect = DROPEFFECT_NONE;
        return S_OK;
    }
    float x, y;
    client_point(shelf, point, &x, &y);
    // 悬停的处理有间隔，松手时按松手的位置再判断一次落在哪张快速操作卡片上。
    int action = hit_test_tiles(shelf, x, y);
    bool from_self = shelf->drag_from_self;
    DropContentKind kind = shelf->drag_kind;
    ShelfDragSession *session = from_self ? NULL : shelf_drag_session_from(data);
#ifdef LOOK_VARIANT_CARDS
    // 松手时摊开的牌留在堆叠上，等新牌落进中间再合拢。来自另一个置物架的项目稍后才交过来，那时摊开的牌已经收好，这里照常淡回去。
    bool fan = action < 0 && !session && !from_self && !shelf->model->expanded && shelf_take_fan(shelf);
    end_drag(shelf, fan);
#else
    shelf_end_drag(shelf);
#endif

    if (from_self || kind == DROP_NONE || shelf->model->busy || shelf->closing || (action >= 0 && !drop_can_provide_files(kind)))
    {
        *effect = DROPEFFECT_NONE;
        drop_helper_drop(shelf->drop_helper, data, *effect);
        if (!from_self && kind == DROP_NONE) shelf_notify(shelf, S(STR_SourceProvidedNothing), false);
        return S_OK;
    }
    *effect = preferred_effect(*effect);
    drop_helper_drop(shelf->drop_helper, data, *effect);
    shelf->model->has_interacted = true;
    // 来自另一个置物架：记下放在了这里，拖动结束后那边把项目交过来；放到快速操作上时照常读取文件来处理。
    if (session && action < 0)
    {
        shelf_drag_session_drop_on(session, shelf, x, y);
        return S_OK;
    }

    if (action >= 0 && action < shelf->actions.count)
    {
        // 直接放到快速操作上：只要文件，读好后交给这个操作。
        Receive *receive = xcalloc(1, sizeof(Receive));
        receive->shelf = shelf_window_retain(shelf);
        receive->for_action = true;
        quick_action_clone(&receive->action, &shelf->actions.items[action]);
        shelf->receiving++;
        shelf_show_receiving(shelf, S(STR_ReadingDrop));
        drop_read(data, true, false, &shelf->model->lifetime_over, shelf_received, receive);
        return S_OK;
    }

#ifdef LOOK_VARIANT_CARDS
    if (fan) shelf_hold_fan(shelf);
#endif
    // 文件很多、在网络盘上，或磁盘很久没用时，读取可能要好几秒：这期间显示正在读取。
    Receive *receive = xcalloc(1, sizeof(Receive));
    receive->shelf = shelf_window_retain(shelf);
    receive->x = x;
    receive->y = y;
    shelf->receiving++;
    shelf_show_receiving(shelf, S(STR_ReadingDrop));
    int files = drop_read(data, false, true, &shelf->model->lifetime_over, shelf_received, receive);
    if (files > 1 && shelf->receiving > 0)
    {
        wchar_t *text = str_reading_files(files);
        shelf_show_receiving(shelf, text);
        free(text);
    }
    return S_OK;
}

static IDropTargetVtbl target_functions = {
    target_query_interface, target_add_ref, target_release, target_drag_enter, target_drag_over, target_drag_leave, target_drop
};

void shelf_register_drop_target(ShelfWindow *shelf)
{
    shelf->drop_target.base.lpVtbl = &target_functions;
    shelf->drop_target.shelf = shelf;
    shelf->drop_helper = drop_helper_create();
    HRESULT result = RegisterDragDrop(shelf->handle, &shelf->drop_target.base);
    shelf->drop_registered = SUCCEEDED(result);
    if (!shelf->drop_registered) log_error(L"置物架无法接收拖放\r\nHRESULT 0x%08lX", (unsigned long)result);
}

void shelf_revoke_drop_target(ShelfWindow *shelf)
{
    if (!shelf->drop_registered || !shelf->handle) return;
    shelf->drop_registered = false;
    RevokeDragDrop(shelf->handle);
    if (shelf->drag_data) IDataObject_Release(shelf->drag_data);
    shelf->drag_data = NULL;
}

/* 拖出 */

// 拖出：被拖的牌或行变淡，取消或留在置物架上时恢复，移走的由移除动画接着淡出。
void shelf_begin_drag_out(ShelfWindow *shelf, ShelfItem **items, int count)
{
    ShelfModel *model = shelf->model;
    if (count == 0 || model->busy || shelf->dragging_out) return;
    shelf_window_retain(shelf);
    // 刚在别处改了名或挪了位置的文件先找回来，再检查还在不在；之后拖出期间不再跟着改名走。
    shelf_model_relink(model, items, count);
    shelf->dragging_out = true;
    model->dragging_out = true;
    ReleaseCapture();
    ui_window_set_tooltip(shelf->ui, NULL);

    ShelfItem **files = xalloc((size_t)count * sizeof(ShelfItem *));
    ShelfItem **others = xalloc((size_t)count * sizeof(ShelfItem *));
    int file_count = 0, other_count = 0;
    for (int index = 0; index < count; index++)
    {
        ShelfItem *item = items[index];
        if (!shelf_item_is_file_system(item)) others[other_count++] = item;
        else if (shelf_item_refresh_availability(item)) files[file_count++] = item;
    }
    shelf_repaint(shelf);
    // 有文件要拖出时，一起选中的文本和链接各写成一个文件跟着走，不再被落下。
    StrList extra = {0};
    if (file_count > 0 && other_count > 0) shelf_model_write_for_drag(model, others, other_count, &extra);
    bool carried = file_count > 0 && extra.count == other_count && other_count > 0;
    ShelfItem **dragged = xalloc((size_t)count * sizeof(ShelfItem *));
    int dragged_count = 0;
    if (file_count > 0)
    {
        memcpy(dragged, files, (size_t)file_count * sizeof(ShelfItem *));
        dragged_count = file_count;
        if (carried)
        {
            memcpy(dragged + dragged_count, others, (size_t)other_count * sizeof(ShelfItem *));
            dragged_count += other_count;
        }
    }
    else
    {
        memcpy(dragged, others, (size_t)other_count * sizeof(ShelfItem *));
        dragged_count = other_count;
    }
    for (int index = 0; index < dragged_count; index++) shelf_item_retain(dragged[index]);

    shelf_dim_dragged(shelf, items, count);
    // 从列表里只拖出一部分时，下边伸出“新置物架”，放上去就拆成一个新的置物架。
    if (model->expanded && count < model->count) split_pad_show_for(shelf);
    ShelfDragSession session = { shelf, NULL, 0, 0, false };
    shelf_drag_session_begin(&session);
    DragOutRequest request = { shelf->handle, dragged, dragged_count, carried ? &extra : NULL, model->id, shelf->move_mode, shelf_scale(shelf) };
    // 拖进观察的文件夹的不算新文件。
    StrList names = {0};
    for (int index = 0; index < dragged_count; index++)
        if (shelf_item_is_file_system(dragged[index])) strlist_add(&names, dragged[index]->value);
    for (int index = 0; index < extra.count; index++) strlist_add(&names, extra.items[index]);
    folder_watch_drag_begin(&names);
    strlist_clear(&names);
    DragOutOutcome outcome = dragged_count > 0 ? drag_out(&request) : (DragOutOutcome){ DRAG_OUT_CANCELLED, false };
    folder_watch_drag_end();
    shelf_drag_session_end();
    SplitPlace place;
    bool has_place = split_pad_dismiss(&place);
    shelf->dragging_out = false;
    model->has_interacted = true;

    if (!shelf->closed)
    {
        if (session.target && !session.target->closing && !session.target->closed && session.target != shelf)
        {
            // 放到了另一个置物架上：项目交过去，这边按移走处理。
            shelf_receive(session.target, items, count, model, session.drop_x, session.drop_y);
            shelf_let_go(shelf, items, count);
        }
        else if (session.split && has_place)
        {
            POINT cursor;
            GetCursorPos(&cursor);
            shelf_split_off(shelf, items, count, &place, &cursor);
        }
        else if (outcome.result != DRAG_OUT_CANCELLED)
        {
            // 聊天软件和浏览器常在放下之后才读取文件，临时附件要多保留一会儿。
            for (int index = 0; index < dragged_count; index++)
                if (dragged[index]->temporary || !shelf_item_is_file_system(dragged[index]))
                    shelf_model_keep_temporary_files(model);
            shelf_model_apply_drag_out(model, dragged, dragged_count, outcome.result, shelf_close_when_empty());
        }
        else if (outcome.refused && dragged_count > 0)
        {
            bool all_text = true;
            for (int index = 0; index < dragged_count && all_text; index++) all_text = !shelf_item_is_file_system(dragged[index]);
            POINT cursor;
            GetCursorPos(&cursor);
            if (all_text && !shelves_contain_point(cursor))
                shelf_offer_convert(shelf, dragged, dragged_count);
        }
    }
    model->dragging_out = false;
    shelf_restore_dimmed(shelf);
    if (session.target) shelf_window_release(session.target);
    for (int index = 0; index < dragged_count; index++) shelf_item_release(dragged[index]);
    free(dragged);
    free(files);
    free(others);
    strlist_clear(&extra);
    shelf_window_release(shelf);
}

#else
// Linux 的拖入拖出走 GdkDrop / GdkDrag，接在 ui_window 的 GTK 后端上；读取结果和移除逻辑和 Windows 共用。

static GdkContentProvider *linux_drag_prepare(UiWindow *window, void *context, double x, double y, GdkDragAction *actions, void **data);
static void drag_out_finished(UiWindow *window, void *context, void *data, GdkDragAction action);

static DropContentKind classify_drop(GdkDrop *drop)
{
    if (!drop) return DROP_NONE;
    GdkContentFormats *formats = gdk_drop_get_formats(drop);
    // 和 ui_window 里 drop target 的类型顺序保持一致：有图片就按图片接。
    if (gdk_content_formats_contain_gtype(formats, GDK_TYPE_TEXTURE)) return DROP_IMAGE;
    if (gdk_content_formats_contain_gtype(formats, GDK_TYPE_FILE_LIST) || gdk_content_formats_contain_gtype(formats, G_TYPE_FILE))
        return DROP_FILES;
    if (gdk_content_formats_contain_gtype(formats, G_TYPE_STRING)) return DROP_TEXT;
    return DROP_NONE;
}

/* 拖图片时顺便读来的来源信息 */
// 浏览器拖图往往同时给 GdkTexture 和 GdkFileList：纹理是解码好的一帧（动画只剩第一帧），
// 原文件才保得住格式和动画。文件列表里有本地路径就用原文件；只有网页地址时在放下后下载原图；
// 都没有才照旧把纹理存成 PNG。悬停时先把列表读出来，松手比读完还快就照旧用纹理。
// Chrome 拖网页图片时不给图片也不给文件列表，只给网址和一份 application/octet-stream;name="原名"，
// 后者就是原图本身：悬停时读进内存，放下时存成文件，不用联网，也不再只收到一个链接。

typedef struct DropPrefetch
{
    ShelfWindow *shelf;     // 置物架还想要结果时非空（持有引用），不要了清空
    StrList paths;          // 来源给的本地文件
    char *uri;              // 没有本地文件时的第一个 http(s) 地址
    char *image_name;       // 来源直接给原图时的文件名
    GBytes *image;          // 来源直接给的原图内容
    bool done;              // 读取回调已经跑过
} DropPrefetch;

static DropPrefetch *drop_prefetch;
// 置物架弹出来的时候 GTK 会先发一次离开再发松开：离开时先别丢，等一小会儿。
#define DROP_PREFETCH_GRACE_MILLISECONDS 3000
static guint drop_prefetch_timer;

static void drop_prefetch_free(DropPrefetch *prefetch)
{
    if (prefetch->shelf) shelf_window_release(prefetch->shelf);
    strlist_clear(&prefetch->paths);
    free(prefetch->uri);
    g_free(prefetch->image_name);
    if (prefetch->image) g_bytes_unref(prefetch->image);
    free(prefetch);
}

static void drop_prefetch_clear(void)
{
    DropPrefetch *prefetch = drop_prefetch;
    drop_prefetch = NULL;
    if (!prefetch) return;
    if (prefetch->done) drop_prefetch_free(prefetch);
    else
    {
        // 回调还在路上，结构由它收尾。
        shelf_window_release(prefetch->shelf);
        prefetch->shelf = NULL;
    }
}

static void drop_prefetch_cancel_timer(void)
{
    if (!drop_prefetch_timer) return;
    g_source_remove(drop_prefetch_timer);
    drop_prefetch_timer = 0;
}

static gboolean drop_prefetch_timer_fired(gpointer data)
{
    (void)data;
    drop_prefetch_timer = 0;
    drop_prefetch_clear();
    return G_SOURCE_REMOVE;
}

// 置物架弹出的瞬间 GTK 会先发离开、紧接着才发松开；离开时留一会儿，等松开用完再收。
static void drop_prefetch_clear_later(void)
{
    drop_prefetch_cancel_timer();
    drop_prefetch_timer = g_timeout_add(DROP_PREFETCH_GRACE_MILLISECONDS, drop_prefetch_timer_fired, NULL);
}

static void drop_prefetch_done(GObject *source, GAsyncResult *result, gpointer data)
{
    DropPrefetch *prefetch = data;
    GError *error = NULL;
    const GValue *value = gdk_drop_read_value_finish(GDK_DROP(source), result, &error);
    prefetch->done = true;
    if (error)
    {
        if (prefetch->shelf) log_info(L"拖入：读取来源的文件列表失败（%hs）", error->message);
        g_error_free(error);
    }
    else if (prefetch->shelf && value)
    {
        GSList *files = NULL;
        bool owned_list = false;
        if (G_VALUE_TYPE(value) == GDK_TYPE_FILE_LIST)
        {
            files = gdk_file_list_get_files(g_value_get_boxed(value));
            owned_list = true;
        }
        else if (G_VALUE_TYPE(value) == G_TYPE_FILE)
        {
            GFile *file = g_value_get_object(value);
            if (file) files = g_slist_append(NULL, file);
            owned_list = true;
        }
        for (GSList *each = files; each; each = each->next)
        {
            char *path = g_file_get_path(G_FILE(each->data));
            if (path)
            {
                wchar_t *wide = wide_from_utf8(path, strlen(path));
                if (wide)
                {
                    strlist_add(&prefetch->paths, wide);
                    free(wide);
                }
                g_free(path);
                continue;
            }
            char *uri = g_file_get_uri(G_FILE(each->data));
            if (uri && !prefetch->uri && (g_str_has_prefix(uri, "http://") || g_str_has_prefix(uri, "https://")))
                prefetch->uri = g_strdup(uri);
            g_free(uri);
        }
        if (owned_list) g_slist_free(files);
        if (prefetch->paths.count > 0)
            log_info(L"拖入：来源同时给了 %d 个本地文件，放下时用文件", prefetch->paths.count);
        else if (prefetch->uri)
            log_info(L"拖入：来源的文件列表里只有网址 %hs，放下时下载原图", prefetch->uri);
        else
            log_info(L"拖入：来源的文件列表里没有本地文件，放下时仍旧用图片");
    }
    if (!prefetch->shelf) drop_prefetch_free(prefetch);
}

#define REMOTE_IMAGE_MAX_BYTES (128ll * 1024 * 1024)
#define DROP_CONTENTS_PREFIX "application/octet-stream;name="

static bool is_image_extension(const char *name);

// 找出来源直接给的图片文件内容（Chrome 的 application/octet-stream;name="spin.gif"），返回格式名，name 带回文件名。
static const char *drop_image_contents_type(GdkContentFormats *formats, char **name)
{
    gsize count = 0;
    const char *const *types = gdk_content_formats_get_mime_types(formats, &count);
    for (gsize index = 0; index < count; index++)
    {
        if (!g_str_has_prefix(types[index], DROP_CONTENTS_PREFIX)) continue;
        const char *value = types[index] + strlen(DROP_CONTENTS_PREFIX);
        char *found = *value == '"' ? g_strndup(value + 1, strcspn(value + 1, "\"")) : g_strdup(value);
        if (*found && is_image_extension(found))
        {
            *name = found;
            return types[index];
        }
        g_free(found);
    }
    return NULL;
}

static void drop_image_read(GObject *source, GAsyncResult *result, gpointer data)
{
    DropPrefetch *prefetch = data;
    GError *error = NULL;
    gssize size = g_output_stream_splice_finish(G_OUTPUT_STREAM(source), result, &error);
    prefetch->done = true;
    if (prefetch->shelf && size > 0 && size <= REMOTE_IMAGE_MAX_BYTES)
    {
        prefetch->image = g_memory_output_stream_steal_as_bytes(G_MEMORY_OUTPUT_STREAM(source));
        log_info(L"拖入：来源直接给了原图 %hs（%lld 字节），放下时存成文件", prefetch->image_name, (long long)size);
    }
    else if (prefetch->shelf)
        log_info(L"拖入：读取来源给的原图失败（%lld 字节，%hs）", (long long)size, error ? error->message : "大小不对");
    if (error) g_error_free(error);
    g_object_unref(source);
    if (!prefetch->shelf) drop_prefetch_free(prefetch);
}

static void drop_image_opened(GObject *source, GAsyncResult *result, gpointer data)
{
    DropPrefetch *prefetch = data;
    GError *error = NULL;
    GInputStream *stream = gdk_drop_read_finish(GDK_DROP(source), result, NULL, &error);
    if (!stream)
    {
        prefetch->done = true;
        if (prefetch->shelf) log_info(L"拖入：读取来源给的原图失败（%hs）", error ? error->message : "");
        if (error) g_error_free(error);
        if (!prefetch->shelf) drop_prefetch_free(prefetch);
        return;
    }
    GOutputStream *memory = g_memory_output_stream_new_resizable();
    g_output_stream_splice_async(memory, stream, G_OUTPUT_STREAM_SPLICE_CLOSE_SOURCE | G_OUTPUT_STREAM_SPLICE_CLOSE_TARGET,
        G_PRIORITY_DEFAULT, NULL, drop_image_read, prefetch);
    g_object_unref(stream);
}

static void drop_prefetch_start(ShelfWindow *shelf, GdkDrop *drop)
{
    drop_prefetch_cancel_timer();
    drop_prefetch_clear();
    if (!drop) return;
    GdkContentFormats *formats = gdk_drop_get_formats(drop);
    if (!formats) return;
    // 只给文件列表时本来就会按文件收；只有同时给纹理和文件列表时才需要挑一下。
    bool texture = gdk_content_formats_contain_gtype(formats, GDK_TYPE_TEXTURE);
    bool file_list = gdk_content_formats_contain_gtype(formats, GDK_TYPE_FILE_LIST);
    bool file = gdk_content_formats_contain_gtype(formats, G_TYPE_FILE);
    char *name = NULL;
    const char *contents = file_list || file ? NULL : drop_image_contents_type(formats, &name);
    if (!contents && !(texture && (file_list || file))) return;
    DropPrefetch *prefetch = xcalloc(1, sizeof(DropPrefetch));
    prefetch->shelf = shelf_window_retain(shelf);
    drop_prefetch = prefetch;
    if (contents)
    {
        prefetch->image_name = name;
        const char *types[] = { contents, NULL };
        gdk_drop_read_async(drop, types, G_PRIORITY_DEFAULT, NULL, drop_image_opened, prefetch);
        return;
    }
    gdk_drop_read_value_async(drop, file_list ? GDK_TYPE_FILE_LIST : G_TYPE_FILE, G_PRIORITY_DEFAULT, NULL,
        drop_prefetch_done, prefetch);
}

// 放下时取走这次拖动的来源信息；置物架对不上或还没读完就当作没有。
static DropPrefetch *drop_prefetch_take(void)
{
    drop_prefetch_cancel_timer();
    DropPrefetch *prefetch = drop_prefetch;
    drop_prefetch = NULL;
    if (!prefetch) return NULL;
    // 每次“进入”都会重置预读，所以放下时留下的这份一定属于当前这次拖动，直接用。
    if (prefetch->done) return prefetch;
    log_info(L"拖入：来源信息还没读完，这次照旧处理");
    shelf_window_release(prefetch->shelf);
    prefetch->shelf = NULL;
    return NULL;
}

/* 网页图片：放下后下载原图 */
// 网页里的图片拖出来时文件列表里只有网址。纹理只剩一帧，下载原文件才保得住 webp/gif 的动画。

// 打不开的地址要尽快退回 PNG，不能让置物架一直停在“正在下载”。
#define REMOTE_IMAGE_CONNECT_TIMEOUT_MS 8000L
#define REMOTE_IMAGE_TIMEOUT_MS 20000L
#define REMOTE_IMAGE_LOW_SPEED_BYTES 1024L
#define REMOTE_IMAGE_LOW_SPEED_TIME_SECONDS 8L

// 临时附件文件夹里的一个文件交给置物架：文件夹由置物架持有，项目移除后连同文件一起清理。拿走 path。
static void receive_cached_file(ShelfWindow *shelf, const wchar_t *directory, wchar_t *path, float x, float y)
{
    DropReadResult *result = xcalloc(1, sizeof(DropReadResult));
    result->with_facts = true;
    result->entries = xcalloc(1, sizeof(DroppedEntry));
    result->entries[0].kind = ITEM_FILE;
    result->entries[0].temporary = true;
    result->entries[0].value = path;
    result->entries[0].has_facts = file_facts_read(path, &result->entries[0].facts);
    result->entries[0].type_name = file_type_name(path);
    result->count = 1;
    strlist_add(&result->caches, directory);
    Receive *receive = xcalloc(1, sizeof(Receive));
    receive->shelf = shelf_window_retain(shelf);
    receive->x = x;
    receive->y = y;
    shelf->receiving++;
    shelf_received(result, receive);
}

typedef struct RemoteImage
{
    ShelfWindow *shelf;     // 持有引用，结束前交回或释放
    GdkTexture *fallback;   // 下载失败时退回把它存成 PNG
    char *uri;
    wchar_t *directory;     // 临时附件文件夹
    float x, y;
    wchar_t *path;          // 下载好的文件；NULL 表示失败
} RemoteImage;

typedef struct RemoteSink
{
    FILE *file;
    long long written;
} RemoteSink;

static size_t remote_receive(char *part, size_t size, size_t count, void *data)
{
    RemoteSink *sink = data;
    if (!size || !count) return 0;
    if ((long long)count > (REMOTE_IMAGE_MAX_BYTES - sink->written) / (long long)size) return 0;
    size_t bytes = size * count;
    if (fwrite(part, 1, bytes, sink->file) != bytes) return 0;
    sink->written += (long long)bytes;
    return bytes;
}

static const wchar_t *image_extension_for_type(const char *type)
{
    if (!type) return NULL;
    if (g_str_has_prefix(type, "image/webp")) return L".webp";
    if (g_str_has_prefix(type, "image/png")) return L".png";
    if (g_str_has_prefix(type, "image/jpeg")) return L".jpg";
    if (g_str_has_prefix(type, "image/gif")) return L".gif";
    if (g_str_has_prefix(type, "image/avif")) return L".avif";
    if (g_str_has_prefix(type, "image/bmp")) return L".bmp";
    if (g_str_has_prefix(type, "image/svg")) return L".svg";
    if (g_str_has_prefix(type, "image/tiff")) return L".tif";
    if (g_str_has_prefix(type, "image/x-icon") || g_str_has_prefix(type, "image/vnd.microsoft.icon")) return L".ico";
    return NULL;
}

static bool is_image_extension(const char *name)
{
    const char *dot = strrchr(name, '.');
    if (!dot) return false;
    static const char *const extensions[] = {
        "png", "jpg", "jpeg", "gif", "webp", "avif", "bmp", "svg", "tif", "tiff", "ico", "jxl", "heic", "heif"
    };
    for (size_t index = 0; index < sizeof(extensions) / sizeof(extensions[0]); index++)
        if (g_ascii_strcasecmp(dot + 1, extensions[index]) == 0) return true;
    return false;
}

static char *remote_name_from_url(const char *url)
{
    if (!url) return NULL;
    const char *end = url + strcspn(url, "?#");
    const char *slash = memrchr(url, '/', (size_t)(end - url));
    const char *start = slash ? slash + 1 : url;
    size_t length = (size_t)(end - start);
    if (length == 0) return NULL;
    char *encoded = g_strndup(start, length);
    char *decoded = g_uri_unescape_string(encoded, NULL);
    g_free(encoded);
    return decoded && *decoded ? decoded : (g_free(decoded), NULL);
}

static wchar_t *remote_image_name(const char *url, const char *content_type)
{
    bool image_type = content_type && g_ascii_strncasecmp(content_type, "image/", 6) == 0;
    if (content_type && *content_type && !image_type)
    {
        size_t length = strcspn(content_type, "; 	");
        const char generic[] = "application/octet-stream";
        if (length != sizeof(generic) - 1 || g_ascii_strncasecmp(content_type, generic, length) != 0)
            return NULL;
    }
    char *name = remote_name_from_url(url);
    bool image_extension = name && is_image_extension(name);
    if (!image_type && !image_extension)
    {
        g_free(name);
        return NULL;
    }
    WStr built = {0};
    if (name && *name)
    {
        wchar_t *wide = wide_from_utf8(name, strlen(name));
        if (wide)
        {
            wstr_append(&built, wide);
            free(wide);
        }
    }
    g_free(name);
    if (built.length == 0) wstr_append(&built, L"image");
    // 网址里的文件名没有图片扩展名（比如 foo.php、download）时补一个，方便以后认。
    if (!image_extension)
    {
        char *lower_type = content_type ? g_ascii_strdown(content_type, -1) : NULL;
        const wchar_t *extension = image_extension_for_type(lower_type);
        g_free(lower_type);
        if (extension) wstr_append(&built, extension);
    }
    StrList used = {0};
    wchar_t *raw = wstr_take(&built);
    wchar_t *safe = attachment_safe_name(raw, &used);
    free(raw);
    strlist_clear(&used);
    return safe;
}

static void remote_image_work(void *data)
{
    RemoteImage *job = data;
    static gsize curl_ready;
    if (g_once_init_enter(&curl_ready))
    {
        curl_global_init(CURL_GLOBAL_DEFAULT);
        g_once_init_leave(&curl_ready, 1);
    }
    wchar_t *temporary = path_join(job->directory, L"download.tmp");
    size_t temporary_length = 0;
    char *temporary_utf8 = utf8_from_wide(temporary, &temporary_length);
    free(temporary);
    FILE *file = temporary_utf8 ? fopen(temporary_utf8, "wb") : NULL;
    if (!file)
    {
        free(temporary_utf8);
        return;
    }
    CURL *curl = curl_easy_init();
    if (!curl)
    {
        fclose(file);
        remove(temporary_utf8);
        free(temporary_utf8);
        return;
    }
    RemoteSink sink = { file, 0 };
    curl_easy_setopt(curl, CURLOPT_URL, job->uri);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "DropShelf");
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, REMOTE_IMAGE_CONNECT_TIMEOUT_MS);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, REMOTE_IMAGE_TIMEOUT_MS);
    // 连上了但一直不动（被墙、源站卡住）也尽快放弃，退回 PNG。
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, REMOTE_IMAGE_LOW_SPEED_BYTES);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, REMOTE_IMAGE_LOW_SPEED_TIME_SECONDS);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, remote_receive);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &sink);
    CURLcode result = curl_easy_perform(curl);
    long status = 0;
    if (result == CURLE_OK) curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    char *effective = NULL, *content_type = NULL;
    curl_easy_getinfo(curl, CURLINFO_EFFECTIVE_URL, &effective);
    curl_easy_getinfo(curl, CURLINFO_CONTENT_TYPE, &content_type);
    bool complete = result == CURLE_OK && status >= 200 && status < 300 && sink.written > 0;
    wchar_t *name = complete ? remote_image_name(effective ? effective : job->uri, content_type) : NULL;
    if (name && *name)
    {
        wchar_t *final = path_join(job->directory, name);
        size_t final_length = 0;
        char *final_utf8 = utf8_from_wide(final, &final_length);
        if (final_utf8 && rename(temporary_utf8, final_utf8) == 0) job->path = final;
        else free(final);
        free(final_utf8);
    }
    free(name);
    curl_easy_cleanup(curl);
    fclose(file);
    if (!job->path)
    {
        remove(temporary_utf8);
        log_info(L"拖入：下载网页图片失败（%hs，HTTP %ld，%lld 字节，%hs）", job->uri, status, sink.written,
            curl_easy_strerror(result));
    }
    free(temporary_utf8);
}

static void remote_image_finished(void *data)
{
    RemoteImage *job = data;
    ShelfWindow *shelf = job->shelf;
    job->shelf = NULL;
    if (shelf) shelf->receiving--;
    if (shelf && !shelf->closed && !shelf->closing && job->path)
    {
        log_info(L"拖入：已下载网页图片 %ls", job->path);
        // 开始下载时已经记过一次“正在接收”，这里交还，receive_cached_file 会重新记。
        receive_cached_file(shelf, job->directory, job->path, job->x, job->y);
        job->path = NULL;
        free(job->directory);
        job->directory = NULL;
    }
    else if (shelf && !shelf->closed && !shelf->closing)
    {
        // 下载不成，照旧把纹理存成 PNG。
        if (shelf->receiving == 0) shelf_show_receiving(shelf, NULL);
        if (job->fallback) shelf_receive_texture_at(shelf, job->fallback, job->x, job->y);
    }
    if (shelf) shelf_window_release(shelf);
    if (job->directory) attachment_cache_release(job->directory);
    free(job->directory);
    free(job->path);
    if (job->fallback) g_object_unref(job->fallback);
    free(job->uri);
    free(job);
}

static void remote_image_start(ShelfWindow *shelf, GdkTexture *texture, const char *uri, float x, float y)
{
    wchar_t *directory = attachment_cache_create();
    if (!directory)
    {
        shelf_receive_texture_at(shelf, texture, x, y);
        return;
    }
    RemoteImage *job = xcalloc(1, sizeof(RemoteImage));
    job->shelf = shelf_window_retain(shelf);
    job->fallback = texture ? g_object_ref(texture) : NULL;
    job->uri = g_strdup(uri);
    job->directory = directory;
    job->x = x;
    job->y = y;
    shelf->receiving++;
    shelf_show_receiving(shelf, S(STR_DownloadingImage));
    task_run(remote_image_work, remote_image_finished, job);
}

// 粘贴（以及其他调用方）拿到的只是一帧纹理：有网址时下载原图，没有就照旧存 PNG。
void shelf_receive_remote_image_at(ShelfWindow *shelf, GdkTexture *texture, const char *uri, float x, float y)
{
    if (!shelf || shelf->closed || shelf->closing) return;
    if (!uri || !*uri)
    {
        if (texture) shelf_receive_texture_at(shelf, texture, x, y);
        return;
    }
    remote_image_start(shelf, texture, uri, x, y);
}

// 放下纹理时优先用来源同时给的东西：本地文件或者要下载的网址。
// 来源直接给的原图存进临时附件文件夹，当文件放进置物架。
static bool receive_source_image(ShelfWindow *shelf, const char *name, GBytes *image, float x, float y)
{
    wchar_t *directory = attachment_cache_create();
    if (!directory) return false;
    wchar_t *wide = wide_from_utf8(name, strlen(name));
    StrList used = {0};
    wchar_t *safe = attachment_safe_name(wide, &used);
    strlist_clear(&used);
    free(wide);
    wchar_t *path = path_join(directory, safe);
    free(safe);
    size_t utf8_length = 0;
    char *utf8 = utf8_from_wide(path, &utf8_length);
    gsize size = 0;
    const char *data = g_bytes_get_data(image, &size);
    GError *error = NULL;
    bool saved = utf8 && g_file_set_contents(utf8, data, (gssize)size, &error);
    free(utf8);
    if (!saved)
    {
        log_info(L"拖入：保存来源给的原图失败（%hs）", error ? error->message : "");
        if (error) g_error_free(error);
        attachment_cache_release(directory);
        free(directory);
        free(path);
        return false;
    }
    log_info(L"拖入：用来源给的原图代替链接：%ls", path);
    receive_cached_file(shelf, directory, path, x, y);
    free(directory);
    return true;
}

static bool drop_use_source_info(ShelfWindow *shelf, GdkTexture *texture, float x, float y)
{
    DropPrefetch *prefetch = drop_prefetch_take();
    if (!prefetch)
    {
        log_info(L"拖入：没有可用的来源文件信息，照旧处理");
        return false;
    }
    bool used = false;
    if (prefetch->image)
        used = receive_source_image(shelf, prefetch->image_name, prefetch->image, x, y);
    else if (prefetch->paths.count > 0)
    {
        log_info(L"拖入：用来源提供的 %d 个文件代替图片", prefetch->paths.count);
        shelf_receive_paths_at(shelf, &prefetch->paths, x, y);
        used = true;
    }
    else if (prefetch->uri)
    {
        log_info(L"拖入：用网址下载原图代替图片：%hs", prefetch->uri);
        remote_image_start(shelf, texture, prefetch->uri, x, y);
        used = true;
    }
    drop_prefetch_free(prefetch);
    return used;
}

// 文件列表里的本地路径放进 paths；网页一类的地址没有本地路径，放进 uris 当链接。
static void add_file_paths(GdkFileList *list, StrList *paths, StrList *uris)
{
    GSList *files = gdk_file_list_get_files(list);
    for (GSList *each = files; each; each = each->next)
    {
        char *path = g_file_get_path(G_FILE(each->data));
        if (!path)
        {
            // 浏览器拖链接、拖网页图片时给的是 http(s) 地址：没有本地文件，按链接收。
            char *uri = g_file_get_uri(G_FILE(each->data));
            if (uri && (g_str_has_prefix(uri, "http://") || g_str_has_prefix(uri, "https://")))
            {
                wchar_t *wide = wide_from_utf8(uri, strlen(uri));
                if (wide)
                {
                    strlist_add(uris, wide);
                    free(wide);
                }
            }
            if (uri) g_free(uri);
            continue;
        }
        wchar_t *wide = wide_from_utf8(path, strlen(path));
        if (wide)
        {
            strlist_add(paths, wide);
            free(wide);
        }
        g_free(path);
    }
    g_slist_free(files);
}

void shelf_receive_paths_at(ShelfWindow *shelf, const StrList *paths, float x, float y)
{
    if (paths->count == 0) return;
    Receive *receive = xcalloc(1, sizeof(Receive));
    receive->shelf = shelf_window_retain(shelf);
    receive->x = x;
    receive->y = y;
    shelf->receiving++;
    shelf_show_receiving(shelf, S(STR_ReadingDrop));
    drop_read_paths(paths, shelf_received, receive);
}

void shelf_receive_text_at(ShelfWindow *shelf, const wchar_t *text, float x, float y)
{
    wchar_t *trimmed = wcs_trim_dup(text ? text : L"");
    if (!trimmed || !*trimmed)
    {
        free(trimmed);
        return;
    }
    DropReadResult *result = xcalloc(1, sizeof(DropReadResult));
    result->entries = xcalloc(1, sizeof(DroppedEntry));
    result->entries[0].kind = text_is_single_url(trimmed) ? ITEM_LINK : ITEM_TEXT;
    result->entries[0].value = trimmed;
    result->count = 1;
    Receive *receive = xcalloc(1, sizeof(Receive));
    receive->shelf = shelf_window_retain(shelf);
    receive->x = x;
    receive->y = y;
    shelf->receiving++;
    shelf_received(result, receive);
}

// 浏览器拖来的网页地址（链接、网页图片的地址）：没有本地文件，当成链接放进去。
static void receive_links_at(ShelfWindow *shelf, const StrList *uris, float x, float y)
{
    if (uris->count == 0) return;
    DropReadResult *result = xcalloc(1, sizeof(DropReadResult));
    result->entries = xcalloc((size_t)uris->count, sizeof(DroppedEntry));
    for (int index = 0; index < uris->count; index++)
    {
        result->entries[index].kind = ITEM_LINK;
        result->entries[index].value = wcs_dup(uris->items[index]);
    }
    result->count = uris->count;
    Receive *receive = xcalloc(1, sizeof(Receive));
    receive->shelf = shelf_window_retain(shelf);
    receive->x = x;
    receive->y = y;
    shelf->receiving++;
    shelf_received(result, receive);
}

void shelf_receive_texture_at(ShelfWindow *shelf, GdkTexture *texture, float x, float y)
{
    wchar_t *directory = attachment_cache_create();
    if (!directory) return;
    wchar_t *path = path_join(directory, L"image.png");
    size_t utf8_length = 0;
    char *utf8 = utf8_from_wide(path, &utf8_length);
    gboolean saved = utf8 ? gdk_texture_save_to_png(texture, utf8) : FALSE;
    free(utf8);
    if (!saved)
    {
        attachment_cache_release(directory);
        free(path);
        free(directory);
        return;
    }
    receive_cached_file(shelf, directory, path, x, y);
    free(directory);
}

struct LinuxDragOut
{
    ShelfWindow *shelf;
    ShelfItem **items;
    int count;
    // 改由 X11 拖动源分几批送时，每项跟着第几批走（-1 是没送）；NULL 表示都在第一批里。
    int *parts;
    bool transferred;           // 已经交给别的置物架，结束时不要再按拖出的结果处理
};
typedef struct LinuxDragOut LinuxDragOut;
static LinuxDragOut *current_drag_out;

static const wchar_t *drop_kind_label(DropContentKind kind, bool from_self)
{
    if (from_self) return L"本程序自己的拖动";
    if (kind == DROP_FILES) return L"文件";
    if (kind == DROP_IMAGE) return L"图片";
    if (kind == DROP_TEXT) return L"文字";
    return L"不支持的内容";
}

static bool drop_from_self(ShelfWindow *shelf, double x, double y, GdkDragAction *action)
{
    LinuxDragOut *out = current_drag_out;
    if (!out || shelf->model->busy) return false;
    if (out->shelf == shelf)
    {
        int row = -1;
        ShelfTarget target = shelf_hit_test(shelf, (float)x, (float)y, &row);
        int index = (target == TARGET_ROW || target == TARGET_ROW_REMOVE) ? row : shelf->model->count;
        out->transferred = true;
        shelf_model_move(shelf->model, out->items, out->count, index);
        log_info(L"拖入：在原来的置物架上重排，放到第 %d 项", index);
        if (action) *action = GDK_ACTION_MOVE;
        return true;
    }
    if (!out->shelf->closed && !out->shelf->closing)
    {
        out->transferred = true;
        shelf->model->has_interacted = true;
        shelf_receive(shelf, out->items, out->count, out->shelf->model, (float)x, (float)y);
        shelf_let_go(out->shelf, out->items, out->count);
        if (action) *action = GDK_ACTION_MOVE;
        return true;
    }
    return false;
}

static void drop_single_gfile(ShelfWindow *shelf, GFile *file, float x, float y)
{
    StrList paths = {0};
    StrList uris = {0};
    char *path = g_file_get_path(file);
    if (path)
    {
        wchar_t *wide = wide_from_utf8(path, strlen(path));
        if (wide)
        {
            strlist_add(&paths, wide);
            free(wide);
        }
        g_free(path);
    }
    else
    {
        char *uri = g_file_get_uri(file);
        if (uri && (g_str_has_prefix(uri, "http://") || g_str_has_prefix(uri, "https://")))
        {
            wchar_t *wide = wide_from_utf8(uri, strlen(uri));
            if (wide)
            {
                strlist_add(&uris, wide);
                free(wide);
            }
        }
        g_free(uri);
    }
    shelf_receive_paths_at(shelf, &paths, x, y);
    receive_links_at(shelf, &uris, x, y);
    strlist_clear(&paths);
    strlist_clear(&uris);
}

static void drop_external_value(ShelfWindow *shelf, const GValue *value, float x, float y)
{
    GType type = G_VALUE_TYPE(value);
    if (type == GDK_TYPE_FILE_LIST)
    {
        StrList paths = {0};
        StrList uris = {0};
        add_file_paths((GdkFileList *)g_value_get_boxed(value), &paths, &uris);
        shelf_receive_paths_at(shelf, &paths, x, y);
        receive_links_at(shelf, &uris, x, y);
        strlist_clear(&paths);
        strlist_clear(&uris);
    }
    else if (type == G_TYPE_FILE)
    {
        drop_single_gfile(shelf, g_value_get_object(value), x, y);
    }
    else if (type == G_TYPE_STRING)
    {
        if (drop_prefetch && drop_use_source_info(shelf, NULL, x, y)) return;
        const char *utf8 = g_value_get_string(value);
        wchar_t *wide = utf8 ? wide_from_utf8(utf8, strlen(utf8)) : NULL;
        if (wide)
        {
            shelf_receive_text_at(shelf, wide, x, y);
            free(wide);
        }
    }
    else if (type == GDK_TYPE_TEXTURE)
    {
        if (drop_use_source_info(shelf, g_value_get_object(value), x, y)) return;
        shelf_receive_texture_at(shelf, g_value_get_object(value), x, y);
    }
}

static bool shelf_drop_phase(ShelfWindow *shelf, UiDropPhase phase, DropContentKind incoming_kind,
    bool from_self, const GValue *value, double x, double y, GdkDragAction *action)
{
    if (shelf->closing || shelf->closed)
    {
        log_info(L"拖入：置物架已经关闭，忽略（阶段 %d）", (int)phase);
        return false;
    }
    switch (phase)
    {
        case UI_DROP_ENTER:
        {
            shelf->drag_inside = true;
            shelf->drag_from_self = from_self;
            shelf->drag_from_shelf = false;
            shelf->drag_kind = from_self ? DROP_NONE : incoming_kind;
            if (!from_self && shelf->drag_kind != DROP_NONE && !shelf->model->busy)
            {
#ifdef LOOK_VARIANT_CARDS
                shelf_show_drop_overlay(shelf, NULL, 0);
#else
                shelf_show_drop_overlay(shelf);
#endif
            }
            bool accepted = !shelf->model->busy && (from_self || shelf->drag_kind != DROP_NONE);
            log_info(L"拖入：识别为 %ls，置物架%ls，%ls", drop_kind_label(shelf->drag_kind, from_self),
                shelf->model->busy ? L"正忙" : L"空闲", accepted ? L"接受" : L"不接受");
            return accepted;
        }
        case UI_DROP_MOTION:
            log_trace(L"拖入：移动到（%g, %g）", x, y);
            return !shelf->model->busy && (from_self || shelf->drag_kind != DROP_NONE);
        case UI_DROP_LEAVE:
            log_info(L"拖入：离开置物架");
            shelf_end_drag(shelf);
            return true;
        case UI_DROP_DROP:
        {
            DropContentKind kind = incoming_kind;
            bool self = from_self;
            GType value_type = value ? G_VALUE_TYPE(value) : G_TYPE_INVALID;
            const char *type_name = (value_type != G_TYPE_INVALID && g_type_name(value_type))
                ? g_type_name(value_type) : "无";
            log_info(L"拖入：在（%g, %g）放下，识别为 %d，数据是 %hs，%ls",
                x, y, (int)kind, type_name, self ? L"本程序拖出的" : L"外部拖入");
            shelf_end_drag(shelf);
            if (self) return drop_from_self(shelf, x, y, action);
            if (kind == DROP_NONE || shelf->model->busy || !value) return false;
            shelf->model->has_interacted = true;
            drop_external_value(shelf, value, (float)x, (float)y);
            return true;
        }
    }
    return false;
}

static bool linux_drop(UiWindow *window, void *context, UiDropPhase phase, GdkDrop *drop, const GValue *value, double x, double y,
    GdkDragAction *action)
{
    (void)window;
    ShelfWindow *shelf = context;
    // 拖动是不是本程序从置物架里拖出去的那一次，要认准同一个 GdkDrag。
    // 不能只看一个全局开关：合成器漏发结束通知时，那个开关会一直留着，把之后拖进来的东西全当成自己的。
    // 也不能只看“是不是本程序的窗口”：设置页和输入框里拖出来的文字是要放进置物架的，不算自己拖出。
    GdkDrag *source = drop ? gdk_drop_get_drag(drop) : NULL;
    // 拖出的来源置物架已经关掉的话，这次拖动早就该结束了，按外部拖入处理。
    bool from_self = source && source == ui_active_drag() && current_drag_out && !current_drag_out->shelf->closed;
    DropContentKind kind = DROP_NONE;
    if (phase == UI_DROP_ENTER)
    {
        GdkContentFormats *formats = drop ? gdk_drop_get_formats(drop) : NULL;
        char *format_text = formats ? gdk_content_formats_to_string(formats) : NULL;
        log_info(L"拖入：进入置物架（%g, %g），格式 %hs，允许动作 0x%x，来自本程序 %ls", x, y,
            format_text ? format_text : "", (unsigned)(drop ? gdk_drop_get_actions(drop) : 0), from_self ? L"是" : L"否");
        g_free(format_text);
        drop_prefetch_cancel_timer();
        drop_prefetch_clear();
        if (!from_self)
        {
            kind = classify_drop(drop);
            if (drop) drop_prefetch_start(shelf, drop);
        }
    }
    else if (phase == UI_DROP_LEAVE) drop_prefetch_clear_later();
    else if (phase == UI_DROP_DROP)
    {
        if (!from_self) kind = classify_drop(drop);
        drop_prefetch_cancel_timer();
        // 放下的是文件，用不上这次读来的来源信息；图片和文字（Chrome 拖图时给的网址）还要用。
        if (!value || (G_VALUE_TYPE(value) != GDK_TYPE_TEXTURE && G_VALUE_TYPE(value) != G_TYPE_STRING)) drop_prefetch_clear();
    }
    bool accepted = shelf_drop_phase(shelf, phase, kind, from_self, value, x, y, action);
    if (!accepted || (phase == UI_DROP_DROP && from_self))
    {
        drop_prefetch_cancel_timer();
        drop_prefetch_clear();
    }
    return accepted;
}

/* X11 应用的拖放 */
// Hyprland 不会把 X11 源的拖动转给原生 Wayland 窗口（见 xdnd_linux.c），X11 拖放桥在探针或置物架的
// 位置放一个看不见的 X11 窗口接住拖动。数据在这里变回和 GTK 一样的 GValue，再走同一个 shelf_drop_phase。

static DropContentKind xdnd_kind(XdndKind kind)
{
    switch (kind)
    {
        case XDND_KIND_FILES: return DROP_FILES;
        case XDND_KIND_TEXT: return DROP_TEXT;
        case XDND_KIND_IMAGE: return DROP_IMAGE;
        default: return DROP_NONE;
    }
}

static const wchar_t *xdnd_kind_name(XdndKind kind)
{
    switch (kind)
    {
        case XDND_KIND_FILES: return L"文件列表";
        case XDND_KIND_TEXT: return L"文字";
        case XDND_KIND_IMAGE: return L"图片";
        default: return L"不支持的内容";
    }
}

// text/uri-list 里一行一个地址：本地文件变成路径，网页地址按链接收（和 GTK 那边一样）。
static GdkFileList *file_list_from_uri_list(const char *text)
{
    if (!text) return NULL;
    GSList *files = NULL;
    char **lines = g_strsplit(text, "\n", -1);
    for (int index = 0; lines[index]; index++)
    {
        char *line = lines[index];
        size_t length = strlen(line);
        while (length > 0 && (line[length - 1] == '\r' || line[length - 1] == ' ' || line[length - 1] == '\t')) line[--length] = 0;
        while (*line == ' ' || *line == '\t') line++;
        if (!*line || *line == '#') continue;
        if (g_str_has_prefix(line, "file://"))
        {
            char *path = g_filename_from_uri(line, NULL, NULL);
            if (path)
            {
                files = g_slist_append(files, g_file_new_for_path(path));
                g_free(path);
            }
        }
        else if (g_str_has_prefix(line, "http://") || g_str_has_prefix(line, "https://"))
            files = g_slist_append(files, g_file_new_for_uri(line));
    }
    g_strfreev(lines);
    if (!files) return NULL;
    GdkFileList *list = gdk_file_list_new_from_list(files);
    g_slist_free_full(files, g_object_unref);
    return list;
}

static void x11_drag_enter(void *context, XdndKind kind, double x, double y)
{
    ShelfWindow *shelf = context;
    GdkDragAction action = GDK_ACTION_COPY;
    drop_prefetch_cancel_timer();
    drop_prefetch_clear();
    log_info(L"X11 拖入：进入置物架（%g, %g），%ls", x, y, xdnd_kind_name(kind));
    shelf_drop_phase(shelf, UI_DROP_ENTER, xdnd_kind(kind), false, NULL, x, y, &action);
}

static void x11_drag_motion(void *context, XdndKind kind, double x, double y)
{
    ShelfWindow *shelf = context;
    GdkDragAction action = GDK_ACTION_COPY;
    shelf_drop_phase(shelf, UI_DROP_MOTION, xdnd_kind(kind), false, NULL, x, y, &action);
}

static void x11_drag_leave(void *context)
{
    ShelfWindow *shelf = context;
    log_info(L"X11 拖入：离开置物架");
    GdkDragAction action = 0;
    shelf_drop_phase(shelf, UI_DROP_LEAVE, DROP_NONE, false, NULL, 0, 0, &action);
}

static bool x11_drag_drop(void *context, const XdndPayload *payload, double x, double y)
{
    ShelfWindow *shelf = context;
    if (!payload) return false;
    GValue value = G_VALUE_INIT;
    bool have_value = false;
    if (payload->kind == XDND_KIND_FILES)
    {
        GdkFileList *list = file_list_from_uri_list(payload->text);
        if (list)
        {
            g_value_init(&value, GDK_TYPE_FILE_LIST);
            g_value_take_boxed(&value, list);
            have_value = true;
        }
    }
    else if (payload->kind == XDND_KIND_TEXT)
    {
        g_value_init(&value, G_TYPE_STRING);
        g_value_set_string(&value, payload->text ? payload->text : "");
        have_value = true;
    }
    else if (payload->kind == XDND_KIND_IMAGE && payload->image && payload->image_size > 0)
    {
        GBytes *bytes = g_bytes_new(payload->image, payload->image_size);
        GError *error = NULL;
        GdkTexture *texture = gdk_texture_new_from_bytes(bytes, &error);
        g_bytes_unref(bytes);
        if (texture)
        {
            g_value_init(&value, GDK_TYPE_TEXTURE);
            g_value_take_object(&value, texture);
            have_value = true;
        }
        else
        {
            log_info(L"X11 拖入：图片解不开（%hs）", error ? error->message : "?");
            g_clear_error(&error);
        }
    }
    log_info(L"X11 拖入：在（%g, %g）放下，%ls", x, y, xdnd_kind_name(payload->kind));
    GdkDragAction action = GDK_ACTION_COPY;
    bool accepted = shelf_drop_phase(shelf, UI_DROP_DROP, xdnd_kind(payload->kind), false, have_value ? &value : NULL, x, y, &action);
    if (G_IS_VALUE(&value)) g_value_unset(&value);
    return accepted;
}

static bool x11_drag_frame(void *context, int *x, int *y, int *width, int *height)
{
    ShelfWindow *shelf = context;
    if (!shelf || !shelf->ui) return false;
    return ui_window_frame(shelf->ui, x, y, width, height);
}

void shelf_register_drop_target(ShelfWindow *shelf)
{
    if (!shelf || !shelf->ui) return;
    ui_window_set_drop_handler(shelf->ui, linux_drop, shelf);
    ui_window_set_drag_handler(shelf->ui, linux_drag_prepare, drag_out_finished, shelf);
    // X11 应用的拖动接不到 Wayland 窗口上，给置物架也挂一个 X11 接放窗口。
    if (!shelf->xdnd_sink)
        shelf->xdnd_sink = xdnd_add_sink(shelf, x11_drag_enter, x11_drag_motion, x11_drag_leave, x11_drag_drop, x11_drag_frame);
}

void shelf_revoke_drop_target(ShelfWindow *shelf)
{
    if (!shelf || !shelf->ui) return;
    ui_window_set_drop_handler(shelf->ui, NULL, NULL);
    ui_window_set_drag_handler(shelf->ui, NULL, NULL, NULL);
    if (shelf->xdnd_sink)
    {
        xdnd_remove_sink(shelf->xdnd_sink);
        shelf->xdnd_sink = NULL;
    }
}

static GdkDragAction gdk_action(DWORD effects)
{
    GdkDragAction action = 0;
    if (effects & DROPEFFECT_COPY) action |= GDK_ACTION_COPY;
    if (effects & DROPEFFECT_MOVE) action |= GDK_ACTION_MOVE;
    if (effects & DROPEFFECT_LINK) action |= GDK_ACTION_LINK;
    return action;
}

// 拖出从哪个位置开始；标题栏、滚动条、按钮上不拖出。
static ShelfItem **drag_items_at(ShelfWindow *shelf, double x, double y, int *count)
{
    *count = 0;
    ShelfModel *model = shelf->model;
    int row = -1;
    ShelfTarget target = shelf_hit_test(shelf, (float)x, (float)y, &row);
    if (target == TARGET_STACK)
    {
        int total = model->count;
        if (total == 0) return NULL;
        ShelfItem **items = xalloc((size_t)total * sizeof(ShelfItem *));
        for (int index = 0; index < total; index++) items[index] = shelf_item_retain(model->items[index]);
        *count = total;
        return items;
    }
    if (target != TARGET_ROW || row < 0 || row >= model->count) return NULL;
    if (!model->items[row]->selected)
    {
        shelf_clear_selection(shelf);
        model->items[row]->selected = true;
    }
    ShelfItem **items = shelf_selected_items(shelf, count);
    for (int index = 0; index < *count; index++) shelf_item_retain(items[index]);
    return items;
}

static void drag_out_finished(UiWindow *window, void *context, void *data, GdkDragAction action)
{
    (void)window;
    (void)context;
    LinuxDragOut *out = data;
    if (!out) return;
    folder_watch_drag_end();
    ShelfWindow *shelf = out->shelf;
    SplitPlace place;
    bool had_place = split_pad_dismiss(&place);
    bool split = split_pad_take_request();
    if (shelf && !shelf->closed)
    {
        shelf->dragging_out = false;
        shelf->model->dragging_out = false;
        shelf->model->has_interacted = true;
        if (!out->transferred && split && had_place)
        {
            // 松手在“新置物架”上：拆成一个新的置物架。
            POINT cursor;
            GetCursorPos(&cursor);
            shelf_split_off(shelf, out->items, out->count, &place, &cursor);
        }
        else if (!out->transferred && action != 0)
        {
            DragOutResult result = (action & GDK_ACTION_MOVE) ? DRAG_OUT_MOVED : (action & GDK_ACTION_LINK) ? DRAG_OUT_LINKED : DRAG_OUT_COPIED;
            // 改由 X11 拖动源送的时候，只算对方确认收下的那几批；被拒、超时、没送出去的项目留在置物架上。
            ShelfItem **sent = out->items;
            int sent_count = out->count;
            uint32_t delivered = 0;
            if (xdnd_source_delivered(&delivered))
            {
                sent = xalloc((size_t)out->count * sizeof(ShelfItem *));
                sent_count = 0;
                for (int index = 0; index < out->count; index++)
                {
                    int part = out->parts ? out->parts[index] : 0;
                    if (part >= 0 && part < 32 && (delivered >> part & 1u))
                        sent[sent_count++] = out->items[index];
                }
                log_info(L"拖出：X11 拖动源确认送到 %d / %d 项", sent_count, out->count);
            }
            // 聊天软件和浏览器常在放下之后才读取文件，临时附件多保留一会儿。
            for (int index = 0; index < sent_count; index++)
                if (sent[index]->temporary || !shelf_item_is_file_system(sent[index]))
                    shelf_model_keep_temporary_files(shelf->model);
            if (sent_count > 0)
                shelf_model_apply_drag_out(shelf->model, sent, sent_count, result, shelf_close_when_empty());
            if (sent != out->items) free(sent);
        }
        shelf_restore_dimmed(shelf);
    }
    current_drag_out = NULL;
    for (int index = 0; index < out->count; index++) shelf_item_release(out->items[index]);
    free(out->items);
    free(out->parts);
    shelf_window_release(out->shelf);
    free(out);
}

static char *join_drag_text(ShelfItem **others, int other_count)
{
    WStr joined = {0};
    for (int index = 0; index < other_count; index++)
    {
        if (others[index]->kind != ITEM_TEXT && others[index]->kind != ITEM_LINK) continue;
        if (joined.length > 0) wstr_append(&joined, L"\n");
        wstr_append(&joined, others[index]->value);
    }
    char *utf8_text = joined.length > 0 ? utf8_from_wide(joined.data, NULL) : NULL;
    wstr_free(&joined);
    return utf8_text;
}

static GdkContentProvider *build_file_drag_provider(const StrList *extra, char *const *names, int object_count,
    GBytes *image_bytes, const char *image_mime)
{
    // 真实文件的 UTF-8 路径同时给 GTK 和 X11，临时 .txt 只加进 GTK 的文件列表。
    GFile **objects = g_new(GFile *, (gsize)object_count + (gsize)extra->count);
    int list_count = 0;
    for (; list_count < object_count; list_count++) objects[list_count] = g_file_new_for_path(names[list_count]);
    for (int index = 0; index < extra->count; index++)
    {
        char *utf8 = utf8_from_wide(extra->items[index], NULL);
        if (!utf8) continue;
        objects[list_count++] = g_file_new_for_path(utf8);
        free(utf8);
    }

    GdkFileList *list = list_count > 0 ? gdk_file_list_new_from_array(objects, (gsize)list_count) : NULL;
    for (int index = 0; index < list_count; index++) g_object_unref(objects[index]);
    g_free(objects);
    if (!list) return NULL;

    GdkContentProvider *files_provider = gdk_content_provider_new_typed(GDK_TYPE_FILE_LIST, list);
    GdkContentProvider *provider = files_provider;
    // GdkFileList 是 boxed 类型，不能用 g_object_unref。
    g_boxed_free(GDK_TYPE_FILE_LIST, list);

    GdkContentProvider *image = NULL;
    if (image_bytes && list_count == 1 && extra->count == 0)
        image = gdk_content_provider_new_for_bytes(image_mime, image_bytes);

    GdkContentProvider *parts[2];
    int part_count = 1;
    parts[0] = files_provider;
    if (image)
    {
        parts[part_count++] = image;
    }
    else if (object_count > 0)
    {
        // 补一份不带 charset 的 text/plain（微信等 X11 程序不认带 charset 的格式）；图片除外以免顶掉 image/png。
        GString *plain = g_string_new(NULL);
        for (int index = 0; index < object_count; index++)
        {
            if (plain->len > 0) g_string_append_c(plain, '\n');
            g_string_append(plain, names[index]);
        }
        gsize length = plain->len;
        char *text = g_string_free(plain, FALSE);
        GBytes *bytes = g_bytes_new_take(text, length);
        parts[part_count++] = gdk_content_provider_new_for_bytes("text/plain", bytes);
        g_bytes_unref(bytes);
    }
    // new_union 接管 parts 的所有权，调用后不再单独 unref。
    if (part_count > 1) provider = gdk_content_provider_new_union(parts, (gsize)part_count);
    return provider;
}

static void queue_xdnd_mixed_batches(ShelfItem **items, int count, char *const *names, int object_count,
    bool move, GBytes *image_bytes, const char *image_mime, int *item_parts)
{
    bool first = true;
    int part = 0;
    for (int index = 0; index < count; index++)
    {
        ShelfItem *item = items[index];
        char *one = NULL;
        if (shelf_item_is_file_system(item))
        {
            if (!shelf_item_refresh_availability(item)) continue;
            one = utf8_from_wide(item->value, NULL);
        }
        else if (item->kind == ITEM_TEXT || item->kind == ITEM_LINK)
        {
            if (item->value && *item->value) one = utf8_from_wide(item->value, NULL);
        }
        if (!one || !*one)
        {
            free(one);
            continue;
        }
        if (first)
        {
            if (shelf_item_is_file_system(item))
            {
                const char *first_mime = image_mime;
                bool reuse_image = object_count == 1 && strcmp(one, names[0]) == 0;
                GBytes *first_image = reuse_image ? image_bytes : xdnd_read_drag_image(one, &first_mime);
                xdnd_source_set_payload((const char *const *)&one, 1, NULL, NULL, move, first_image, first_mime);
                if (!reuse_image) g_clear_pointer(&first_image, g_bytes_unref);
            }
            else
            {
                xdnd_source_set_payload(NULL, 0, one, NULL, false, NULL, NULL);
            }
            first = false;
            item_parts[index] = 0;
        }
        else
        {
            bool queued = shelf_item_is_file_system(item)
                ? xdnd_source_add_batch((const char *const *)&one, 1, NULL)
                : xdnd_source_add_batch(NULL, 0, one);
            if (queued) item_parts[index] = ++part;
        }
        free(one);
    }
    if (first)
    {
        xdnd_source_set_payload((const char *const *)names, object_count, NULL, NULL, move, image_bytes, image_mime);
        for (int index = 0; index < count; index++)
        {
            if (shelf_item_is_file_system(items[index])) item_parts[index] = 0;
        }
    }
}

static void configure_xdnd_file_drag(ShelfItem **items, int count, char *const *names, int object_count,
    bool move, bool mixed_batch, bool mixed_smart, bool text_planned, const char *utf8_text,
    GBytes *image_bytes, const char *image_mime, int *item_parts)
{
    if (mixed_batch)
    {
        queue_xdnd_mixed_batches(items, count, names, object_count, move, image_bytes, image_mime, item_parts);
        return;
    }
    char *html = mixed_smart ? xdnd_source_html_build(utf8_text, (const char *const *)names, object_count) : NULL;
    xdnd_source_set_payload((const char *const *)names, object_count, NULL, html, move, image_bytes, image_mime);
    bool text_queued = text_planned && xdnd_source_add_batch(NULL, 0, utf8_text);
    if (item_parts)
    {
        for (int index = 0; index < count; index++)
        {
            if (shelf_item_is_file_system(items[index])) item_parts[index] = 0;
            else item_parts[index] = text_queued ? 1 : -1;
        }
    }
    free(html);
}

static GdkContentProvider *linux_drag_prepare(UiWindow *window, void *context, double x, double y,
    GdkDragAction *actions, void **data)
{
    (void)window;
    ShelfWindow *shelf = context;
    ShelfModel *model = shelf->model;
    if (shelf->closing || shelf->closed || model->busy || shelf->dragging_out)
    {
        log_trace(L"拖出：这次还不能开始（关闭 %ls，忙 %ls，已经在拖出 %ls）",
            shelf->closing || shelf->closed ? L"是" : L"否",
            model->busy ? L"是" : L"否", shelf->dragging_out ? L"是" : L"否");
        return NULL;
    }
    int count = 0;
    ShelfItem **items = drag_items_at(shelf, x, y, &count);
    if (!items || count == 0)
    {
        free(items);
        return NULL;
    }
    shelf_model_relink(model, items, count);
    shelf->dragging_out = true;
    model->dragging_out = true;
    ui_window_set_tooltip(shelf->ui, NULL);

    ShelfItem **files = xalloc((size_t)count * sizeof(ShelfItem *));
    ShelfItem **others = xalloc((size_t)count * sizeof(ShelfItem *));
    // 文件索引从前往后存，文本索引从后往前存。
    int *dragged_indices = xalloc((size_t)count * sizeof(int));
    int file_count = 0;
    int other_count = 0;
    bool has_temporary = false;
    for (int index = 0; index < count; index++)
    {
        ShelfItem *item = items[index];
        if (!shelf_item_is_file_system(item))
        {
            dragged_indices[count - 1 - other_count] = index;
            others[other_count++] = item;
        }
        else if (shelf_item_refresh_availability(item))
        {
            dragged_indices[file_count] = index;
            files[file_count++] = item;
            has_temporary |= item->temporary;
        }
    }

    int mixed = app_settings()->mixed_drag;
    if (file_count > 0 && other_count > 0 && mixed == MIXED_DRAG_TEXT) file_count = 0;
    bool mixed_text = file_count > 0 && other_count > 0 && mixed != MIXED_DRAG_FILES;
    bool mixed_smart = mixed_text && mixed == MIXED_DRAG_SMART;
    bool mixed_batch = mixed_text && mixed == MIXED_DRAG_BATCH;

    StrList extra = {0};
    if (mixed_text) shelf_model_write_for_drag(model, others, other_count, &extra);
    char *utf8_text = join_drag_text(others, other_count);
    bool text_planned = mixed_text && utf8_text && *utf8_text;

    int *item_parts = NULL;
    if (mixed_text)
    {
        item_parts = xalloc((size_t)count * sizeof(int));
        for (int index = 0; index < count; index++) item_parts[index] = -1;
    }

    GdkContentProvider *provider = NULL;
    ShelfItem **dragged = xalloc((size_t)count * sizeof(ShelfItem *));
    int dragged_count = 0;
    if (file_count > 0)
    {
        memcpy(dragged, files, (size_t)file_count * sizeof(ShelfItem *));
        dragged_count = file_count;
        if (text_planned)
        {
            memcpy(dragged + dragged_count, others, (size_t)other_count * sizeof(ShelfItem *));
            dragged_count += other_count;
        }
        for (int index = 0; index < dragged_count; index++) shelf_item_retain(dragged[index]);

        char **names = xalloc((size_t)file_count * sizeof(char *));
        int object_count = 0;
        for (int index = 0; index < file_count; index++)
        {
            char *utf8 = utf8_from_wide(files[index]->value, NULL);
            if (utf8) names[object_count++] = utf8;
        }
        const char *image_mime = NULL;
        GBytes *image_bytes = object_count == 1 ? xdnd_read_drag_image(names[0], &image_mime) : NULL;
        provider = build_file_drag_provider(&extra, names, object_count, image_bytes, image_mime);
        if (provider)
        {
            *actions = gdk_action(drag_allowed_effects(shelf->move_mode, has_temporary || extra.count > 0));
            if (!*actions) *actions = GDK_ACTION_COPY;
            bool move = (*actions & GDK_ACTION_MOVE) != 0;
            configure_xdnd_file_drag(items, count, names, object_count, move,
                mixed_batch, mixed_smart, text_planned, utf8_text, image_bytes, image_mime, item_parts);
        }
        g_clear_pointer(&image_bytes, g_bytes_unref);
        for (int index = 0; index < object_count; index++) free(names[index]);
        free(names);
    }
    else
    {
        for (int index = 0; index < other_count; index++)
        {
            if (others[index]->kind == ITEM_TEXT || others[index]->kind == ITEM_LINK)
                dragged[dragged_count++] = shelf_item_retain(others[index]);
        }
        if (utf8_text && *utf8_text)
        {
            provider = gdk_content_provider_new_typed(G_TYPE_STRING, utf8_text);
            xdnd_source_set_payload(NULL, 0, utf8_text, NULL, false, NULL, NULL);
        }
        *actions = GDK_ACTION_COPY;
    }

    free(utf8_text);
    strlist_clear(&extra);
    free(files);
    free(others);
    if (!provider || dragged_count == 0)
    {
        if (provider) g_object_unref(provider);
        for (int index = 0; index < dragged_count; index++) shelf_item_release(dragged[index]);
        free(dragged);
        free(item_parts);
        free(dragged_indices);
        shelf->dragging_out = false;
        model->dragging_out = false;
        for (int index = 0; index < count; index++) shelf_item_release(items[index]);
        free(items);
        return NULL;
    }

    LinuxDragOut *out = xcalloc(1, sizeof(LinuxDragOut));
    out->shelf = shelf_window_retain(shelf);
    out->items = dragged;
    out->count = dragged_count;
    if (item_parts)
    {
        out->parts = xalloc((size_t)dragged_count * sizeof(int));
        for (int index = 0; index < dragged_count; index++)
        {
            int original = index < file_count
                ? dragged_indices[index]
                : dragged_indices[count - 1 - (index - file_count)];
            out->parts[index] = item_parts[original];
        }
        free(item_parts);
    }
    free(dragged_indices);
    *data = out;
    current_drag_out = out;
    StrList paths = {0};
    for (int index = 0; index < dragged_count; index++)
        if (shelf_item_is_file_system(dragged[index])) strlist_add(&paths, dragged[index]->value);
    folder_watch_drag_begin(&paths);
    strlist_clear(&paths);
    shelf_dim_dragged(shelf, items, count);
    if (model->expanded && count < model->count) split_pad_show_for(shelf);
    for (int index = 0; index < count; index++) shelf_item_release(items[index]);
    free(items);
    return provider;
}

// Linux 的拖出由 GTK 的拖动源在拖动阈值到达时发起（见 linux_drag_prepare），共享代码里到阈值时的入口不用做别的。
void shelf_begin_drag_out(ShelfWindow *shelf, ShelfItem **items, int count)
{
    (void)shelf;
    (void)items;
    (void)count;
}
#endif

