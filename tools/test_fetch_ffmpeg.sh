#!/usr/bin/env bash
# 只在 build/ 的临时副本里运行，模拟两个远端和标签查询，不连接网络。
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd -P)"
mkdir -p "$ROOT/build"
work="$(mktemp -d "$ROOT/build/ffmpeg fetch test.XXXXXXXX")"
mkdir "$work/bin"
export PATH="$work/bin:$PATH" GIT_ALLOW_PROTOCOL=file
unset GIT_HTTP_LOW_SPEED_LIMIT GIT_HTTP_LOW_SPEED_TIME
cat > "$work/bin/git" <<'FAKE_GIT'
#!/usr/bin/env bash
set -euo pipefail
if [[ $1 == clone ]]; then
    [[ $2 == --depth && $3 == 1 && $4 == --branch && $5 == n7.1.5 ]] || exit 2
    case "$6" in
        https://github.com/FFmpeg/FFmpeg.git) source=github ;;
        https://gitee.com/mirrors/FFmpeg.git) source=gitee ;;
        *) exit 2 ;;
    esac
    echo "$source" >> "$LOG"
    echo "${GIT_HTTP_LOW_SPEED_LIMIT-unset} ${GIT_HTTP_LOW_SPEED_TIME-unset}" >> "$LOG.http"
    # 模拟中断的克隆。即使生成了 configure，也不能让下次运行误认为有效。
    mkdir -p "$7"
    echo "$source" > "$7/configure"
    if [[ $MODE == fail || $MODE == fail-"$source" ]]; then exit 1; fi
    mkdir "$7/.git" "$7/libavcodec"
    echo original > "$7/libavcodec/mfenc.c"
    if [[ $MODE == race ]]; then
        mkdir "$DEST"
        echo private > "$DEST/existing"
    fi
    exit 0
fi
[[ " $* " == *" rev-parse "* ]] || exit 2
if [[ $MODE == normal && ( -v GIT_HTTP_LOW_SPEED_LIMIT || -v GIT_HTTP_LOW_SPEED_TIME ) ]]; then
    echo "下载超时配置不应影响本地标签检查。" >&2
    exit 2
fi
case "${!#}" in
    refs/tags/n7.1.5|refs/tags/n7.1.5^'{tag}')
        if [[ $MODE == missing-tag ]]; then exit 1; fi
        if [[ $MODE == bad-tag ]]; then echo wrong; else echo eefb3654c445a9004712036be4ffb01a68b2c3e1; fi ;;
    refs/tags/n7.1.5^'{commit}'|refs/tags/n7.1.5^'{}') echo 3a0867c2bfda4a4d4309ca1a8cbdc6175e67f587 ;;
    HEAD|HEAD^'{commit}')
        if [[ $MODE == bad-head ]]; then echo wrong; else echo 3a0867c2bfda4a4d4309ca1a8cbdc6175e67f587; fi ;;
    *) exit 2 ;;
esac
FAKE_GIT
chmod +x "$work/bin/git"

fixture() {
    dir="$work/$1"
    mkdir -p "$dir/tools" "$dir/build"
    cp "$ROOT/tools/fetch_ffmpeg.sh" "$dir/tools/"
    export LOG="$dir/attempts" DEST="$dir/build/ffmpeg-src"
}

run_fetch() {
    local result=ok
    : > "$LOG"
    : > "$LOG.http"
    MODE="$1" XREC_FFMPEG_MIRROR="$2" bash "$dir/tools/fetch_ffmpeg.sh" > "$dir/output" 2>&1 || result=error
    if [[ $result != "$3" || $(< "$LOG") != "$4" ]]; then
        cat "$dir/output" >&2
        echo "失败：$dir 模式 $1，实际结果 $result，尝试的源 $(< "$LOG")" >&2
        exit 1
    fi
    if compgen -G "$dir/build/.ffmpeg-fetch-*" > /dev/null; then
        echo "未清理临时克隆：$dir" >&2
        exit 1
    fi
}

fixture default
run_fetch normal '' ok github
[[ $(< "$LOG.http") == '1 45' ]] || { echo "默认低速阈值与等待时间不符：$(< "$LOG.http")" >&2; exit 1; }
[[ $(< "$DEST/configure") == github ]]
echo modified > "$DEST/libavcodec/mfenc.c"
run_fetch normal '' ok ''
for mode in bad-tag missing-tag bad-head; do
    run_fetch "$mode" '' error ''
    [[ $(< "$DEST/libavcodec/mfenc.c") == modified ]]
done

fixture fallback
run_fetch fail-github '' ok $'github\ngitee'
[[ $(< "$LOG.http") == $'1 45\n1 45' ]]
[[ $(< "$DEST/configure") == gitee ]]
fixture override
GIT_HTTP_LOW_SPEED_LIMIT=8 GIT_HTTP_LOW_SPEED_TIME=120 run_fetch custom github ok github
[[ $(< "$LOG.http") == '8 120' ]]
fixture override-time
GIT_HTTP_LOW_SPEED_TIME=0 run_fetch custom gitee ok gitee
[[ $(< "$LOG.http") == '1 0' ]]
for source in github gitee; do
    fixture "$source"
    run_fetch fail "$source" error "$source"
    [[ ! -e $DEST ]]
    run_fetch normal "$source" ok "$source"
done
fixture invalid
run_fetch normal unknown error ''
[[ ! -e $DEST ]]

for mode in fail bad-tag missing-tag bad-head; do
    fixture "$mode"
    attempts=github
    if [[ $mode == fail ]]; then attempts=$'github\ngitee'; fi
    run_fetch "$mode" '' error "$attempts"
    [[ ! -e $DEST ]]
    run_fetch normal '' ok github
done

fixture offline
mkdir "$DEST"
echo archive > "$DEST/configure"
run_fetch normal '' error ''
[[ $(< "$DEST/configure") == archive ]]
grep -Fq 'docs/RELEASE.md' "$dir/output"

fixture partial
mkdir "$DEST" "$DEST/.git"
echo private > "$DEST/existing"
run_fetch normal '' error ''
[[ $(< "$DEST/existing") == private ]]

fixture race
run_fetch race '' error github
[[ $(< "$DEST/existing") == private && ! -e $DEST/configure ]]
echo "FFmpeg 获取测试通过。已检查选源、停滞超时配置、回退、标签与提交、失败重试和原目录保护。"
