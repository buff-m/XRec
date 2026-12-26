#!/usr/bin/env bash
# 只保留生成 GIF、录制和播放视频（MP4 / H.264，可以带一条 AAC 音轨）所需的组件。
# 不启用 scale / format 滤镜，并关掉 swscale 库：两个调色板滤镜都不依赖它，
# 而它一整库有 340 KB 代码。画面缩放由 GDI 在抓屏时完成，不需要 ffmpeg 的缩放库。
# 需要由 build_ffmpeg.bat 在导入 VS 环境变量后调用。
# 用法: bash build_ffmpeg.sh <项目根目录> <ffmpeg 源码目录> [--check]
set -euo pipefail

ROOT="$(cygpath -u "$1")"
SRC="$(cygpath -u "$2")"
# 原生 Windows 版 make 不认 MSYS 风格路径，给它的路径一律用 D:/... 形式
PREFIX_W="$(cygpath -m "$ROOT")/third_party/ffmpeg"
JOBS="${NUMBER_OF_PROCESSORS:-8}"
# C 运行库：MD（默认）依赖 Windows 10 起系统自带的 ucrtbase.dll，exe 更小；
#            MT  静态链进 exe，不依赖任何运行库，可用于更老的 Windows。
# 必须与 CMake 里的 XREC_DYNAMIC_CRT 一致（MD ↔ ON，MT ↔ OFF），CMake 配置时会核对。
# 注意用 -MD 而不是 /MD：sh.exe 调用原生的 cl.exe 时，MSYS 会把以 / 开头的参数当成路径改写
# （变成 C:/Program Files/Git/MD），cl 只报一个 D9024 警告就把它当成文件名忽略掉，运行库选项等于没加。
CRT_FLAG="-MD"
if [ "${XREC_CRT:-MD}" = "MT" ]; then CRT_FLAG="-MT"; fi

if ! command -v cl.exe >/dev/null 2>&1; then
    echo "cl.exe 不在 PATH 里: 请通过 tools\\build_ffmpeg.bat 运行" >&2
    exit 1
fi
# MSVC 的 link.exe / lib.exe 必须排在 Git Bash 自带的 coreutils link.exe 之前。
MSVC_BIN="$(dirname "$(command -v cl.exe)")"
export PATH="$MSVC_BIN:$PATH"

# 仅用原生 Windows GNU Make，不向 PATH 添加含 cmp.exe 的 NDK 工具目录。
useMake() {
    local version
    [[ -f "$1" && -x "$1" ]] || return 1
    version="$(LC_ALL=C "$1" --version 2>/dev/null)" || return 1
    [[ "$version" == "GNU Make "* && ( "$version" == *Windows32* || "$version" == *mingw* ) ]] || return 1
    MAKE="$1"
}
findMake() {
    local path sdk ndk
    local -a dirs
    if [[ -n "${XREC_MAKE:-}" ]]; then
        path="$(cygpath -u "$XREC_MAKE")" || return 1
        [[ "$path" == /* ]] && useMake "$path"
        return
    fi
    IFS=: read -ra dirs <<< "$PATH"
    for path in "${dirs[@]}"; do
        [[ "$path" == /* ]] || continue
        useMake "$path/make.exe" && return
        useMake "$path/mingw32-make.exe" && return
    done
    for ndk in "${ANDROID_NDK_HOME:-}" "${ANDROID_NDK_ROOT:-}" "${NDK_HOME:-}"; do
        [[ -n "$ndk" ]] && useMake "$(cygpath -u "$ndk")/prebuilt/windows-x86_64/bin/make.exe" && return
    done
    for path in "${ANDROID_SDK_ROOT:-}" "${ANDROID_HOME:-}" "${LOCALAPPDATA:-}/Android/Sdk" "C:/AndroidSDK"; do
        [[ -n "$path" ]] || continue
        sdk="$(cygpath -u "$path")"
        for ndk in "$sdk"/ndk/* "$sdk/ndk-bundle"; do
            useMake "$ndk/prebuilt/windows-x86_64/bin/make.exe" && return
        done
    done
    return 1
}
if ! findMake; then
    echo "找不到 Windows 版 GNU Make。请将 XREC_MAKE 设为 make.exe 的完整路径。" >&2
    exit 1
fi
printf '[build_ffmpeg] XREC_MAKE="%s"\n' "$(cygpath -aw "$MAKE")"
if [[ "${3:-}" == --check ]]; then exit 0; fi
if [ ! -f "$SRC/configure" ]; then
    echo "找不到 ffmpeg 源码: $SRC (先运行 tools/fetch_ffmpeg.sh)" >&2
    exit 1
fi

rm -rf "$ROOT/third_party/ffmpeg"
mkdir -p "$ROOT/third_party/ffmpeg"

# 在源码目录内构建：Makefile 里的路径全部是相对路径，make 才能正确处理。
cd "$SRC"
# 必须先彻底清掉上次的构建产物。lib.exe 往已有的 .a 归档里是「合并」而不是「重建」，
# 旧的目标文件会一直留在库里——哪怕 configure 已经把对应组件关掉了。
if [ -d "$SRC/.git" ]; then
    git -C "$SRC" clean -xdfq
else
    "$MAKE" distclean >/dev/null 2>&1 || true
    find . -name '*.o' -delete
    find . -name '*.a' -path '*lib*' -delete
fi

# 给 ffmpeg 打补丁（tools/patches/*.patch，按文件名顺序）。克隆是脚本按标签生成的，不手改源码：改动都放在补丁文件里。
# 三份都改 libavcodec/mfenc.c：
#   ffmpeg-mfenc-notice.patch —— 随源码保留修改人、内容和日期。
#   ffmpeg-mfenc-shutdown.patch —— 关编码器之前先 IMFShutdown::Shutdown（改动 16 行）。
#     为什么：ffmpeg 的 h264_mf 在硬件模式下只 Release、不 Shutdown，Intel 的编码器因此留着 4 条工作线程和显存表面
#     不放——每开、关一次编码器多 51 个句柄、约 60 MB 私有内存（程序常驻托盘，每录一段视频开关一次）。
#     上游（2026-11 的 master）没有这个修改。
#   ffmpeg-mfenc-types-kept.patch —— 排在它后面：协商类型时枚举到的媒体类型留到 MFT 释放之后再放。
#     为什么：Intel 的编码器会去读调用方已经放掉的媒体类型对象（释放后使用），别的线程正好复用那块内存时就崩。
# 补丁打不上就停下来：多半是换了 ffmpeg 的标签，有人手改过源码，或者补丁文件改了（后一种先 git checkout 那个源文件）。
# 上一次构建打的补丁还在源码里（git clean 不动已跟踪的文件；没有 .git 的目录更没人动它）：先撤掉才打得上下一次。
# 撤要倒着撤（后打的先撤）：每份补丁撤的时候，源码得是它打上去之前的样子；正着「撤一份、打一份」，前一份的
# 上下文要是被后一份改到了就撤不动，脚本会在「打不上」那儿停下。哪一份撤不动（没打过）就不撤它，由下面重新打。
# git apply 找文件跟着「自己在哪个仓库里」走。源码目录自己有 .git（fetch_ffmpeg.sh 克隆出来的）就是它；没有 .git 的时候
# git 会往上找到本项目的仓库，把补丁里的路径当成相对项目根目录的，一句「Skipped patch」就什么都不做，还返回 0
# （试做的副本里出过：补丁没打上，编出来还是漏的）。所以把往上找的范围挡在源码目录之外（GIT_CEILING_DIRECTORIES），
# 再用 --verbose 看着它真的检查了文件。补丁里的上下文是 LF 的，和仓库里的源码一致（检出的 CRLF 由 git 读、写时自己换）。
export GIT_CEILING_DIRECTORIES
GIT_CEILING_DIRECTORIES="$(cygpath -m "$SRC/..")"
# 两个检查都看 git 的退出码，再看输出里有没有「Checking patch」（没有 .git 的目录往上找错仓库时一句都不检查，
# 见上）；--verbose 下 git 失败时也会先打印这一行，所以不能只看它。git 的输出留在 patchLog 里，打不上时给用户看
patchApplied() {  # 补丁已经在源码里（倒着检查能过）
    local rc=0
    patchLog="$(LC_ALL=C git -C "$SRC" apply -R --check --verbose "$1" 2>&1)" || rc=$?
    [ "$rc" -eq 0 ] && grep -q '^Checking patch' <<< "$patchLog"
}
patchFits() {  # 补丁打得上（正着检查能过）
    local rc=0
    patchLog="$(LC_ALL=C git -C "$SRC" apply --check --verbose "$1" 2>&1)" || rc=$?
    [ "$rc" -eq 0 ] && grep -q '^Checking patch' <<< "$patchLog"
}
patches=()
for patch in "$ROOT"/tools/patches/*.patch; do
    [ -f "$patch" ] || continue
    patches+=("$patch")
done
for ((i = ${#patches[@]} - 1; i >= 0; --i)); do
    if patchApplied "${patches[i]}"; then
        git -C "$SRC" apply -R "${patches[i]}"
    fi
done
for patch in "${patches[@]}"; do
    if ! patchFits "$patch"; then
        echo "补丁打不上: $patch（ffmpeg 源码和补丁期望的不一样）" >&2
        echo "$patchLog" >&2
        exit 1
    fi
    git -C "$SRC" apply "$patch"
done

# /std:c17 必须一开始就带上：MSVC 只有在它开启后才提供 <stdatomic.h>，
# 否则 configure 会因原子操作检查失败而关闭线程支持。
#
# 录制和播放 MP4 所需的组件
#   h264_mf          Windows 的 Media Foundation H.264 编码器：显卡的（硬件）和系统自带的（软件）都是经它
#   mediafoundation / d3d11va   要显式开：下面有 --disable-autodetect
#   h264_d3d11va + h264_d3d11va2  H.264 解码的 Direct3D 11 硬件加速，两个必须一起开：只开前一个，
#                    硬件那条路不认 hw_device_ctx（一帧也解不出来）；只开后一个，链接时找不到
#                    ff_h264_d3d11va2_hwaccel（libavcodec/Makefile 里 dxva2_h264.o 只跟着前一个编）
#   aac_mf            Media Foundation 的 AAC 编码器，用于录制 MP4 音轨。
#                     和 h264_mf 在同一个目标文件里，不显式开的话 avcodec_find_encoder 找不到它
#   aac（解码器）      播放器解自己录的音轨；别的编码的音轨当没有声音（viddec）
#   iamf             关掉：mov 的封装和解析「建议」带上 IAMF 音频，而「建议」的依赖只有显式关才不加
./configure \
    --toolchain=msvc \
    --prefix="$PREFIX_W" \
    --disable-everything \
    --enable-encoder=gif,h264_mf,aac_mf \
    --enable-muxer=gif,mp4 \
    --disable-iamf \
    --enable-decoder=h264,aac \
    --enable-demuxer=mov \
    --enable-mediafoundation \
    --enable-d3d11va \
    --enable-hwaccel=h264_d3d11va,h264_d3d11va2 \
    --enable-protocol=file \
    --enable-filter=palettegen,paletteuse \
    --disable-swscale \
    --disable-programs \
    --disable-doc \
    --disable-network \
    --disable-autodetect \
    --disable-avdevice \
    --disable-swresample \
    --disable-postproc \
    --disable-x86asm \
    --disable-debug \
    --enable-small \
    --extra-cflags="-Gy -Gw /std:c17 $CRT_FLAG"

# 核对线程支持没被关掉。configure 靠现场编译、链接一个个小测试程序来探测（config.h 里的 HAVE_*）；机器忙的
# 时候这种链接会偶发失败（见过 LNK1104「无法打开文件 test.exe」）：MemoryBarrier 那一个没链接上，configure 就
# 认为没有原子操作，w32threads 跟着关掉。它不报错，只在最后打印一行「Threading support was disabled」，编出来
# 的库照样能用——只是小了 70 KB（没有 pthread_*.o），解码器没有多线程。
if ! grep -a -q "^#define HAVE_W32THREADS 1" "$SRC/config.h"; then
    echo "configure 没有启用线程支持（w32threads），多半是哪一项探测偶发失败了：看 $SRC/ffbuild/config.log 的末尾，重跑一次" >&2
    exit 1
fi

# CCDEP 等置空 = 关闭 .d 依赖文件生成。原因：原生 Windows 版 make 把配方转给 sh.exe 时，
# 含双引号的行里 "\\" 会被折半，config.mak 里生成依赖的 awk 命令因此语法错误。
# 这里每次都是 distclean 后全量构建，用不到增量依赖。
LOG="$ROOT/build/ffmpeg-build.log"
mkdir -p "$(dirname "$LOG")"
# 把断言中的 __FILE__ 限定在源码相对路径。只影响本次编译，绝对路径不写进配置参数。
export _CL_="${_CL_:-} -experimental:deterministic \"-pathmap:$(cygpath -aw "$SRC")=.\""
"$MAKE" -j"$JOBS" CCDEP= CXXDEP= ASDEP= HOSTCCDEP= 2>&1 | tee "$LOG" | tail -n 3
# D9024 = cl 把某个参数当成了源文件名。出现就说明有编译选项被悄悄忽略了，不能带病往下走。
if grep -a -q "D9024" "$LOG"; then
    echo "有编译选项没有被 cl 识别（见 $LOG 里的 D9024）" >&2
    exit 1
fi
"$MAKE" install
# 核对运行库选项确实生效了：目标文件里的默认库标记必须是选定的那一个。
if [ "$CRT_FLAG" = "-MD" ]; then WANT_LIB=MSVCRT; else WANT_LIB=LIBCMT; fi
if ! dumpbin.exe -nologo -directives "$ROOT/third_party/ffmpeg/lib/libavutil.a" | grep -a -q "DEFAULTLIB:$WANT_LIB"; then
    echo "运行库选项 $CRT_FLAG 没有生效，请检查 build/ffmpeg-build.log" >&2
    exit 1
fi
echo "ffmpeg 静态库已安装到: $PREFIX_W（C 运行库 $CRT_FLAG）"
