// 主窗口的四个设置页（常规、手势与置物架、快速操作、外观）。
#include "look_variant.h"
#include "main_window_internal.h"
#include "ui_internal.h"
#include "file_dialog.h"
#include "file_ops.h"
#include "foreground.h"
#include "gesture.h"
#include "lang.h"
#include "onboarding_window.h"
#include "quick_action.h"
#include "shelf_history.h"
#include "task.h"
#include "theme.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define SENSITIVITY_SAVE_DELAY 250

static struct
{
    UiElement *language, *language_pack_card, *language_pack;
    int language_pack_count;
    UiElement *startup, *startup_description;
    UiElement *hotkey, *hotkey_description;
    UiElement *performance, *performance_description;
    UiElement *trigger, *sensitivity_card, *sensitivity_description, *sensitivity_slider, *edge_dwell_card, *edge_dwell;
    UiElement *blocked_list, *pause_fullscreen;
    UiElement *watch_list, *add_folder_button, *peek_seconds, *peek_seconds_card, *separate_shelves, *separate_shelves_card;
    UiElement *shelf_size, *drag_out_mode, *mixed_drag, *close_when_empty;
    UiElement *history_description, *clear_history;
    UiElement *layout, *layout_description;
    UiElement *look;
    UiElement *theme_tiles[3];
    UiElement *swatches;
    UiElement *add_app_button;
    Anim label_value;           // 灵敏度下三个字的大小按这个值
    int pending_sensitivity;    // 拖动中还没保存的灵敏度，-1 表示没有
    unsigned sensitivity_generation;
    bool sensitivity_dragging;
} pages = { .pending_sensitivity = -1 };

/* 修改设置 */

typedef struct IntChange
{
    size_t offset;
    int value;
} IntChange;

static void change_int(AppSettings *settings, void *context)
{
    const IntChange *change = context;
    *(int *)((char *)settings + change->offset) = change->value;
}

static void set_int(size_t offset, int value)
{
    IntChange change = { offset, value };
    app_update_settings(change_int, &change);
}

#define SET_INT(field, value) set_int(offsetof(AppSettings, field), (value))

static void on_language(int index, void *context) { (void)context; SET_INT(language, index); }
static void on_performance(int index, void *context) { (void)context; SET_INT(performance_mode, index); }
// 换风格会重建整个主窗口，不能在选择框自己的点击处理里做：等这一轮消息处理完再改设置。
static void apply_look(void *data) { SET_INT(look, (int)(intptr_t)data); }
static void on_look(int index, void *context) { (void)context; task_post(apply_look, (void *)(intptr_t)index); }
static void on_trigger(int index, void *context) { (void)context; SET_INT(auto_open_trigger, index); }
static void on_edge_dwell(int index, void *context) { (void)context; SET_INT(edge_dwell, index); }
static void on_shelf_size(int index, void *context) { (void)context; SET_INT(quick_shelf_size, index); }
static void on_drag_out(int index, void *context) { (void)context; app_update_drag_out_mode(index); }
#ifdef __linux__
static void on_mixed_drag(int index, void *context) { (void)context; app_update_mixed_drag(index); }
#endif
static void on_layout(int index, void *context)
{
    (void)context;
    static const int layouts[] = { LAYOUT_OFF, LAYOUT_TWO, LAYOUT_FOUR };
    SET_INT(quick_action_layout, layouts[index]);
}

static void change_close_when_empty(AppSettings *settings, void *context) { settings->close_when_empty = *(bool *)context; }
static void on_close_when_empty(bool checked, void *context) { (void)context; app_update_settings(change_close_when_empty, &checked); }
static void change_separate_shelves(AppSettings *settings, void *context) { settings->watch_separate_shelves = *(bool *)context; }
static void on_separate_shelves(bool checked, void *context) { (void)context; app_update_settings(change_separate_shelves, &checked); }

static void change_pause_fullscreen(AppSettings *settings, void *context) { settings->pause_in_fullscreen = *(bool *)context; }
static void on_pause_fullscreen(bool checked, void *context) { (void)context; app_update_settings(change_pause_fullscreen, &checked); }

static bool startup_failed;

static void on_startup(bool checked, void *context)
{
    (void)context;
    // 写入注册表失败时设置保持原值，开关拨回去，说明换成失败的原因。
    startup_failed = !app_set_start_with_windows(checked);
    main_window_refresh();
}

static void change_hotkey(AppSettings *settings, void *context)
{
    free(settings->hotkey);
    settings->hotkey = wcs_dup(context);
}

static void on_hotkey(const wchar_t *gesture, void *context)
{
    (void)context;
    app_update_settings(change_hotkey, (void *)gesture);
}

static void change_language_pack(AppSettings *settings, void *context)
{
    free(settings->language_pack);
    settings->language_pack = context ? wcs_dup(context) : NULL;
}

static void on_language_pack(int index, void *context)
{
    (void)context;
    // 第一项是“不使用”，其余按语言包的顺序。
    const wchar_t *id = index > 0 && index - 1 < language_packs_count() ? language_pack_id(language_packs_at(index - 1)) : NULL;
    app_update_settings(change_language_pack, (void *)id);
}

static void change_getting_started(AppSettings *settings, void *context)
{
    (void)context;
    settings->show_getting_started = false;
}

void pages_dismiss_getting_started(void *context)
{
    (void)context;
    app_update_settings(change_getting_started, NULL);
}

static void on_view_tutorial(void *context)
{
    (void)context;
    onboarding_window_show();
}

void pages_open_shelf(void *context)
{
    (void)context;
    main_open_shelf();
}

static void on_back(void *context)
{
    (void)context;
    flip_back();
}

static void on_clear_history(void *context)
{
    (void)context;
    shelf_history_clear();
}

/* 灵敏度 */

static int current_sensitivity(void)
{
    return pages.pending_sensitivity >= 0 ? pages.pending_sensitivity : app_settings()->shake_sensitivity;
}

static void change_sensitivity(AppSettings *settings, void *context) { settings->shake_sensitivity = *(int *)context; }

static void save_sensitivity(void)
{
    if (pages.pending_sensitivity < 0) return;
    int level = pages.pending_sensitivity;
    pages.pending_sensitivity = -1;
    app_update_settings(change_sensitivity, &level);
}

static void on_sensitivity_timer(void *data)
{
    // 拖动停下 0.25 秒后才保存，不会每移动一格就写一次设置文件。
    if ((unsigned)(uintptr_t)data == pages.sensitivity_generation) save_sensitivity();
}

static void update_sensitivity_description(void)
{
    int reversals = 0, distance = 0;
    shake_describe(current_sensitivity(), &reversals, &distance);
    wchar_t *text = str_sensitivity_detail(reversals, distance);
    ui_label_set_text(pages.sensitivity_description, UI_LIT(text));
    free(text);
}

static void on_sensitivity(int value, bool dragging, void *context)
{
    (void)context;
    // 三个字拖动时紧跟滑钮，点轨道或按方向键时用一小段动画跟上。
    if (dragging || pages.sensitivity_dragging) anim_set(&pages.label_value, value);
    else anim_start(&pages.label_value, value, 0.22, EASE_OF(EASE_CUBIC_OUT));
    pages.sensitivity_dragging = dragging;
    main_request_frame();
    if (value == current_sensitivity()) return;
    pages.pending_sensitivity = value;
    update_sensitivity_description();
    pages.sensitivity_generation++;
    task_delay(SENSITIVITY_SAVE_DELAY, on_sensitivity_timer, (void *)(uintptr_t)pages.sensitivity_generation);
}

void pages_apply_calibration(int level)
{
    pages.sensitivity_generation++;
    pages.pending_sensitivity = -1;
    if (level < SHAKE_STEADY) level = SHAKE_STEADY;
    if (level > SHAKE_RESPONSIVE) level = SHAKE_RESPONSIVE;
    app_update_settings(change_sensitivity, &level);
}

static void on_calibrate(void *context)
{
    (void)context;
    dialogs_open_calibration();
}

// 滑块下的三个字对准 0、50、100：像 macOS 程序坞，离滑钮 50 以内的字按余弦曲线放大、变清楚，两端的字从外侧放大，不会超出滑块。
static GfxSize sensitivity_labels_measure(UiElement *element, float available)
{
    (void)element;
    return (GfxSize){ available, 20 };
}

// 第 index 个字离滑钮多近：0 是 50 以外，1 是正对着。
static double sensitivity_label_weight(int index)
{
    const int stops[3] = { SHAKE_STEADY, SHAKE_BALANCED, SHAKE_RESPONSIVE };
    double distance = pages.label_value.value - stops[index];
    return fabs(distance) >= 50 ? 0 : 0.5 + 0.5 * cos(3.14159265358979 * distance / 50);
}

float pages_sensitivity_label_scale(int index)
{
    return (float)(0.85 + 0.35 * sensitivity_label_weight(index));
}

static void sensitivity_labels_paint(UiElement *element, double time)
{
    (void)time;
    GfxRect bounds = element->bounds;
    const StringId names[3] = { STR_SensitivitySteady, STR_SensitivityBalanced, STR_SensitivityResponsive };
    const GfxAlign aligns[3] = { GFX_ALIGN_START, GFX_ALIGN_CENTER, GFX_ALIGN_END };
    for (int index = 0; index < 3; index++)
    {
        double weight = sensitivity_label_weight(index);
        float scale = pages_sensitivity_label_scale(index);
        float opacity = (float)(0.5 + 0.5 * weight);
        GfxTextStyle style = { GFX_FONT_TEXT, 12, 400, false, false, aligns[index], GFX_ALIGN_START };
        float width = gfx_text_measure(S(names[index]), &style, 0).width;
        float left = index == 0 ? bounds.left : index == 1 ? (bounds.left + bounds.right - width) / 2 : bounds.right - width;
        // 缩放的原点：左边的字在左上角，中间的在上边中点，右边的在右上角。
        float origin = index == 0 ? left : index == 1 ? left + width / 2 : left + width;
        gfx_push_transform(gfx_matrix_scale(scale, scale, origin, bounds.top));
        Color color = theme_color(THEME_TEXT_PRIMARY);
        color.a = (uint8_t)(color.a * opacity);
        style.align = GFX_ALIGN_START;
        gfx_text_draw(S(names[index]), (GfxRect){ left, bounds.top, left + width + 1, bounds.bottom }, &style, color);
        gfx_pop_transform();
    }
}

static const UiElementType sensitivity_labels_type = { sensitivity_labels_measure, NULL, sensitivity_labels_paint, NULL, NULL, false };

static UiElement *build_sensitivity_control(void)
{
    UiElement *column = ui_stack(false, 0);
    column->width = 200;
    column->cross = UI_CROSS_CENTER;
    pages.sensitivity_slider = ui_slider(0, 100, current_sensitivity(), 5, on_sensitivity, NULL);
    ui_set_tooltip(pages.sensitivity_slider, UI_STR(STR_ShakeSensitivity));
    ui_add(column, pages.sensitivity_slider);
    UiElement *labels = ui_element_new(&sensitivity_labels_type, sizeof(UiElement));
    ui_set_margin(labels, 0, -3, 0, 0);
    ui_add(column, labels);
    anim_set(&pages.label_value, current_sensitivity());
    UiElement *calibrate = ui_button(UI_BUTTON_SUBTLE, UI_STR(STR_CalibrateShake), on_calibrate, NULL);
    calibrate->height = 26;
    ui_button_set_padding(calibrate, 8, 0, 8, 1);
    ui_button_set_font_size(calibrate, 12);
    ui_button_set_color(calibrate, THEME_ACCENT_TEXT);
    ui_set_margin(calibrate, 0, 4, -8, -2);
    calibrate->cross = UI_CROSS_END;
    ui_set_tooltip(calibrate, UI_STR(STR_CalibrateShakeTooltip));
    ui_add(column, calibrate);
    return column;
}

/* 屏蔽的应用 */

static void change_blocked_add(AppSettings *settings, void *context)
{
    if (strlist_index_of(&settings->blocked_apps, context, true) < 0)
        strlist_add(&settings->blocked_apps, context);
}

static void change_blocked_remove(AppSettings *settings, void *context)
{
    int index = strlist_index_of(&settings->blocked_apps, context, true);
    if (index < 0) return;
    free(settings->blocked_apps.items[index]);
    memmove(&settings->blocked_apps.items[index], &settings->blocked_apps.items[index + 1],
        (size_t)(settings->blocked_apps.count - index - 1) * sizeof(wchar_t *));
    settings->blocked_apps.count--;
}

static StrList menu_apps;
#define MENU_BROWSE_APP 1000

static void on_blocked_menu(int id, void *context)
{
    (void)context;
    if (id == MENU_BROWSE_APP)
    {
        wchar_t *path = file_dialog_open(ui_window_handle(main_shell.window), S(STR_ChooseProgram), S(STR_AppFilter), NULL);
        if (path) app_update_settings(change_blocked_add, (void *)path_file_name(path));
        free(path);
    }
    else if (id >= 0 && id < menu_apps.count)
    {
        app_update_settings(change_blocked_add, menu_apps.items[id]);
    }
    strlist_clear(&menu_apps);
}

// 从有窗口的程序中选择，或浏览选择程序文件。
static void on_add_app(void *context)
{
    (void)context;
    strlist_clear(&menu_apps);
    StrList all = {0};
    foreground_windowed_apps(&all);
    const AppSettings *settings = app_settings();
    for (int index = 0; index < all.count; index++)
        if (strlist_index_of(&settings->blocked_apps, all.items[index], true) < 0)
            strlist_add(&menu_apps, all.items[index]);
    strlist_clear(&all);
    int count = menu_apps.count;
    UiMenuItem *items = xcalloc((size_t)count + 2, sizeof(UiMenuItem));
    int used = 0;
    for (int index = 0; index < count; index++) items[used++] = (UiMenuItem){ .id = index, .text = menu_apps.items[index] };
    if (count > 0) items[used++] = (UiMenuItem){ .separator = true };
    items[used++] = (UiMenuItem){ .id = MENU_BROWSE_APP, .text = S(STR_BrowseApp) };
    // 菜单出现在按钮下方。
    UiElement *button = pages.add_app_button;
    float x = button->bounds.left, y = button->bounds.bottom;
    ui_element_to_window(button, &x, &y);
    POINT point = ui_window_to_screen(main_shell.window, x, y);
    ui_menu_show(items, used, point.x, point.y, on_blocked_menu, NULL);
    free(items);
}

// 上面那项列表里的一行（屏蔽的应用、观察的文件夹）：往右缩进一截、矮一点、底色深一点点，一眼看出属于上面那项。
// 行尾是删除按钮，它自己带着留白，右边留白给小一点。
static void make_sub_item(UiElement *card, float minimum_height)
{
    ui_stack_set_background(card, THEME_SUB_ROW, theme_is_cards() ? THEME_SETTING_ROW_BORDER : THEME_CARD_BORDER, 6);
    ui_set_margin(card, 40, 0, 0, 4);
    ui_stack_set_padding(card, 16, 6, 10, 6);
    card->minimum_height = minimum_height;
}

// 列表上显示的程序名；删除按钮记着自己在第几个。
static StrList blocked_names;

static void on_remove_app(void *context)
{
    int index = (int)(intptr_t)context;
    if (index < 0 || index >= blocked_names.count) return;
    wchar_t *name = wcs_dup(blocked_names.items[index]);
    app_update_settings(change_blocked_remove, name);
    free(name);
}

static void rebuild_blocked_list(void)
{
    const AppSettings *settings = app_settings();
    // 列表没变时不重建（悬停状态不会闪）。
    if (pages.blocked_list->child_count == blocked_names.count && strlist_equal(&blocked_names, &settings->blocked_apps, false))
        return;
    ui_clear_children(pages.blocked_list);
    strlist_clear(&blocked_names);
    strlist_clone(&blocked_names, &settings->blocked_apps);
    for (int index = 0; index < blocked_names.count; index++)
    {
        UiElement *remove = ui_button(UI_BUTTON_ICON, UI_LIT(GLYPH_DELETE), on_remove_app, (void *)(intptr_t)index);
        ui_button_set_font_size(remove, 14);
        ui_set_tooltip(remove, UI_STR(STR_RemoveBlockedApp));
        UiElement *card = ui_settings_card(NULL, UI_LIT(blocked_names.items[index]), UI_NO_TEXT, remove, NULL);
        make_sub_item(card, 44);
        ui_add(pages.blocked_list, card);
    }
}

/* 观察文件夹 */

static void on_add_watch_folder(void *context)
{
    (void)context;
    app_choose_watch_folder(ui_window_handle(main_shell.window));
}

// 列表上显示的文件夹；删除按钮记着自己在第几个。
static StrList watch_names;

static void on_remove_watch_folder(void *context)
{
    int index = (int)(intptr_t)context;
    if (index < 0 || index >= watch_names.count) return;
    wchar_t *folder = wcs_dup(watch_names.items[index]);
    app_unwatch_folder(folder);
    free(folder);
}

static void rebuild_watch_list(void)
{
    const AppSettings *settings = app_settings();
    if (pages.watch_list->child_count == watch_names.count && strlist_equal(&watch_names, &settings->watched_folders, false))
        return;
    ui_clear_children(pages.watch_list);
    strlist_clear(&watch_names);
    strlist_clone(&watch_names, &settings->watched_folders);
    for (int index = 0; index < watch_names.count; index++)
    {
        UiElement *remove = ui_button(UI_BUTTON_ICON, UI_LIT(GLYPH_DELETE), on_remove_watch_folder, (void *)(intptr_t)index);
        ui_button_set_font_size(remove, 14);
        ui_set_tooltip(remove, UI_STR(STR_StopWatchingFolder));
        // 名字在上，完整的位置在下：同名的文件夹也分得清。
        wchar_t *name = path_folder_name(watch_names.items[index]);
        UiElement *card = ui_settings_card(NULL, UI_LIT(name), UI_LIT(watch_names.items[index]), remove, NULL);
        free(name);
        make_sub_item(card, 52);
        ui_add(pages.watch_list, card);
    }
}

// 输入框里是 1–99 的整数时才保存；正在输入的空白或别的字不改设置，下次刷新时换回保存的值。
static bool parse_peek_seconds(const wchar_t *text, int *seconds)
{
    wchar_t *trimmed = wcs_trim_dup(text);
    int value = 0;
    bool ok = *trimmed != 0;
    for (const wchar_t *at = trimmed; ok && *at; at++)
    {
        ok = *at >= L'0' && *at <= L'9';
        if (ok) value = value * 10 + (*at - L'0');
        if (value > WATCH_PEEK_MAXIMUM_SECONDS) ok = false;
    }
    free(trimmed);
    ok = ok && value >= WATCH_PEEK_MINIMUM_SECONDS;
    if (ok) *seconds = value;
    return ok;
}

static void on_peek_seconds(const wchar_t *text, void *context)
{
    (void)context;
    int seconds = 0;
    if (parse_peek_seconds(text, &seconds) && seconds != app_settings()->watch_peek_seconds)
        SET_INT(watch_peek_seconds, seconds);
}

static UiElement *build_peek_seconds_control(void)
{
    UiElement *row = ui_stack(true, 8);
    wchar_t text[8];
    swprintf(text, ARRAYSIZE(text), L"%d", app_settings()->watch_peek_seconds);
    pages.peek_seconds = ui_textbox(text, UI_NO_TEXT, 2, on_peek_seconds, NULL, NULL);
    pages.peek_seconds->width = 56;
    ui_add(row, pages.peek_seconds);
    UiElement *unit = ui_label(UI_STR(STR_SecondsUnit), UI_TEXT_BODY);
    unit->cross = UI_CROSS_CENTER;
    ui_add(row, unit);
    return row;
}

static void refresh_peek_seconds(const AppSettings *settings)
{
    int shown_value = 0;
    bool valid = parse_peek_seconds(ui_textbox_text(pages.peek_seconds), &shown_value);
    // 正在输入时不打断（删空了准备重填也算）；其余时候显示保存的值。
    if (pages.peek_seconds->focused && (valid || wcs_is_blank(ui_textbox_text(pages.peek_seconds)))) return;
    if (valid && shown_value == settings->watch_peek_seconds) return;
    wchar_t text[8];
    swprintf(text, ARRAYSIZE(text), L"%d", settings->watch_peek_seconds);
    ui_textbox_set_text(pages.peek_seconds, text);
}

/* 页面的框架 */

void pages_section_header(UiElement *parent, StringId text, float top, float bottom)
{
    UiElement *header = ui_label(UI_STR(text), UI_TEXT_BODY_STRONG);
    ui_set_margin(header, 2, top, 0, bottom);
    ui_add(parent, header);
}

// 概览页的内容：页边距和最大宽度，状态栏出现时左边距加宽。内容不够高时撑满可见范围，牌堆贴着窗口底边。
static GfxSize column_measure(UiElement *element, float available)
{
    float left, right;
    main_content_columns(&left, &right);
    UiElement *child = element->children[0];
    ui_measure(child, right - left);
    (void)available;
    return (GfxSize){ available, child->desired.height + PAGE_TOP + PAGE_MARGIN };
}

static void column_arrange(UiElement *element)
{
    float left, right;
    main_content_columns(&left, &right);
    UiElement *child = element->children[0];
    ui_arrange(child, (GfxRect){ left, element->bounds.top + PAGE_TOP, right, element->bounds.bottom - PAGE_MARGIN });
}

static const UiElementType column_type = { column_measure, column_arrange, NULL, NULL, NULL, false };

UiElement *pages_column_create(void)
{
    return ui_element_new(&column_type, sizeof(UiElement));
}

// 设置页的外层：翻牌时整页的变换和裁剪放在这里，里面的牌按页面那张牌的位置摆。
static GfxSize host_measure(UiElement *element, float available)
{
    GfxRect area = main_sheet_area();
    ui_measure(element->children[0], area.right - area.left);
    return (GfxSize){ available, 0 };
}

static void host_arrange(UiElement *element)
{
    ui_arrange(element->children[0], main_sheet_area());
}

static const UiElementType host_type = { host_measure, host_arrange, NULL, NULL, NULL, false };

// 设置页那张牌：整张铺一层很淡的强调色，左上角稍浓；圆角 12，上下留一点空，滚动条不会伸进圆角。
static void sheet_paint(UiElement *element, double time)
{
    (void)time;
    PageView *view = element->tag;
    GfxRect bounds = element->bounds;
#ifdef LOOK_VARIANT_CARDS
    gfx_fill_rounded(bounds, SHEET_RADIUS, theme_color(THEME_CARD));
    ThemePattern back = theme_pattern(THEME_PATTERN_SHEET_BORDER);
    if (!view->sheet_border_hidden) gfx_stroke_rounded_pattern(bounds, SHEET_RADIUS, &back, SHEET_BAND);
#else
    float width = bounds.right - bounds.left, height = bounds.bottom - bounds.top;
    GfxStop stops[2] = { { 0, theme_color(THEME_SHEET_GLOW) }, { 0.7f, theme_color(THEME_STACK_EDGE) } };
    gfx_fill_rounded_radial(bounds, SHEET_RADIUS, bounds.left, bounds.top, width * 1.1f, height * 0.7f, stops, 2);
    if (!view->sheet_border_hidden)
        gfx_stroke_rounded(bounds, SHEET_RADIUS, theme_color(THEME_SHEET_BORDER), 1);
#endif
}

static void sheet_arrange(UiElement *element)
{
    GfxRect bounds = element->bounds;
#ifdef LOOK_VARIANT_CARDS
    ui_arrange(element->children[0], (GfxRect){ bounds.left + SHEET_BAND, bounds.top + SHEET_BAND + 6, bounds.right - SHEET_BAND, bounds.bottom - SHEET_BAND - 6 });
#else
    ui_arrange(element->children[0], (GfxRect){ bounds.left + 1, bounds.top + 1 + 6, bounds.right - 1, bounds.bottom - 1 - 6 });
#endif
}

static GfxSize sheet_measure(UiElement *element, float available)
{
#ifdef LOOK_VARIANT_CARDS
    ui_measure(element->children[0], available - 2 * SHEET_BAND);
#else
    ui_measure(element->children[0], available - 2);
#endif
    return (GfxSize){ available, 0 };
}

static const UiElementType sheet_type = { sheet_measure, sheet_arrange, sheet_paint, NULL, NULL, false };

static UiElement *pages_build_header_row(int page, float bottom)
{
    UiElement *row = ui_stack(true, 0);
    ui_set_margin(row, 0, 0, 0, bottom);
    UiElement *back = ui_button(UI_BUTTON_ICON, UI_LIT(GLYPH_BACK), on_back, NULL);
    back->width = back->height = 36;
    ui_button_set_font_size(back, 14);
    ui_set_margin(back, -6, 3, 8, 0);
    ui_set_tooltip(back, UI_STR(STR_BackTooltip));
    ui_add(row, back);
    UiElement *title = ui_label(UI_STR(main_page_title(page)), UI_TEXT_TITLE);
    title->cross = UI_CROSS_CENTER;
    ui_add(row, title);
    return row;
}

static void build_page_frame(int page, float header_bottom)
{
    PageView *view = &main_shell.pages[page];
    view->title = main_page_title(page);
    view->glyph = main_page_glyph(page);
    view->content = ui_stack(false, 0);
#ifdef LOOK_VARIANT_CARDS
    // 牌里的留白：两侧 14 加上 10 的牌背边框，正好等于 SHEET_PADDING，内容和概览页对齐。
    ui_stack_set_padding(view->content, 14, 10, 14, 24);
#else
    ui_stack_set_padding(view->content, 23, 12, 23, 24);
#endif
    view->header = pages_build_header_row(page, header_bottom);
    ui_add(view->content, view->header);
    view->scroll = ui_scroll(view->content);
    view->sheet = ui_element_new(&sheet_type, sizeof(UiElement));
    view->sheet->tag = view;
    ui_add(view->sheet, view->scroll);
    view->host = ui_element_new(&host_type, sizeof(UiElement));
    view->host->hidden = true;
    ui_add(view->host, view->sheet);
}

static UiElement *add_card(UiElement *parent, const wchar_t *glyph, UiText header, UiText description, UiElement *control, UiElement **description_label)
{
    UiElement *card = ui_settings_card(glyph, header, description, control, description_label);
    ui_add(parent, card);
    return card;
}

static UiElement *segmented(const StringId *items, int count, int selected, UiSelectHandler changed)
{
    UiText texts[4];
    for (int index = 0; index < count; index++) texts[index] = UI_STR(items[index]);
    return ui_segmented(texts, count, selected, changed, NULL);
}

static UiElement *wide_button(StringId text, UiClickHandler clicked)
{
    UiElement *button = ui_button(UI_BUTTON_STANDARD, UI_STR(text), clicked, NULL);
    button->minimum_width = 96;
    return button;
}

/* 常规 */

static UiElement *build_language_pack_selector(void)
{
    int count = language_packs_count();
    UiText *texts = xcalloc((size_t)count + 1, sizeof(UiText));
    texts[0] = UI_STR(STR_LanguagePackNone);
    for (int index = 0; index < count; index++) texts[index + 1] = UI_LIT(language_pack_name(language_packs_at(index)));
    UiElement *selector = ui_segmented(texts, count + 1, 0, on_language_pack, NULL);
    free(texts);
    pages.language_pack_count = count;
    return selector;
}

static void build_general_page(void)
{
    build_page_frame(PAGE_GENERAL, 20);
    UiElement *content = main_shell.pages[PAGE_GENERAL].content;
    const AppSettings *settings = app_settings();
    // 语言名称始终用该语言本身书写，切换错了也能认出来。
    UiText languages[3] = { UI_STR(STR_FollowSystem), UI_LIT(L"中文"), UI_LIT(L"English") };
    pages.language = ui_segmented(languages, 3, settings->language, on_language, NULL);
    add_card(content, GLYPH_LANGUAGE, UI_STR(STR_Language), UI_STR(STR_LanguageDescription), pages.language, NULL);
    // 找到语言包时才显示：用别的语言显示界面。
    pages.language_pack = build_language_pack_selector();
    pages.language_pack_card = add_card(content, GLYPH_LANGUAGE, UI_STR(STR_LanguagePackHeader), UI_STR(STR_LanguagePackDescription), pages.language_pack, NULL);
    pages.startup = ui_toggle(settings->start_with_windows, on_startup, NULL);
    add_card(content, GLYPH_POWER, UI_STR(STR_StartWithWindows), UI_STR(STR_StartupDescription), pages.startup, &pages.startup_description);
    pages.hotkey = ui_hotkey_box(settings->hotkey, on_hotkey, NULL);
    add_card(content, GLYPH_KEYBOARD, UI_STR(STR_GlobalHotkey), UI_STR(STR_HotkeyRegistered), pages.hotkey, &pages.hotkey_description);
    const StringId modes[3] = { STR_PerformanceAuto, STR_PerformanceOff, STR_PerformanceOn };
    pages.performance = segmented(modes, 3, settings->performance_mode, on_performance);
    add_card(content, GLYPH_LIGHTNING, UI_STR(STR_LowPerformanceMode), UI_STR(STR_PerformanceDescriptionAuto), pages.performance, &pages.performance_description);
    add_card(content, GLYPH_HELP, UI_STR(STR_Tutorial), UI_STR(STR_TutorialDescription), wide_button(STR_ViewTutorial, on_view_tutorial), NULL);
}

/* 手势与置物架 */

static void build_shelf_page(void)
{
    build_page_frame(PAGE_SHELF, 20);
    UiElement *content = main_shell.pages[PAGE_SHELF].content;
    const AppSettings *settings = app_settings();
    pages_section_header(content, STR_AutoOpen, 0, 8);
    const StringId triggers[3] = { STR_TriggerShake, STR_TriggerEdge, STR_TriggerBoth };
    pages.trigger = segmented(triggers, 3, settings->auto_open_trigger, on_trigger);
    add_card(content, GLYPH_EXPAND, UI_STR(STR_TriggerHeader), UI_STR(STR_TriggerDescription), pages.trigger, NULL);
    pages.sensitivity_card = add_card(content, GLYPH_LIGHTNING, UI_STR(STR_ShakeSensitivity), UI_LIT(L" "), build_sensitivity_control(),
        &pages.sensitivity_description);
    const StringId dwells[3] = { STR_DwellShort, STR_DwellMedium, STR_DwellLong };
    pages.edge_dwell = segmented(dwells, 3, settings->edge_dwell, on_edge_dwell);
    pages.edge_dwell_card = add_card(content, GLYPH_TIMER, UI_STR(STR_EdgeDwellHeader), UI_STR(STR_EdgeDwellDescription), pages.edge_dwell, NULL);
    pages.pause_fullscreen = ui_toggle(settings->pause_in_fullscreen, on_pause_fullscreen, NULL);
    add_card(content, GLYPH_EXPAND, UI_STR(STR_PauseInFullscreen), UI_STR(STR_PauseInFullscreenDescription), pages.pause_fullscreen, NULL);
    pages.add_app_button = wide_button(STR_AddApp, on_add_app);
    add_card(content, GLYPH_SHIELD, UI_STR(STR_BlockedAppsHeader), UI_STR(STR_BlockedAppsDescription), pages.add_app_button, NULL);
    pages.blocked_list = ui_stack(false, 0);
    ui_add(content, pages.blocked_list);

    pages_section_header(content, STR_Shelf, 24, 8);
    const StringId sizes[3] = { STR_SizeSmall, STR_SizeMedium, STR_SizeLarge };
    pages.shelf_size = segmented(sizes, 3, settings->quick_shelf_size, on_shelf_size);
    add_card(content, GLYPH_VIEW_ALL, UI_STR(STR_Size), UI_STR(STR_SizeDescription), pages.shelf_size, NULL);
    const StringId transfers[2] = { STR_TransferMove, STR_TransferCopy };
    pages.drag_out_mode = segmented(transfers, 2, settings->drag_out_mode, on_drag_out);
    add_card(content, GLYPH_MOVE, UI_STR(STR_DragOutModeHeader), UI_STR(STR_DragOutModeDescription), pages.drag_out_mode, NULL);
#ifdef __linux__
    // 一次拖放里 WPS 这类 X11 程序只肯插入一种内容，怎么把文件和文字都送过去只有 Linux 版管得上。
    const StringId mixed[4] = { STR_MixedDragSmart, STR_MixedDragBatch, STR_MixedDragFiles, STR_MixedDragText };
    pages.mixed_drag = segmented(mixed, 4, settings->mixed_drag, on_mixed_drag);
    add_card(content, GLYPH_DOCUMENT, UI_STR(STR_MixedDragHeader), UI_STR(STR_MixedDragDescription), pages.mixed_drag, NULL);
#endif
    pages.close_when_empty = ui_toggle(settings->close_when_empty, on_close_when_empty, NULL);
    add_card(content, GLYPH_CLEAR, UI_STR(STR_CloseWhenEmpty), UI_STR(STR_CloseWhenEmptyDescription), pages.close_when_empty, NULL);
    pages.clear_history = wide_button(STR_Clear, on_clear_history);
    add_card(content, GLYPH_HISTORY, UI_STR(STR_ClearShelfHistory), UI_STR(STR_HistoryEmpty), pages.clear_history, &pages.history_description);

    pages_section_header(content, STR_WatchFolders, 24, 8);
    pages.add_folder_button = wide_button(STR_AddFolder, on_add_watch_folder);
    add_card(content, GLYPH_VIEW, UI_STR(STR_WatchedFoldersHeader), UI_STR(STR_WatchFoldersDescription), pages.add_folder_button, NULL);
    pages.watch_list = ui_stack(false, 0);
    ui_add(content, pages.watch_list);
    pages.separate_shelves = ui_toggle(settings->watch_separate_shelves, on_separate_shelves, NULL);
    pages.separate_shelves_card = add_card(content, GLYPH_VIEW_ALL, UI_STR(STR_WatchSeparateShelves), UI_STR(STR_WatchSeparateShelvesDescription),
        pages.separate_shelves, NULL);
    pages.peek_seconds_card = add_card(content, GLYPH_TIMER, UI_STR(STR_WatchPeekSecondsHeader), UI_STR(STR_WatchPeekSecondsDescription),
        build_peek_seconds_control(), NULL);
}

/* 快速操作 */

static void build_actions_page(void)
{
    build_page_frame(PAGE_ACTIONS, 8);
    UiElement *content = main_shell.pages[PAGE_ACTIONS].content;
    UiElement *description = ui_label(UI_STR(STR_ActionsPageDescription), UI_TEXT_CAPTION);
    ui_label_set_size(description, 13);
    ui_set_margin(description, 0, 0, 0, 20);
    ui_add(content, description);
    const StringId layouts[3] = { STR_LayoutOff, STR_LayoutTwo, STR_LayoutFour };
    int layout = app_settings()->quick_action_layout;
    pages.layout = segmented(layouts, 3, layout == LAYOUT_FOUR ? 2 : layout == LAYOUT_TWO ? 1 : 0, on_layout);
    add_card(content, GLYPH_VIEW_ALL, UI_STR(STR_ActionLayoutHeader), UI_STR(STR_ActionLayoutDescription), pages.layout, &pages.layout_description);
    actions_build(content);
}

/* 外观 */

typedef struct ThemeTile
{
    UiElement base;
    int theme;
} ThemeTile;

static GfxSize theme_tile_measure(UiElement *element, float available)
{
    (void)element;
    (void)available;
    GfxTextStyle label = { GFX_FONT_TEXT, 13, 400 };
    return (GfxSize){ 140 + 12 + 4, 92 + 8 + gfx_text_measure(L"Ag", &label, 0).height + 2 + 12 + 4 };
}

static void preview_box(GfxRect rect, float radius, uint32_t fill, uint32_t border)
{
    Color fill_color = COLOR_ARGB((uint8_t)(fill >> 24), (uint8_t)(fill >> 16), (uint8_t)(fill >> 8), (uint8_t)fill);
    Color border_color = COLOR_ARGB((uint8_t)(border >> 24), (uint8_t)(border >> 16), (uint8_t)(border >> 8), (uint8_t)border);
    gfx_fill_rounded(rect, radius, fill_color);
    if (border) gfx_stroke_rounded(rect, radius, border_color, 1);
}

#ifdef LOOK_VARIANT_CARDS
static GfxRect centered_card(GfxRect outer)
{
    float x = (outer.left + outer.right - 44) / 2;
    float y = (outer.top + outer.bottom - 60) / 2;
    return (GfxRect){ x, y, x + 44, y + 60 };
}
#else
static GfxRect centered(GfxRect outer, float size)
{
    float x = (outer.left + outer.right - size) / 2;
    float y = (outer.top + outer.bottom - size) / 2;
    return (GfxRect){ x, y, x + size, y + size };
}
#endif

static void theme_tile_paint(UiElement *element, double time)
{
    (void)time;
    ThemeTile *tile = (ThemeTile *)element;
    GfxRect bounds = element->bounds;
    bool selected = app_settings()->theme == tile->theme;
    if (element->hovered) gfx_fill_rounded(bounds, 10, theme_color(THEME_SUBTLE_HOVER));
    if (selected) gfx_stroke_rounded(bounds, 10, theme_color(THEME_ACCENT), 2);
    GfxRect preview = { bounds.left + 8, bounds.top + 8, bounds.left + 8 + 140, bounds.top + 8 + 92 };
    switch (tile->theme)
    {
        case THEME_LIGHT:
#ifdef LOOK_VARIANT_CARDS
            preview_box(preview, 7, 0xFFE8E5DE, 0xFFD2CEC5);
            preview_box(centered_card(preview), 5, 0xFFFBFAF6, 0xFF15171C);
#else
            preview_box(preview, 7, 0xFFF9F7F1, 0x14000000);
            preview_box(centered(preview, 64), 8, 0xFFFFFFFF, 0x1A000000);
            preview_box(centered(preview, 30), 5, 0xFFF9F7F1, 0x26000000);
#endif
            break;
        case THEME_DARK:
#ifdef LOOK_VARIANT_CARDS
            preview_box(preview, 7, 0xFF1C1B19, 0xFF3A3834);
            preview_box(centered_card(preview), 5, 0xFF262522, 0xFFA6A39C);
#else
            preview_box(preview, 7, 0xFF202020, 0x33FFFFFF);
            preview_box(centered(preview, 64), 8, 0xFF2B2B2B, 0x26FFFFFF);
            preview_box(centered(preview, 30), 5, 0xFF3B3B3B, 0x33FFFFFF);
#endif
            break;
        default:
        {
            // 跟随系统：左浅右深。
            float middle = (preview.left + preview.right) / 2;
            gfx_push_layer(preview, 7, 1);
#ifdef LOOK_VARIANT_CARDS
            gfx_fill_rect((GfxRect){ preview.left, preview.top, middle, preview.bottom }, COLOR_RGB(0xE8, 0xE5, 0xDE));
            gfx_fill_rect((GfxRect){ middle, preview.top, preview.right, preview.bottom }, COLOR_RGB(0x1C, 0x1B, 0x19));
#else
            gfx_fill_rect((GfxRect){ preview.left, preview.top, middle, preview.bottom }, COLOR_RGB(0xF9, 0xF7, 0xF1));
            gfx_fill_rect((GfxRect){ middle, preview.top, preview.right, preview.bottom }, COLOR_RGB(0x20, 0x20, 0x20));
#endif
            gfx_pop_layer();
#ifdef LOOK_VARIANT_CARDS
            // 牌也是左右各一半：左边浅色的牌面配墨色的边，右边深色的牌面配浅灰的边。
            GfxRect card = centered_card(preview);
            float half = (card.left + card.right) / 2;
            gfx_push_clip((GfxRect){ card.left, card.top, half, card.bottom });
            preview_box(card, 5, 0xFFFBFAF6, 0xFF15171C);
            gfx_pop_clip();
            gfx_push_clip((GfxRect){ half, card.top, card.right, card.bottom });
            preview_box(card, 5, 0xFF262522, 0xFFA6A39C);
            gfx_pop_clip();
#else
            preview_box(centered(preview, 64), 8, 0x80808080, 0);
            preview_box(centered(preview, 30), 5, 0xFFFFFFFF, 0x33000000);
#endif
            break;
        }
    }
    StringId names[3] = { STR_FollowSystem, STR_ThemeLight, STR_ThemeDark };
    GfxTextStyle label = { GFX_FONT_TEXT, 13, 400, false, true, GFX_ALIGN_START, GFX_ALIGN_START };
    gfx_text_draw(S(names[tile->theme]), (GfxRect){ preview.left + 2, preview.bottom + 8, preview.right, bounds.bottom - 6 }, &label,
        theme_color(THEME_TEXT_PRIMARY));
}

static void theme_tile_mouse(UiElement *element, const UiMouseEvent *event)
{
    ThemeTile *tile = (ThemeTile *)element;
    if (event->kind == UI_MOUSE_UP && event->inside && !event->right_button && app_settings()->theme != tile->theme)
        SET_INT(theme, tile->theme);
}

static const UiElementType theme_tile_type = { theme_tile_measure, NULL, theme_tile_paint, theme_tile_mouse, NULL, true };

#ifdef LOOK_VARIANT_CARDS
// 强调色色块的编号：先是默认的钴蓝、跟随 Windows，后面是 theme_accent_preset 的各个颜色。
#define SWATCH_COBALT (-2)
#define SWATCH_SYSTEM (-1)

#else
// 强调色色块：选中时外圈和对勾。index 为 -1 是跟随 Windows。
#endif
typedef struct Swatch
{
    UiElement base;
    int index;
} Swatch;

static GfxSize swatch_measure(UiElement *element, float available)
{
    (void)element;
    (void)available;
#ifdef LOOK_VARIANT_CARDS
    return (GfxSize){ 30, 38 };
}

// 色块代表的设置值：钴蓝是 NULL，跟随 Windows 是 "system"。
static const wchar_t *swatch_value(const Swatch *swatch)
{
    if (swatch->index == SWATCH_COBALT) return NULL;
    if (swatch->index == SWATCH_SYSTEM) return THEME_SYSTEM_ACCENT_VALUE;
    return theme_accent_preset(swatch->index);
#else
    return (GfxSize){ 32, 32 };
#endif
}

static bool swatch_selected(const Swatch *swatch)
{
#ifdef LOOK_VARIANT_CARDS
    const wchar_t *accent = app_settings()->accent_color;
    const wchar_t *value = swatch_value(swatch);
    if (!value) return !accent || !*accent;
    return accent && wcs_equal_ignore_case(accent, value);
#else
    const wchar_t *accent = app_settings()->accent_color;
    if (swatch->index < 0) return !accent || !*accent;
    return accent && wcs_equal_ignore_case(accent, theme_accent_preset(swatch->index));
#endif
}

static void swatch_paint(UiElement *element, double time)
{
    (void)time;
    Swatch *swatch = (Swatch *)element;
    GfxRect bounds = element->bounds;
#ifndef LOOK_VARIANT_CARDS
    float x = (bounds.left + bounds.right) / 2, y = (bounds.top + bounds.bottom) / 2;
#endif
    bool selected = swatch_selected(swatch);
    float ring = selected ? 1.0f : element->hovered ? 0.35f : 0;
    if (ring > 0)
    {
        Color color = theme_color(THEME_TEXT_PRIMARY);
        color.a = (uint8_t)(color.a * ring);
#ifdef LOOK_VARIANT_CARDS
        gfx_stroke_rounded(bounds, 6, color, 2);
#else
        gfx_stroke_ellipse(x, y, 16, 16, color, 2);
#endif
    }
#ifdef LOOK_VARIANT_CARDS
    Color fill = swatch->index == SWATCH_SYSTEM ? theme_color(THEME_SYSTEM_ACCENT) : THEME_COBALT;
#else
    Color fill = theme_color(THEME_SYSTEM_ACCENT);
#endif
    COLORREF rgb;
    if (swatch->index >= 0 && accent_color_parse(theme_accent_preset(swatch->index), &rgb))
        fill = COLOR_RGB(GetRValue(rgb), GetGValue(rgb), GetBValue(rgb));
#ifdef LOOK_VARIANT_CARDS
    gfx_fill_rounded((GfxRect){ bounds.left + 5, bounds.top + 5, bounds.right - 5, bounds.bottom - 5 }, 3, fill);
#else
    gfx_fill_ellipse(x, y, 11, 11, fill);
#endif
    if (selected)
    {
        GfxTextStyle check = { GFX_FONT_ICON, 11, 400, false, false, GFX_ALIGN_CENTER, GFX_ALIGN_CENTER };
        gfx_text_draw(GLYPH_CHECK, bounds, &check, COLOR_WHITE);
    }
}

static void change_accent(AppSettings *settings, void *context)
{
    free(settings->accent_color);
    settings->accent_color = context ? wcs_dup(context) : NULL;
}

static void swatch_mouse(UiElement *element, const UiMouseEvent *event)
{
    Swatch *swatch = (Swatch *)element;
    if (event->kind != UI_MOUSE_UP || !event->inside || event->right_button || swatch_selected(swatch))
        return;
#ifdef LOOK_VARIANT_CARDS
    app_update_settings(change_accent, (void *)swatch_value(swatch));
#else
    app_update_settings(change_accent, swatch->index >= 0 ? (void *)theme_accent_preset(swatch->index) : NULL);
#endif
}

static const UiElementType swatch_type = { swatch_measure, NULL, swatch_paint, swatch_mouse, NULL, true };

static void build_appearance_page(void)
{
    build_page_frame(PAGE_APPEARANCE, 20);
    UiElement *content = main_shell.pages[PAGE_APPEARANCE].content;
    UiText looks[2] = { UI_STR(STR_LookSimple), UI_STR(STR_LookCards) };
    pages.look = ui_segmented(looks, 2, app_settings()->look, on_look, NULL);
    UiElement *look_card = add_card(content, GLYPH_STYLE, UI_STR(STR_Look), UI_STR(STR_LookDescription), pages.look, NULL);
    ui_set_margin(look_card, 0, 0, 0, 20);
    pages_section_header(content, STR_Theme, 0, 10);
    UiElement *themes = ui_stack(true, 12);
    for (int index = 0; index < 3; index++)
    {
        ThemeTile *tile = (ThemeTile *)ui_element_new(&theme_tile_type, sizeof(ThemeTile));
        tile->theme = index;
        pages.theme_tiles[index] = &tile->base;
        ui_add(themes, &tile->base);
    }
    ui_add(content, themes);

    // 强调色：一张卡片，色块排在标题下面。
    UiElement *card = ui_stack(false, 0);
    ui_stack_set_padding(card, 20, 14, 16, 14);
#ifdef LOOK_VARIANT_CARDS
    ui_stack_set_background(card, THEME_SETTING_ROW, THEME_SETTING_ROW_BORDER, 6);
#else
    ui_stack_set_background(card, THEME_CARD, THEME_CARD_BORDER, 8);
#endif
    ui_set_margin(card, 0, 20, 0, 0);
    UiElement *row = ui_stack(true, 0);
    UiElement *icon = ui_label(UI_LIT(GLYPH_BRUSH), UI_TEXT_GLYPH);
    ui_label_set_size(icon, 20);
    ui_set_margin(icon, 0, 0, 20, 0);
    ui_add(row, icon);
    UiElement *texts = ui_stack(false, 0);
    texts->grow = 1;
    ui_add(texts, ui_label(UI_STR(STR_AccentColor), UI_TEXT_BODY));
    UiElement *description = ui_label(UI_STR(STR_AccentDescription), UI_TEXT_CAPTION);
    ui_set_margin(description, 0, 2, 0, 0);
    ui_add(texts, description);
    pages.swatches = ui_stack(true, 4);
    ui_set_margin(pages.swatches, -5, 10, 0, 0);
#ifdef LOOK_VARIANT_CARDS
    for (int index = SWATCH_COBALT; index < theme_accent_preset_count(); index++)
#else
    for (int index = -1; index < theme_accent_preset_count(); index++)
#endif
    {
        Swatch *swatch = (Swatch *)ui_element_new(&swatch_type, sizeof(Swatch));
        swatch->index = index;
#ifdef LOOK_VARIANT_CARDS
        if (index == SWATCH_COBALT) ui_set_tooltip(&swatch->base, UI_STR(STR_AccentCobalt));
#endif
        // 跟随 Windows 显示系统当前的强调色，并与固定颜色之间留出间隔。
#ifdef LOOK_VARIANT_CARDS
        if (index == SWATCH_SYSTEM)
#else
        if (index < 0)
#endif
        {
            ui_set_margin(&swatch->base, 0, 0, 12, 0);
            ui_set_tooltip(&swatch->base, UI_STR(STR_AccentFollowSystem));
        }
        ui_add(pages.swatches, &swatch->base);
    }
    ui_add(texts, pages.swatches);
    ui_add(row, texts);
    ui_add(card, row);
    ui_add(content, card);
}

void pages_build(void)
{
    // 每次打开设置重新找一遍语言包：新放进文件夹的、刚改过的译文不用重启程序就能用上。
    wchar_t *data = settings_data_directory();
    wchar_t *packs = path_join(data, LANGUAGE_PACK_FOLDER);
    language_packs_reload(packs);
    language_set_pack(language_packs_find(app_settings()->language_pack));
    free(packs);
    free(data);
    pages.pending_sensitivity = -1;
    startup_failed = false;
    pages_overview_build();
    build_general_page();
    build_shelf_page();
    build_actions_page();
    build_appearance_page();
}

/* 刷新 */

void pages_refresh(void)
{
    if (!main_shell.overview_page) return;
    const AppSettings *settings = app_settings();
    bool has_hotkey = settings->hotkey && *settings->hotkey;

    // 常规。
    ui_segmented_set_selected(pages.language, settings->language);
    if (language_packs_count() != pages.language_pack_count)
    {
        UiElement *card = pages.language_pack_card;
        UiElement *old = pages.language_pack;
        pages.language_pack = build_language_pack_selector();
        // 换掉卡片最后的控件。
        for (int index = 0; index < card->child_count; index++)
        {
            if (card->children[index] != old) continue;
            card->children[index] = pages.language_pack;
            pages.language_pack->parent = card;
            ui_element_attach(pages.language_pack, card->window);
            old->parent = NULL;
            ui_element_destroy(old);
            break;
        }
    }
    pages.language_pack_card->hidden = language_packs_count() == 0;
    int pack_index = 0;
    for (int index = 0; index < language_packs_count(); index++)
        if (settings->language_pack && wcs_equal_ignore_case(language_pack_id(language_packs_at(index)), settings->language_pack))
            pack_index = index + 1;
    ui_segmented_set_selected(pages.language_pack, pack_index);
    ui_toggle_set_checked(pages.startup, settings->start_with_windows);
    ui_label_set_text(pages.startup_description, UI_STR(startup_failed ? STR_StartupFailed : STR_StartupDescription));
    ui_hotkey_box_set(pages.hotkey, settings->hotkey);
    ui_label_set_text(pages.hotkey_description, UI_STR(!has_hotkey ? STR_HotkeyNotSetDescription
                                                    : app_is_hotkey_registered() ? STR_HotkeyRegistered : STR_HotkeyTaken));
    ui_label_set_color(pages.hotkey_description, has_hotkey && !app_is_hotkey_registered() ? THEME_CRITICAL : THEME_TEXT_SECONDARY);
    ui_segmented_set_selected(pages.performance, settings->performance_mode);
    ui_segmented_set_selected(pages.look, settings->look);
    ui_label_set_text(pages.performance_description, UI_STR(settings->performance_mode == PERFORMANCE_NORMAL ? STR_PerformanceDescriptionNormal
                                                        : settings->performance_mode == PERFORMANCE_LOW ? STR_PerformanceDescriptionLow
                                                                                                         : STR_PerformanceDescriptionAuto));

    // 手势与置物架。
    ui_segmented_set_selected(pages.trigger, settings->auto_open_trigger);
    pages.sensitivity_card->hidden = !auto_open_uses_shake(settings->auto_open_trigger);
    pages.edge_dwell_card->hidden = !auto_open_uses_edge(settings->auto_open_trigger);
    if (pages.pending_sensitivity < 0 && ui_slider_value(pages.sensitivity_slider) != settings->shake_sensitivity)
    {
        ui_slider_set_value(pages.sensitivity_slider, settings->shake_sensitivity);
        anim_start(&pages.label_value, settings->shake_sensitivity, 0.22, EASE_OF(EASE_CUBIC_OUT));
        main_request_frame();
    }
    update_sensitivity_description();
    ui_segmented_set_selected(pages.edge_dwell, settings->edge_dwell);
    ui_toggle_set_checked(pages.pause_fullscreen, settings->pause_in_fullscreen);
    rebuild_blocked_list();
    ui_segmented_set_selected(pages.shelf_size, settings->quick_shelf_size);
    ui_segmented_set_selected(pages.drag_out_mode, settings->drag_out_mode);
#ifdef __linux__
    ui_segmented_set_selected(pages.mixed_drag, settings->mixed_drag);
#endif
    ui_toggle_set_checked(pages.close_when_empty, settings->close_when_empty);
    int history_count = 0;
    shelf_history_entries(&history_count);
    pages_overview_refresh(settings, has_hotkey, history_count);
    if (history_count > 0)
    {
        wchar_t *text = str_history_count(history_count);
        ui_label_set_text(pages.history_description, UI_LIT(text));
        free(text);
    }
    else ui_label_set_text(pages.history_description, UI_STR(STR_HistoryEmpty));
    ui_set_disabled(pages.clear_history, history_count == 0);
    rebuild_watch_list();
    // 没有观察的文件夹时这两项用不上。
    pages.separate_shelves_card->hidden = pages.peek_seconds_card->hidden = settings->watched_folders.count == 0;
    ui_toggle_set_checked(pages.separate_shelves, settings->watch_separate_shelves);
    refresh_peek_seconds(settings);

    // 快速操作。
    int layout = settings->quick_action_layout;
    ui_segmented_set_selected(pages.layout, layout == LAYOUT_FOUR ? 2 : layout == LAYOUT_TWO ? 1 : 0);
    ui_label_set_text(pages.layout_description, UI_STR(layout != LAYOUT_OFF ? STR_ActionLayoutDescription : STR_ActionLayoutOffDescription));
    main_repaint();
}

void pages_animate(double time)
{
    if (!main_shell.overview_page) return;
    if (anim_update(&pages.label_value, time)) main_request_frame();
    pages_overview_animate(time);
}

void pages_close(void)
{
    save_sensitivity();
    unsigned generation = pages.sensitivity_generation + 1;
    strlist_clear(&menu_apps);
    strlist_clear(&blocked_names);
    strlist_clear(&watch_names);
    memset(&pages, 0, sizeof(pages));
    pages_overview_close();
    // 关掉之后还在等的保存计时不再起作用。
    pages.sensitivity_generation = generation;
    pages.pending_sensitivity = -1;
}

/* 测试用 */

UiElement *pages_control(PagesControl control)
{
    switch (control)
    {
        case PAGES_GETTING_STARTED: return pages_overview_getting_started();
        case PAGES_LANGUAGE: return pages.language;
        case PAGES_PERFORMANCE: return pages.performance;
        case PAGES_PERFORMANCE_DESCRIPTION: return pages.performance_description;
        case PAGES_TRIGGER: return pages.trigger;
        case PAGES_SENSITIVITY_CARD: return pages.sensitivity_card;
        case PAGES_SENSITIVITY_SLIDER: return pages.sensitivity_slider;
        case PAGES_SENSITIVITY_DESCRIPTION: return pages.sensitivity_description;
        case PAGES_EDGE_DWELL_CARD: return pages.edge_dwell_card;
        case PAGES_EDGE_DWELL: return pages.edge_dwell;
        case PAGES_SHELF_SIZE: return pages.shelf_size;
        case PAGES_DRAG_OUT_MODE: return pages.drag_out_mode;
        case PAGES_MIXED_DRAG: return pages.mixed_drag;
        case PAGES_CLOSE_WHEN_EMPTY: return pages.close_when_empty;
        case PAGES_WATCH_LIST: return pages.watch_list;
        case PAGES_PEEK_SECONDS: return pages.peek_seconds;
        case PAGES_PEEK_SECONDS_CARD: return pages.peek_seconds_card;
        case PAGES_LAYOUT: return pages.layout;
        case PAGES_LOOK: return pages.look;
        case PAGES_THEME_SYSTEM: return pages.theme_tiles[THEME_SYSTEM];
        case PAGES_THEME_LIGHT: return pages.theme_tiles[THEME_LIGHT];
        case PAGES_THEME_DARK: return pages.theme_tiles[THEME_DARK];
        case PAGES_SWATCHES: return pages.swatches;
    }
    return NULL;
}

