# Privacy in XRec

[简体中文](#隐私说明)

XRec processes captures on your PC. The desktop app has no built-in telemetry or upload service. A shared drive, a synced Pictures folder or a clipboard manager can still make your data available elsewhere. Check these settings before capturing sensitive material.

## What a capture can include

- **Screen.** GIF and MP4 recordings follow a fixed rectangle. If you move a window, whatever takes its place can appear in the recording. The cursor is included by default. Change this under **General**.
- **Screenshots and pins.** XRec freezes the desktop across all monitors in memory before you select a region. It can keep the last selection in memory for pinning even if you only copied it or canceled the save dialog. Whiteboard exports include the entire monitor containing the toolbar, including the desktop behind your annotations.
- **Audio.** Under **Video**, system audio and microphone capture are both off by default. System audio can include other apps playing through the selected output device. Enabling both sources mixes them into one MP4 track.
- **Keys.** XRec registers global shortcuts with Windows. The drawing and selection tools check modifier keys. **General → Show pressed keys** is off by default. When enabled, it polls key states during recording and draws shortcuts and special keys into the frames. It omits ordinary typed letters and digits from the overlay. Text visible on screen can still be recorded.
- **Clipboard.** Copying replaces the Windows clipboard with a file reference, image or color value. **General → Copy after saving** is off by default. Pinning a screenshot directly leaves the clipboard unchanged.

The command-line `--selftest` mode makes a real recording without opening the main window. It defaults to the primary monitor and can capture audio for MP4 with `--audio`.

## Files and cleanup

| Item | Location and retention |
| --- | --- |
| Saved captures | The default is `Pictures\XRec`, falling back to `%USERPROFILE%\XRec` if Pictures is unavailable. Change the folder or enable **Ask where to save** under **General**. Saved files remain until you delete them. |
| Preferences | `%LOCALAPPDATA%\XRec\settings.ini` stores preferences including the output folder, shortcuts and selected audio device IDs. Using `--settings` for another settings file leaves the log location unchanged. |
| Diagnostics | `%LOCALAPPDATA%\XRec\log.txt` can include full paths, capture coordinates, hotkeys, audio settings and errors. On startup XRec tries to delete the old log if it exceeds 1 MiB. Review it before sharing. |
| Temporary data | GIF frames and in-progress MP4 files use the Windows temporary folder, typically `%TEMP%\xre*.tmp`. XRec normally removes or moves them on save or discard. On startup it tries to delete matching files last modified more than 24 hours ago. Interrupted PNG and settings writes can leave a separate `.tmp` beside the destination. |

**Start with Windows** is off by default. Enabling it under **General** creates `XRec.lnk` in your Windows Startup folder and starts XRec in the tray at sign-in. Turning it off removes the shortcut.

Closing the main window normally leaves XRec running. Choose **Exit** from the tray menu before deleting unwanted captures, settings or logs. Clear clipboard history and synced copies separately if needed.

## 隐私说明

XRec 在你的电脑上处理录屏和截图。桌面程序没有内置遥测或上传服务。共享盘、开启同步的「图片」文件夹或剪贴板管理器仍可能将数据传到其他位置。采集敏感内容前，请先检查这些设置。

### 可能采集的内容

- **屏幕。** GIF 和 MP4 录制的是固定矩形区域。移走窗口后，原位置露出的内容也可能被录进去。默认录制鼠标指针，可在「通用」页关闭。
- **截图和贴图。** 选区前，XRec 会在内存中定格所有显示器的桌面。即使只复制或取消了另存为，也可能在内存中保留上一次选区，供再次贴图。白板导出会包含工具条所在显示器的整幅画面，包括标注下方的桌面。
- **声音。** 「视频」页的「系统声音」和「麦克风」默认都关闭。系统声音可能包含其他应用通过所选输出设备播放的声音。两项都开启时会混成一条 MP4 音轨。
- **按键。** XRec 向 Windows 注册全局热键。绘图和选区工具会检查修饰键状态。「通用」页的「显示按下的键」默认关闭。开启后，录制期间会轮询键态，将快捷键和功能键画进录制画面。普通打字输入的字母和数字不会出现在按键提示里，屏幕上可见的文字仍可能被录下。
- **剪贴板。** 复制会将 Windows 剪贴板内容替换为文件引用、图像或色值。「通用」页的「生成后复制到剪贴板」默认关闭。截图后直接贴图不会改动剪贴板。

命令行 `--selftest` 模式会在不打开主窗口的情况下实际录屏。默认录制主显示器，录制 MP4 时可以用 `--audio` 采集声音。

### 文件位置和清理

| 项目 | 位置和保留方式 |
| --- | --- |
| 保存的文件 | 默认目录为「图片」下的 `XRec`。若无法取得「图片」目录，改用 `%USERPROFILE%\XRec`。可在「通用」页更改目录或开启「每次询问保存位置」。已保存的文件需自行删除。 |
| 偏好设置 | `%LOCALAPPDATA%\XRec\settings.ini` 保存输出目录、热键、所选音频设备编号等设置。用 `--settings` 指定其他设置文件时，日志位置不变。 |
| 诊断日志 | `%LOCALAPPDATA%\XRec\log.txt` 可能包含完整路径、录制区域坐标、热键、声音设置和错误信息。启动时，若旧日志超过 1 MiB，XRec 会尝试删除它。分享前请检查内容。 |
| 临时数据 | GIF 帧缓存和录制中的 MP4 写入 Windows 临时目录，通常为 `%TEMP%\xre*.tmp`。保存或放弃时通常会移走或删除。启动时，XRec 会尝试删除符合该命名规则且超过 24 小时未修改的文件。写入 PNG 或设置文件时若中途退出，目标文件旁还可能留下单独的 `.tmp` 文件。 |

「开机自动启动」默认关闭。在「通用」页开启后，XRec 会在当前用户的「启动」文件夹中创建 `XRec.lnk`，登录时自动启动并留在托盘。关闭此项会删除快捷方式。

仅关闭主窗口通常会让 XRec 留在托盘。清理不需要的录制文件、截图、设置或日志前，请在托盘菜单中选择「退出」。如有需要，请另行清理剪贴板历史和同步副本。
