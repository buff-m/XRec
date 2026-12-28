<p align="center"><img src="docs/images/logo.png" width="76" height="76" alt=""></p>

<h1 align="center">XRec</h1>

<p align="center"><strong>Draw on your screen while recording, then paste the GIF straight into chat.</strong><br>
Record an MP4 with system audio and your microphone, or capture, annotate and pin screenshots.<br>
Windows 10+ · x64 · Free · Single 2.43 MiB executable · No installation required · Nine languages</p>

<p align="center">
  <strong><a href="https://github.com/buff-m/XRec/releases/latest/download/XRec.exe">Download XRec.exe</a></strong> ·
  <a href="https://github.com/buff-m/XRec/releases/latest">Latest release</a> ·
  <a href="https://github.com/buff-m/XRec/releases/latest/download/SHA256SUMS.txt">SHA-256 checksums</a> ·
  <a href="README.zh-CN.md">简体中文</a>
</p>

<p align="center">
  <a href="#record-a-gif">Record a GIF</a> ·
  <a href="#gif-output">GIF output</a> ·
  <a href="#annotate-a-screenshot">Annotate a screenshot</a> ·
  <a href="#pin-a-screenshot">Pin a screenshot</a> ·
  <a href="#record-your-screen">Record an MP4</a>
</p>

## Record a GIF

![Select a recording area in XRec, circle the moon button with the whiteboard, release Ctrl and click to switch to night mode, then copy the GIF and paste it into chat.](docs/images/demo.gif)

1. Press `Ctrl+Alt+B` to open the transparent whiteboard and select the pen. Press `Ctrl+Alt+G`, drag to select an area and click **▶**.
2. Hold `Ctrl` and drag to circle a control. Release `Ctrl` to click it. In the demo, clicking the moon turns on night mode.
3. Click **Stop** and press `Ctrl+Alt+B` to close the whiteboard. Choose **Copy** in the preview, then press `Ctrl+V` in a chat that accepts pasted files.

*The demos on this page simulate the steps and speed up the three-second recording countdown.*

### GIF output

The red circle and the click appear in the GIF. The recording controls and whiteboard toolbar stay out of the frame. XRec’s GIF encoder produced this 5.25-second silent loop (736 × 300 pixels, 119.5 KiB).

<p align="center"><img src="docs/images/gif-result.gif" width="736" alt="The lighthouse switches from day to night when the pointer clicks the moon button circled in red. Only the selected region appears."></p>

## Annotate a screenshot

Press `Alt+F1` to freeze the screen and drag to select the chart. Circle the growth rate and draw an arrow to Friday’s peak. Press `Enter` to copy the screenshot or `Ctrl+S` to save a PNG.

![Select a chart of site visits, circle the 24.8% increase, point to Friday’s peak and save the annotated screenshot as a PNG.](docs/images/shot.gif)

## Pin a screenshot

Press `Alt+F1` to select the palette, then `Ctrl+T` to pin it in place. It stays on top when you switch to the editor. Drag it away from the input field and scroll to zoom in. When you’re done, click the pinned image and press `Esc` to close it.

![Pin a palette over an illustration editor, move it, zoom in and type #E55440 to turn the lighthouse red.](docs/images/pin.gif)

[Download details](#download) · [Keyboard shortcuts](#keyboard-shortcuts) · [Build from source](#build-from-source) · [Feedback](#feedback) · [License](#license)

## Download

[Download the latest XRec.exe](https://github.com/buff-m/XRec/releases/latest/download/XRec.exe) and double-click it to use all features. The codecs are bundled.

**Version 1.0.0 is unsigned.** To check your download before running XRec, open PowerShell in the download folder and run `Get-FileHash .\XRec.exe -Algorithm SHA256`. Compare the result with the `XRec.exe` entry in [SHA256SUMS.txt](https://github.com/buff-m/XRec/releases/latest/download/SHA256SUMS.txt). For older builds, use the checksum file from the [matching release](https://github.com/buff-m/XRec/releases).

- **Windows 10 or later, x64.** Windows 10 version 2004 or later can keep the recording controls out of the capture. Windows N editions need the Media Feature Pack to record MP4.
- **Local files.** XRec saves recordings to `Pictures\XRec` by default. Change the folder under **General**. See [Privacy](PRIVACY.md) for details about recordings, temporary files and logs.
- **Language.** XRec follows your Windows display language on first launch. Switch instantly under **General → Language**. Available languages include English, 简体中文, 繁體中文, 日本語, Deutsch, Español, Français, Português (Brasil) and Русский.

## Record your screen

1. Choose **Record GIF** for a silent loop or **Record Video** for an MP4. For sound, enable **System audio**, **Microphone** or both on the **Video** tab before you start. Both are off by default.
2. Click a window or drag a rectangle. Adjust the edges and click **▶**. Recording begins after a three-second countdown. The area stays fixed even if the window moves.
3. Press the same recording shortcut again or click **Stop**. The file is saved and opens in the preview or player. **Copy** puts the file on your clipboard so you can paste it into a chat that accepts files.

<p align="center"><img src="docs/images/xrec.png" width="560" alt="XRec Video settings with frame rate, scale, quality, audio sources and the recording shortcut"></p>

## Keyboard shortcuts

| Default shortcut | Action |
| --- | --- |
| `Ctrl+Alt+G` | Start or stop a GIF |
| `Ctrl+Alt+V` | Start or stop an MP4 |
| `Ctrl+Alt+S` | Pause or resume either recording |
| `Alt+F1` | Take and annotate a screenshot |
| `Alt+F3` | Pin the last screenshot or reopen the last recording |
| `Ctrl+Alt+B` | Toggle the transparent whiteboard |

Upgrading keeps your saved shortcuts. To switch to the new defaults for screenshots, pinning or pausing, open **General**, click **Change…** next to each action, press the combination above and click **Save**. If a shortcut is taken, check the active combination in XRec.

**Record a tutorial**  The recording includes your drawings and hides the whiteboard toolbar. Under **General**, you can also highlight clicks, enlarge the pointer and show keyboard shortcuts in the recording.

Closing the main window keeps XRec in the system tray. Right-click the tray icon and choose **About XRec** to check your version or **Exit** to quit. To capture **About XRec** or **Licenses**, press the screenshot shortcut and click the open dialog or drag a box.

## Build from source

Use Windows x64 with Visual Studio 2022 (Community, Professional, Enterprise or Build Tools), the C++ x64 tools, Windows SDK, CMake 3.24+, Git for Windows and a native Windows build of GNU Make. The Make bundled with the Android NDK also works.

Run `.\tools\build_ffmpeg.bat --check` to see which tools XRec found. To override a path in the current PowerShell session, set `$env:XREC_VCVARS`, `$env:XREC_BASH` or `$env:XREC_MAKE` to the full path of `vcvars64.bat`, Git Bash or GNU Make respectively. Keep the checkout path short and free of spaces.

From the repository root in PowerShell, run each step after the previous one succeeds.

```powershell
.\tools\build_ffmpeg.bat --fetch
.\tools\build_ffmpeg.bat
.\build.bat
```

The [fetch script](tools/fetch_ffmpeg.sh) tries GitHub first, then Gitee if cloning fails. Set `$env:XREC_FFMPEG_MIRROR` to `'github'` or `'gitee'` to use only that mirror. It checks the pinned tag and checkout before accepting the source. If you have both source archives from a release, [skip the fetch step](docs/RELEASE.md#relink-with-a-modified-ffmpeg).

The last step opens test windows, captures the screen and plays test sounds. Save any ongoing recording, exit XRec from the tray and keep the desktop unlocked. A successful run writes `dist\XRec.exe`. If the FFmpeg libraries are already built and unchanged, only the last step is needed.

[Changelog](CHANGELOG.md#v100) · [Technical reference in Chinese](docs/development/reference.zh-CN.md)

## Feedback

XRec is developed and maintained by its author. Use [GitHub Issues](https://github.com/buff-m/XRec/issues/new/choose) to report bugs, suggest features or share your experience. The [feedback guide](CONTRIBUTING.md) explains which form to use and what to include. For security vulnerabilities, follow the [private reporting instructions](SECURITY.md).

All features are free on GitHub. We plan to offer the same features on the Microsoft Store for people who want to support development. A one-time purchase will include automatic updates with no subscription or extra fees.

The project does not currently accept external code contributions or pull requests. You can download, study and modify the source under the [project license](LICENSE). If you clone the repository, you can use `git pull` to get updates.

## License

XRec is **source available** under the [Apache License 2.0 with Commons Clause 1.0](LICENSE). You can use it at work and sell videos or courses you record with it. The license prohibits selling XRec itself or offering a paid product or service whose value comes entirely or substantially from XRec’s functionality. This includes reselling a renamed copy.

XRec uses **FFmpeg**. The FFmpeg libraries in this build, their patches and the two FFmpeg build scripts are covered by [LGPL 2.1 or later](LICENSES/LGPL-2.1.txt) and are outside the Commons Clause. For the matching sources, get both source archives from the same release as the executable. See [third-party notices](THIRD_PARTY_NOTICES.md) and [how to relink](docs/RELEASE.md#relink-with-a-modified-ffmpeg). To read the licenses offline, right-click the tray icon and select **Licenses**.
