// X11（XWayland）拖动源：当拖出指向 XWayland 程序时直接通过 Xdnd 协议发送数据，避免合成器拦截 selection。
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "xdnd_linux_internal.h"
#include "gesture_linux.h"
#include "log.h"
#include "platform_linux.h"
#include "ui_linux.h"

#include <errno.h>
#include <fcntl.h>
#include <gdk/gdk.h>
#include <glib.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <xcb/xcb.h>

/* 自己当 X11 拖动源 */
// 从置物架往 WPS 这类 XWayland 程序拖东西时，Hyprland 会把 Wayland 的拖动转成 Xdnd 发给对方，
// 可是拖动期间它不让 X11 程序读任何 selection（连剪贴板都读不到），对方拿不到数据，只能退回
// 粘贴剪贴板，或者干脆什么都不做。所以光标停在 XWayland 程序上时改成自己发 Xdnd：消息和数据
// 都直接由我们给，不经过合成器。

// 光标在同一个 XWayland 窗口上停这么久，才把这次拖出接过来。
#define TAKEOVER_DWELL_MICROSECONDS 250000
// 取消 GTK 的拖动以后等一会儿再发 XdndEnter：让 Hyprland 先把它的那次拖动收干净。
#define TAKEOVER_SETTLE_MICROSECONDS 160000
// 每隔多久重新看一眼光标底下还是不是原来那个窗口。
#define SOURCE_RECHECK_MICROSECONDS 200000
// 发过 XdndDrop 以后等 XdndFinished 的上限。
#define SOURCE_FINISH_TIMEOUT_MICROSECONDS 3000000
// 自己送太久（看不到按键状态时会这样）就不再挂着。
#define SOURCE_TIMEOUT_MICROSECONDS 30000000
// 放下以后隔多久送下一批：给接收方一点时间把上一批收完。
#define BATCH_DELAY_MILLISECONDS 450
// 送下一批时等接收方回应 XdndPosition 的上限。
#define BATCH_ACCEPT_TIMEOUT_MICROSECONDS 1500000
// 一次最多排这么多批：选中的东西再多也不会一直送个不停。
#define MAXIMUM_BATCHES 16
// 发出 XdndDrop 以后对方取过哪些格式。
#define DROP_TYPE_URI_LIST 1u
#define DROP_TYPE_TEXT 2u
#define DROP_TYPE_HTML 4u
#define DROP_TYPE_IMAGE 8u

static struct
{
    // 置物架交过来的东西。
    bool prepared;
    char *uri_list;                 // text/uri-list 的内容（\r\n 分隔）
    char *text;                     // 纯文字；有文件时是路径列表
    char *html;                     // text/html：混合拖出时把文字和图片放在一起
    GBytes *image;                  // 单张图片的原文件内容，与 GTK 提供器共用
    xcb_atom_t image_type;          // image/png 或 image/jpeg
    bool move_allowed;
    uint32_t drop_types;            // 发出 XdndDrop 以后对方取了哪些格式（DROP_TYPE_*）
    // 这次拖出有没有改由自己送，送到第几批（0 是跟着拖动走的那批），哪几批对方用 XdndFinished 确认收下了。
    bool took_over;
    int part;
    uint32_t delivered;
    // 自动分批：一次拖出分成几批送给同一个窗口，不用鼠标按键。
    bool batching;
    guint batch_timer;
    GdkDragAction batch_report;      // 分批全部送完后告诉置物架的动作
    xcb_window_t batch_window;
    int batch_pid;
    RECT batch_rect;
    int batch_target_x, batch_target_y, batch_target_width, batch_target_height;
    int batch_point_x, batch_point_y;
    // 光标底下停在哪；两次轮询之间不做别的。
    int dwell_pid;
    gint64 dwell_since;
    // 取消 GTK 的拖动以后，等一小会儿再真正接管。
    bool starting;
    gint64 start_at;
    bool assisting;                  // 保留旧 Xdnd，只替它提供 selection 数据
    guint assist_clear_source;       // 拖动结束后延迟交回 selection
    // 接管以后。
    bool active;
    xcb_window_t window;            // 我们自己的 selection 窗口
    xcb_window_t target;            // 接收方 X 窗口
    xcb_window_t entered;           // 已经发过 XdndEnter 的窗口
    RECT target_rect;               // 接收方在逻辑坐标里的位置
    int target_pid;
    int target_x, target_y;         // 接收方窗口在 X 根坐标里的位置
    int target_width, target_height;
    bool accepted;                  // 对方接受了这次拖动
    uint32_t action;                // 对方答应的动作
    uint32_t proposed;              // 我们提议的动作
    uint32_t time;                  // 服务器时间，XdndPosition / XdndDrop 要带
    bool have_point;
    int point_x, point_y;
    bool waiting_finish;
    gint64 drop_at;
    gint64 started_at;
    gint64 checked_at;
    int owner_retries;
} source;

static void source_finish(bool dropped);
static gboolean source_batch_start(gpointer data);
static void served_clear_all(void);
static GList *served_transfers;

// 排着队、主拖动放下后一批一批送出去的内容。
typedef struct SourceBatch
{
    char *uri_list;
    char *text;
} SourceBatch;

static GQueue batches = G_QUEUE_INIT;

static void source_batch_free(SourceBatch *batch)
{
    if (!batch) return;
    g_free(batch->uri_list);
    g_free(batch->text);
    g_free(batch);
}

static void source_batches_clear(void)
{
    SourceBatch *batch;
    while ((batch = g_queue_pop_head(&batches)) != NULL) source_batch_free(batch);
}

// 撤掉还没送出的批次。report 时把置物架那次拖出的收尾补上（分批排着的时候收尾是推迟的）。
static void source_batches_cancel(bool report)
{
    bool pending = source.batch_timer != 0;
    if (source.batch_timer)
    {
        g_source_remove(source.batch_timer);
        source.batch_timer = 0;
    }
    source_batches_clear();
    // 正在送某一批时收尾还没推迟：source_finish 会自己处理，这里不做。
    if (!pending) return;
    GdkDragAction action = source.batch_report;
    source.batch_report = 0;
    log_info(L"X11 拖动源：取消排着的分批");
    // 分批排着的时候，置物架那次拖出的收尾是推迟的；取消时补上，别让它一直停在“正在拖”。
    if (report) ui_drag_taken_over_finished(action);
}

static void source_clear_payload(void)
{
    g_free(source.uri_list);
    g_free(source.text);
    g_free(source.html);
    g_clear_pointer(&source.image, g_bytes_unref);
    source.uri_list = NULL;
    source.text = NULL;
    source.html = NULL;
    source.image_type = XCB_ATOM_NONE;
    source.prepared = false;
}

GBytes *xdnd_read_drag_image(const char *path, const char **mime)
{
    *mime = NULL;
    const char *dot = path ? strrchr(path, '.') : NULL;
    if (!dot) return NULL;
    const char *type = NULL;
    if (g_ascii_strcasecmp(dot, ".png") == 0) type = "image/png";
    else if (g_ascii_strcasecmp(dot, ".jpg") == 0 || g_ascii_strcasecmp(dot, ".jpeg") == 0)
        type = "image/jpeg";
    if (!type) return NULL;

    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return NULL;
    struct stat info;
    if (fstat(fd, &info) != 0 || !S_ISREG(info.st_mode) || info.st_size <= 0
        || (uintmax_t)info.st_size > XDND_MAXIMUM_IMAGE_BYTES)
    {
        close(fd);
        return NULL;
    }

    // 多留一个字节，以便发现文件在读取期间变大，不发送截断的图片。
    size_t expected = (size_t)info.st_size;
    char *buffer = g_malloc(expected + 1);
    size_t length = 0;
    while (length <= expected)
    {
        ssize_t count = read(fd, buffer + length, expected + 1 - length);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0)
        {
            if (count < 0) length = 0;
            break;
        }
        length += (size_t)count;
    }
    close(fd);
    if (length != expected)
    {
        g_free(buffer);
        return NULL;
    }
    *mime = type;
    return g_bytes_new_take(buffer, length);
}

// 路径里的特殊字节按 URI 的规矩转义：WPS 这类程序要的是能直接用的 file:// URI。
static void append_uri_path(GString *out, const char *path)
{
    static const char digits[] = "0123456789ABCDEF";
    for (const unsigned char *cursor = (const unsigned char *)path; *cursor; cursor++)
    {
        unsigned char byte = *cursor;
        bool plain = (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || (byte >= '0' && byte <= '9')
            || byte == '-' || byte == '.' || byte == '_' || byte == '~' || byte == '/';
        if (plain) g_string_append_c(out, (char)byte);
        else
        {
            g_string_append_c(out, '%');
            g_string_append_c(out, digits[byte >> 4]);
            g_string_append_c(out, digits[byte & 15]);
        }
    }
}

// 把一组路径做成 text/uri-list 和一行一条的纯文字。
static void source_paths_build(const char *const *paths, int count, char **uri_list, char **text)
{
    *uri_list = NULL;
    *text = NULL;
    GString *list = g_string_new(NULL);
    GString *plain = g_string_new(NULL);
    for (int index = 0; paths && index < count; index++)
    {
        if (!paths[index] || !*paths[index]) continue;
        if (list->len > 0) g_string_append(list, "\r\n");
        g_string_append(list, "file://");
        append_uri_path(list, paths[index]);
        if (plain->len > 0) g_string_append_c(plain, '\n');
        g_string_append(plain, paths[index]);
    }
    if (list->len > 0)
    {
        g_string_append(list, "\r\n");
        *uri_list = g_string_free(list, FALSE);
        *text = g_string_free(plain, FALSE);
    }
    else
    {
        g_string_free(list, TRUE);
        g_string_free(plain, TRUE);
    }
}

void xdnd_source_set_payload(const char *const *paths, int count, const char *text, const char *html, bool move_allowed,
    GBytes *image, const char *image_mime)
{
    if (source.active || source.starting) return;
    // 上一次拖出还留着 selection：新的一次要开始了，立刻收回来，别让旧数据再被取到。
    if (source.assist_clear_source)
    {
        g_source_remove(source.assist_clear_source);
        source.assist_clear_source = 0;
    }
    if (source.assisting && xdnd_bridge.connection)
        xcb_set_selection_owner(xdnd_bridge.connection, XCB_ATOM_NONE, xdnd_bridge.atoms.selection, XCB_CURRENT_TIME);
    source.assisting = false;
    source_batches_cancel(true);
    served_clear_all();
    source_clear_payload();
    source.move_allowed = move_allowed;
    source.html = html && *html ? g_strdup(html) : NULL;
    source.drop_types = 0;
    source.took_over = false;
    source.part = 0;
    source.delivered = 0;
    source_paths_build(paths, count, &source.uri_list, &source.text);
    if (!source.uri_list && !source.text && text && *text) source.text = g_strdup(text);
    if (xdnd_bridge.connection && image && image_mime)
    {
        source.image_type = strcmp(image_mime, "image/png") == 0 ? xdnd_bridge.atoms.image_png : xdnd_bridge.atoms.image_jpeg;
        if (source.image_type) source.image = g_bytes_ref(image);
    }
    source.prepared = source.uri_list != NULL || source.text != NULL || source.html != NULL || source.image != NULL;
    source.proposed = source.move_allowed ? xdnd_bridge.atoms.action_move : xdnd_bridge.atoms.action_copy;
    log_trace(L"X11 拖动源：准备好内容（%d 个文件，文字 %ls，HTML %ls，排着 %u 批，%ls），提议动作 0x%x（移动 0x%x，复制 0x%x）", count,
        source.text ? L"有" : L"无", source.html ? L"有" : L"无", g_queue_get_length(&batches),
        source.move_allowed ? L"可移动" : L"只复制", (unsigned)source.proposed,
        (unsigned)xdnd_bridge.atoms.action_move, (unsigned)xdnd_bridge.atoms.action_copy);
    if (source.text) log_trace(L"X11 拖动源：要拖出去的文字 %zu 字节", strlen(source.text));
}

bool xdnd_source_add_batch(const char *const *paths, int count, const char *text)
{
    SourceBatch *batch = g_new0(SourceBatch, 1);
    source_paths_build(paths, count, &batch->uri_list, &batch->text);
    if (!batch->uri_list && !batch->text && text && *text) batch->text = g_strdup(text);
    if (!batch->uri_list && !batch->text)
    {
        source_batch_free(batch);
        return false;
    }
    if (g_queue_get_length(&batches) >= MAXIMUM_BATCHES)
    {
        log_info(L"X11 拖动源：排着的批次到了上限 %d，后面的不送了", MAXIMUM_BATCHES);
        source_batch_free(batch);
        return false;
    }
    g_queue_push_tail(&batches, batch);
    log_trace(L"X11 拖动源：排入一批（%ls）", batch->uri_list ? L"文件" : L"文字");
    return true;
}

static bool path_is_image(const char *path)
{
    static const char *const extensions[] = {
        ".png", ".jpg", ".jpeg", ".jfif", ".gif", ".bmp", ".webp", ".svg", ".ico", ".tif", ".tiff"
    };
    size_t length = strlen(path);
    for (size_t index = 0; index < sizeof extensions / sizeof extensions[0]; index++)
    {
        size_t extension = strlen(extensions[index]);
        if (length > extension && g_ascii_strcasecmp(path + length - extension, extensions[index]) == 0)
            return true;
    }
    return false;
}

static void append_html_text(GString *out, const char *text)
{
    for (const char *cursor = text; *cursor; cursor++)
    {
        char character = *cursor;
        if (character == '&') g_string_append(out, "&amp;");
        else if (character == '<') g_string_append(out, "&lt;");
        else if (character == '>') g_string_append(out, "&gt;");
        else if (character == '"') g_string_append(out, "&quot;");
        else if (character == '\r')
        {
            if (cursor[1] != '\n') g_string_append(out, "<br>");
        }
        else if (character == '\n') g_string_append(out, "<br>");
        else g_string_append_c(out, character);
    }
}

char *xdnd_source_html_build(const char *text, const char *const *paths, int count)
{
    GString *out = g_string_new("<html><head><meta charset=\"utf-8\"></head><body>");
    bool any = false;
    if (text && *text)
    {
        g_string_append(out, "<div>");
        append_html_text(out, text);
        g_string_append(out, "</div>");
        any = true;
    }
    for (int index = 0; paths && index < count; index++)
    {
        const char *path = paths[index];
        if (!path || !*path || !path_is_image(path)) continue;
        // 图片用本地 file:// 地址：文档程序读得到本机文件，不用把整张图再塞进 selection。
        g_string_append(out, "<p><img src=\"file://");
        append_uri_path(out, path);
        g_string_append(out, "\"></p>");
        any = true;
    }
    g_string_append(out, "</body></html>");
    if (!any)
    {
        g_string_free(out, TRUE);
        return NULL;
    }
    return g_string_free(out, FALSE);
}

static uint32_t window_pid_reply(xcb_get_property_cookie_t cookie)
{
    xcb_get_property_reply_t *reply = xcb_get_property_reply(xdnd_bridge.connection, cookie, NULL);
    uint32_t pid = 0;
    if (reply)
    {
        if (xcb_get_property_value_length(reply) >= 4) memcpy(&pid, xcb_get_property_value(reply), 4);
        free(reply);
    }
    return pid;
}

static bool window_aware(xcb_window_t window)
{
    if (!xdnd_bridge.connection || !xdnd_bridge.atoms.aware) return false;
    // 不能要求属性类型是 ATOM：微信把它写成了 BITMAP，值倒还是版本号。类型不查，读到的第一个 32 位值算数。
    xcb_get_property_cookie_t cookie =
        xcb_get_property(xdnd_bridge.connection, 0, window, xdnd_bridge.atoms.aware, XCB_GET_PROPERTY_TYPE_ANY, 0, 1);
    xcb_get_property_reply_t *reply = xcb_get_property_reply(xdnd_bridge.connection, cookie, NULL);
    bool aware = false;
    if (reply)
    {
        if (xcb_get_property_value_length(reply) >= 4)
        {
            xcb_atom_t version = XCB_ATOM_NONE;
            memcpy(&version, xcb_get_property_value(reply), 4);
            aware = version >= 3;
        }
        free(reply);
    }
    return aware;
}

// 窗口标题（_NET_WM_NAME，没有就用 WM_NAME），调用方 free。Hyprland 报的标题就是从这里读的。
static wchar_t *window_title(xcb_window_t window)
{
    xcb_atom_t names[2] = { xdnd_bridge.atoms.net_wm_name, XCB_ATOM_WM_NAME };
    for (int index = 0; index < 2; index++)
    {
        if (!names[index]) continue;
        xcb_get_property_reply_t *reply = xcb_get_property_reply(xdnd_bridge.connection,
            xcb_get_property(xdnd_bridge.connection, 0, window, names[index], XCB_GET_PROPERTY_TYPE_ANY, 0, 1024), NULL);
        int length = reply ? xcb_get_property_value_length(reply) : 0;
        wchar_t *title = length > 0 ? wide_from_utf8(xcb_get_property_value(reply), (size_t)length) : NULL;
        free(reply);
        if (title) return title;
    }
    return NULL;
}

// 位置和大小都对上才认：两份坐标都是屏幕坐标，差几个像素是窗口边框，差几十就说明不是同一个窗口。
#define TARGET_GEOMETRY_TOLERANCE 64

// 在 X 的顶层窗口里找光标下那个窗口：同一个程序可能开着好几个大小一样的窗口，先按标题认，再看大小。
// pid 也不一定靠得住（微信把自己的 _NET_WM_PID 写成了 22），对不上时再按位置和大小兜底。
static bool source_find_target(int pid, const RECT *rect, const wchar_t *title)
{
    if (!xdnd_bridge.connection || !xdnd_bridge.screen || !rect) return false;
    int width = rect->right - rect->left;
    int height = rect->bottom - rect->top;
    if (width <= 0 || height <= 0) return false;
    xcb_query_tree_reply_t *tree = xcb_query_tree_reply(xdnd_bridge.connection, xcb_query_tree(xdnd_bridge.connection, xdnd_bridge.screen->root), NULL);
    if (!tree) return false;
    xcb_window_t best = XCB_NONE;
    int best_score = 0;
    bool tied = false;
    xcb_window_t best_x = 0, best_y = 0;
    int best_width = 0, best_height = 0;
    int count = xcb_query_tree_children_length(tree);
    xcb_window_t *children = xcb_query_tree_children(tree);
    xcb_get_property_cookie_t *pid_requests = NULL;
    if (pid > 0 && xdnd_bridge.atoms.net_wm_pid && count > 0)
    {
        // 先发出所有 PID 查询，再按原来的窗口顺序取回，不用逐个等 X server 往返。
        pid_requests = xalloc((size_t)count * sizeof(*pid_requests));
        for (int index = 0; index < count; index++)
        {
            xcb_window_t window = children[index];
            if (!window || window == source.window) continue;
            pid_requests[index] = xcb_get_property(xdnd_bridge.connection, 0, window, xdnd_bridge.atoms.net_wm_pid,
                XCB_ATOM_CARDINAL, 0, 1);
        }
    }
    for (int pass = pid_requests ? 0 : 1; pass < 2 && !best; pass++)
    {
        for (int index = 0; index < count; index++)
        {
            xcb_window_t window = children[index];
            if (!window || window == source.window) continue;
            if (pass == 0 && window_pid_reply(pid_requests[index]) != (uint32_t)pid) continue;
            if (!window_aware(window)) continue;
            xcb_get_window_attributes_reply_t *attributes = xcb_get_window_attributes_reply(
                xdnd_bridge.connection, xcb_get_window_attributes(xdnd_bridge.connection, window), NULL);
            bool viewable = attributes && attributes->map_state == XCB_MAP_STATE_VIEWABLE;
            free(attributes);
            if (!viewable) continue;
            xcb_get_geometry_reply_t *geometry =
                xcb_get_geometry_reply(xdnd_bridge.connection, xcb_get_geometry(xdnd_bridge.connection, window), NULL);
            if (!geometry) continue;
            int score = abs((int)geometry->x - (int)rect->left) + abs((int)geometry->y - (int)rect->top)
                + abs((int)geometry->width - width) + abs((int)geometry->height - height);
            if (pass == 1 && score > TARGET_GEOMETRY_TOLERANCE)
            {
                free(geometry);
                continue;
            }
            if (pass == 0 && title && *title)
            {
                wchar_t *own = window_title(window);
                // Hyprland 那边的标题最多存 255 个字，只比这么长。
                if (!own || wcsncmp(own, title, 255) != 0) score += 1 << 20;
                free(own);
            }
            if (!best || score < best_score)
            {
                tied = false;
                best = window;
                best_score = score;
                best_x = geometry->x;
                best_y = geometry->y;
                best_width = geometry->width;
                best_height = geometry->height;
            }
            // pid 对得上时并列就取第一个；pid 靠不住的第二轮并列说明认不准，宁可不接管。
            else if (pass == 1 && score == best_score) tied = true;
            free(geometry);
        }
    }
    free(pid_requests);
    free(tree);
    if (!best || tied) return false;
    source.target = best;
    source.target_pid = pid;
    source.target_rect = *rect;
    source.target_x = best_x;
    source.target_y = best_y;
    source.target_width = best_width;
    source.target_height = best_height;
    return true;
}

static int source_type_atoms(xcb_atom_t *out, int max)
{
    int count = 0;
    // 图片放最前面：聊天程序见到图片就按图片发，否则它会把文件 URI 当文字插进输入框。
    if (source.image && count < max) out[count++] = source.image_type;
    // 再是 HTML：认 HTML 的程序（文档程序）拿到它就能一次把文字和图片都插进去。
    if (source.html && count < max) out[count++] = xdnd_bridge.atoms.text_html;
    if (source.uri_list && count < max) out[count++] = xdnd_bridge.atoms.uri_list;
    if (source.text)
    {
        if (count < max) out[count++] = xdnd_bridge.atoms.utf8_string;
        if (count < max) out[count++] = xdnd_bridge.atoms.text_plain;
    }
    return count;
}

static bool source_create_window(void)
{
    if (source.window) return true;
    if (!xdnd_bridge.connection || !xdnd_bridge.screen) return false;
    // 只用来占着 XdndSelection 和收 XdndStatus，什么都不画。
    source.window = xcb_generate_id(xdnd_bridge.connection);
    uint32_t values[1] = { XCB_EVENT_MASK_PROPERTY_CHANGE };
    xcb_create_window(xdnd_bridge.connection, XCB_COPY_FROM_PARENT, source.window, xdnd_bridge.screen->root, -10, -10, 1, 1, 0,
        XCB_WINDOW_CLASS_INPUT_ONLY, XCB_COPY_FROM_PARENT, XCB_CW_EVENT_MASK, values);
    xcb_flush(xdnd_bridge.connection);
    return true;
}

static bool source_take_ownership(void)
{
    xcb_set_selection_owner(xdnd_bridge.connection, source.window, xdnd_bridge.atoms.selection, XCB_CURRENT_TIME);
    xcb_flush(xdnd_bridge.connection);
    xcb_get_selection_owner_reply_t *reply =
        xcb_get_selection_owner_reply(xdnd_bridge.connection, xcb_get_selection_owner(xdnd_bridge.connection, xdnd_bridge.atoms.selection), NULL);
    if (!reply) return false;
    bool owned = reply->owner == source.window;
    free(reply);
    if (!owned) log_info(L"X11 拖动源：XdndSelection 没抢到");
    return owned;
}

bool xdnd_source_copy_only(void)
{
    // 混合拖出（带 HTML、排着几批）不能只替 Hyprland 的拖动提供数据：放下以后还要由我们自己
    // 跟对方一批一批地谈完，第几批送到了、还差几批都只有我们知道。
    if (source.html || !g_queue_is_empty(&batches)) return false;
    return source.prepared && !source.move_allowed;
}

bool xdnd_source_assist_begin(void)
{
    if (!xdnd_bridge.connection || !source.prepared || source.active || source.starting || source.assisting)
        return false;
    if (!source_create_window() || !source_take_ownership()) return false;
    source.assisting = true;
    log_info(L"X11 拖动源：保留 Hyprland 的拖动，接管它的数据 selection");
    return true;
}

// 松手以后接收方可能还在读数据；等够了再放手，下一次拖动开始前也会立刻清掉。
#define ASSIST_CLEAR_MICROSECONDS 5000000

static gboolean assist_clear(gpointer data)
{
    (void)data;
    if (served_transfers) return G_SOURCE_CONTINUE;
    source.assist_clear_source = 0;
    if (!source.assisting) return G_SOURCE_REMOVE;
    source.assisting = false;
    if (xdnd_bridge.connection && source.window && xdnd_bridge.atoms.selection)
    {
        // 这期间可能已经有别的程序开始拖动、接管了 selection，别把它清掉。
        xcb_get_selection_owner_reply_t *reply =
            xcb_get_selection_owner_reply(xdnd_bridge.connection, xcb_get_selection_owner(xdnd_bridge.connection, xdnd_bridge.atoms.selection), NULL);
        bool ours = reply && reply->owner == source.window;
        free(reply);
        if (ours)
        {
            xcb_set_selection_owner(xdnd_bridge.connection, XCB_ATOM_NONE, xdnd_bridge.atoms.selection, XCB_CURRENT_TIME);
            xcb_flush(xdnd_bridge.connection);
            log_info(L"X11 拖动源：交回拖动的数据 selection");
        }
    }
    source_clear_payload();
    return G_SOURCE_REMOVE;
}

void xdnd_source_assist_finish(void)
{
    if (!source.assisting || source.assist_clear_source) return;
    source.assist_clear_source = g_timeout_add(ASSIST_CLEAR_MICROSECONDS / 1000, assist_clear, NULL);
}

static void source_send_enter(xcb_window_t window)
{
    if (!window) return;
    xcb_atom_t all[8];
    int total = source_type_atoms(all, (int)(sizeof all / sizeof all[0]));
    bool in_property = total > 3;
    if (in_property)
        xcb_change_property(xdnd_bridge.connection, XCB_PROP_MODE_REPLACE, source.window, xdnd_bridge.atoms.type_list, XCB_ATOM_ATOM, 32,
            (uint32_t)total, all);
    uint32_t data[5];
    memset(data, 0, sizeof data);
    data[0] = source.window;
    data[1] = ((uint32_t)XDND_VERSION << 24) | (in_property ? 1u : 0u);
    if (total > 0) data[2] = all[0];
    if (total > 1) data[3] = all[1];
    if (total > 2) data[4] = all[2];
    xdnd_send_message(window, xdnd_bridge.atoms.enter, data);
    source.entered = window;
    source.accepted = false;
    source.action = 0;
    source.have_point = false;
}

static void source_send_leave(void)
{
    if (!source.entered) return;
    uint32_t data[5];
    memset(data, 0, sizeof data);
    data[0] = source.window;
    xdnd_send_message(source.entered, xdnd_bridge.atoms.leave, data);
    source.entered = 0;
    source.accepted = false;
    source.action = 0;
    source.have_point = false;
}

// 光标在接收方窗口里的本地坐标 -> X 根坐标。缩放过的屏幕上两边的尺寸不一样，按比例折算。
static bool source_root_position(int *root_x, int *root_y)
{
    POINT cursor;
    if (!GetCursorPos(&cursor)) return false;
    int width = source.target_rect.right - source.target_rect.left;
    int height = source.target_rect.bottom - source.target_rect.top;
    double scale_x = width > 0 && source.target_width > 0 ? (double)source.target_width / width : 1.0;
    double scale_y = height > 0 && source.target_height > 0 ? (double)source.target_height / height : 1.0;
    *root_x = source.target_x + (int)lround((cursor.x - source.target_rect.left) * scale_x);
    *root_y = source.target_y + (int)lround((cursor.y - source.target_rect.top) * scale_y);
    return true;
}

// X 没有“现在几点”的请求：改一下自己窗口上的属性，服务器会回一个带时间的 PropertyNotify。
// XdndPosition / XdndDrop 的时间戳要真实的时间，0（CurrentTime）有的接收方不认。
static void source_request_time(void)
{
    if (!xdnd_bridge.connection || !source.window || !xdnd_bridge.atoms.time_probe) return;
    // 每次换一个值，确保属性真的变了、服务器一定会发 PropertyNotify。
    static uint32_t probe_value;
    uint32_t value = ++probe_value;
    xcb_change_property(xdnd_bridge.connection, XCB_PROP_MODE_REPLACE, source.window, xdnd_bridge.atoms.time_probe, XCB_ATOM_INTEGER,
        32, 1, &value);
    xcb_flush(xdnd_bridge.connection);
}

static void source_send_position(void)
{
    if (!source.active || !source.entered) return;
    int root_x = 0, root_y = 0;
    // 自动分批时鼠标早就离开了：还用上次放下的那个点，光标现在的坐标跟接收窗口没关系。
    if (source.batching)
    {
        root_x = source.point_x;
        root_y = source.point_y;
    }
    else if (!source_root_position(&root_x, &root_y)) return;
    if (source.have_point && root_x == source.point_x && root_y == source.point_y) return;
    source.have_point = true;
    source.point_x = root_x;
    source.point_y = root_y;
    uint32_t data[5];
    memset(data, 0, sizeof data);
    data[0] = source.window;
    // 两个 16 位有符号坐标拼成一个 32 位数；x 也要截断，副屏在左边时根坐标是负的。
    data[2] = (((uint32_t)root_x & 0xffff) << 16) | ((uint32_t)root_y & 0xffff);
    data[3] = source.time;
    data[4] = source.proposed;
    xdnd_send_message(source.entered, xdnd_bridge.atoms.position, data);
}

static void source_send_drop(void)
{
    if (!source.entered || !source.accepted)
    {
        log_info(L"X11 拖动源：接收方没接受，不放下");
        source_finish(false);
        return;
    }
    uint32_t data[5];
    memset(data, 0, sizeof data);
    data[0] = source.window;
    data[2] = source.time;
    xdnd_send_message(source.entered, xdnd_bridge.atoms.drop, data);
    log_info(L"X11 拖动源：发出 XdndDrop");
    source.waiting_finish = true;
    source.drop_at = g_get_monotonic_time();
}

static bool source_start(void)
{
    if (!xdnd_bridge.connection || !source.target) return false;
    if (!source_create_window() || !source_take_ownership()) return false;
    source.active = true;
    source.took_over = true;
    source.waiting_finish = false;
    source.have_point = false;
    source.owner_retries = 0;
    source.time = XCB_CURRENT_TIME;
    source.started_at = g_get_monotonic_time();
    source.checked_at = source.started_at;
    // 第一个位置可能还带着 0（时间戳的回复还没到），下一拍会补一次带真实时间的。
    source_request_time();
    source_send_enter(source.target);
    source_send_position();
    log_info(L"X11 拖动源：接管这次拖出，目标窗口 0x%x（pid %d，%dx%d）", (unsigned)source.target, source.target_pid,
        source.target_width, source.target_height);
    return true;
}

// 排着的批次不再送了：清掉队列，把置物架那次拖出的收尾补上。
static void source_batches_abort(void)
{
    source_batches_cancel(false);
    GdkDragAction action = source.batch_report;
    source.batch_report = 0;
    ui_drag_taken_over_finished(action);
}

static void source_finish(bool dropped)
{
    if (!source.active && !source.starting) return;
    // 正在分段送的数据不在这里收掉：对方可能先回 XdndFinished 再接着读，各自送完或停顿超时再放。
    bool batching = source.batching;
    GdkDragAction action = 0;
    if (batching) action = source.batch_report;
    else if (dropped && source.accepted)
        action = source.action == xdnd_bridge.atoms.action_move && source.move_allowed ? GDK_ACTION_MOVE : GDK_ACTION_COPY;
    log_info(L"X11 拖动源：%ls（动作 0x%x）", dropped ? L"放下完成" : L"取消", (unsigned)action);
    // 还有排着的批次、而且这一批真的放下了：记下窗口和落点，等一下接着送下一批。
    // 主拖动被拒或者取消时就不再送了，剩下的内容留在置物架上。
    bool next = dropped && source.accepted && !g_queue_is_empty(&batches);
    if (next)
    {
        source.batch_window = source.target;
        source.batch_pid = source.target_pid;
        source.batch_rect = source.target_rect;
        source.batch_target_x = source.target_x;
        source.batch_target_y = source.target_y;
        source.batch_target_width = source.target_width;
        source.batch_target_height = source.target_height;
        source.batch_point_x = source.point_x;
        source.batch_point_y = source.point_y;
        if (!batching)
        {
            // 主拖动刚松手：落点就是最后一次 XdndPosition 报的点；没报过才按光标现算。
            // 后面几批都落在同一个点。
            if (!source.have_point)
            {
                int root_x = 0, root_y = 0;
                if (source_root_position(&root_x, &root_y))
                {
                    source.batch_point_x = root_x;
                    source.batch_point_y = root_y;
                }
            }
            source.batch_report = action;
        }
    }
    if (source.active && xdnd_bridge.connection)
    {
        if (!dropped && !source.waiting_finish) source_send_leave();
        // 松手以后对方可能还在读数据，等它回过 XdndFinished（或者等够了）再把 selection 交回去。
        if (source.window && xdnd_bridge.atoms.selection)
            xcb_set_selection_owner(xdnd_bridge.connection, XCB_ATOM_NONE, xdnd_bridge.atoms.selection, XCB_CURRENT_TIME);
        xcb_flush(xdnd_bridge.connection);
    }
    source.starting = false;
    source.active = false;
    source.batching = false;
    source.target = 0;
    source.entered = 0;
    source.accepted = false;
    source.action = 0;
    source.waiting_finish = false;
    source.have_point = false;
    source.owner_retries = 0;
    source.dwell_pid = 0;
    source.dwell_since = 0;
    source.drop_types = 0;
    if (next)
    {
        log_info(L"X11 拖动源：还有 %u 批，%d 毫秒后接着送下一批", g_queue_get_length(&batches), BATCH_DELAY_MILLISECONDS);
        source.batch_timer = g_timeout_add(BATCH_DELAY_MILLISECONDS, source_batch_start, NULL);
        return;
    }
    source_batches_clear();
    source.batch_report = 0;
    source_clear_payload();
    ui_drag_taken_over_finished(action);
}

// 送下一批：取出排在最前面的一批，重新和同一个窗口走一遍 Xdnd，不需要鼠标按键。
static gboolean source_batch_start(gpointer data)
{
    (void)data;
    source.batch_timer = 0;
    SourceBatch *batch = g_queue_pop_head(&batches);
    if (!batch)
    {
        source_batches_abort();
        return G_SOURCE_REMOVE;
    }
    if (source.active || source.starting || source.assisting || !xdnd_bridge.connection)
    {
        log_info(L"X11 拖动源：下一批开始前状态变了，剩下 %u 批不送了", g_queue_get_length(&batches) + 1);
        source_batch_free(batch);
        source_batches_abort();
        return G_SOURCE_REMOVE;
    }
    source.batching = true;
    source.active = true;
    source.part++;
    source.target = source.batch_window;
    source.target_pid = source.batch_pid;
    source.target_rect = source.batch_rect;
    source.target_x = source.batch_target_x;
    source.target_y = source.batch_target_y;
    source.target_width = source.batch_target_width;
    source.target_height = source.batch_target_height;
    source.point_x = source.batch_point_x;
    source.point_y = source.batch_point_y;
    source.have_point = false;
    // 上一批的时间早于这次重新拿 selection 的时间，接收方按它取数据会被拒；先用 0，真实时间由 source_request_time 补上。
    source.time = XCB_CURRENT_TIME;
    source.entered = 0;
    source.waiting_finish = false;
    source.accepted = false;
    source.action = 0;
    source.started_at = g_get_monotonic_time();
    source.checked_at = source.started_at;
    source.owner_retries = 0;
    source.drop_types = 0;
    g_free(source.uri_list);
    source.uri_list = batch->uri_list;
    batch->uri_list = NULL;
    g_free(source.text);
    source.text = batch->text;
    batch->text = NULL;
    g_free(source.html);
    source.html = NULL;
    // 分批送的都是文件 URI 和文字，不拆图片；上一批的图片内容不能跟着这一批发出去。
    g_clear_pointer(&source.image, g_bytes_unref);
    source.image_type = XCB_ATOM_NONE;
    source_batch_free(batch);
    source.prepared = source.uri_list != NULL || source.text != NULL;
    source.move_allowed = false;
    source.proposed = xdnd_bridge.atoms.action_copy;
    if (!source_create_window() || !source_take_ownership())
    {
        log_info(L"X11 拖动源：下一批抢不到 XdndSelection，剩下的不送了");
        source_finish(false);
        return G_SOURCE_REMOVE;
    }
    source_request_time();
    source_send_enter(source.target);
    source_send_position();
    log_info(L"X11 拖动源：自动再送一批（%ls，还有 %u 批）到窗口 0x%x", source.uri_list ? L"文件" : L"文字",
        g_queue_get_length(&batches), (unsigned)source.target);
    return G_SOURCE_REMOVE;
}

void xdnd_source_handle_status(xcb_client_message_event_t *event)
{
    if (!source.active || !source.entered) return;
    if ((xcb_window_t)event->data.data32[0] != source.entered) return;
    bool accepted = (event->data.data32[1] & 1) != 0;
    uint32_t action = accepted ? event->data.data32[4] : 0;
    log_trace(L"X11 拖动源：XdndStatus 接受 %d，动作 0x%x（我们提议 0x%x）", accepted ? 1 : 0,
        (unsigned)event->data.data32[4], (unsigned)source.proposed);
    if (!accepted && source.proposed == xdnd_bridge.atoms.action_move)
    {
        // 文档程序（WPS 这类）往往只肯复制，不接受移动。改成复制重新进入一次——
        // 它们只在进入时认一次动作，光换个位置不行。不然这次拖出去一点反应都没有。
        source.proposed = xdnd_bridge.atoms.action_copy;
        log_info(L"X11 拖动源：接收方不接受移动，改按复制重新进入");
        source_send_leave();
        source_send_enter(source.target);
        source_send_position();
        return;
    }
    if (accepted && action != xdnd_bridge.atoms.action_move) action = xdnd_bridge.atoms.action_copy;
    if (accepted != source.accepted || action != source.action)
        log_info(L"X11 拖动源：接收方%ls%ls", accepted ? L"接受" : L"不接受",
            accepted ? (action == xdnd_bridge.atoms.action_move ? L"（按移动）" : L"（按复制）") : L"");
    source.accepted = accepted;
    source.action = accepted ? action : 0;
}

void xdnd_source_handle_finished(xcb_client_message_event_t *event)
{
    if (!source.waiting_finish) return;
    if (event->data.data32[0] != source.entered)
        log_trace(L"X11 拖动源：XdndFinished 报的窗口 0x%x 不是放下的 0x%x，照样算", (unsigned)event->data.data32[0],
            (unsigned)source.entered);
    bool success = event->data.data32[1] != 0;
    if (success && event->data.data32[2] == xdnd_bridge.atoms.action_move)
        source.action = xdnd_bridge.atoms.action_move;
    log_info(L"X11 拖动源：对方收完了%ls", success ? L"" : L"（没收下）");
    // 只有这里算确认送到：等 XdndFinished 超时、被拒或取消的那批，项目留在置物架上。
    if (success && source.part < 32) source.delivered |= 1u << source.part;
    source_finish(success);
}

static void source_send_notify(xcb_selection_request_event_t *request, xcb_atom_t property)
{
    xcb_selection_notify_event_t notify;
    memset(&notify, 0, sizeof notify);
    notify.response_type = XCB_SELECTION_NOTIFY;
    notify.time = request->time;
    notify.requestor = request->requestor;
    notify.selection = request->selection;
    notify.target = request->target;
    notify.property = property;
    xcb_send_event(xdnd_bridge.connection, 0, request->requestor, XCB_EVENT_MASK_NO_EVENT, (const char *)&notify);
    xcb_flush(xdnd_bridge.connection);
}

#define INCR_CHUNK_SIZE ((size_t)128 * 1024)
// 分段送时对方这么久没来取下一段，就当它不要了：放掉那份拷贝（最大是一整张图片）。
#define INCR_STALL_SECONDS 5
#define INCR_MAX_TRANSFERS 8

// 正在分段（ICCCM 的 INCR）送给对方的数据：一次 X 请求塞不下时一段一段写。
typedef struct ServedTransfer
{
    xcb_window_t requestor;
    xcb_atom_t property, type;
    GBytes *bytes;
    size_t offset;
    guint stall_timer;
} ServedTransfer;

static ServedTransfer *served_find(xcb_window_t window, xcb_atom_t property)
{
    for (GList *link = served_transfers; link; link = link->next)
    {
        ServedTransfer *transfer = link->data;
        if (transfer->requestor == window && (!property || transfer->property == property)) return transfer;
    }
    return NULL;
}

static void served_clear(ServedTransfer *transfer)
{
    served_transfers = g_list_remove(served_transfers, transfer);
    if (transfer->stall_timer) g_source_remove(transfer->stall_timer);
    xcb_window_t requestor = transfer->requestor;
    if (xdnd_bridge.connection && requestor != xdnd_bridge.window && requestor != source.window && !served_find(requestor, XCB_ATOM_NONE))
    {
        uint32_t none = XCB_EVENT_MASK_NO_EVENT;
        xcb_change_window_attributes(xdnd_bridge.connection, requestor, XCB_CW_EVENT_MASK, &none);
        xcb_flush(xdnd_bridge.connection);
    }
    g_bytes_unref(transfer->bytes);
    g_free(transfer);
    // 已经放下的话，最后一份数据结束（送完、停顿超时或被新请求顶掉）后才开始等 XdndFinished。
    if (!served_transfers && source.waiting_finish) source.drop_at = g_get_monotonic_time();
}

static void served_clear_all(void)
{
    while (served_transfers) served_clear(served_transfers->data);
}

static gboolean served_stalled(gpointer data)
{
    ServedTransfer *transfer = data;
    transfer->stall_timer = 0;
    log_info(L"X11 拖动源：对方 %d 秒没有取下一段，停止发送", INCR_STALL_SECONDS);
    served_clear(transfer);
    return G_SOURCE_REMOVE;
}

static void served_wait(ServedTransfer *transfer)
{
    if (transfer->stall_timer) g_source_remove(transfer->stall_timer);
    transfer->stall_timer = g_timeout_add_seconds(INCR_STALL_SECONDS, served_stalled, transfer);
}

static void served_step(ServedTransfer *transfer)
{
    size_t length;
    const char *data = g_bytes_get_data(transfer->bytes, &length);
    size_t chunk = MIN(length - transfer->offset, INCR_CHUNK_SIZE);
    xcb_change_property(xdnd_bridge.connection, XCB_PROP_MODE_REPLACE, transfer->requestor, transfer->property, transfer->type, 8,
        (uint32_t)chunk, chunk ? data + transfer->offset : NULL);
    xcb_flush(xdnd_bridge.connection);
    if (chunk == 0)
    {
        served_clear(transfer);
        return;
    }
    transfer->offset += chunk;
    served_wait(transfer);
}

static void served_begin(xcb_selection_request_event_t *request, xcb_atom_t property, xcb_atom_t type, GBytes *bytes)
{
    ServedTransfer *transfer = g_new0(ServedTransfer, 1);
    transfer->requestor = request->requestor;
    transfer->property = property;
    transfer->type = type;
    transfer->bytes = g_bytes_ref(bytes);
    served_transfers = g_list_prepend(served_transfers, transfer);
    uint32_t mask = XCB_EVENT_MASK_PROPERTY_CHANGE;
    xcb_change_window_attributes(xdnd_bridge.connection, request->requestor, XCB_CW_EVENT_MASK, &mask);
    uint32_t total = (uint32_t)g_bytes_get_size(bytes);
    xcb_change_property(xdnd_bridge.connection, XCB_PROP_MODE_REPLACE, request->requestor, property, xdnd_bridge.atoms.incr, 32, 1,
        &total);
    served_wait(transfer);
    log_info(L"X11 拖动源：数据 %u 字节，改成分段送（INCR）", total);
    source_send_notify(request, property);
}

void xdnd_source_serve_selection(xcb_selection_request_event_t *request)
{
    if (!xdnd_bridge.connection || !source.window) return;
    if (request->owner != source.window || request->selection != xdnd_bridge.atoms.selection)
    {
        source_send_notify(request, XCB_ATOM_NONE);
        return;
    }
    xcb_atom_t property = request->property ? request->property : request->target;
    // 同一个窗口在同一个属性上又来要（多半是不会收分段、改要别的格式）：上一次作废，按新的来。
    ServedTransfer *previous = served_find(request->requestor, property);
    if (previous) served_clear(previous);
    if (request->target == xdnd_bridge.atoms.targets)
    {
        xcb_atom_t atoms[8];
        int count = 0;
        atoms[count++] = xdnd_bridge.atoms.targets;
        if (source.image) atoms[count++] = source.image_type;
        if (source.html) atoms[count++] = xdnd_bridge.atoms.text_html;
        if (source.uri_list) atoms[count++] = xdnd_bridge.atoms.uri_list;
        if (source.text)
        {
            atoms[count++] = xdnd_bridge.atoms.utf8_string;
            atoms[count++] = xdnd_bridge.atoms.text_plain;
            atoms[count++] = xdnd_bridge.atoms.text_utf8;
        }
        xcb_change_property(xdnd_bridge.connection, XCB_PROP_MODE_REPLACE, request->requestor, property, XCB_ATOM_ATOM, 32, (uint32_t)count, atoms);
        source_send_notify(request, property);
        return;
    }
    const char *data = NULL;
    xcb_atom_t type = XCB_ATOM_NONE;
    uint32_t drop_type = 0;
    size_t binary_length = 0;
    if (source.image && request->target == source.image_type)
    {
        data = g_bytes_get_data(source.image, &binary_length);
        type = source.image_type;
        drop_type = DROP_TYPE_IMAGE;
    }
    else if (request->target == xdnd_bridge.atoms.uri_list && source.uri_list)
    {
        data = source.uri_list;
        type = xdnd_bridge.atoms.uri_list;
        drop_type = DROP_TYPE_URI_LIST;
    }
    else if (request->target == xdnd_bridge.atoms.text_html && source.html)
    {
        data = source.html;
        type = xdnd_bridge.atoms.text_html;
        drop_type = DROP_TYPE_HTML;
    }
    else if ((request->target == xdnd_bridge.atoms.utf8_string || request->target == xdnd_bridge.atoms.text_plain
                 || request->target == xdnd_bridge.atoms.text_utf8) && source.text)
    {
        data = source.text;
        type = xdnd_bridge.atoms.utf8_string;
        drop_type = DROP_TYPE_TEXT;
    }
    if (!data)
    {
        log_trace(L"X11 拖动源：对方要了不支持的格式（atom 0x%x）", (unsigned)request->target);
        source_send_notify(request, XCB_ATOM_NONE);
        return;
    }
    // 发出 XdndDrop 以后才来要的格式才是对方真的在取：记下来，出问题时从日志里能看出它取了什么。
    if (source.waiting_finish)
    {
        if (!(source.drop_types & drop_type)) log_info(L"X11 拖动源：对方放下时取了%ls", type == xdnd_bridge.atoms.uri_list ? L"文件列表"
            : type == xdnd_bridge.atoms.text_html ? L"HTML" : drop_type == DROP_TYPE_IMAGE ? L"图片" : L"文字");
        source.drop_types |= drop_type;
    }
    const wchar_t *name = type == xdnd_bridge.atoms.uri_list ? L"文件列表"
        : type == xdnd_bridge.atoms.text_html ? L"HTML" : drop_type == DROP_TYPE_IMAGE ? L"图片" : L"文字";
    size_t length = binary_length ? binary_length : strlen(data);
    if (length > INCR_CHUNK_SIZE)
    {
        if (g_list_length(served_transfers) >= INCR_MAX_TRANSFERS)
        {
            source_send_notify(request, XCB_ATOM_NONE);
            return;
        }
        GBytes *bytes = binary_length ? g_bytes_ref(source.image) : g_bytes_new(data, length);
        served_begin(request, property, type, bytes);
        g_bytes_unref(bytes);
        return;
    }
    xcb_change_property(xdnd_bridge.connection, XCB_PROP_MODE_REPLACE, request->requestor, property, type, 8, (uint32_t)length, data);
    log_info(L"X11 拖动源：对方来要数据（%ls），给了 %zu 字节", name, length);
    source_send_notify(request, property);
}

void xdnd_source_handle_selection_clear(xcb_selection_clear_event_t *event)
{
    if (event->selection != xdnd_bridge.atoms.selection || event->owner != source.window) return;
    if (source.assisting && !source.assist_clear_source)
    {
        // 拖到一半 selection 又被别人（多半是 Hyprland 原来那次拖动）抢回去：
        // 不马上拿回来，目标程序就会读到拿不到数据的那一边，退回粘贴剪贴板。
        log_trace(L"X11 拖动源：XdndSelection 被 0x%x 抢走了，重新接管", (unsigned)event->owner);
        source_take_ownership();
        return;
    }
    if (!source.active) return;
    // Hyprland 结束它那次拖动时会把 selection 收回去，下一拍再抢回来。
    log_trace(L"X11 拖动源：XdndSelection 被 0x%x 抢走了", (unsigned)event->owner);
    source.owner_retries = 0;
}

void xdnd_source_tick(gint64 now)
{
    if (source.starting)
    {
        if (now < source.start_at) return;
        // 启动失败也要经过 source_finish（它只认 starting 和 active）：GTK 的拖动已经取消了，
        // 不收尾的话置物架一直停在“正在拖出”，以后再也拖不出东西。
        if (source_start()) source.starting = false;
        else source_finish(false);
        return;
    }
    if (!source.active || !xdnd_bridge.connection) return;
    if (source.waiting_finish)
    {
        if (!served_transfers && now - source.drop_at >= SOURCE_FINISH_TIMEOUT_MICROSECONDS)
        {
            log_info(L"X11 拖动源：等 XdndFinished 超时，剩余批次不再发送");
            source_finish(false);
        }
        return;
    }
    if (source.batching)
    {
        // 自动分批不跟着鼠标走，也不看按键。
        if (!source.have_point) source_send_position();
        if (source.accepted) source_send_drop();
        else if (now - source.started_at >= BATCH_ACCEPT_TIMEOUT_MICROSECONDS)
        {
            log_info(L"X11 拖动源：接收方不理这一批，剩下的不送了");
            source_finish(false);
        }
        return;
    }
    if (now - source.started_at >= SOURCE_TIMEOUT_MICROSECONDS)
    {
        log_info(L"X11 拖动源：拖得太久，收起来");
        source_finish(false);
        return;
    }
    bool released = gesture_left_button_state() == 0;
    if (released || now - source.checked_at >= SOURCE_RECHECK_MICROSECONDS)
    {
        source.checked_at = now;
        xcb_get_selection_owner_reply_t *owner =
            xcb_get_selection_owner_reply(xdnd_bridge.connection, xcb_get_selection_owner(xdnd_bridge.connection, xdnd_bridge.atoms.selection), NULL);
        bool ours = owner && owner->owner == source.window;
        free(owner);
        if (!ours && source.owner_retries < 5)
        {
            source.owner_retries++;
            if (!source_take_ownership())
            {
                log_info(L"X11 拖动源：XdndSelection 抢不回来，取消");
                source_finish(false);
                return;
            }
        }
        POINT cursor;
        HyprClientAt client;
        if (!GetCursorPos(&cursor) || !hyprland_client_at(cursor.x, cursor.y, &client) || !client.found || !client.xwayland
            || client.pid <= 0)
        {
            log_info(L"X11 拖动源：光标离开 X11 程序，取消");
            source_finish(false);
            return;
        }
        // 同一个程序的另一个窗口 pid 一样，所以还要看窗口的位置和大小变没变。
        if (client.pid != source.target_pid || memcmp(&client.rect, &source.target_rect, sizeof client.rect) != 0)
        {
            xcb_window_t previous = source.target;
            if (!source_find_target(client.pid, &client.rect, client.title))
            {
                log_info(L"X11 拖动源：找不到新的接收窗口，取消");
                source_finish(false);
                return;
            }
            if (source.target != previous)
            {
                log_info(L"X11 拖动源：换到窗口 0x%x（pid %d）", (unsigned)source.target, source.target_pid);
                xcb_window_t window = source.target;
                source_send_leave();
                source_send_enter(window);
            }
        }
    }
    source_send_position();
    if (released) source_send_drop();
}

bool xdnd_source_should_take_over(void)
{
    if (!xdnd_bridge.connection || !xdnd_bridge.atoms.selection) return false;
    if (source.active || source.starting || source.assisting || !source.prepared) return false;
    // 自己当拖动源时靠左键松开来放下；读不到按键状态就等不到松手，拖动会一直挂着，还是交给 GTK。
    // 只替 Hyprland 的拖动提供数据（复制）不用管松手，照样可以。
    if (gesture_left_button_state() < 0 && !xdnd_source_copy_only()) return false;
    if (!hyprland_available()) return false;
    POINT cursor;
    if (!GetCursorPos(&cursor)) return false;
    HyprClientAt client;
    if (!hyprland_client_at(cursor.x, cursor.y, &client) || !client.found || !client.xwayland || client.pid <= 0)
    {
        log_trace(L"接管检查：光标（%d,%d）下没有 XWayland 窗口（找到 %d，xwayland %d，pid %d）", (int)cursor.x,
            (int)cursor.y, client.found ? 1 : 0, client.xwayland ? 1 : 0, client.pid);
        source.dwell_pid = 0;
        source.dwell_since = 0;
        return false;
    }
    log_trace(L"接管检查：光标（%d,%d）下是 XWayland pid %d，窗口 %d,%d %dx%d", (int)cursor.x, (int)cursor.y, client.pid,
        (int)client.rect.left, (int)client.rect.top, (int)(client.rect.right - client.rect.left),
        (int)(client.rect.bottom - client.rect.top));
    gint64 now = g_get_monotonic_time();
    // 移动模式要换成自己的拖动源（会取消 GTK 那次），得确认光标真的停在 XWayland 程序上，
    // 免得只是路过就把拖动打断了。复制模式只是接管 selection，不打断拖动，看到目标就立刻接管。
    bool copy_only = !source.move_allowed;
    if (source.dwell_pid != client.pid || source.dwell_since == 0)
    {
        source.dwell_pid = client.pid;
        source.dwell_since = now;
        if (!copy_only) return false;
    }
    if (!copy_only && now - source.dwell_since < TAKEOVER_DWELL_MICROSECONDS) return false;
    // 真找到那个 X 窗口才动手：找不到就别把 GTK 的拖动打断。
    if (!source_find_target(client.pid, &client.rect, client.title))
    {
        log_trace(L"接管检查：pid %d 没有 XdndAware 的可见窗口", client.pid);
        source.dwell_pid = 0;
        source.dwell_since = 0;
        return false;
    }
    log_info(L"X11 拖动源：光标停在 XWayland 程序上（pid %d，窗口 0x%x）", client.pid, (unsigned)source.target);
    return true;
}

bool xdnd_source_begin(void)
{
    if (!xdnd_bridge.connection || !source.target || source.active || source.starting || gesture_left_button_state() < 0)
        return false;
    source.starting = true;
    source.start_at = g_get_monotonic_time() + TAKEOVER_SETTLE_MICROSECONDS;
    source.dwell_pid = 0;
    source.dwell_since = 0;
    return true;
}

bool xdnd_source_delivered(uint32_t *parts)
{
    if (parts) *parts = source.delivered;
    return source.took_over;
}

bool xdnd_source_active(void)
{
    return source.active || source.starting;
}

void xdnd_source_abort(void)
{
    if (source.assisting)
    {
        xdnd_source_assist_finish();
        return;
    }
    if (source.batch_timer)
    {
        source_batches_cancel(true);
        return;
    }
    if (!source.active && !source.starting) return;
    source_finish(false);
}

xcb_window_t xdnd_source_window(void)
{
    return source.window;
}

bool xdnd_source_handle_property_delete(xcb_property_notify_event_t *event)
{
    ServedTransfer *transfer = served_find(event->window, event->atom);
    if (!transfer) return false;
    served_step(transfer);
    return true;
}

bool xdnd_source_handle_time_probe(xcb_property_notify_event_t *event)
{
    if (!source.window || event->window != source.window || event->atom != xdnd_bridge.atoms.time_probe) return false;
    if (event->time != XCB_CURRENT_TIME)
    {
        source.time = event->time;
        // 让下一拍重新发一次位置，把新时间带给接收方。
        if (source.active) source.have_point = false;
    }
    return true;
}

void xdnd_source_shutdown(void)
{
    if (source.assist_clear_source)
    {
        g_source_remove(source.assist_clear_source);
        source.assist_clear_source = 0;
    }
    source.starting = false;
    source.active = false;
    source.batching = false;
    source.assisting = false;
    if (source.batch_timer)
    {
        g_source_remove(source.batch_timer);
        source.batch_timer = 0;
    }
    source_batches_clear();
    source.batch_report = 0;
    source.target = 0;
    source.entered = 0;
    source.waiting_finish = false;
    source.dwell_pid = 0;
    source.dwell_since = 0;
    served_clear_all();
    source_clear_payload();
    if (xdnd_bridge.connection && source.window) xcb_destroy_window(xdnd_bridge.connection, source.window);
    source.window = 0;
}
