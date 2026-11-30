// 缩略图：向 Windows 外壳要文件的缩略图（和资源管理器里看到的一样），在图片处理线程上取。
// 保留最近 32 张缩略图缓存，避免重复生成。
#pragma once

#include "gfx.h"

// 取到后在界面线程调用 ready；image 可能是 NULL（没有缩略图），不是 NULL 时由 ready 收下这个引用。
typedef void (*ThumbnailReady)(GfxImage *image, void *context);

// size 是需要的像素大小（正方形，按比例缩进去）。
void thumbnail_load(const wchar_t *path, int size, ThumbnailReady ready, void *context);
