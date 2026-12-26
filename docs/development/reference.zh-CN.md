# XRec 构建与开发参考

[中文首页](../../README.zh-CN.md) · [使用指南](../guide.zh-CN.md) · [发布与重新链接](../RELEASE.md) · [Issue 反馈指南](../../CONTRIBUTING.md#简体中文)

[从源码构建](#从源码构建) · [两种运行库](#两种运行库) · [命令行自测](#命令行自测) · [工作原理](#工作原理) · [体积构成](#体积构成) · [测试](#测试) · [目录结构](#目录结构)

## 从源码构建

以下命令在仓库根目录的 PowerShell 中运行。准备 Windows x64、Visual Studio 2022 的 C++ x64 工具集、Windows SDK、CMake 3.24 或更新版本和 Git for Windows（含 Git Bash）。首次构建裁剪版 FFmpeg 还需要 Windows 版 GNU make。无需修改系统 PATH，构建本身不需要管理员权限。

运行 `.\tools\build_ffmpeg.bat --check` 检查工具链。该命令打印实际选中的文件路径，不下载或编译。建议把工程放到简短且不含空格的路径。以下变量仅需在自动查找不合适时设置，路径指向文件本身。

| PowerShell 变量 | 用途 | 自动查找 |
| --- | --- | --- |
| `$env:XREC_VCVARS` | VS 2022 的 `vcvars64.bat` | 已就绪的 x64 开发环境、vswhere、常规安装目录，支持 Community、Professional、Enterprise 和 Build Tools |
| `$env:XREC_BASH` | Git for Windows 的 `bin\bash.exe` | 从 Git 命令位置和常用安装目录查找 |
| `$env:XREC_MAKE` | Windows 版 GNU Make 的 `make.exe` 或 `mingw32-make.exe` | PATH、NDK 环境变量、Android SDK 下的 NDK |
| `$env:XREC_FFMPEG_MIRROR` | 仅使用 `github` 或 `gitee` | 默认先试 GitHub，克隆失败再试 Gitee |

显式路径不可用会报错。可在当前 PowerShell 中用 `$env:XREC_MAKE = $null` 恢复自动查找，其他变量同理。

### 首次构建

从 Git 仓库开始时，先下载指定版本的 FFmpeg 到 `build\ffmpeg-src`，再编译静态库和头文件到 `third_party\ffmpeg`。若已有同配置的库，可直接运行最后一步。使用发布页的两份对应源码包时，按[重新链接说明](../RELEASE.md)解压，跳过下载。

```powershell
.\tools\build_ffmpeg.bat --fetch
if ($LASTEXITCODE) { throw 'FFmpeg 下载失败' }
.\tools\build_ffmpeg.bat
if ($LASTEXITCODE) { throw 'FFmpeg 编译失败' }
.\build.bat
```

[build.bat](../../build.bat) 配置 CMake、开启 `XREC_MAP`、编译 Release，依次运行 `unit` 和 `ui_smoke`。全套测试会打开窗口、抓屏并播放短音，请先阅读[测试环境](#测试环境)。只有全部通过后才把程序复制到 `dist\XRec.exe`。失败时脚本返回非零退出码，`dist` 里可能仍是旧版。

### 局部开发

已有 FFmpeg 静态库时，可只编译待验证的目标。第一次配置可以显式指定 VS 2022 和 x64。若已配置，沿用原有生成器。

```powershell
cmake -S . -B build/out -G "Visual Studio 17 2022" -A x64 -DXREC_MAP=ON
cmake --build build/out --config Release --target XRec
```

运行 `build\out\Release\XRec.exe` 检查局部改动。仅编译不会更新 `dist\`。将目标换成 `xrec_tests` 或 `ui_smoke` 可单独编译对应测试工具。省略 `--target` 会编译全部默认目标。测试命令和运行条件见[测试](#测试)。

### FFmpeg 补丁

[build_ffmpeg.sh](../../tools/build_ffmpeg.sh) 会先倒序撤回能撤回的补丁，再按文件名顺序应用 [tools/patches/](../../tools/patches/) 中的 `.patch`。三份补丁都作用于 Media Foundation 编码器封装 `libavcodec/mfenc.c`。

- `ffmpeg-mfenc-notice.patch` 注明修改内容、作者和日期。
- `ffmpeg-mfenc-shutdown.patch` 在释放硬件编码器前调用 `IMFShutdown::Shutdown`。这份 16 行的修正处理了部分 Intel 编码器每次关闭后残留 4 条工作线程和约 60 MB 内存的问题。
- `ffmpeg-mfenc-types-kept.patch` 把协商时枚举到的媒体类型对象保留到编码器释放之后，防止硬件编码器继续读取已被释放并复用的对象。详见[补丁](../../tools/patches/ffmpeg-mfenc-types-kept.patch)。

调整补丁、切换 FFmpeg 版本或改变运行库后需重建对应的库。下载脚本会复用已有源码，切换版本时需核实源码目录与目标标签一致。将本地修改保存在补丁中，供上游阅读的注释保留英文。许可范围和补丁日期见[第三方声明](../../THIRD_PARTY_NOTICES.md)。

### 两种运行库

FFmpeg 始终静态链接。这里的开关只决定 C 运行库的链接方式。应用和 FFmpeg 必须一致，CMake 检测到配置不匹配时会报错。

| 模式 | FFmpeg 的 `XREC_CRT` | CMake 的 `XREC_DYNAMIC_CRT` | 影响 |
| --- | --- | --- | --- |
| 默认动态运行库 | `MD` | `ON` | 使用 Windows 10 自带的 `ucrtbase.dll` |
| 静态运行库 | `MT` | `OFF` | 将 C 运行库编入 EXE，历史构建约多 275 KiB。系统要求仍为 Windows 10 或更高版本 |

切换到静态运行库时，在同一个 PowerShell 会话中执行以下命令。

```powershell
$env:XREC_CRT = 'MT'
.\tools\build_ffmpeg.bat
if ($LASTEXITCODE) { throw 'FFmpeg 编译失败' }
cmake -S . -B build/out -DXREC_DYNAMIC_CRT=OFF
if ($LASTEXITCODE) { throw '配置失败' }
cmake --build build/out --config Release
```

恢复默认时，先将 `$env:XREC_CRT` 设为 `'MD'`，重新运行 `.\tools\build_ffmpeg.bat`，再用 `-DXREC_DYNAMIC_CRT=ON` 重新配置并编译。需完整验证和交付时运行 `.\build.bat`。

## 命令行自测

`--selftest` 不开主窗口，会**实际录制屏幕**。默认录制主显示器，按输出文件的扩展名选择视频或 GIF。请先移走敏感内容，并使用尚未占用的输出文件名。以下示例假设已有 Release 构建，将输出放在 `build\`。

```powershell
$exe = (Resolve-Path .\build\out\Release\XRec.exe).Path
Start-Process -FilePath $exe -WindowStyle Hidden -Wait -ArgumentList '--selftest 2 build\sample.gif'
Start-Process -FilePath $exe -WindowStyle Hidden -Wait -ArgumentList '--selftest 3 build\region.gif --fps 5 --percent 50 --region 100,100,640,480'
Start-Process -FilePath $exe -WindowStyle Hidden -Wait -ArgumentList '--selftest 2 build\sample.mp4 --fps 25 --region 100,100,640,480'
Start-Process -FilePath $exe -WindowStyle Hidden -Wait -ArgumentList '--selftest 2 build\sound.mp4 --audio system'
```

`-Wait` 会等待每次自测结束。加上 `-PassThru` 可以检查进程退出码。

```powershell
$run = Start-Process -FilePath $exe -ArgumentList '--selftest','2','build\check.gif' -WindowStyle Hidden -Wait -PassThru
$run.ExitCode
Get-Content -LiteralPath "$env:LOCALAPPDATA\XRec\log.txt" -Tail 5 -Encoding UTF8
```

| 参数 | 含义 |
| --- | --- |
| `--selftest 秒数 文件名` | 时长大于 0 且不超过 3600 秒。用 `.mp4` 录制视频，用 `.gif` 生成动图 |
| `--fps` | 每秒帧数，默认 10，允许 1–100 |
| `--percent` | 缩放百分比，默认 100，允许 10–100 |
| `--region` | 左上角横坐标、纵坐标、宽、高，以英文逗号分隔 |
| `--audio` | 仅 MP4 有效。`system` 录系统声音，`mic` 录麦克风，`both` 将两者混为一轨。使用默认设备，省略此参数时无声 |

退出码 0 表示成功。参数有误、录制无法开始、中途失败及输出失败都会返回非零值。排查时查看本次自测的日志，留意 `selftest: FAILED`、参数提示及 `error=` 后的错误。示例中的帧数随实际录制而变化。

```text
selftest: ok seconds=2.0 fps=10 percent=100 ticks=21 frames=21 file_bytes=... path=...
selftest: audio system=1 microphone=0
selftest: ok seconds=2.0 fps=25 frames=51 decoded=51 file_bytes=... encoder=hardware path=...
```

GIF 的 `ticks` 记录节拍数，`frames` 记录帧数。MP4 自测走正常的 H.264 录制路径，录完读回核对，`decoded` 应等于 `frames`。`encoder` 可为 `hardware`、`software` 或 `none`。音频行列出请求的声音来源。分享日志前请检查文件路径等信息。

## 工作原理

### GIF

后台线程按固定节拍抓帧，对齐绝对时间以避免累计漂移。

1. 用 GDI 把选区抓成 32 位位图，同时按设置缩放。
2. 与上一帧完全相同时，只累加持续时间。
3. 有变化时计算变化矩形，用 Windows 压缩 API 压缩并追加到临时文件。
4. 录制过程中把画面交给 FFmpeg 的 `palettegen`，统计整段共用的调色板。

停止后只需再读一遍临时文件。`paletteuse` 用 `sierra2_4a` 抖动将画面转为 256 色，再交给 GIF 编码器和封装器写出。整段录制无需同时驻留内存。

### MP4

抓帧线程将画面送入有上限的帧队列，经色彩转换后边录边编码。H.264 编码优先使用显卡，必要时退回 Windows 软件编码器。选中的系统声音和麦克风通过 WASAPI 采集，按时间戳对齐并混成一条 AAC 音轨。编码结果先写入临时文件，停止后再移到保存目录。

暂停前等待正在抓取的帧结束。继续录制前恢复窗口的抓屏排除设置并重置鼠标点击和按键状态。相关实现见[录制控制](../../src/app.cpp)、[视频录制](../../src/videorec.cpp)和[抓屏](../../src/capture.cpp)。

## 体积构成

本次 Windows x64 Release 构建采用 `/MD`，`build\out\Release\XRec.exe` 实测 **2,551,296 字节**（约 2.43 MiB）。上限为 3,145,728 字节，余量 594,432 字节。不同工具链或不同构建选项可能改变结果。

| 归属 | 代码 | 数据 | 小计 |
|---|---:|---:|---:|
| FFmpeg（libavcodec / libavutil / libavfilter / libavformat） | 1,261 KiB | 378 KiB | 1,639 KiB |
| 程序自身（含多语言的词表和查表代码） | 317 KiB | 247 KiB | 564 KiB |
| C 运行库（启动代码和静态链入的基础函数） | 10 KiB | 39 KiB | 49 KiB |
| 图标资源（`res\app.ico`，五档 16 / 24 / 32 / 48 / 256） | — | 24 KiB | 24 KiB |
| 软件许可、第三方声明及许可原文 | — | 55 KiB | 55 KiB |

代码和数据按 `XRec.map` 的公开符号估算，图标按 `res\app.ico` 的文件大小统计，内嵌许可合计 `XRec-licenses.txt`、`LICENSE.zh-CN.md` 和 `THIRD_PARTY_NOTICES.md` 三份资源。静态函数、对齐、导入表、资源及 PE 头等会导致各项之和与实际文件大小有差异。脚本按相邻公开符号估算大小，无法完整区分匿名命名空间的函数。精确核对时以 EXE 及各节的实际大小为准。

未初始化数据约 1,743 万字节，主要是按需填充的 AAC 解码器变换表，还包括 `theme.cpp` 的 256 KiB 投影缓存。这些零初始化区域不占同等的磁盘空间，脚本单列，未计入文件体积合计。

```powershell
cmake -S . -B build/out -DXREC_MAP=ON
cmake --build build/out --config Release --target XRec
(Get-Item -LiteralPath .\build\out\Release\XRec.exe).Length
& "$env:ProgramFiles\Git\bin\bash.exe" tools/size_report.sh build/out/Release/XRec.map
```

### 主要取舍

- FFmpeg 仅启用所需的 GIF 编码和封装、文件协议、调色板滤镜、H.264 和 AAC 编解码、MP4 封装与解析等组件。禁用网络和 `swscale`，缩放交给 GDI，减少约 340 KiB。FFmpeg 的元数据表也参与设置默认值，直接裁掉会改变行为。
- GIF 预览使用项目自带的小型解码器。视频色彩转换由 SSE2 实现。H.264 编解码及 MP4 封装、解析沿用 FFmpeg，减少维护负担。
- `XRec` 与 `xrec_core` 不使用异常、RTTI 或 STL。对象通过进程堆分配，无需额外部署 `MSVCP140.dll` 或 `VCRUNTIME140.dll`。Release 使用 `/O1`，配合 `/Gy /Gw /OPT:REF /OPT:ICF` 删除未引用的代码和数据，合并相同内容。链接后运行[导入检查](../../cmake/check_imports.cmake)。
- Direct2D 负责圆角和投影，投影按卡片尺寸生成小图并复用缓存，避免引入 D3D11 与 DXGI 的模糊效果渲染链。文字用 GDI 绘制，无需引入 DirectWrite。

## 测试

### 测试环境

整套测试需要已解锁、测试窗口没有被遮挡的桌面。确认没有其他 XRec 或旧版 GifRec 正在运行。测试窗口会短暂出现，涉及最大化、托盘、抓屏和播放约 1–2 秒的 1000 Hz 测试音。`--settings` 隔离设置文件，单实例互斥量、全局热键和程序日志仍共用。

按修改范围选择下面的命令。筛选单元测试时检查输出的 `case(s)` 大于 0，空匹配也可能以成功退出。只运行端到端测试时，先确保主程序和测试工具都已重新编译。

```powershell
.\build\out\Release\xrec_tests.exe preview_resizing
.\build\out\Release\xrec_tests.exe
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss-fff'
ctest --test-dir build/out -C Release -R '^ui_smoke$' -V --output-log "$PWD\build\ui_smoke_$stamp.log"
ctest --test-dir build/out -C Release --output-on-failure
```

- 检查实际失败和 `SKIP`。抓屏、屏幕遮挡、显示器及 DPI 条件可能影响覆盖范围。播放器缩放对比在原尺寸显示时会跳过。没有 Direct2D 时，相关像素断言会跳过，倒计时换数字和按下 **▶** 时的 GDI 重画测试则只在这种环境运行。
- 默认不移动真实光标验证工具提示。仅在设置了 `XREC_TEST_REALCURSOR`、用户至少 2 秒未动键鼠且按钮无遮挡时，相关单元测试才会把光标短暂移到按钮上再移回。
- 端到端优先发送窗口消息。真实点击和按键需通过 `realKeysAllowed()`，即用户至少 30 秒没有动键鼠，测试自身注入的操作不计入。守卫未放行或测试靶被遮挡时跳过相关步骤，其他可独立核对的流程仍继续。端到端测试不点击会覆盖剪贴板的「复制」，复制功能需手动确认。
- 没有硬件编码或解码支持时可退回软件实现。Windows N 版缺少媒体功能包时，视频编码测试可能失败。`videnc_output_is_read_by_ffprobe` 用 `ffprobe.exe` 独立校验输出。`viddec_reports_a_stream_that_changes_its_size_midway` 用带 libx264 的 `ffmpeg.exe` 制造中途改变画面尺寸的 MP4。找不到对应工具时会跳过相关用例。
- `ui_smoke.exe <XRec.exe> <输出.gif> --shots <目录>` 会按状态保存 BMP。录制时被排除抓屏的窗口可能不会出现在截图中。每次运行单独留存日志，比较失败时注意用户输入、遮挡和残留测试进程。

## 目录结构

以下路径相对仓库根目录。`build\`、`dist\` 和 `third_party\ffmpeg\` 是本地生成的目录。

```text
CMakeLists.txt            工程定义
build.bat                 一键构建（编译 → 测试 → 输出到 dist\）
cmake\check_imports.cmake 构建后检查 exe 只依赖系统 DLL
res\version.h.in          版本和版权模板，版本号来自 CMake 的 project(VERSION)
res\app.manifest          清单模板，PerMonitorV2 DPI 感知 + 通用控件 v6
res\app.ico               程序图标（五档，由 tools\make_icon.cpp 生成后入库，日常构建不依赖它）
res\app.rc                把图标、版本属性、关于窗口及软件许可编进 exe
src\
  main.cpp                入口、单实例、--settings、--minimized
  app.cpp / app.h         主窗口（分「视频 · GIF · 通用」三页，宽 560，通用页十二行，最后一行是「语言」下拉框）、状态机，把热键 / 托盘 / 录制条 / 预览 / 选区器串起来（流程带着「GIF 还是视频」），语言热切换 refreshLanguage 也在这里，命令 ID 在 app.h
  i18n.cpp / .h           多语言，查表与格式化、原子当前语言、系统语言匹配
  i18n_ids.inc            词条 ID 的唯一真源清单（X-Macro）
  i18n_zh.inc / i18n_en.inc / i18n_zh_tw.inc / i18n_ja.inc / i18n_de.inc / i18n_es.inc / i18n_fr.inc / i18n_pt_br.inc / i18n_ru.inc
                          九种语言的词表（新增语言照 i18n_en.inc 复制一份并在 i18n.cpp 注册）
  theme.cpp / .h          「清新风格」的画法，色板、圆角和投影（Direct2D 只出现在这里）、文字（GDI）、系统按钮的外壳
  dialogs.cpp / .h        任务对话框、软件许可、选文件夹（系统文件对话框）
  hotkeydlg.cpp / .h      「更改热键」小窗，小窗里的热键输入、校验、注册、出错提示（六个热键互相避让）
  advancedlg.cpp / .h     「视频高级设置」小窗，目标码率、码率上限、关键帧间隔、编码器
  selector.cpp / .h       选区器，窗口点选、拖框、拖着边角调整、选区正中的 ▶ 开始
  countdown.cpp / .h      录制开始前的倒计时
  capture.cpp / .h        GDI 抓屏（画上鼠标指针，另有不画指针的 grabWithoutPointer 给白板用）
  framestore.cpp / .h     帧去重、变化矩形、压缩、临时文件
  recorder.cpp / .h       录制线程
  videorec.cpp / .h       视频的录制线程，抓帧、色彩转换、边录边编码，能暂停，带声音时顺带采集（audiocap）
  gifenc.cpp / .h         调色板统计与 GIF 编码（FFmpeg 的头文件只出现在 gifenc、avlog、videnc、viddec 四个 .cpp 里）
  gifdec.cpp / .h         预览用的最小 GIF 解码器
  avlog.cpp / .h          FFmpeg 的日志回调（记下最后一条报错）和报错的格式化，编解码模块共用
  yuv.cpp / .h            色彩转换，BGRX 和 NV12 / I420 之间（SSE2，BT.601 / BT.709）
  videnc.cpp / .h         视频编码（MP4 / H.264，可带 AAC 音轨），显卡的编码器优先，退回 Windows 自带的软编码器
  viddec.cpp / .h         视频文件的读取与解码，显卡优先，退回 FFmpeg 软件解码，能跳转，取 AAC 音轨（takeAudio）
  audiocap.cpp / .h       声音采集（WASAPI），麦克风、输出设备的环回，包按时刻放到时间轴上，混成一条 PCM
  audioout.cpp / .h       出声，waveOut 的外壳（按块排队、暂停 / 继续、计数）
  audiodevdlg.cpp / .h    「声音设备」小窗，选麦克风和录哪台输出设备
  encodejob.cpp / .h      后台编码任务
  border.cpp / .h         录制框（强调色细线 + 四个角的角标）
  hud.cpp / .h            录制条（GIF 和视频均能暂停、继续、结束、放弃）
  keydisp.cpp / .h        录制时采样按键状态并绘制键名
  board.cpp / .h          白板的纯几何、笔画表与撤销栈、箭头三角、橡皮命中、字模覆盖率与矩形钳回工作区
  boardui.cpp / .h        截图、贴图和白板共用的粗细菜单、圆点数字控件和标注工具光标
  whiteboard.cpp / .h     白板的透明画布、9 种工具（含原地文字框）、浮动工具条、三窗叠放与显示器布局变化原地重建
  shot.cpp / .h           定格截图、选区微调、放大镜、取色和标注
  pin.cpp / .h            置顶贴图、多窗、缩放、标注与导出
  preview.cpp / .h        预览窗（能最小化、最大化、拉伸，黑底的画面区、工具条上三个图标按钮的画法和悬停提示，预览窗和播放器共用的排法也在这里），视频文件交给播放器（show 按扩展名分派，对主窗口的接口不变）
  player.cpp / .h         播放器，解码线程和就绪队列、播放条（三个图标按钮、进度条、时间、静音按钮）、工具条、带声音的文件出声（audioout）
  tray.cpp / .h           托盘图标（运行时画的取景框，和程序图标同一套坐标）
  hotkey.cpp / .h         全局热键（含多热键避让候选，log.txt 的热键行永远按英文记）
  startup.cpp / .h        当前用户的启动快捷方式
  settings.cpp / .h       设置文件（含视频、声音、白板与界面语言 language 的键）
  clipboard.cpp / .h      复制 GIF / MP4 文件、24 位位图或色值文字
  pngwrite.cpp / .h       用系统 WIC 把 BGRX 写成 24 位 PNG（先写 .tmp 再改名）
  selftest.cpp            --selftest 命令行自测（按扩展名写 GIF 或 MP4，MP4 可带 --audio）
  util.cpp / .h           时间轴、选区计算、状态机规则、主窗口每一页的行数和高度（通用页十二行，96 DPI 高 708）、画面等比缩放的算法、视频的画质预设与输出画面的尺寸、输出文件名、播放器的状态机、声音的时间轴与混音、播放器和声音对时钟、遮罩绘制、投影不透明度、日志等
tests\test_main.cpp       单元测试
tests\gifparse.h          最小的 GIF 结构解析（测试用来校验编码结果）
tools\
  fetch_ffmpeg.sh         下载并核对 FFmpeg 源码
  test_fetch_ffmpeg.sh    隔离测试镜像回退、标签和提交检查
  build_ffmpeg.bat / .sh  编译裁剪版 FFmpeg（编译前打上 patches\ 里的补丁）
  patches\                给 FFmpeg 的补丁（构建脚本自动打）
  ui_smoke.cpp            端到端测试工具
  make_icon.cpp           生成程序图标 res\app.ico（改 logo 时手动运行，不进默认构建）
  size_report.sh          按 map 文件统计体积构成
  package_ffmpeg_source.ps1  打包 FFmpeg 对应源码与构建资料
  test_*.ps1              检查构建工具定位、FFmpeg 源码包或 EXE
third_party\ffmpeg\       裁剪后的 FFmpeg 静态库与头文件（脚本生成）
docs\                     使用指南、构建参考与重新链接说明
```
