# XRec changelog

[简体中文](#v100-简体中文)

## v1.0.0

XRec runs as a single portable executable on Windows 10 and later (x64). Download **XRec.exe** from the release assets and run it directly. See [Getting started](README.md#record-your-screen) for your first recording.

### Recording and screenshots

- Record a window or a selected region as GIF or MP4. MP4 can include system audio, microphone input or both.
- Pause and resume a recording. Highlight clicks, enlarge the pointer or show keyboard shortcuts in the recording.
- Capture a region, annotate it and copy it, save it as PNG or pin it above other windows. Multiple screenshots can stay pinned at once.
- Draw on a transparent whiteboard while presenting or recording.

### Shortcuts and tools

- Press `Alt+F1` to take a screenshot, `Alt+F3` to pin the last screenshot and `Ctrl+Alt+S` to pause or resume a recording. Existing settings take precedence. Change these shortcuts under **General**.
- Use the screenshot shortcut while **About XRec** or **Licenses** is open. Click the dialog to select it or drag to capture part of it.
- With the matching tool selected, you can move or recolor the last mark on a screenshot. Mosaic strokes stay fixed. Drag either endpoint to adjust a line or an arrow.
- Adjust stroke width from the toolbar or with the mouse wheel. The mosaic cursor shows the size of the brush.
- Switch between nine interface languages without restarting XRec.
- Check the version in **About XRec** in the tray menu or in the executable’s Windows file properties.
- Read the software and third-party licenses offline from **Licenses** in the tray menu.

### Fixes

- The **Licenses** window now preserves line breaks between headings and paragraphs, making the text easier to read.
- The main window and settings dialogs now redraw fully when moved between monitors with different scale factors.
- The language selector displays its dropdown arrow again.

### Building and verifying XRec

- The build scripts detect Visual Studio, Git Bash and GNU Make and verify the FFmpeg checkout.
- Use `SHA256SUMS.txt` to [verify your download](README.md#download). The two source archives let you [rebuild XRec with a modified FFmpeg](docs/RELEASE.md#relink-with-a-modified-ffmpeg).

## v1.0.0 简体中文

XRec 支持 Windows 10 及以上的 x64 系统。从发布页下载 **XRec.exe**，双击即可运行，无需安装。第一次使用可参阅[录制入门](README.zh-CN.md#录第一段视频或-gif)。

### 录制与截图

- 选择窗口或框选区域，录成 GIF 或 MP4。录制 MP4 时可选系统声音、麦克风或两者同时录制。
- 录制中可以暂停、继续，还可高亮点击、放大指针或显示按下的快捷键。
- 框选截图并标注后，可复制、保存为 PNG 或贴在其他窗口上方。支持同时保留多张贴图。
- 演示或录制时，可在透明白板上绘图。

### 快捷键与工具

- 默认按 `Alt+F1` 截图、`Alt+F3` 贴出上一次截图、`Ctrl+Alt+S` 暂停或继续录制。已有设置会保留，可在「通用」页逐项修改。
- 打开「关于 XRec」或「软件许可」时也能按截图热键，单击选中当前对话框，或拖框截取局部。
- 选中对应的标注工具，就能移动截图上的最后一笔或为它改色，马赛克除外。拖动直线或箭头的任一端即可调整。
- 可在工具条上选择粗细，也可滚动鼠标滚轮调节。马赛克光标会显示笔刷大小。
- 界面支持九种语言，切换后无需重启。
- 从托盘菜单的「关于 XRec」或 EXE 的文件属性查看版本号。
- 通过托盘菜单的「软件许可」可离线查看软件许可和第三方声明。

### 问题修复

- 「软件许可」窗口恢复了标题与段落之间的换行，方便阅读。
- 主窗口和设置小窗移到缩放比例不同的显示器后会完整重绘，修复了窗口内文字和控件残留的问题。
- 语言选择框恢复下拉框外观，修复了它显示成复选框的问题。

### 构建与校验

- 构建脚本自动查找 Visual Studio、Git Bash 和 GNU Make，并核对 FFmpeg 源码版本。
- 按照[下载说明](README.zh-CN.md#下载)，用 `SHA256SUMS.txt` 核对文件。使用配套的两份源码包可以[替换 FFmpeg 并重新链接 XRec](docs/RELEASE.md#使用发布包替换-ffmpeg)。
