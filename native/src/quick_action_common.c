// 平台无关的快速操作元数据、列表管理与结果辅助（Windows 与 Linux 共用）。
#include "quick_action.h"
#include "file_ops.h"

#include <stdlib.h>
#include <string.h>

#define GLYPH_COMPRESS L"\xF012"
#define GLYPH_COPY_PATH L"\xE8C8"
#define GLYPH_MOVE_TO L"\xE8DE"
#define GLYPH_PROPERTIES L"\xE946"
#define GLYPH_REVEAL L"\xE838"
#define GLYPH_COPY_TO L"\xE8B7"
#define GLYPH_COMPRESS_IMAGE L"\xE8B9"
#define GLYPH_CONVERT_IMAGE L"\xE8AB"
#define GLYPH_OPEN_WITH L"\xE7AC"

/* 操作查找与列表 */

void quick_action_clone(QuickAction *target, const QuickAction *source)
{
    if (!target) return;
    *target = (QuickAction){0};
    if (!source) return;
    target->id = wcs_dup(source->id);
    target->type = source->type;
    target->is_custom = source->is_custom;
    if (source->is_custom) custom_action_clone(&target->custom, &source->custom);
}

void quick_action_free(QuickAction *action)
{
    if (!action) return;
    free(action->id);
    if (action->is_custom) custom_action_free(&action->custom);
    *action = (QuickAction){0};
}

bool quick_action_find(const wchar_t *id, const AppSettings *settings, QuickAction *action)
{
    *action = (QuickAction){0};
    if (wcs_is_blank(id)) return false;
    for (int index = 0; index < quick_action_builtin_count(); index++)
    {
        if (wcscmp(quick_action_builtin_id(index), id) != 0) continue;
        action->id = wcs_dup(id);
        action->type = quick_action_builtin_type(index);
        return true;
    }
    for (int index = 0; index < settings->custom_action_count; index++)
    {
        const CustomAction *custom = &settings->custom_actions[index];
        if (!wcs_equal(custom->id, id)) continue;
        action->id = wcs_dup(id);
        action->type = QUICK_ACTION_CUSTOM;
        action->is_custom = true;
        custom_action_clone(&action->custom, custom);
        return true;
    }
    return false;
}

QuickActionList quick_actions_available(const AppSettings *settings)
{
    QuickActionList list = {0};
    int total = quick_action_builtin_count() + settings->custom_action_count;
    list.items = xcalloc((size_t)(total > 0 ? total : 1), sizeof(QuickAction));
    for (int index = 0; index < quick_action_builtin_count(); index++)
    {
        if (quick_action_find(quick_action_builtin_id(index), settings, &list.items[list.count]))
            list.count++;
    }
    for (int index = 0; index < settings->custom_action_count; index++)
    {
        if (quick_action_find(settings->custom_actions[index].id, settings, &list.items[list.count]))
            list.count++;
    }
    return list;
}

QuickActionList quick_actions_visible(const AppSettings *settings)
{
    QuickActionList list = {0};
    int wanted = settings->quick_action_layout;
    if (wanted > settings->quick_action_slots.count) wanted = settings->quick_action_slots.count;
    if (wanted <= 0) return list;
    list.items = xcalloc((size_t)wanted, sizeof(QuickAction));
    for (int index = 0; index < wanted; index++)
    {
        if (quick_action_find(settings->quick_action_slots.items[index], settings, &list.items[list.count]))
            list.count++;
    }
    return list;
}

void quick_action_list_free(QuickActionList *list)
{
    if (!list) return;
    for (int index = 0; index < list->count; index++) quick_action_free(&list->items[index]);
    free(list->items);
    *list = (QuickActionList){0};
}

bool quick_action_list_same(const QuickActionList *first, const QuickActionList *second)
{
    if (!first || !second || first->count != second->count) return false;
    for (int index = 0; index < first->count; index++)
    {
        const QuickAction *a = &first->items[index];
        const QuickAction *b = &second->items[index];
        if (!wcs_equal(a->id, b->id) || a->is_custom != b->is_custom) return false;
        if (a->is_custom && !custom_action_same(&a->custom, &b->custom)) return false;
    }
    return true;
}

/* 图标与文字 */

const wchar_t *quick_action_glyph(const QuickAction *action)
{
    if (action->is_custom)
    {
        switch (action->custom.kind)
        {
            case CUSTOM_ACTION_FOLDER:
                return action->custom.folder_mode == TRANSFER_COPY ? GLYPH_COPY_TO : GLYPH_MOVE_TO;
            case CUSTOM_ACTION_COMPRESS_IMAGE: return GLYPH_COMPRESS_IMAGE;
            case CUSTOM_ACTION_CONVERT_IMAGE: return GLYPH_CONVERT_IMAGE;
            default: return GLYPH_OPEN_WITH;
        }
    }
    switch (action->type)
    {
        case QUICK_ACTION_COMPRESS_ZIP: return GLYPH_COMPRESS;
        case QUICK_ACTION_COPY_FULL_PATH: return GLYPH_COPY_PATH;
        case QUICK_ACTION_MOVE_TO: return GLYPH_MOVE_TO;
        case QUICK_ACTION_REVEAL: return GLYPH_REVEAL;
        default: return GLYPH_PROPERTIES;
    }
}

static wchar_t *custom_auto_name(const CustomAction *custom)
{
    switch (custom->kind)
    {
        case CUSTOM_ACTION_FOLDER:
        {
            wchar_t *name = custom->folder ? path_folder_name(custom->folder) : NULL;
            return !wcs_is_blank(name) ? name : (free(name), wcs_dup(S(STR_Folder)));
        }
        case CUSTOM_ACTION_COMPRESS_IMAGE:
        {
            wchar_t *size = str_image_size_text(custom->image_size_kb);
            WStr name = {0};
            wstr_appendf(&name, L"≤ %ls", size);
            free(size);
            return wstr_take(&name);
        }
        case CUSTOM_ACTION_CONVERT_IMAGE:
        {
            WStr name = {0};
            wstr_appendf(&name, L"→ %ls", quick_action_image_format_name(custom->image_format));
            return wstr_take(&name);
        }
        default:
            return wcs_is_blank(custom->program_path) ? wcs_dup(S(STR_KindOpenWith)) : program_display_name(custom->program_path);
    }
}

wchar_t *quick_action_label(const QuickAction *action)
{
    if (action->is_custom)
        return !wcs_is_blank(action->custom.name) ? wcs_dup(action->custom.name) : custom_auto_name(&action->custom);
    switch (action->type)
    {
        case QUICK_ACTION_COMPRESS_ZIP: return wcs_dup(S(STR_ActionCompress));
        case QUICK_ACTION_COPY_FULL_PATH: return wcs_dup(S(STR_ActionCopyPath));
        case QUICK_ACTION_MOVE_TO: return wcs_dup(S(STR_ActionMoveTo));
        case QUICK_ACTION_REVEAL: return wcs_dup(S(STR_ActionReveal));
        default: return wcs_dup(S(STR_ActionProperties));
    }
}

wchar_t *quick_action_title(const QuickAction *action)
{
    if (!action->is_custom)
    {
        if (action->type == QUICK_ACTION_REVEAL) return wcs_dup(S(STR_MenuReveal));
        return quick_action_label(action);
    }
    const CustomAction *custom = &action->custom;
    if (!wcs_is_blank(custom->name)) return wcs_dup(custom->name);
    wchar_t *label = custom_auto_name(custom);
    wchar_t *title = NULL;
    switch (custom->kind)
    {
        case CUSTOM_ACTION_FOLDER:
            title = custom->folder_mode == TRANSFER_COPY ? str_copy_to_folder_title(label) : str_move_to_folder_title(label);
            break;
        case CUSTOM_ACTION_COMPRESS_IMAGE:
        {
            wchar_t *size = str_image_size_text(custom->image_size_kb);
            title = str_compress_images_title(size);
            free(size);
            break;
        }
        case CUSTOM_ACTION_CONVERT_IMAGE:
            title = str_convert_images_title(quick_action_image_format_name(custom->image_format));
            break;
        default:
            title = str_open_with_title(label);
            break;
    }
    free(label);
    return title;
}

wchar_t *quick_action_description(const QuickAction *action)
{
    if (!action->is_custom)
    {
        switch (action->type)
        {
            case QUICK_ACTION_COMPRESS_ZIP: return wcs_dup(S(STR_QuickActionDescriptionCompress));
            case QUICK_ACTION_COPY_FULL_PATH: return wcs_dup(S(STR_QuickActionDescriptionCopyPath));
            case QUICK_ACTION_MOVE_TO: return wcs_dup(S(STR_QuickActionDescriptionMoveTo));
            case QUICK_ACTION_REVEAL: return wcs_dup(S(STR_QuickActionDescriptionReveal));
            default: return wcs_dup(S(STR_QuickActionDescriptionProperties));
        }
    }
    const CustomAction *custom = &action->custom;
    switch (custom->kind)
    {
        case CUSTOM_ACTION_FOLDER:
            return custom->folder_mode == TRANSFER_COPY
                ? str_copy_to_folder_description(custom->folder ? custom->folder : L"")
                : str_move_to_folder_description(custom->folder ? custom->folder : L"");
        case CUSTOM_ACTION_COMPRESS_IMAGE:
        {
            wchar_t *size = str_image_size_text(custom->image_size_kb);
            wchar_t *text = str_compress_images_description(size);
            free(size);
            return text;
        }
        case CUSTOM_ACTION_CONVERT_IMAGE:
            return str_convert_images_description(quick_action_image_format_name(custom->image_format));
        default:
            return str_open_with_description(custom->program_path ? custom->program_path : L"");
    }
}

wchar_t *quick_action_busy_text(const QuickAction *action)
{
    if (!action->is_custom)
    {
        switch (action->type)
        {
            case QUICK_ACTION_COMPRESS_ZIP: return wcs_dup(S(STR_BusyCompressing));
            case QUICK_ACTION_COPY_FULL_PATH: return wcs_dup(S(STR_BusyCopyingPaths));
            case QUICK_ACTION_MOVE_TO: return wcs_dup(S(STR_BusyMoving));
            case QUICK_ACTION_REVEAL: return wcs_dup(S(STR_BusyOpeningFolder));
            default: return wcs_dup(S(STR_BusyOpeningProperties));
        }
    }
    switch (action->custom.kind)
    {
        case CUSTOM_ACTION_FOLDER:
            return wcs_dup(S(action->custom.folder_mode == TRANSFER_COPY ? STR_BusyCopying : STR_BusyMoving));
        case CUSTOM_ACTION_COMPRESS_IMAGE: return wcs_dup(S(STR_BusyCompressingImages));
        case CUSTOM_ACTION_CONVERT_IMAGE: return wcs_dup(S(STR_BusyConvertingImages));
        default: return wcs_dup(S(STR_BusyOpening));
    }
}

wchar_t *quick_action_tooltip(const QuickAction *action)
{
    wchar_t *label = quick_action_label(action);
    wchar_t *description = quick_action_description(action);
    wchar_t *tip = str_quick_action_tooltip(label, description);
    free(label);
    free(description);
    return tip;
}

bool quick_action_shows_progress(const QuickAction *action)
{
    if (!action->is_custom)
        return action->type == QUICK_ACTION_COMPRESS_ZIP || action->type == QUICK_ACTION_MOVE_TO;
    return action->custom.kind != CUSTOM_ACTION_OPEN_WITH;
}

bool quick_action_takes_text(const QuickAction *action)
{
    if (!action->is_custom)
        return action->type == QUICK_ACTION_COMPRESS_ZIP || action->type == QUICK_ACTION_MOVE_TO;
    return action->custom.kind == CUSTOM_ACTION_FOLDER || action->custom.kind == CUSTOM_ACTION_OPEN_WITH;
}

bool quick_action_asks_for_folder(const QuickAction *action)
{
    return !action->is_custom && action->type == QUICK_ACTION_MOVE_TO;
}

/* 结果辅助 */

void quick_action_result_set(QuickActionResult *result, bool succeeded, wchar_t *message)
{
    free(result->message);
    result->succeeded = succeeded;
    result->message = message;
}

void quick_action_result_fail(QuickActionResult *result, StringId message)
{
    quick_action_result_set(result, false, wcs_dup(S(message)));
}

void quick_action_result_free(QuickActionResult *result)
{
    if (!result) return;
    free(result->message);
    strlist_clear(&result->outputs);
    strlist_clear(&result->move_sources);
    strlist_clear(&result->move_destinations);
    strlist_clear(&result->replaced_sources);
    strlist_clear(&result->replaced_outputs);
    *result = (QuickActionResult){0};
}
