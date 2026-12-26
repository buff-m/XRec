# XRec 第三方软件声明

XRec 使用 [FFmpeg](https://ffmpeg.org/)，该库及其在 XRec 中的使用受 GNU LGPL 2.1 或更高版本许可。请从下载 XRec 的同一版本发布页获取对应源码和重新链接说明。

XRec uses FFmpeg under the GNU LGPL v2.1 or later. Download the corresponding source code and relinking instructions from the same release page as your copy of XRec.

FFmpeg — Copyright (c) 2000–2026 the FFmpeg developers.

## FFmpeg 7.1.6

XRec 静态链接了 FFmpeg 的 `libavcodec`、`libavformat`、`libavfilter` 和 `libavutil`。上游版本为 [n7.1.6](https://github.com/FFmpeg/FFmpeg/tree/n7.1.6)，提交为 `bfc1195a2bc9b3d88cd4d1fddfb23193a6ef08ee`。此构建未启用 GPL 或 nonfree 组件。

XRec 应用的 Commons Clause 销售限制不适用于 FFmpeg、下列三份补丁或编译 FFmpeg 的 [批处理脚本](tools/build_ffmpeg.bat)和 [Bash 脚本](tools/build_ffmpeg.sh)。它们采用 [LGPL 2.1](LICENSES/LGPL-2.1.txt) 或更高版本。你可以为自己使用而修改组合后的程序，将 XRec 与修改后的 FFmpeg 重新链接，并为调试这些修改进行逆向工程。

从同一发布页下载 XRec 和 FFmpeg 的对应源码包，按 XRec 源码中的[重新链接说明](docs/RELEASE.md)构建。FFmpeg 源码包中的 `LICENSE.md` 与各源文件保留了上游许可及版权信息。

## XRec 对 FFmpeg 的修改

以下补丁均修改 `libavcodec/mfenc.c`，沿用 LGPL-2.1-or-later。

- 2026-11-28，[ffmpeg-mfenc-shutdown.patch](tools/patches/ffmpeg-mfenc-shutdown.patch) 在释放硬件编码器之前调用 `IMFShutdown::Shutdown`。
- 2026-12-01，[ffmpeg-mfenc-types-kept.patch](tools/patches/ffmpeg-mfenc-types-kept.patch) 保留协商期间取得的媒体类型对象，直至编码器释放。
- 2026-12-26，[ffmpeg-mfenc-notice.patch](tools/patches/ffmpeg-mfenc-notice.patch) 在文件开头注明修改内容和日期。

## FFmpeg 中的其他许可与署名

[版权及许可原文](LICENSES/FFmpeg-notices.txt)收录了以下代码的声明。

- `libavutil/avsscanf.c` 使用 MIT 许可证。
- `libavcodec/aom_film_grain_template.c` 包含采用两条款 BSD 许可证的代码。
- AAC 解码器引用的 `libavutil/fixed_dsp.h` 包含采用三条款 BSD 许可证的代码。
- `libavutil/mathematics.c` 的 `av_bessel_i0` 算法来自 Boost，采用 Boost Software License 1.0。

`libavutil/sha.c` 由 Michael Niedermayer 和 Konstantin Shishkov 编写，基于 Steve Reid 的公有领域 SHA-1 代码和 Aaron D. Gifford 的 BSD 许可 SHA-2 代码。
