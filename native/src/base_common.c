// 平台无关的基础工具：内存分配、宽字符串、列表、有序集合与通用路径/文件辅助。
#include "base.h"
#include "log.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

/* 内存 */

void *xalloc(size_t size)
{
    void *pointer = malloc(size ? size : 1);
    if (!pointer) abort();
    return pointer;
}

void *xcalloc(size_t count, size_t size)
{
    void *pointer = calloc(count ? count : 1, size ? size : 1);
    if (!pointer) abort();
    return pointer;
}

void *xrealloc(void *pointer, size_t size)
{
    void *result = realloc(pointer, size ? size : 1);
    if (!result) abort();
    return result;
}

/* 宽字符串 */

wchar_t *wcs_dup_n(const wchar_t *text, size_t length)
{
    wchar_t *copy = xalloc((length + 1) * sizeof(wchar_t));
    if (length) memcpy(copy, text, length * sizeof(wchar_t));
    copy[length] = 0;
    return copy;
}

wchar_t *wcs_dup(const wchar_t *text)
{
    return text ? wcs_dup_n(text, wcslen(text)) : NULL;
}

bool wchar_is_white_space(wchar_t character)
{
    if (character == L' ' || (character >= 0x09 && character <= 0x0D)) return true;
    if (character < 0x85) return false;
    return character == 0x85 || character == 0xA0 || character == 0x1680 ||
           (character >= 0x2000 && character <= 0x200A) || character == 0x2028 ||
           character == 0x2029 || character == 0x202F || character == 0x205F || character == 0x3000;
}

wchar_t *wcs_trim_dup(const wchar_t *text)
{
    if (!text) return NULL;
    while (*text && wchar_is_white_space(*text)) text++;
    size_t length = wcslen(text);
    while (length > 0 && wchar_is_white_space(text[length - 1])) length--;
    return wcs_dup_n(text, length);
}

bool wcs_is_blank(const wchar_t *text)
{
    if (!text) return true;
    for (; *text; text++)
    {
        if (!wchar_is_white_space(*text)) return false;
    }
    return true;
}

bool wcs_equal(const wchar_t *first, const wchar_t *second)
{
    if (!first || !second) return first == second;
    return wcscmp(first, second) == 0;
}

#ifndef _WIN32
static int ordinal_compare_n(const wchar_t *first, size_t first_length,
    const wchar_t *second, size_t second_length, bool ignore_case)
{
    size_t length = first_length < second_length ? first_length : second_length;
    for (size_t index = 0; index < length; index++)
    {
        wchar_t a = ignore_case ? (wchar_t)towlower((wint_t)first[index]) : first[index];
        wchar_t b = ignore_case ? (wchar_t)towlower((wint_t)second[index]) : second[index];
        if (a != b) return a < b ? -1 : 1;
    }
    if (first_length == second_length) return 0;
    return first_length < second_length ? -1 : 1;
}
#endif

const wchar_t *wcs_find_ignore_case(const wchar_t *text, const wchar_t *part)
{
    size_t part_length = wcslen(part);
    if (part_length == 0) return text;
#ifdef _WIN32
    for (const wchar_t *cursor = text; *cursor; cursor++)
        if (CompareStringOrdinal(cursor, (int)wcsnlen(cursor, part_length), part, (int)part_length, TRUE) == CSTR_EQUAL)
            return cursor;
#else
    size_t text_length = wcslen(text);
    if (text_length < part_length) return NULL;
    const wchar_t *last = text + text_length - part_length;
    for (const wchar_t *cursor = text; cursor <= last; cursor++)
        if (ordinal_compare_n(cursor, part_length, part, part_length, true) == 0)
            return cursor;
#endif
    return NULL;
}

bool wcs_equal_ignore_case(const wchar_t *first, const wchar_t *second)
{
    if (!first || !second) return first == second;
#ifdef _WIN32
    return CompareStringOrdinal(first, -1, second, -1, TRUE) == CSTR_EQUAL;
#else
    return ordinal_compare_n(first, wcslen(first), second, wcslen(second), true) == 0;
#endif
}

/* 可增长宽字符串 */

void wstr_reserve(WStr *string, size_t extra)
{
    size_t needed = string->length + extra + 1;
    if (needed <= string->capacity) return;
    size_t capacity = string->capacity ? string->capacity : 64;
    while (capacity < needed) capacity *= 2;
    string->data = xrealloc(string->data, capacity * sizeof(wchar_t));
    string->capacity = capacity;
}

void wstr_append_n(WStr *string, const wchar_t *text, size_t length)
{
    wstr_reserve(string, length);
    if (length) memcpy(string->data + string->length, text, length * sizeof(wchar_t));
    string->length += length;
    string->data[string->length] = 0;
}

void wstr_append(WStr *string, const wchar_t *text)
{
    if (text) wstr_append_n(string, text, wcslen(text));
}

void wstr_append_char(WStr *string, wchar_t character)
{
    wstr_append_n(string, &character, 1);
}

void wstr_appendf(WStr *string, const wchar_t *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    wstr_appendv(string, format, arguments);
    va_end(arguments);
}

wchar_t *wstr_take(WStr *string)
{
    wchar_t *result = string->data ? string->data : wcs_dup(L"");
    string->data = NULL;
    string->length = 0;
    string->capacity = 0;
    return result;
}

void wstr_free(WStr *string)
{
    free(string->data);
    string->data = NULL;
    string->length = 0;
    string->capacity = 0;
}

/* 字符串列表 */

void strlist_add_owned(StrList *list, wchar_t *owned)
{
    if (list->count == list->capacity)
    {
        list->capacity = list->capacity ? list->capacity * 2 : 8;
        list->items = xrealloc(list->items, (size_t)list->capacity * sizeof(wchar_t *));
    }
    list->items[list->count++] = owned;
}

void strlist_add(StrList *list, const wchar_t *text)
{
    strlist_add_owned(list, wcs_dup(text ? text : L""));
}

void strlist_clear(StrList *list)
{
    for (int index = 0; index < list->count; index++) free(list->items[index]);
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->capacity = 0;
}

void strlist_clone(StrList *target, const StrList *source)
{
    *target = (StrList){0};
    for (int index = 0; index < source->count; index++) strlist_add(target, source->items[index]);
}

int strlist_index_of(const StrList *list, const wchar_t *text, bool ignore_case)
{
    for (int index = 0; index < list->count; index++)
    {
        bool match = ignore_case ? wcs_equal_ignore_case(list->items[index], text) : wcs_equal(list->items[index], text);
        if (match) return index;
    }
    return -1;
}

bool strlist_equal(const StrList *first, const StrList *second, bool ignore_case)
{
    if (first->count != second->count) return false;
    for (int index = 0; index < first->count; index++)
    {
        const wchar_t *a = first->items[index];
        const wchar_t *b = second->items[index];
        bool match = ignore_case ? wcs_equal_ignore_case(a, b) : wcs_equal(a, b);
        if (!match) return false;
    }
    return true;
}

/* 有序字符串集合 */

static int text_set_find(const TextSet *set, const wchar_t *text, bool *found)
{
    int low = 0;
    int high = set->count;
    *found = false;
    while (low < high)
    {
        int middle = low + (high - low) / 2;
#ifdef _WIN32
        int order = set->ignore_case
            ? CompareStringOrdinal(set->items[middle], -1, text, -1, TRUE) - CSTR_EQUAL
            : wcscmp(set->items[middle], text);
#else
        int order = ordinal_compare_n(set->items[middle], wcslen(set->items[middle]), text, wcslen(text), set->ignore_case);
#endif
        if (order == 0)
        {
            *found = true;
            return middle;
        }
        if (order < 0) low = middle + 1;
        else high = middle;
    }
    return low;
}

bool text_set_add(TextSet *set, const wchar_t *text)
{
    bool found;
    int at = text_set_find(set, text, &found);
    if (found) return false;
    if (set->count == set->capacity)
    {
        set->capacity = set->capacity ? set->capacity * 2 : 64;
        set->items = xrealloc((void *)set->items, (size_t)set->capacity * sizeof(const wchar_t *));
    }
    memmove(&set->items[at + 1], &set->items[at], (size_t)(set->count - at) * sizeof(const wchar_t *));
    set->items[at] = text;
    set->count++;
    return true;
}

bool text_set_contains(const TextSet *set, const wchar_t *text)
{
    bool found;
    text_set_find(set, text, &found);
    return found;
}

void text_set_clear(TextSet *set)
{
    free((void *)set->items);
    set->items = NULL;
    set->count = 0;
    set->capacity = 0;
}

/* 通用路径与文件辅助 */

wchar_t *path_file_stem(const wchar_t *path)
{
    const wchar_t *name = path_file_name(path);
    const wchar_t *dot = wcsrchr(name, L'.');
    return dot ? wcs_dup_n(name, (size_t)(dot - name)) : wcs_dup(name);
}

bool path_exists(const wchar_t *path)
{
    return io_get_attributes(path) != INVALID_FILE_ATTRIBUTES;
}

bool path_is_directory(const wchar_t *path)
{
    DWORD attributes = io_get_attributes(path);
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
}

void file_keep_unreadable(const wchar_t *path)
{
    WStr backup = {0};
    wstr_appendf(&backup, L"%ls.bad", path);
    if (io_copy_file(path, backup.data, FALSE)) log_error(L"原来的文件已另存为 %ls", backup.data);
    else log_win32_error(L"无法另存读不懂的文件", GetLastError());
    wstr_free(&backup);
}

wchar_t *executable_directory(void)
{
    wchar_t *path = executable_path();
    wchar_t *directory = path_directory(path);
    free(path);
    return directory ? directory : wcs_dup(L".");
}
