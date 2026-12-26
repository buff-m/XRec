# XRec 源码与重新链接

[Relink with a modified FFmpeg](#relink-with-a-modified-ffmpeg) · [中文重新链接说明](#使用发布包替换-ffmpeg)

## Relink with a modified FFmpeg

1. Download `XRec-source.zip` and `FFmpeg-v7.1.6-source.zip` from the release that supplied your executable. Compare the SHA-256 hashes to `SHA256SUMS.txt`. Extract the XRec archive into an empty folder, then extract the FFmpeg archive alongside `CMakeLists.txt`. You should now have `build/ffmpeg-src/configure` and `build/ffmpeg-relink/MANIFEST.txt`.
2. Set up the [Windows build tools](../README.md#build-from-source). Skip the download step. The FFmpeg archive already contains the patches. Make changes in this separate copy. If a change overlaps an existing patch, save it as a new LF-only patch sorted after the others in [tools/patches/](../tools/patches/).
3. Run the [PowerShell commands below](#重新编译) from the XRec root. Match the runtime in the manifest. The default uses `MD` and `ON`. For a static C runtime, use `MT` and `OFF`. The build replaces `third_party/ffmpeg/`. The new executable is `build/out/Release/XRec.exe`.

See the [third-party notices](../THIRD_PARTY_NOTICES.md) and the [LGPL](../LICENSES/LGPL-2.1.txt) for your rights to modify and relink.

## 使用发布包替换 FFmpeg

XRec 静态链接 FFmpeg。可以在自己的电脑上修改 FFmpeg 并重新生成可运行的 XRec。这个过程无需联系作者、签名密钥、网络下载或原作者的 Git 历史。相关权利见[第三方声明](../THIRD_PARTY_NOTICES.md)和 [LGPL 2.1 第 6 条](../LICENSES/LGPL-2.1.txt)。

1. 从提供该 EXE 的同一发布页取得配套的 XRec 源码包和 `FFmpeg-v7.1.6-source.zip`。先把 XRec 源码解压到空目录，再把 FFmpeg 包解压到含 `CMakeLists.txt` 的那一级。不要把新包覆盖到已有的开发目录。此时应能看到 `build/ffmpeg-src/configure` 和 `build/ffmpeg-relink/MANIFEST.txt`。
2. FFmpeg 上游版本为 `n7.1.6`，提交为 `bfc1195a2bc9b3d88cd4d1fddfb23193a6ef08ee`。包内的 `libavcodec/mfenc.c` 已含[三份补丁](../tools/patches/)。清单列出版本、运行库和校验值，`build/ffmpeg-relink/tools/` 留有构建脚本和补丁副本。完整编译选项见 [build_ffmpeg.sh](../tools/build_ffmpeg.sh)。
3. 准备 Windows x64、Visual Studio 2022 的 MSVC x64 工具集、Windows SDK、CMake 3.24 或更新版本、Git for Windows（含 Bash）及 Windows 版 GNU make。运行 `.\tools\build_ffmpeg.bat --check` 检查自动探测结果。若需指定文件，按[构建说明](development/reference.zh-CN.md#从源码构建)设置环境变量。建议用简短、无空格的工作路径。
4. 可在该副本中修改 FFmpeg。若修改触及既有补丁的上下文，可将修改另存为排在现有补丁之后的 LF 格式补丁放入 `tools/patches/`。构建脚本会先倒序撤回可撤的补丁，再按文件名顺序应用。使用源码包时跳过下载步骤。

### 重新编译

在源码根目录用 PowerShell 依次执行以下命令。这里使用默认的动态 C 运行库和静态 FFmpeg。构建会重新生成 `third_party/ffmpeg/`，请勿把自己的文件放入该目录。

```powershell
$env:XREC_CRT = 'MD'
.\tools\build_ffmpeg.bat
if ($LASTEXITCODE) { throw 'FFmpeg 构建失败' }
cmake -S . -B build/out -G "Visual Studio 17 2022" -A x64 -DXREC_DYNAMIC_CRT=ON -DXREC_MAP=ON
if ($LASTEXITCODE) { throw '配置失败' }
cmake --build build/out --config Release --target XRec
if ($LASTEXITCODE) { throw '重新链接失败' }
```

使用 `build/out/Release/XRec.exe`。原发布文件不会被覆盖。修改 FFmpeg 后，从构建库开始重跑即可。如果配套清单写的是 `MT`，同时换成 `XREC_CRT=MT` 和 `-DXREC_DYNAMIC_CRT=OFF`。
