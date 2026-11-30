// “关于”窗口：程序和数据路径、语言包、检查更新、退出与卸载。
#pragma once

#include "base.h"

// 在 owner 窗口中央打开（模态：关掉之前 owner 不能操作）。
void about_window_show(HWND owner);
void about_window_close(void);
bool about_window_is_open(void);

// 换风格后换上那种风格的系统材质和图标（内容按新颜色重画）。
void about_window_apply_look(void);
