#pragma once

#include "base.h"
#include <gio/gio.h>

bool drop_image_has_extension(const char *name);
// 后台保存原图。stream 非空时 source 是文件名，否则是下载网址。成功返回归调用方所有的路径。
wchar_t *drop_image_save(const wchar_t *directory, const char *source, GInputStream *stream, GCancellable *cancel);
