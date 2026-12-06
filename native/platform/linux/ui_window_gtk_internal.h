// ui_window_gtk.c 与 ui_window_gtk_dnd.c 之间的内部结构与协作接口。
#pragma once

#include "ui.h"
#include "ui_internal.h"
#include "ui_linux.h"
#include "gfx_gtk.h"

#include <gtk/gtk.h>

struct UiWindow
{
    GtkWidget *window;
    GtkWidget *overlay;
    GtkWidget *area;
    GtkWidget *editor;
    UiElement *editing;
    GfxSurface *surface;
    UiWindowOptions options;
    UiElement *root;
    UiElement *hovered;
    UiElement *captured;
    UiElement *focused;
    UiElement *maximize_button;
    int x, y;
    float width, height;
    bool layer;
    bool keyboard_deferred;
    bool visible;
    bool active;
    bool layout_dirty;
    int layout_width, layout_height;
    bool frame_requested;
    bool subscribed;
    bool rendering;
    bool destroyed;
    bool cloaked;
    bool hide_posted;
    bool moving;
    bool move_by_cursor;
    bool move_button_seen;
    int move_blind_ticks;
    guint move_source;
    guint caret_source;
    int move_offset_x, move_offset_y;
    bool layer_placed;
    GdkMonitor *layer_monitor;
    int layer_margin_x, layer_margin_y;
    bool caption_press;
    float caption_press_x, caption_press_y;
    float move_last_x, move_last_y;
    float pointer_x, pointer_y;
    bool pointer_inside;
    wchar_t *tooltip_text;
    UiDropHandler drop_handler;
    void *drop_context;
    UiDragPrepare drag_prepare;
    UiDragEnd drag_end;
    void *drag_context;
    void *drag_data;
    GtkDragSource *drag_source;
    GdkDrag *drag;
    guint drag_guard;
    gint64 drag_began_at;
    gint64 drag_released_at;
    bool drag_active;
    bool drag_saw_button;
    bool drag_stale;
    guint stale_cancel_source;
    bool drag_taken_over;
    bool drag_cancelled;
    GtkWidget *drag_icon_label;
    UiWindow *next;
};

extern UiWindow *ui_gtk_windows;

void ui_gtk_attach_dnd(UiWindow *window);
void ui_gtk_dnd_on_destroy(UiWindow *window);
void ui_gtk_dnd_cancel_stale(void);
void ui_gtk_dnd_release_active(UiWindow *window);
void ui_gtk_update_editor(UiWindow *window);
