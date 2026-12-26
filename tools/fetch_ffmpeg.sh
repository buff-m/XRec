#!/usr/bin/env bash
# 默认先试 GitHub，克隆失败再试 Gitee。设置 XREC_FFMPEG_MIRROR 可只用一个源。
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd -P)"
TAG="n7.1.5"
# 官方 GitHub 上 refs/tags/n7.1.5 的对象哈希（附注标签）
EXPECTED_TAG="eefb3654c445a9004712036be4ffb01a68b2c3e1"
DEST="$ROOT/build/ffmpeg-src"

fail() {
    echo "FFmpeg 获取失败：$*" >&2
    exit 1
}

case "${XREC_FFMPEG_MIRROR:-}" in
    '') mirrors=(github gitee) ;;
    github|gitee) mirrors=("$XREC_FFMPEG_MIRROR") ;;
    *) fail "XREC_FFMPEG_MIRROR 只支持 github 或 gitee，留空自动选择。" ;;
esac

verify_checkout() {
    local dir="$1" tag commit head
    # 指定 .git，避免在无 Git 的离线源码目录中向上找到 XRec 仓库。
    local verify=(git --no-replace-objects -C "$dir" --git-dir=.git rev-parse --verify)
    [[ -e "$dir/.git" ]] || fail "无法验证 $dir 的 Git 标签。若使用离线源码包，请跳过下载，按 docs/RELEASE.md 重新链接。"
    [[ -f "$dir/configure" && -f "$dir/libavcodec/mfenc.c" ]] || fail "$dir 中的源码不完整。"
    tag="$("${verify[@]}" "refs/tags/$TAG^{tag}")" || fail "无法读取 $TAG 的附注标签。"
    [[ "$tag" == "$EXPECTED_TAG" ]] || fail "$TAG 的标签哈希与官方记录不一致。"
    commit="$("${verify[@]}" "refs/tags/$TAG^{commit}")" || fail "无法读取 $TAG 对应的提交。"
    head="$("${verify[@]}" 'HEAD^{commit}')" || fail "无法读取当前提交。"
    [[ "$head" == "$commit" ]] || fail "$dir 当前检出的提交与 $TAG 不符。"
}

# 已有工作区可能含有构建脚本应用的补丁。只核实基线，不改写本地文件。
if [[ -e "$DEST" || -L "$DEST" ]]; then
    verify_checkout "$DEST"
    echo "FFmpeg 源码基线已核对为 $TAG，保留本地文件。"
    exit 0
fi

# 两次克隆使用各自的临时目录，只有校验成功后才放到构建脚本读取的位置。
mkdir -p "$ROOT/build"
stage="$(mktemp -d "$ROOT/build/.ffmpeg-fetch-XXXXXXXX")"
cleanup() {
    if [[ -d "$stage" && "$(cd "$stage" && pwd -P)" == "$ROOT/build/.ffmpeg-fetch-"???????? ]]; then
        rm -rf -- "$stage"
    fi
}
trap cleanup EXIT

for mirror in "${mirrors[@]}"; do
    case "$mirror" in
        github) url=https://github.com/FFmpeg/FFmpeg.git ;;
        gitee)  url=https://gitee.com/mirrors/FFmpeg.git ;;
    esac
    candidate="$stage/$mirror"
    # HTTP 速度持续低于每秒 1 字节超过 45 秒时，默认中止本次传输。只作用于 clone。
    if GIT_HTTP_LOW_SPEED_LIMIT="${GIT_HTTP_LOW_SPEED_LIMIT:-1}" \
       GIT_HTTP_LOW_SPEED_TIME="${GIT_HTTP_LOW_SPEED_TIME:-45}" \
       git clone --depth 1 --branch "$TAG" "$url" "$candidate"; then
        verify_checkout "$candidate"
        # 下载期间其他进程可能已经创建目标。既不覆盖，也不移入现有目录。
        mv -nT -- "$candidate" "$DEST"
        [[ ! -e "$candidate" ]] || fail "目标目录已存在，保留原文件。"
        echo "FFmpeg $TAG 源码就绪：$DEST"
        exit 0
    fi
done
fail "未能克隆 $TAG。请检查网络或设置 XREC_FFMPEG_MIRROR 后重试。"
