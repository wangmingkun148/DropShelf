# DropShelf on Linux (Wayland)

DropShelf 的原生 Wayland 实现，基于 C + GTK 4 + `gtk4-layer-shell`，不依赖 X11 兼容层。置物架、边缘探角和菜单运行在 layer-shell 的 overlay 层，天然置顶；主窗口、首次引导和“关于”为普通窗口。

## 依赖

- GTK 4（4.14 及以上）
- `gtk4-layer-shell`
- `gdk-pixbuf`（JPEG/PNG/WebP 通常随 `gdk-pixbuf2` 提供；HEIC/AVIF 需安装 `libheif`/`libavif` 对应加载器）
- `fontconfig`（运行时加载内置图标字体）
- `libcurl`（用于检查更新）
- `libxcb`（用于接管 XWayland 应用的拖放，如 WPS；无 X 服务器时自动跳过）
- `bsdtar`（仅用于解压 7z，ZIP 使用内置 `miniz`）：Arch 在 `libarchive` 中，Debian/Ubuntu 为 `libarchive-tools`，Fedora 为 `bsdtar`
- 支持 `wlr-layer-shell` 的 Wayland 合成器（Hyprland、Sway、KDE 等）

Arch Linux 安装依赖：

```bash
sudo pacman -S --needed gtk4 gtk4-layer-shell gdk-pixbuf2 curl libarchive fontconfig libxcb
```

## 构建与运行

```bash
cmake -S linux -B linux/build -G Ninja
cmake --build linux/build
./linux/build/dropshelf --shelf        # 打开一个置物架
./linux/build/dropshelf                # 后台常驻（托盘、手势、观察文件夹）
ctest --test-dir linux/build --output-on-failure
```

安装到 `/usr/local`：

```bash
sudo cmake --install linux/build
```

打包便携版：

```bash
linux/package.sh        # 输出到 dist/DropShelf-<版本>-linux-<架构>.tar.gz
```

打包发行版格式（AppImage、deb、rpm、pacman）：

```bash
linux/package-formats.sh   # 输出到 dist/，所需打包工具自动下载到 linux/build/packaging-tools
```

Release 默认附带 AppImage 和 pacman 包，deb、rpm 及便携版可用上述脚本自行构建。AppImage 内置 GTK 等运行时依赖，开箱即用；deb/rpm/pacman 包依赖系统库（GTK 4、gtk4-layer-shell、gdk-pixbuf、libarchive、curl、fontconfig、libxcb）。

Arch 本地打 `makepkg` 包：

```bash
cd linux && makepkg -si
```

## 使用说明

- **后台与托盘**：启动后常驻后台，通过托盘图标（StatusNotifierItem）新建置物架、打开主窗口或退出。
- **全局快捷键**：优先使用 `xdg-desktop-portal` 的 GlobalShortcuts；在 Hyprland 下若 portal 仅注册而未实际绑定，会在运行时通过 `hyprctl` 绑定组合键（描述为 `DropShelf`），重新启动时会自动清理旧绑定。
- **鼠标手势**：通过 `/dev/input/event*` 监听鼠标输入（用户需在 `input` 组内），并经由 Hyprland IPC 获取光标位置；无权限时自动回退为快捷键呼出。
- **观察文件夹**：在“设置 → 手势与置物架 → 观察文件夹”中添加目录。出现新文件时，光标所在一侧的屏幕边缘会探出置物架的一角，左键展开、右键收起。
- **拖放与 XWayland**：Wayland 应用直接走 GTK 拖放协议；由于 Hyprland 不会把 XWayland 应用（如 WPS）的拖动转发给 Wayland 窗口，程序会用透明 X11 接收窗口和自带 Xdnd 拖动源桥接双向拖放。拖入置物架一律按复制处理，拖出按协商动作决定移动或复制。
- **窗口与平铺合成器**：主窗口、引导页和“关于”为自绘标题栏的普通窗口（拖动标题栏空白处移动，双击最大化）。Hyprland 下启动时会自动通过 `hyprctl` 添加运行时 `float` 规则（不改动配置文件）；其他平铺合成器需手动配置浮动规则，例如 Sway：
  ```
  for_window [app_id="io.github.wangmingkun148.DropShelf"] floating enable
  ```

## 与 Windows 版的差异

- **背景材质**：Wayland 没有 Mica/Acrylic 系统材质，主窗口使用半透明纯色背景。Hyprland 下可按需添加 `layerrule = blur, dropshelf` 给 layer 层开启模糊。
- **窗口定位**：Wayland 协议不允许普通客户端指定自身坐标，主窗口位置由合成器决定；位置记忆仅作用于 layer-shell 窗口（置物架、探角）。
- **拖到桌面**：纯 Wayland 环境通常没有接收拖放的桌面表面，请拖入文件管理器窗口。
- **拖出缩略图**：Wayland 暂无系统级跟手 drag-icon 支持。
- **前台屏蔽应用**：按 `app_id` / `class` 匹配，而非 Windows 的进程名。
- **文件属性窗口**：Linux 无统一的系统文件属性弹窗，由程序自绘窗口展示名称、类型、位置、大小和修改时间（文件夹大小后台统计）。
- **输入法**：自绘输入框获得焦点时会在原位置叠加一个 `GtkEntry` 承接输入法，中文输入正常可用。
- **快速操作**：内置的压缩/解压、复制路径、移动到、在文件管理器中显示、属性，以及四类自定义操作均可用。
- **卸载**：通过发行版包管理器卸载。

## 图标字体

界面图标随包附带 `DropShelfIcons.ttf`（WinSymbols3 的 53 字形子集，字体族名 `DropShelf Icons`，MIT 许可），启动时通过 `fontconfig` 注册，无需手动安装。若缺少该字体文件，图标会显示为占位方块，文字不受影响。

## 配置与数据路径

- 设置：`$XDG_CONFIG_HOME/dropshelf/settings.json`
- 历史记录：`$XDG_DATA_HOME/dropshelf/history.json`
- 日志：`$XDG_STATE_HOME/dropshelf/logs/`
- 开机自启：`$XDG_CONFIG_HOME/autostart/io.github.wangmingkun148.DropShelf.desktop`

常用调试环境变量：

- `DROPSHELF_LOG_DIRECTORY`：指定日志目录
- `DROPSHELF_TRACE=1`：输出详细跟踪日志
- `DROPSHELF_POINTER=x,y`：覆盖光标坐标，方便测试多显示器定位
- `DROPSHELF_DEBUG_SIZE=1`：每帧打印窗口与布局尺寸