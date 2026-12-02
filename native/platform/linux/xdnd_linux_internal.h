// xdnd_linux.c 与 xdnd_source_linux.c 之间的内部协作接口。
#pragma once

#include "xdnd_linux.h"

#include <glib.h>
#include <stdbool.h>
#include <stdint.h>
#include <xcb/xcb.h>

#define XDND_VERSION 5
#define XDND_POLL_MILLISECONDS 40

typedef struct XdndAtoms
{
    xcb_atom_t aware, enter, position, status, leave, drop, finished, selection, type_list, incr;
    xcb_atom_t action_copy, action_move;
    xcb_atom_t uri_list, image_png, image_jpeg, text_utf8, text_plain, utf8_string, text_html;
    xcb_atom_t data_property;
    xcb_atom_t time_probe;              // 在自己窗口上改它，靠 PropertyNotify 拿服务器时间
    xcb_atom_t targets, net_wm_pid, net_wm_name;
} XdndAtoms;

typedef struct XdndBridge
{
    xcb_connection_t *connection;
    xcb_window_t window;
    xcb_screen_t *screen;
    XdndAtoms atoms;
    bool mapped;
    int x, y, width, height;
    guint poll_source;
    guint io_source;
} XdndBridge;

extern XdndBridge xdnd_bridge;

void xdnd_send_message(xcb_window_t destination, xcb_atom_t type, const uint32_t data[5]);

// X11 拖动源的内部事件入口（实现在 xdnd_source_linux.c）
xcb_window_t xdnd_source_window(void);
void xdnd_source_handle_status(xcb_client_message_event_t *event);
void xdnd_source_handle_finished(xcb_client_message_event_t *event);
void xdnd_source_serve_selection(xcb_selection_request_event_t *request);
void xdnd_source_handle_selection_clear(xcb_selection_clear_event_t *event);
bool xdnd_source_handle_property_delete(xcb_property_notify_event_t *event);
bool xdnd_source_handle_time_probe(xcb_property_notify_event_t *event);
void xdnd_source_tick(gint64 now);
void xdnd_source_shutdown(void);
