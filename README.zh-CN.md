<p align="center"><img src="docs/images/logo.png" width="76" height="76" alt=""></p>

<h1 align="center">XRec</h1>

<p align="center"><strong>边录屏，边圈出关键一步。录完就能把 GIF 粘进聊天框。</strong><br>
录 MP4 时可同时收录麦克风和系统声音。也支持截图、标注和贴图。<br>
Windows 10 及以上 · x64 · 单文件约 2.43 MiB · 免费 · 免安装 · 九种语言</p>

<p align="center">
  <strong><a href="https://github.com/buff-m/XRec/releases/latest/download/XRec.exe">下载 XRec.exe</a></strong> ·
  <a href="https://github.com/buff-m/XRec/releases/latest">最新版本说明</a> ·
  <a href="https://github.com/buff-m/XRec/releases/latest/download/SHA256SUMS.txt">SHA-256 校验值</a> ·
  <a href="README.md">English</a>
</p>

<p align="center">
  <a href="#录制-gif">录制 GIF</a> ·
  <a href="#gif-成片">GIF 成片</a> ·
  <a href="#截图标注">截图标注</a> ·
  <a href="#贴图对照">贴图对照</a> ·
  <a href="#录第一段视频或-gif">录制 MP4</a>
</p>

## 录制 GIF

![用 XRec 框选录制区域，边录边用透明白板圈出重点，松开 Ctrl 后点击月亮按钮切换夜间模式，最后复制 GIF 并粘贴到聊天框。](docs/images/demo-zh.gif)

1. 按 `Ctrl+Alt+B` 打开透明白板，选画笔。再按 `Ctrl+Alt+G` 框选区域，点 **▶** 开始录制。
2. 按住 `Ctrl` 拖动鼠标圈出重点，松开就能继续操作。图中点一下月亮按钮，就切到了夜间模式。
3. 点「结束」，再按 `Ctrl+Alt+B` 收起白板。在预览里点「复制」，到支持粘贴文件的聊天框按 `Ctrl+V`。

*本页操作均为模拟演示，录制前的三秒倒计时已加速。*

### GIF 成片

红圈和点击动作都留在 GIF 里，录制条和白板工具条不会入镜。下面这张无声循环动图由 XRec 的 GIF 编码器生成，尺寸为 736 × 300，时长 5.25 秒，大小 119.5 KiB。

<p align="center"><img src="docs/images/gif-result.gif" width="736" alt="灯塔从白天切到夜晚，红圈标出月亮按钮，画面里只有选区内容"></p>

## 截图标注

按 `Alt+F1` 定格屏幕，框选图表。用椭圆圈出增长率，再画一支箭头指向周五的峰值。按 `Enter` 复制截图，或按 `Ctrl+S` 存成 PNG。

![框选访问量图表，圈出 24.8% 的增长率，用箭头指出周五的峰值，再将标注好的截图保存为 PNG。](docs/images/shot-zh.gif)

## 贴图对照

按 `Alt+F1` 框选参考色板，再按 `Ctrl+T` 将它贴在原位。切换到编辑器后，色板仍在最上层。拖动贴图让出输入框，再用滚轮放大，方便看清色值。用完后单击贴图，按 `Esc` 关闭。

![把色板贴在插画编辑器上方，拖开并放大贴图，对照色值输入 #E55440，给灯塔换上红色。](docs/images/pin-zh.gif)

[下载说明](#下载) · [完整使用指南](docs/guide.zh-CN.md) · [从源码构建](#从源码构建) · [参与项目](#参与项目) · [软件许可](#软件许可)

## 下载

[下载最新版 XRec.exe](https://github.com/buff-m/XRec/releases/latest/download/XRec.exe)，双击即可使用全部功能，无需另装编解码器。

**v1.0.0 未做代码签名。** 运行前，可在下载目录用 PowerShell 执行 `Get-FileHash .\XRec.exe -Algorithm SHA256`，将结果与 [SHA256SUMS.txt](https://github.com/buff-m/XRec/releases/latest/download/SHA256SUMS.txt) 中的 `XRec.exe` 一行核对。若下载的是旧版本，请用[对应版本](https://github.com/buff-m/XRec/releases)的校验文件。

- **系统要求**　Windows 10 及以上，x64。Windows 10 2004 及以上支持在录制时排除录制控件。Windows N 版录 MP4 需要「媒体功能包」。
- **文件位置**　录制文件默认保存在「图片\XRec」，可在「通用」页更改。临时文件、日志和剪贴板的使用见[隐私说明](PRIVACY.md#隐私说明)。
- **切换语言**　首次启动跟随 Windows 界面语言。到「通用 → 语言」即可切换，立即生效。支持简体中文、繁體中文、English、日本語、Deutsch、Español、Français、Português (Brasil) 和 Русский。

## 录第一段视频或 GIF

1. 需要声音时，先在「视频」页勾选「系统声音」或「麦克风」，也可以两项一起勾选。默认都关闭。点击「录制视频」生成 MP4，或点击「录制 GIF」生成无声动图。
2. 单击要录的窗口，或拖出一个矩形。调整好边角后点击 **▶**，倒数三秒开始录制。选区固定在屏幕上，移动窗口时录制范围保持原位。
3. 再按一次对应的录制热键，或点击录制条上的「结束」。文件会自动保存并打开预览。点击「复制」就能把整个文件粘贴到支持接收文件的聊天窗口。

<p align="center"><img src="docs/images/xrec-zh.png" width="560" alt="XRec 视频设置页，可以调整帧率、缩放、画质、音源和录制热键"></p>

## 常用热键

| 默认热键 | 操作 |
| --- | --- |
| `Ctrl+Alt+G` | 开始或结束 GIF 录制 |
| `Ctrl+Alt+V` | 开始或结束 MP4 录制 |
| `Ctrl+Alt+S` | 暂停或继续录制 |
| `Alt+F1` | 截图并标注 |
| `Alt+F3` | 贴出上一次的截图，或重新打开上一次的录制 |
| `Ctrl+Alt+B` | 打开或收起透明白板 |

升级后会保留已保存的热键。要改用截图、贴图或暂停的新默认组合，请在「通用」页点对应行的「更改…」，按下相应的组合键，再点「保存」。热键被占用时，以界面实际显示的组合为准。

**录制教程**　白板笔迹会出现在录制文件里，白板工具条不会。还可以在「通用」页开启点击高亮、放大指针或显示按键。

关掉主窗口后，XRec 会留在系统托盘中。右键点击托盘图标，选择「关于 XRec」可查看版本，选择「退出」可完全退出。打开「关于 XRec」或「软件许可」后也能按截图热键，单击选中当前对话框，或拖框截取局部。

[查看完整使用指南](docs/guide.zh-CN.md)，了解音频设备、保存选项、截图取色、多张贴图、白板和已知限制。

## 从源码构建

准备 Windows x64、Visual Studio 2022（Community、Professional、Enterprise 或 Build Tools 均可）、C++ x64 工具集、Windows SDK、CMake 3.24 及以上、Git for Windows 和原生 Windows 版 GNU Make。也可以用 Android NDK 附带的 Make。

运行 `.\tools\build_ffmpeg.bat --check` 查看自动找到的工具。若需手动指定路径，在当前 PowerShell 窗口设置 `$env:XREC_VCVARS`、`$env:XREC_BASH`、`$env:XREC_MAKE`，分别填写 `vcvars64.bat`、Git Bash 和 GNU Make 的完整文件路径。建议把工程放在简短且不含空格的目录中。

在仓库根目录用 PowerShell 逐行执行。每步成功后再运行下一步。

```powershell
.\tools\build_ffmpeg.bat --fetch
.\tools\build_ffmpeg.bat
.\build.bat
```

[获取脚本](tools/fetch_ffmpeg.sh)默认先试 GitHub，克隆失败后再试 Gitee。要固定使用国内镜像，可以先执行 `$env:XREC_FFMPEG_MIRROR = 'gitee'`。脚本会核对标签和检出提交。若已从发布页取得两份配套源码包，请按[重新链接说明](docs/RELEASE.md#使用发布包替换-ffmpeg)跳过下载。

最后一步会打开测试窗口、抓屏并播放测试音。请先保存正在录制的内容，从托盘退出 XRec，保持桌面解锁。测试通过后，成品位于 `dist\XRec.exe`。已有匹配的 FFmpeg 静态库时，只需执行最后一步。

[开发参考与体积构成](docs/development/reference.zh-CN.md) · [更新日志](CHANGELOG.md#v100-简体中文)

## 参与项目

XRec 由作者独立开发和维护。欢迎通过 [GitHub Issues](https://github.com/buff-m/XRec/issues/new/choose) 反馈问题、提出功能建议或分享使用体验。如何选择表单和提供复现信息，请看 [Issue 反馈指南](CONTRIBUTING.md#简体中文)。发现安全漏洞时，请按照[安全问题报告指南](SECURITY.md#安全问题报告)私下反馈。

GitHub 版的全部功能都可免费使用。我们计划在 Microsoft Store 提供功能相同的版本，方便希望支持项目的用户一次性购买并享受自动更新，无需订阅或另付更新费。

官方仓库目前不接受外部代码贡献或拉取请求（Pull Request）。你可以在遵守[项目许可证](LICENSE)的前提下下载、学习和修改源码，也可以在克隆仓库后用 `git pull` 获取更新。

## 软件许可

XRec 公开源码，采用 [Apache License 2.0 附 Commons Clause 1.0](LICENSE)。个人和企业都可以免费使用，包括办公、接单、制作和销售课程或视频。不得转售 XRec，也不得有偿提供价值全部或实质上来自 XRec 功能的产品或服务，例如仅换个名字就上架出售。详见[中文许可说明](LICENSE.zh-CN.md)。

XRec 使用 **FFmpeg**。本构建中的 FFmpeg 库、相关补丁和编译该库的两份脚本适用 [LGPL 2.1 或更高版本](LICENSES/LGPL-2.1.txt)，不受 Commons Clause 限制。请在下载程序的同一版本发布页获取两份对应源码，另见[第三方声明](THIRD_PARTY_NOTICES.md)和[重新链接说明](docs/RELEASE.md#使用发布包替换-ffmpeg)。右键点击托盘图标，选择「软件许可」即可离线阅读许可全文。
