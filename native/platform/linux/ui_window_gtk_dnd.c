// GTK4 拖放（拖入/拖出及过期拖动兜底）与输入框 GtkEntry 输入法覆盖层。
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "ui_window_gtk_internal.h"
#include "gesture_linux.h"
#include "xdnd_linux.h"
#include "log.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static GdkDrag *active_drag;
static GtkCssProvider *editor_css;

static void drag_guard_stop(UiWindow *window);
static void finish_stale_drag(UiWindow *window);
static void stop_stale_cancel(UiWindow *window);
static void schedule_stale_cancel(UiWindow *window);
static void release_drag_icon_label(UiWindow *window);

/* 文件拖入 */

static GdkDragAction drop_enter_motion(UiWindow *window, GdkDrop *drop, double x, double y, bool enter)
{
    if (!window->drop_handler || !drop) return 0;
    GdkDragAction action = gdk_drop_get_actions(drop);
    if (!(action & (GDK_ACTION_COPY | GDK_ACTION_MOVE))) action = GDK_ACTION_COPY | GDK_ACTION_MOVE;
    if (!window->drop_handler(window, window->drop_context, enter ? UI_DROP_ENTER : UI_DROP_MOTION, drop, NULL, x, y, &action))
        return 0;
    // GTK 要一个确定的动作：处理函数没挑时，和 Windows 版一样优先复制。
    if (action & GDK_ACTION_COPY) return GDK_ACTION_COPY;
    if (action & GDK_ACTION_MOVE) return GDK_ACTION_MOVE;
    return action;
}

static GdkDragAction on_drop_enter(GtkDropTarget *target, double x, double y, gpointer data)
{
    GdkDrop *drop = gtk_drop_target_get_current_drop(target);
    GdkContentFormats *formats = drop ? gdk_drop_get_formats(drop) : NULL;
    char *text = formats ? gdk_content_formats_to_string(formats) : NULL;
    log_info(L"GTK 拖放：进入窗口（%g, %g），格式 %hs，允许动作 0x%x", x, y, text ? text : "",
        (unsigned)(drop ? gdk_drop_get_actions(drop) : 0));
    g_free(text);
    GdkDragAction action = drop_enter_motion(data, drop, x, y, true);
    log_info(L"GTK 拖放：进入结果 0x%x（0 表示不接收）", (unsigned)action);
    return action;
}

static GdkDragAction on_drop_motion(GtkDropTarget *target, double x, double y, gpointer data)
{
    return drop_enter_motion(data, gtk_drop_target_get_current_drop(target), x, y, false);
}

static void on_drop_leave(GtkDropTarget *target, gpointer data)
{
    UiWindow *window = data;
    log_info(L"GTK 拖放：离开窗口");
    if (!window->drop_handler || window->destroyed) return;
    GdkDragAction action = 0;
    window->drop_handler(window, window->drop_context, UI_DROP_LEAVE, gtk_drop_target_get_current_drop(target), NULL, 0, 0, &action);
}

static gboolean on_drop(GtkDropTarget *target, const GValue *value, double x, double y, gpointer data)
{
    UiWindow *window = data;
    GType type = value ? G_VALUE_TYPE(value) : G_TYPE_INVALID;
    log_info(L"GTK 拖放：在（%g, %g）松开，数据是 %hs", x, y,
        type != G_TYPE_INVALID && g_type_name(type) ? g_type_name(type) : "无");
    if (!window->drop_handler || window->destroyed) return FALSE;
    GdkDrop *drop = gtk_drop_target_get_current_drop(target);
    if (!drop) return FALSE;
    GdkDragAction action = gdk_drop_get_actions(drop);
    bool accepted = window->drop_handler(window, window->drop_context, UI_DROP_DROP, drop, value, x, y, &action);
    log_info(L"GTK 拖放：松开结果 %ls", accepted ? L"已接收" : L"未接收");
    return accepted;
}

bool ui_drag_is_local(GdkDrag *drag)
{
    if (!drag) return false;
    GdkSurface *surface = gdk_drag_get_surface(drag);
    if (!surface) return false;
    for (UiWindow *window = ui_gtk_windows; window; window = window->next)
    {
        if (window->destroyed || !window->window) continue;
        if (gtk_native_get_surface(GTK_NATIVE(window->window)) == surface) return true;
    }
    return false;
}

GdkDrag *ui_active_drag(void)
{
    return active_drag;
}

// 合成器不一定会把拖动的结束事件送回来（Hyprland 上拖到没有窗口的地方就是这样），
// GTK 的拖动会一直挂着：之后从别的程序拖进来的东西都会被当成自己的拖动，怎么都放不进置物架。
// 这里盯着全局左键：已经松开而 GTK 还没结束，就主动取消这次拖动。
#define DRAG_GUARD_POLL_MILLISECONDS 50
#define DRAG_GUARD_GRACE_MICROSECONDS 100000
// 松开以后还等一会儿：给合成器和接收方正常结束的机会，迟迟等不到才当作漏发。
#define DRAG_GUARD_RELEASE_DELAY_MICROSECONDS 1000000

// 从置物架往 XWayland 程序（WPS 这类）拖的时候，Hyprland 转过去的那次拖动对面拿不到数据：
// 拖动期间它不让 X11 程序读 selection，对面只能退回粘贴剪贴板，或者干脆没反应。
// 光标停在 XWayland 窗口上够久，就把这次拖出换成自己的 Xdnd，数据直接由我们给。
static bool take_over_for_x11(void)
{
    if (xdnd_source_active()) return false;
    UiWindow *owner = NULL;
    for (UiWindow *window = ui_gtk_windows; window; window = window->next)
    {
        if (window->destroyed || !window->drag_active || !window->drag_data) continue;
        owner = window;
        break;
    }
    if (!owner) return false;
    // 光标还在置物架上时不算。置物架是层壳，不在合成器的窗口列表里，底下那个 X11 窗口会被
    // 当成“光标下的程序”——刚拖着没离开置物架就把 GTK 的拖动掐掉就错了。
    POINT cursor;
    int frame_x = 0, frame_y = 0, frame_width = 0, frame_height = 0;
    if (GetCursorPos(&cursor) && ui_window_frame(owner, &frame_x, &frame_y, &frame_width, &frame_height)
        && cursor.x >= frame_x && cursor.x < frame_x + frame_width && cursor.y >= frame_y
        && cursor.y < frame_y + frame_height)
        return false;
    if (!xdnd_source_should_take_over()) return false;
    // 复制模式（以及文字、链接这种本来就不能移走的）只接管旧拖动的数据 selection：
    // Hyprland 的拖动还留着，目标程序不会同时看到两个拖动源，也就不会把剪贴板里的东西再放一遍。
    // 移动模式要答应“移动”，旧拖动做不到，仍由自己的 X11 拖动源负责。
    if (xdnd_source_copy_only() && xdnd_source_assist_begin())
    {
        log_info(L"拖出：保留 Hyprland 的拖动，只替 X11 接收方提供数据");
        return false;
    }
    if (!xdnd_source_begin()) return false;
    if (!ui_drag_take_over(owner))
    {
        xdnd_source_abort();
        return false;
    }
    log_info(L"拖出：改由自己的 X11 拖动源送到光标下的程序");
    return true;
}

// 这次拖出的结果。拖动失败时 GDK 留着的还是最后协商出的动作——拖动一开始先经过置物架自己，
// 那时就定成了复制——不能当成送到了，否则在空白处松手，项目也会从置物架上消失。
static GdkDragAction drag_result(UiWindow *window, GdkDrag *drag)
{
    return drag && !window->drag_cancelled ? gdk_drag_get_selected_action(drag) : 0;
}

static gboolean drag_guard_tick(gpointer data)
{
    UiWindow *window = data;
    if (window->destroyed || !window->drag_active)
    {
        window->drag_guard = 0;
        return G_SOURCE_REMOVE;
    }
    if (g_get_monotonic_time() - window->drag_began_at < DRAG_GUARD_GRACE_MICROSECONDS)
        return G_SOURCE_CONTINUE;
    if (take_over_for_x11())
    {
        window->drag_guard = 0;
        return G_SOURCE_REMOVE;
    }
    int buttons = gesture_left_button_state();
    // 没看到过按下就松开的不算：可能是触摸板这种看不到左键的设备，宁可不收也不能把正常拖动掐掉。
    if (buttons == 1)
    {
        window->drag_saw_button = true;
        window->drag_released_at = 0;
        return G_SOURCE_CONTINUE;
    }
    if (buttons != 0 || !window->drag_saw_button) return G_SOURCE_CONTINUE;
    if (!window->drag_released_at) window->drag_released_at = g_get_monotonic_time();
    if (g_get_monotonic_time() - window->drag_released_at < DRAG_GUARD_RELEASE_DELAY_MICROSECONDS)
        return G_SOURCE_CONTINUE;
    log_info(L"GTK 拖动没有收到结束通知：左键已经松开，按拖动结束收尾（动作 0x%x，数据源留着让接收方取完）",
        (unsigned)drag_result(window, window->drag));
    window->drag_guard = 0;
    finish_stale_drag(window);
    return G_SOURCE_REMOVE;
}

static void drag_guard_stop(UiWindow *window)
{
    if (!window->drag_guard) return;
    g_source_remove(window->drag_guard);
    window->drag_guard = 0;
}

static void stop_stale_cancel(UiWindow *window)
{
    if (!window->stale_cancel_source) return;
    g_source_remove(window->stale_cancel_source);
    window->stale_cancel_source = 0;
}

static gboolean stale_cancel_fired(gpointer data)
{
    UiWindow *window = data;
    window->stale_cancel_source = 0;
    if (window->destroyed || !window->drag_stale) return G_SOURCE_REMOVE;
    GtkDragSource *source = window->drag_source;
    window->drag_stale = false;
    window->drag = NULL;
    if (!source) return G_SOURCE_REMOVE;
    log_info(L"拖出：GTK 那边一直没结束，取消挂着的拖动");
    gtk_drag_source_drag_cancel(source);
    return G_SOURCE_REMOVE;
}

// 收过尾以后 GdkDrag 还挂在合成器那边：取消得太早可能把接收方还在读的数据掐掉，
// 太晚又会让 Hyprland 以为我们还在拖，拖进来的东西进不来。等一小会儿再取消。
#define STALE_CANCEL_MILLISECONDS 1500

static void schedule_stale_cancel(UiWindow *window)
{
    if (!window->drag_stale || window->stale_cancel_source) return;
    window->stale_cancel_source = g_timeout_add(STALE_CANCEL_MILLISECONDS, stale_cancel_fired, window);
}

// 新的按下：不用再等，马上把挂着的拖动取消掉。
void ui_gtk_dnd_cancel_stale(void)
{
    for (UiWindow *window = ui_gtk_windows; window; window = window->next)
    {
        if (!window->drag_stale) continue;
        GtkDragSource *source = window->drag_source;
        stop_stale_cancel(window);
        window->drag_stale = false;
        window->drag = NULL;
        if (!source) continue;
        log_info(L"拖出：新的按下，取消上一轮挂着的 GTK 拖动");
        gtk_drag_source_drag_cancel(source);
    }
}

// 合成器迟迟不把拖动的结束送回来时，替 GTK 按“这次拖动已经结束”收尾：
// 通知 GDK 到此为止（藏起跟着光标的拖动图标、清掉全局的拖动状态），置物架这边也恢复原样。
// 但 GdkDrag 和它的数据源故意留着不取消——接收方这时可能还在取数据，
// 提前取消会把内容掐断（拖到 WPS 里就是内容不全、图片放不进去）。留着的那次拖动等下次从这里拖出时再真正取消。
static void finish_stale_drag(UiWindow *window)
{
    if (!window->drag_active) return;
    GdkDrag *drag = window->drag;
    void *data = window->drag_data;
    window->drag_active = false;
    window->drag_stale = true;
    window->drag_data = NULL;
    active_drag = NULL;
    drag_guard_stop(window);
    schedule_stale_cancel(window);
    xdnd_source_assist_finish();
    if (drag) gdk_drag_drop_done(drag, TRUE);
    release_drag_icon_label(window);
    if (window->drag_end && data)
        window->drag_end(window, window->drag_context, data, drag_result(window, drag));
}

static void release_drag_icon_label(UiWindow *window)
{
    if (!window->drag_icon_label) return;
    g_object_unref(window->drag_icon_label);
    window->drag_icon_label = NULL;
}

// 窗口关掉或不再管拖放时，GTK 不会替我们结束进行中的拖动，先取消掉，别让拖动状态卡在全局。
void ui_gtk_dnd_release_active(UiWindow *window)
{
    if (!window->drag_active) return;
    window->drag_active = false;
    window->drag_stale = false;
    window->drag = NULL;
    active_drag = NULL;
    drag_guard_stop(window);
    stop_stale_cancel(window);
    xdnd_source_assist_finish();
    // 先摘掉 drag_data：取消 GTK 拖动时可能同步发来 drag-end，那边会把它当成迟到的通知忽略。
    // 这次拖出不会再有结束回调，窗口又马上要销毁，不在这里按取消收尾就会连同置物架引用一起漏掉。
    void *data = window->drag_data;
    window->drag_data = NULL;
    if (window->drag_source) gtk_drag_source_drag_cancel(window->drag_source);
    release_drag_icon_label(window);
    if (data && window->drag_end) window->drag_end(window, window->drag_context, data, 0);
}

bool ui_drag_take_over(UiWindow *window)
{
    if (!window || window->destroyed || !window->drag_active || !window->drag_data || !window->drag_source)
        return false;
    GtkDragSource *drag_source = window->drag_source;
    window->drag_taken_over = true;
    window->drag_active = false;
    window->drag = NULL;
    window->drag_stale = false;
    if (active_drag) active_drag = NULL;
    drag_guard_stop(window);
    // 取消 GTK 的拖动：Hyprland 那边那次拖动跟着结束，对方也就不会再收到它发过去的 Xdnd，
    // 免得两个拖动源同时往一个窗口上放。drag-end 可能紧接着就到，收尾留给 X11 拖动源。
    gtk_drag_source_drag_cancel(drag_source);
    release_drag_icon_label(window);
    return true;
}

void ui_drag_taken_over_finished(GdkDragAction action)
{
    for (UiWindow *window = ui_gtk_windows; window; window = window->next)
    {
        if (!window->drag_taken_over) continue;
        window->drag_taken_over = false;
        void *data = window->drag_data;
        window->drag_data = NULL;
        if (!data || !window->drag_end) return;
        log_info(L"拖出：X11 拖动源收尾，动作 0x%x", (unsigned)action);
        window->drag_end(window, window->drag_context, data, action);
        return;
    }
}

void ui_window_set_drop_handler(UiWindow *window, UiDropHandler handler, void *context)
{
    if (!window) return;
    window->drop_handler = handler;
    window->drop_context = context;
    log_info(L"拖放：窗口%ls接收文件拖入（层壳 %ls）", handler ? L"开始" : L"不再", window->layer ? L"是" : L"否");
}

void ui_window_set_drag_handler(UiWindow *window, UiDragPrepare prepare, UiDragEnd end, void *context)
{
    if (!window) return;
    // 收掉处理器时如果还在拖动，先让它按取消收尾，再换掉回调，否则这次拖动永远结束不了。
    if (!prepare)
    {
        ui_gtk_dnd_release_active(window);
        // 交给 X11 拖动源的那次拖出不归 GTK 管：这里也要让它收尾，不然置物架一直停在“正在拖”。
        if (window->drag_taken_over) xdnd_source_abort();
    }
    window->drag_prepare = prepare;
    window->drag_end = end;
    window->drag_context = context;
}

// GTK 默认把拖出去的文字整段做成拖动图标里的一个 GtkLabel。文字很长时这个标签会宽得
// 离谱（很多行时还会非常高），拖动图标窗口跟着变得巨大：GL 渲染时 NVIDIA 会报
// Xid 13“3D HEIGHT CT Violation”，显卡通道被重置，严重时整个桌面一起崩。
// 图标只需要让人看出拖的是什么，这里只留开头几十个字符。
#define DRAG_ICON_TEXT_CHARACTERS 32

static char *drag_icon_preview(const char *text)
{
    GString *out = g_string_sized_new(4 * DRAG_ICON_TEXT_CHARACTERS);
    int characters = 0;
    bool space = false;
    const char *cursor = text;
    while (*cursor && characters < DRAG_ICON_TEXT_CHARACTERS)
    {
        gunichar code = g_utf8_get_char(cursor);
        if (g_unichar_isspace(code))
        {
            if (out->len > 0) space = true;
        }
        else
        {
            if (space)
            {
                g_string_append_c(out, ' ');
                characters++;
                space = false;
                if (characters >= DRAG_ICON_TEXT_CHARACTERS) break;
            }
            char bytes[8];
            int length = g_unichar_to_utf8(code, bytes);
            g_string_append_len(out, bytes, length);
            characters++;
        }
        cursor = g_utf8_next_char(cursor);
    }
    if (*cursor) g_string_append(out, "…");
    return g_string_free(out, FALSE);
}

// 文字拖动时换成一个截短的、单行的拖动图标；文件等其它内容仍用 GTK 自己的默认图标。
static void set_drag_icon(UiWindow *window, GtkDragSource *source, GdkContentProvider *provider)
{
    bool text = false;
    GdkContentFormats *formats = gdk_content_provider_ref_formats(provider);
    if (formats) text = gdk_content_formats_contain_gtype(formats, G_TYPE_STRING);
    gdk_content_formats_unref(formats);
    if (!text)
    {
        // 上一次拖文字设过的图标不能用在下一次拖文件上。
        release_drag_icon_label(window);
        gtk_drag_source_set_icon(source, NULL, 0, 0);
        return;
    }
    char *preview = NULL;
    GValue value = G_VALUE_INIT;
    if (gdk_content_provider_get_value(provider, &value, NULL))
    {
        if (G_VALUE_HOLDS_STRING(&value)) preview = drag_icon_preview(g_value_get_string(&value));
        g_value_unset(&value);
    }
    // 取不到文字（或者全是空白）也不能退回 GTK 的默认图标：那正是照整段文字生成大标签的路径。
    if (preview && !*preview)
    {
        g_free(preview);
        preview = NULL;
    }
    // GTK 看到没有图标就会照整段文字生成一个标签。先放一个 1x1 的透明图标挡住它，
    // 真正的截短标签在 drag-begin 里换进拖动图标（见 on_drag_begin）。
    static const guint8 transparent[4] = { 0, 0, 0, 0 };
    GBytes *bytes = g_bytes_new_static(transparent, sizeof transparent);
    GdkTexture *texture = gdk_memory_texture_new(1, 1, GDK_MEMORY_DEFAULT, bytes, 4);
    g_bytes_unref(bytes);
    gtk_drag_source_set_icon(source, GDK_PAINTABLE(texture), 0, 0);
    g_object_unref(texture);
    release_drag_icon_label(window);
    if (!preview) return;
    GtkWidget *label = gtk_label_new(preview);
    g_free(preview);
    // gtk_label_new 给的是浮动引用。先 sink 成窗口自己持有的引用，交给拖动图标时父容器会再加一份；
    // release_drag_icon_label 的 unref 才和窗口这份配对，否则图标销毁后指针悬空。
    g_object_ref_sink(label);
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
    gtk_label_set_lines(GTK_LABEL(label), 1);
    gtk_label_set_max_width_chars(GTK_LABEL(label), DRAG_ICON_TEXT_CHARACTERS);
    window->drag_icon_label = label;
}

static GdkContentProvider *on_drag_prepare(GtkDragSource *source, double x, double y, gpointer data)
{
    UiWindow *window = data;
    if (!window->drag_prepare || window->destroyed) return NULL;
    // GTK 已经在准备新一次拖动了，说明上一次拖动对它来说早该结束了。可 WPS 这类程序常常
    // 不回结束通知，置物架还停在“正在拖出”，新的拖出就会被自己挡回去。这里先按漏发收尾。
    // 不先收掉的话，用户越急着连续拖，左键一直按着，拖动的兜底收尾也永远等不到松开。
    if (window->drag_active)
    {
        log_info(L"拖出：上一次拖动还挂着，先收尾再开始新的拖动");
        finish_stale_drag(window);
    }
    // 正常情况下按下时已经取消过上一轮挂着的拖动了（见 cancel_stale_drags）。这里只把指针放掉，
    // 不能再调 gtk_drag_source_drag_cancel：这时候 GTK 正在准备当前这次拖动，会把新的取消掉。
    if (window->drag_stale)
    {
        stop_stale_cancel(window);
        window->drag_stale = false;
        window->drag = NULL;
    }
    GdkDragAction actions = GDK_ACTION_COPY;
    window->drag_data = NULL;
    GdkContentProvider *provider = window->drag_prepare(window, window->drag_context, x, y, &actions, &window->drag_data);
    if (!provider)
    {
        window->drag_data = NULL;
        return NULL;
    }
    gtk_drag_source_set_actions(source, actions ? actions : GDK_ACTION_COPY);
    set_drag_icon(window, source, provider);
    return provider;
}

static void on_drag_begin(GtkDragSource *source, GdkDrag *drag, gpointer data)
{
    UiWindow *window = data;
    // 上一轮拖动没收到结束通知的话，新的拖动一开就把旧的那次忘掉。
    if (active_drag && active_drag != drag) log_info(L"上一次拖动没有收到结束通知，新的拖动开始时忘掉它");
    log_info(L"拖出：GTK 拖动开始");
    stop_stale_cancel(window);
    active_drag = drag;
    window->drag_source = source;
    window->drag = drag;
    window->drag_active = true;
    window->drag_stale = false;
    window->drag_cancelled = false;
    window->drag_saw_button = gesture_left_button_state() == 1;
    window->drag_released_at = 0;
    window->drag_began_at = g_get_monotonic_time();
    // 文字拖动：把截短的标签换进拖动图标（prepare 里只放了个透明占位）。
    if (window->drag_icon_label)
    {
        GtkWidget *icon = gtk_drag_icon_get_for_drag(drag);
        if (icon) gtk_drag_icon_set_child(GTK_DRAG_ICON(icon), window->drag_icon_label);
    }
    if (!window->drag_guard)
        window->drag_guard = g_timeout_add(DRAG_GUARD_POLL_MILLISECONDS, drag_guard_tick, window);
}

static gboolean on_drag_cancel(GtkDragSource *source, GdkDrag *drag, GdkDragCancelReason reason, gpointer data)
{
    (void)source;
    UiWindow *window = data;
    if (!window->destroyed && window->drag == drag)
    {
        window->drag_cancelled = true;
        log_info(L"拖出：GTK 拖动没有送出去（原因 %d）", (int)reason);
    }
    return FALSE;
}

static void on_drag_end(GtkDragSource *source, GdkDrag *drag, gboolean delete_data, gpointer data)
{
    (void)source;
    (void)delete_data;
    UiWindow *window = data;
    if (window->destroyed) return;
    if (active_drag == drag) active_drag = NULL;
    // 迟到的结束通知：可能是更早一次拖动的，也可能已经由 finish_stale_drag 收过尾了。
    // 不认准是哪一个就收尾，会把正在进行的拖动或置物架状态弄乱。
    if (window->drag != drag)
    {
        log_info(L"拖出结束：收到更早一次拖动的结束通知，忽略");
        return;
    }
    bool was_stale = window->drag_stale;
    window->drag = NULL;
    window->drag_active = false;
    window->drag_stale = false;
    drag_guard_stop(window);
    stop_stale_cancel(window);
    // 复制模式接管过 selection 的话，等接收方把数据取完再交回去。
    xdnd_source_assist_finish();
    release_drag_icon_label(window);
    if (window->drag_taken_over)
    {
        // 这次拖出已经交给 X11 拖动源：GTK 的拖动只是被取消了，收尾等 X11 那边谈完再说。
        log_info(L"拖出结束：GTK 的拖动收起来了，由 X11 拖动源继续");
        return;
    }
    if (was_stale)
    {
        // 已经按漏发收过尾、也回调过置物架了，这里只把 GTK 拖动的残留清掉。
        log_info(L"拖出结束：收到迟到的 GTK 结束通知");
        return;
    }
    GdkDragAction action = drag_result(window, drag);
    log_info(L"拖出结束：收到 GTK 的结束通知，动作 0x%x", (unsigned)action);
    if (window->drag_end) window->drag_end(window, window->drag_context, window->drag_data, action);
    window->drag_data = NULL;
}

/* 输入框的 GtkEntry 覆盖层 */
// 自绘的输入框自己处理按键，但输入法（中文、日文…）只对真正的 GTK 控件生效。
// 有焦点时在输入框上面盖一个同样位置的 GtkEntry：文字、焦点和回车都同步，外观用主题色。

static void editor_css_install(void)
{
    if (!editor_css)
    {
        editor_css = gtk_css_provider_new();
        gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(editor_css),
            GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    }
    Color background = theme_color(THEME_FLYOUT);
    Color text = theme_color(THEME_TEXT_PRIMARY);
    char *css = g_strdup_printf(
        ".dropshelf-editor { background-color: rgba(%u,%u,%u,%.3f); color: rgba(%u,%u,%u,%.3f);"
        " border: none; border-radius: 4px; padding: 0 10px; font-size: 14px; min-height: 0;"
        " box-shadow: none; outline: none; }",
        background.r, background.g, background.b, background.a / 255.0, text.r, text.g, text.b, text.a / 255.0);
    gtk_css_provider_load_from_string(editor_css, css);
    g_free(css);
}

static void editor_apply_text(UiWindow *window)
{
    if (!window->editing || !window->editor) return;
    const char *text = gtk_editable_get_text(GTK_EDITABLE(window->editor));
    wchar_t *wide = wide_from_utf8(text ? text : "", text ? strlen(text) : 0);
    if (wide)
    {
        ui_textbox_type(window->editing, wide);
        free(wide);
    }
}

static void editor_changed(GtkEditable *editable, gpointer data)
{
    (void)editable;
    editor_apply_text(data);
}

static void editor_activated(GtkEntry *entry, gpointer data)
{
    (void)entry;
    UiWindow *window = data;
    if (window->editing && window->editing->type->key) window->editing->type->key(window->editing, VK_RETURN);
}

static gboolean editor_key_pressed(GtkEventControllerKey *controller, guint keyval, guint keycode, GdkModifierType state, gpointer data)
{
    (void)controller;
    (void)keycode;
    (void)state;
    UiWindow *window = data;
    if (!window->editing || !window->options.key) return FALSE;
    unsigned key = 0;
    switch (keyval)
    {
        case GDK_KEY_Escape: key = VK_ESCAPE; break;
        case GDK_KEY_Tab:
        case GDK_KEY_ISO_Left_Tab: key = VK_TAB; break;
        case GDK_KEY_Up: key = VK_UP; break;
        case GDK_KEY_Down: key = VK_DOWN; break;
        case GDK_KEY_Page_Up: key = VK_PRIOR; break;
        case GDK_KEY_Page_Down: key = VK_NEXT; break;
        default: return FALSE;
    }
    return window->options.key(window, window->options.context, key);
}

static void editor_create(UiWindow *window)
{
    if (window->editor || !window->overlay) return;
    GtkWidget *entry = gtk_entry_new();
    gtk_widget_add_css_class(entry, "dropshelf-editor");
    gtk_widget_set_halign(entry, GTK_ALIGN_START);
    gtk_widget_set_valign(entry, GTK_ALIGN_START);
    gtk_widget_set_visible(entry, FALSE);
    g_signal_connect(entry, "changed", G_CALLBACK(editor_changed), window);
    g_signal_connect(entry, "activate", G_CALLBACK(editor_activated), window);
    GtkEventController *keys = gtk_event_controller_key_new();
    g_signal_connect(keys, "key-pressed", G_CALLBACK(editor_key_pressed), window);
    gtk_widget_add_controller(entry, keys);
    gtk_overlay_add_overlay(GTK_OVERLAY(window->overlay), entry);
    window->editor = entry;
}

static void editor_place(UiWindow *window)
{
    if (!window->editor || !window->editing) return;
    GfxRect bounds = window->editing->bounds;
    int left = (int)lroundf(bounds.left) + 1, top = (int)lroundf(bounds.top) + 1;
    int width = (int)lroundf(bounds.right - bounds.left) - 2;
    int height = (int)lroundf(bounds.bottom - bounds.top) - 2;
    gtk_widget_set_margin_start(window->editor, left);
    gtk_widget_set_margin_top(window->editor, top);
    gtk_widget_set_size_request(window->editor, width > 10 ? width : 10, height > 10 ? height : 10);
}

void ui_gtk_update_editor(UiWindow *window)
{
    if (!window || window->destroyed) return;
    UiElement *focused = window->focused;
    bool wanted = focused && focused->type->text_edit && !focused->disabled;
    if (!wanted)
    {
        if (window->editing)
        {
            window->editing = NULL;
            if (window->editor) gtk_widget_set_visible(window->editor, FALSE);
            if (window->area) gtk_widget_grab_focus(window->area);
        }
        return;
    }
    editor_create(window);
    if (!window->editor) return;
    if (window->editing != focused)
    {
        window->editing = focused;
        editor_css_install();
        const wchar_t *text = ui_textbox_text(focused);
        char *utf8 = utf8_from_wide(text ? text : L"", NULL);
        gtk_editable_set_text(GTK_EDITABLE(window->editor), utf8 ? utf8 : "");
        free(utf8);
        const wchar_t *placeholder = ui_textbox_placeholder(focused);
        char *hint = placeholder && *placeholder ? utf8_from_wide(placeholder, NULL) : NULL;
        gtk_entry_set_placeholder_text(GTK_ENTRY(window->editor), hint);
        free(hint);
        gtk_widget_set_visible(window->editor, TRUE);
        gtk_widget_grab_focus(window->editor);
    }
    else
    {
        // 程序改了文字（比如校验后纠正）：让 GtkEntry 跟上；内容一样时不动，不影响输入法的组合。
        const wchar_t *text = ui_textbox_text(focused);
        char *utf8 = utf8_from_wide(text ? text : L"", NULL);
        const char *current = gtk_editable_get_text(GTK_EDITABLE(window->editor));
        if (utf8 && (!current || strcmp(current, utf8) != 0))
            gtk_editable_set_text(GTK_EDITABLE(window->editor), utf8);
        free(utf8);
    }
    editor_place(window);
}

void ui_gtk_attach_dnd(UiWindow *window)
{
    GtkDropTarget *drop = gtk_drop_target_new(G_TYPE_INVALID, GDK_ACTION_COPY | GDK_ACTION_MOVE);
    // 顺序即偏好：浏览器拖图时同时提供 GdkFileList 与 image/png，优先接收纹理。
    GType drop_types[] = { GDK_TYPE_TEXTURE, GDK_TYPE_FILE_LIST, G_TYPE_FILE, G_TYPE_STRING };
    gtk_drop_target_set_gtypes(drop, drop_types, G_N_ELEMENTS(drop_types));
    gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(drop), GTK_PHASE_CAPTURE);
    g_signal_connect(drop, "enter", G_CALLBACK(on_drop_enter), window);
    g_signal_connect(drop, "motion", G_CALLBACK(on_drop_motion), window);
    g_signal_connect(drop, "leave", G_CALLBACK(on_drop_leave), window);
    g_signal_connect(drop, "drop", G_CALLBACK(on_drop), window);
    gtk_widget_add_controller(window->area, GTK_EVENT_CONTROLLER(drop));

    GtkDragSource *source = gtk_drag_source_new();
    gtk_drag_source_set_actions(source, GDK_ACTION_COPY | GDK_ACTION_MOVE);
    g_signal_connect(source, "prepare", G_CALLBACK(on_drag_prepare), window);
    g_signal_connect(source, "drag-begin", G_CALLBACK(on_drag_begin), window);
    g_signal_connect(source, "drag-cancel", G_CALLBACK(on_drag_cancel), window);
    g_signal_connect(source, "drag-end", G_CALLBACK(on_drag_end), window);
    gtk_widget_add_controller(window->area, GTK_EVENT_CONTROLLER(source));
}

void ui_gtk_dnd_on_destroy(UiWindow *window)
{
    if (window->drag_taken_over) xdnd_source_abort();
    // 收尾之后 drag_data 还挂着，说明这次 GTK 拖动不会再有自己的结束回调了。窗口马上释放，
    // 不在这里回调一次，LinuxDragOut 连同它保留的置物架、项目引用都会漏掉。
    void *drag_data = window->drag_data;
    window->drag_data = NULL;
    if ((window->drag_active || window->drag_stale) && window->drag_source)
        g_signal_handlers_disconnect_by_data(window->drag_source, window);
    if (window->drag_active) active_drag = NULL;
    window->drag_active = false;
    window->drag_stale = false;
    window->drag = NULL;
    drag_guard_stop(window);
    stop_stale_cancel(window);
    xdnd_source_assist_finish();
    release_drag_icon_label(window);
    window->drag_source = NULL;
    if (drag_data && window->drag_end) window->drag_end(window, window->drag_context, drag_data, 0);
}
