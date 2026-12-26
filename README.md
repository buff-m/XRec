<p align="center"><img src="docs/images/logo.png" width="76" height="76" alt=""></p>

<h1 align="center">XRec</h1>

<p align="center"><strong>Record a GIF or MP4, mark up a screenshot, or draw over your desktop.</strong><br>
Windows 10+ · x64 · One 2.43 MiB executable · Nine languages</p>

<p align="center">
  <a href="README.zh-CN.md">简体中文</a> ·
  <a href="#download">Download</a> ·
  <a href="#record-your-screen">Quick start</a> ·
  <a href="#build-from-source">Build</a> ·
  <a href="#feedback">Feedback</a> ·
  <a href="#license">License</a>
</p>

![XRec screenshot demo with a sample chart. The growth rate is circled and an arrow points to the peak on Friday.](docs/images/demo.gif)

Press `Alt+F1` to freeze the screen. Drag a box, draw on it, then press `Enter` to copy, `Ctrl+S` to save a PNG or `Ctrl+T` to pin it above other windows.

## Download

You can download XRec for free from **GitHub** and use every feature. We also plan to offer XRec on the **Microsoft Store** with the same features. A one-time purchase there will support ongoing development and include automatic updates at no extra cost. No subscription is required.

Open **Releases** in this repository. For a published build, download **XRec.exe** under **Assets** and run it directly. The codecs are bundled. To check the download, compare the output of `Get-FileHash .\XRec.exe -Algorithm SHA256` in PowerShell with the entry in `SHA256SUMS.txt`. If no build is listed yet, [build from source](#build-from-source).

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

Hold `Ctrl` and drag to draw on the whiteboard. Release it to interact with the windows underneath. For tutorials, **General** also lets you highlight clicks, enlarge the pointer and show keyboard shortcuts in a recording.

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

XRec is developed and maintained by its author. Use **GitHub Issues** to report bugs, suggest features or share your experience. The [feedback guide](CONTRIBUTING.md) explains which form to use and what to include. For security vulnerabilities, follow the [private reporting instructions](SECURITY.md).

The project does not currently accept external code contributions or pull requests. You can download, study and modify the source under the [project license](LICENSE). If you clone the repository, you can use `git pull` to get updates.

## License

XRec is **source available** under the [Apache License 2.0 with Commons Clause 1.0](LICENSE). You can use it at work and sell videos or courses you record with it. The license prohibits selling XRec itself or offering a paid product or service whose value comes entirely or substantially from XRec’s functionality. This includes reselling a renamed copy.

XRec uses **FFmpeg**. The FFmpeg libraries in this build, their patches and the two FFmpeg build scripts are covered by [LGPL 2.1 or later](LICENSES/LGPL-2.1.txt) and are outside the Commons Clause. For the matching sources, get both source archives from the same release as the executable. See [third-party notices](THIRD_PARTY_NOTICES.md) and [how to relink](docs/RELEASE.md#relink-with-a-modified-ffmpeg). To read the licenses offline, right-click the tray icon and select **Licenses**.
