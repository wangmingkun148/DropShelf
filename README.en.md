# DropShelf

[简体中文](README.md) | English

I only recently realised that there are a few other projects with the same name. I apologise for my almost non-existent naming skills (lol). That said, I haven't referenced the UI or logic of any other projects. My only source of inspiration was Dropover, which I mentioned below. I also hope to keep animations as one of the project's defining features and continue improving them.

DropShelf is a temporary holding shelf for files. Shake your mouse while dragging files (or pause at a screen edge) to pop up a shelf. Drop your items there, switch to another window, and drag them all into File Explorer, a chat app, or a browser in one move.

Both Windows and native Wayland Linux builds (C + GTK 4 + gtk4-layer-shell) are actively maintained. See [linux/README-linux.md](linux/README-linux.md) for Linux dependencies, build steps, and platform differences.

**Key points**

- Only activates while you are dragging, without adding mouse lag or popping up accidentally.
- Handles files, folders, images, text, links, and attachments dragged from browsers, mail clients, and chat apps.
- Includes quick actions (compress/extract, copy path, move to, and more) plus custom actions.
- Reopen shelves closed by mistake from recent history.
- Responsive, fluid animations across card flips, stack landings, and page transitions.
- No admin rights required, never reads file contents, and stays offline except for update checks and web image downloads.

There are already plenty of apps like this, and DropShelf may look like reinventing the wheel, but it tries to improve on some of their shortcomings. Inspired by [Dropover](https://dropoverapp.com) on macOS. DropShelf is an independent project and is not affiliated with Dropover.

**Notes**

- The code in this project was written by generative AI.
- The Simplified Chinese UI was proofread by hand; the English UI was translated by AI.
- The Windows build targets Windows 11 and has not been tested on Windows 10 or earlier.

## Download

Grab the latest release from [Releases](https://github.com/wangmingkun148/dropshelf/releases/latest):

- `DropShelf-Setup-<version>.exe`: Windows installer (Simplified Chinese UI).
- `DropShelf-<version>-portable.zip`: Windows portable build. Extract and run `DropShelf.exe`.
- `DropShelf-<version>-x86_64.AppImage` and `dropshelf-<version>-1-x86_64.pkg.tar.zst`: Linux (Wayland) builds. See [linux/README-linux.md](linux/README-linux.md).

DropShelf is not code-signed, so Windows SmartScreen may show "Windows protected your PC" on first launch. Click **More info → Run anyway** to proceed (and choose **Keep** if your browser flags an uncommon download).

## Getting started

1. Install and launch DropShelf. Closing the main window leaves it running in the system tray.
2. While dragging files, quickly shake the mouse back and forth to open a shelf at the cursor, or drag to the left, right, or top edge of the screen and pause.
3. Drop your files onto the shelf. Drag the thumbnail stack to take everything at once, or click the view toggle at the top to expand it and drag out specific items.
4. Press `Ctrl+Shift+Space` anytime to open an empty shelf, then press `Ctrl+V` to paste files, images, or text.

## Features

### Opening a shelf

- **Triggers**: Open shelves with a mouse shake, a screen-edge pause, or both.
- **Shake sensitivity**: Works horizontally, vertically, or diagonally. A continuous slider tunes it from Steady to Responsive and shows the required travel distance and direction changes (at Steady: roughly 100 px back and forth with 6 reversals).
- **Shake calibration**: Click **Calibrate** below the slider to record three natural shakes in a practice area and apply the measured sensitivity directly.
- **Screen edges**: Supports the left, right, and top edges with a 0.3 s, 0.6 s, or 1 s delay. Edges occupied by the taskbar or shared between displays are ignored automatically.
- **Fullscreen pause & excluded apps**: Automatically pauses while a fullscreen app (games, videos, presentations) is in front; this can be toggled off in Settings. You can also add specific apps to an exclusion list so shelves never trigger over them and the global shortcut passes through.
- **Watch folders**: Pick folders to monitor (such as Downloads). Using OS file-change notifications on the top level of each folder, DropShelf peeks a shelf corner from the screen edge on the cursor's side whenever a new file lands. Click the corner to pull out a shelf with the new files, hover to pause the timer, or right-click to dismiss; otherwise it hides after 1–99 seconds (10 s by default). In-progress downloads, renames, save-in-place replacements, and files created by DropShelf itself are ignored, and notifications wait until fullscreen apps close.

### The shelf

- **Stack and expanded views**: Collapsed shelves display a thumbnail stack, item count, and total size (folder counts and sizes are calculated in the background; very large folders show item count only). Toggle between stack and expanded view via the header button or the `⋯` menu to multi-select, drag out subsets, double-click to open, or use the context menu.
- **Drop and transition animations**: Dropped items fly from the release point into the stack or their row (up to 3 staggered items on batch drops), and switching views smoothly resizes the window.
- **Text and links**: Dragged out alone, text and links stay plain text; dragged out alongside files, they are bundled as `.txt` and `.url` files. Right-click any text or link to convert it into a file in place. The shelf also offers to convert it if you drop text somewhere that only accepts files. Quick actions that need files handle text and links automatically.
- **Move vs. copy**: Dragging out moves files by default. Toggle Move/Copy in Settings or on the shelf header, or hold `Ctrl` / `Shift` while dragging to override; dropping into chat apps or browsers automatically uses copy.
- **Auto-close and always-on-top**: **Close empty shelves** is on by default so a shelf closes once its items leave; turn it off to keep copied items on the shelf for repeated drops. Use the pin button in the top-left corner to toggle always-on-top.
- **Chat app compatibility**: Supports PNG, JPG, GIF, DIB image payloads and legacy QQ formats. Temporary files or images that source apps delete right after a drop are cached locally, and temporary attachments dragged or copied to chat apps are kept for an extra 10 minutes.
- **Rename and move tracking**: On NTFS drives, if a held file is renamed or moved to another folder on the same volume, the shelf updates its path automatically (files sent to the Recycle Bin or moved across volumes/network shares are not tracked).
- **Multiple shelves, merging, and splitting**: Keep several shelves open at once in Small, Medium, or Large sizes.
  - **Merge**: Drag a shelf by its title bar onto another shelf and hold for ~0.3 s until it shows **Release to merge**, then let go to combine them. Dragging items directly from one shelf to another moves them across, preserving text, links, and temporary attachments.
  - **Split**: Dragging a partial selection out of an expanded shelf slides out a **New shelf** drop bar underneath; drop there (or use **Move to a new shelf** in the context menu) to split those items off.
- **Undo and recent history**: After removing items or clearing a shelf, a 5-second toast lets you click **Undo** or press `Ctrl+Z` to restore them to their original spots (emptied shelves wait for the toast to clear before closing). Shelves closed while non-empty are kept in **Recently closed shelves** (up to 10) and can be reopened from Overview, the tray menu, or the `⋯` menu. You can also drag a history card out of the Overview fan to open it where you drop it.
- **Shortcuts**: `Esc` collapse/close, `Delete` remove selected, `Ctrl+Z` undo removal, `Ctrl+A` select all, `Ctrl+C` copy, `Ctrl+V` paste, `Enter` open.

### Quick actions

- **Bottom bar**: Show 0, 2, or 4 quick actions at the bottom of each shelf. Hovering over the bottom bar while dragging files expands it into drop targets for one-step processing. Drag cards in Settings to rearrange or swap slots, or drag a custom action to the red zone at the bottom to delete it.
- **Built-in actions**: Compress/Extract (extracts when holding a single ZIP or 7z), Copy path, Move to, Properties, and Show in File Explorer. Created ZIPs and extracted folders open in a new shelf without overwriting existing files.
- **Custom actions**:
  - **Send to folder**: Move or copy to a preset folder in one click.
  - **Compress images**: Create JPG copies under a target size (e.g., 200 KB) and replace the items on the shelf without modifying the originals.
  - **Convert images**: Convert HEIC, WebP, AVIF, BMP, and other formats to JPG or PNG (PNG preserves transparency), replacing the items on the shelf while leaving originals untouched.
  - **Open with app**: Launch a chosen program with the files; use `{files}` to place them inside custom arguments.
- Clicking a button runs on all items in stack view, or only the selected items when expanded.

### Settings and appearance

- **Two styles**: Switch anytime under **Appearance** between **Simple** (clean Mica/Acrylic cards styled like Windows 11 Settings, with a list when expanded) and **Cards** (playing-card faces, backs, and a table surface, with a grid layout and flip-open/fling-away animations). Switching flips the main window and open shelves sequentially and updates the window, tray, and shortcut icons together. New installs default to Simple and let you choose during onboarding.
- **Theme and accent**: Light (ivory tint), Dark, or System theme, plus either the system accent color or 8 presets (Cards defaults to Cobalt).
- **Languages**: Built-in Simplified Chinese and English (follows system language by default). Add other languages via JSON language packs without rebuilding; see [docs/translating.md](docs/translating.md).
- **Card-flip navigation**: Settings take effect immediately and save automatically. Drag a settings card horizontally on the Overview page to flip it open, or drag the blank area of a settings page to flip back; the other cards tuck beneath with peekable edges on hover. `Esc`, `Alt+←`, and the mouse Back button also return to Overview.
- **Tutorial**: Shown on first run and replayable anytime from **General**.
- **Low-performance mode**: Defaults to **Auto** under **General**, turning on automatically on battery or when system power saver is active (can also be forced On or Off). Reduces rendering precision during animations, halves animation frame updates on >100 Hz displays (e.g., ~82 fps on 165 Hz), animates shelf pop-in/out in place instead of moving the OS window, and swaps translucent Mica/Acrylic for opaque surfaces.

### System integration

- **System tray**: Left-click opens Settings; right-click opens a new shelf, reopens recently closed shelves, or quits.
- **Startup**: Optional launch at login.
- **External entry points**: The installer can register DropShelf in the Windows **Send to** menu. Dropping files onto the executable or running `DropShelf.exe --shelf <files...>` also opens a shelf directly.

## Privacy and data safety

- Held files are stored by path and disk file ID only; DropShelf never reads file contents. Folders only have their item count and total size tallied, and removing items from a shelf never touches files on disk.
- Temporary attachments and dropped images live in the system temp folder and are cleaned up after the shelf closes.
- **Recently closed shelves** stores only names and paths and can be cleared anytime in Settings.
- Mouse coordinates are used in memory for gesture detection and are never saved.
- DropShelf goes online in only two cases:
  - When you click **Check for updates** in the About window, it queries this repository's GitHub Releases list with just the app name and version. Nothing is downloaded or installed automatically.
  - When you drag in or paste an image from a web page on Linux, it downloads the original image from its address. It only downloads and never uploads anything; if the download fails, it saves the image as shown instead.

## Install and uninstall

The Windows installer installs to `%LOCALAPPDATA%\Programs\DropShelf` without admin privileges; run a newer installer over an existing copy to upgrade. Uninstall via **Settings → Apps → Installed apps** or the Start menu (settings and logs are kept by default). For the portable build, quit the app and delete its folder.

## Data locations

Windows (see [linux/README-linux.md](linux/README-linux.md) for Linux XDG paths):

- Settings: `%LOCALAPPDATA%\DropShelf\settings.json`
- Recently closed shelves: `%LOCALAPPDATA%\DropShelf\history.json`
- Logs: `%LOCALAPPDATA%\DropShelf\Logs` (kept for 14 days)
- Language packs: `%LOCALAPPDATA%\DropShelf\Languages`, or a `Languages` folder next to `DropShelf.exe`

## System requirements

**Windows**

- Windows 11 (64-bit)
- No separate .NET runtime required

**Linux**

- A Wayland compositor supporting `wlr-layer-shell` (e.g., Hyprland, Sway); Wayland sessions only
- GTK 4, gtk4-layer-shell, gdk-pixbuf, libcurl
- Mouse gestures require your user to be in the `input` group; otherwise use the global shortcut

## Building from source

Since 3.0.0, the active codebase is the C implementation under `native/` (the legacy 2.x C# version remains in [`legacy/csharp`](legacy/csharp) for reference only).

On Windows, install Visual Studio 2022 or Build Tools with **Desktop development with C++** (MSVC, CMake, and Ninja). Run the script below to build and run tests, producing `native\build\Release\DropShelf.exe` (pass `-NoTests` to skip tests or `-Debug` for a debug build):

```powershell
.\native\build.ps1
```

To build both the portable package and installer (requires Inno Setup 6 or 7) into `artifacts/`:

```powershell
.\installer\Build-Installer.ps1
```

For debugging, use `DROPSHELF_INSTANCE` to run an isolated instance, and `DROPSHELF_SETTINGS_PATH` / `DROPSHELF_LOG_DIRECTORY` to override config and log locations.

## Project structure

- `native/`: Core C codebase. `native/src/` contains shared code and Windows platform code, `native/platform/linux/` is the Linux backend, `native/tests/` has Windows tests, and `native/res/` holds icons, manifest, and version resources.
- `linux/`: Linux CMake entry point, packaging scripts, desktop metadata, and tests.
- `installer/`: Inno Setup installer and uninstaller scripts.
- `legacy/csharp/`: Archived 2.x C# version (unmaintained).

## Releasing a new version

1. Bump the version in `native/CMakeLists.txt`, `native/res/app.manifest`, both `.iss` files under `installer/`, `linux/PKGBUILD`, and `linux/io.github.wangmingkun148.DropShelf.metainfo.xml`, then merge into `main`.
2. Draft a release on GitHub with tag `v<version>` (e.g., `v3.2.7`), or add release notes to `docs/releases/v<version>.md` and push the tag directly so Actions creates the release automatically.
3. GitHub Actions builds and attaches the Windows installer, portable ZIP, Linux AppImage, and pacman package.

Code signing and winget publishing are optional and configured via repository variables and secrets; see [docs/publishing.md](docs/publishing.md) (in Chinese).

## Acknowledgements

- The native Wayland Linux port was contributed by [@pingod](https://github.com/pingod) in [#4](https://github.com/wangmingkun148/DropShelf/pull/4), with XWayland drag-and-drop support in [#5](https://github.com/wangmingkun148/DropShelf/pull/5).

## License

[MIT](LICENSE)
