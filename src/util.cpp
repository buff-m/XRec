#include "util.h"

#include <dwmapi.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#pragma comment(lib, "dwmapi.lib")

namespace util {

int tickToCentiseconds(long long tick, int fps) {
    // 四舍五入：分子分母同乘 2 再加一个分母，全程整数运算
    return (int)((tick * 200 + fps) / (fps * 2));
}

bool buildTimeline(const unsigned* repeats, int count, int fps, FrameTime* out) {
    if (!repeats || !out || count <= 0 || fps <= 0) return false;
    long long tick = 0;
    for (int i = 0; i < count; ++i) {
        const unsigned held = repeats[i] ? repeats[i] : 1;  // 至少持续一个节拍
        const int start = tickToCentiseconds(tick, fps);
        out[i].pts = start;
        out[i].delay = tickToCentiseconds(tick + held, fps) - start;
        tick += held;
    }
    return true;
}

bool normalizeRegion(int x0, int y0, int x1, int y1, RECT bounds, int minSize, RECT* out) {
    if (!out) return false;
    int left = x0 < x1 ? x0 : x1;
    int right = x0 < x1 ? x1 : x0;
    int top = y0 < y1 ? y0 : y1;
    int bottom = y0 < y1 ? y1 : y0;
    if (left < bounds.left) left = bounds.left;
    if (top < bounds.top) top = bounds.top;
    if (right > bounds.right) right = bounds.right;
    if (bottom > bounds.bottom) bottom = bounds.bottom;
    if (right - left < minSize || bottom - top < minSize) return false;
    out->left = left;
    out->top = top;
    out->right = right;
    out->bottom = bottom;
    return true;
}

void scaledSize(int width, int height, int percent, int* outWidth, int* outHeight) {
    if (percent <= 0) percent = 100;
    const int w = (width * percent + 50) / 100;
    const int h = (height * percent + 50) / 100;
    *outWidth = w > 0 ? w : 1;
    *outHeight = h > 0 ? h : 1;
}

// ---- 界面逻辑 ----

namespace {

// 把矩形夹到位图范围内后，用一种预乘 BGRA 颜色填满
void fillRect32(unsigned char* bgra, int width, int height, RECT rect, unsigned char b,
                unsigned char g, unsigned char r, unsigned char alpha) {
    if (rect.left < 0) rect.left = 0;
    if (rect.top < 0) rect.top = 0;
    if (rect.right > width) rect.right = width;
    if (rect.bottom > height) rect.bottom = height;
    for (int y = rect.top; y < rect.bottom; ++y) {
        unsigned char* pixel = bgra + ((size_t)y * width + rect.left) * 4;
        for (int x = rect.left; x < rect.right; ++x, pixel += 4) {
            pixel[0] = b;
            pixel[1] = g;
            pixel[2] = r;
            pixel[3] = alpha;
        }
    }
}

RECT inflated(RECT rect, int by) {
    rect.left -= by;
    rect.top -= by;
    rect.right += by;
    rect.bottom += by;
    return rect;
}

// 只画 rect 外侧 by 像素宽的一圈（选区边框的蓝色），不动 rect 内部
void frameRect32(unsigned char* bgra, int width, int height, RECT rect, int by, unsigned char b,
                 unsigned char g, unsigned char r) {
    const RECT outer = inflated(rect, by);
    fillRect32(bgra, width, height, RECT{outer.left, outer.top, outer.right, rect.top}, b, g, r, 255);
    fillRect32(bgra, width, height, RECT{outer.left, rect.bottom, outer.right, outer.bottom}, b, g, r, 255);
    fillRect32(bgra, width, height, RECT{outer.left, rect.top, rect.left, rect.bottom}, b, g, r, 255);
    fillRect32(bgra, width, height, RECT{rect.right, rect.top, outer.right, rect.bottom}, b, g, r, 255);
}

// 虚线上的一个点：(x + y) 每 8 个像素里前 4 个画成 line 这个颜色，后 4 个是遮罩底色
void dashPixel(unsigned char* bgra, int width, int height, int x, int y, unsigned char maskAlpha, COLORREF line) {
    if (x < 0 || y < 0 || x >= width || y >= height) return;
    unsigned char* pixel = bgra + ((size_t)y * width + x) * 4;
    if (((x + y) & 7) < 4) {
        pixel[0] = GetBValue(line);
        pixel[1] = GetGValue(line);
        pixel[2] = GetRValue(line);
        pixel[3] = 255;
    } else {
        pixel[0] = 0;
        pixel[1] = 0;
        pixel[2] = 0;
        pixel[3] = maskAlpha;
    }
}

void dashBorder(unsigned char* bgra, int width, int height, RECT rect, unsigned char maskAlpha, COLORREF line) {
    // 紧贴 rect 外侧的一圈：横边从 left-1 到 right，竖边从 top-1 到 bottom
    for (int x = rect.left - 1; x <= rect.right; ++x) {
        dashPixel(bgra, width, height, x, rect.top - 1, maskAlpha, line);
        dashPixel(bgra, width, height, x, rect.bottom, maskAlpha, line);
    }
    for (int y = rect.top; y < rect.bottom; ++y) {
        dashPixel(bgra, width, height, rect.left - 1, y, maskAlpha, line);
        dashPixel(bgra, width, height, rect.right, y, maskAlpha, line);
    }
}

// 每种（DPI、字号、粗细、灰度抗锯齿）只建一份界面字体，留着反复用。pixels 为 0 表示系统消息字体自己的字号。
// 24 个槽够多块缩放比例不同的显示器加上白板文字框的灰度字体同时用
constexpr int kFontCache = 24;
struct CachedFont {
    UINT dpi;
    int pixels;
    bool bold;
    bool grayscale;
    HFONT font;
};
CachedFont g_fonts[kFontCache] = {};
int g_fontCount = 0;
int g_fontOldest = 0;  // 缓存满了以后，下一个被顶掉的位置

}  // namespace

void clearOverlay(unsigned char* bgra, int width, int height, bool masked) {
    fillRect32(bgra, width, height, RECT{0, 0, width, height}, 0, 0, 0,
               masked ? kOverlayAlpha : kOverlayClear);
}

void paintOverlay(unsigned char* bgra, int width, int height, bool masked, const RECT* previous,
                  const RECT* current, bool dashed, COLORREF line, int restore) {
    const unsigned char maskAlpha = masked ? kOverlayAlpha : kOverlayClear;
    // 连同旧边框（以及画在它外面的取景框）一起恢复成遮罩底色
    if (previous) fillRect32(bgra, width, height, inflated(*previous, restore), 0, 0, 0, maskAlpha);
    if (!current) return;
    if (dashed) {
        dashBorder(bgra, width, height, *current, maskAlpha, line);
    } else {
        frameRect32(bgra, width, height, *current, kOverlayBorder, GetBValue(line), GetGValue(line), GetRValue(line));
    }
    fillRect32(bgra, width, height, *current, 0, 0, 0, kOverlayClear);  // 选区内部：透明
}

bool actionEnabled(State state, Action action) {
    switch (action) {
        case Action::SelectAndRecord:
            return state == State::Idle || state == State::Preview;
        case Action::Stop:
            return state == State::Recording || state == State::Paused;
        case Action::Discard:
            return state == State::Recording || state == State::Paused || state == State::Failed;
        case Action::Retry:
            return state == State::Failed;
        case Action::CopyLast:
        case Action::PreviewLast:
            return state == State::Idle || state == State::Preview;
    }
    return false;
}

HotkeyAction hotkeyAction(State state) {
    switch (state) {
        case State::Idle:
        case State::Preview:
            return HotkeyAction::OpenSelector;
        case State::Selecting:
            return HotkeyAction::CancelSelector;
        case State::Countdown:
            return HotkeyAction::CancelCountdown;  // 倒计时：取消，带着选区回到选区器
        case State::Recording:
        case State::Paused:
            return HotkeyAction::StopRecording;  // 暂停中再按热键是结束，不是继续
        default:  // 编码中、等待另存为、失败待重试：忽略，不打断也不丢掉当前结果
            return HotkeyAction::None;
    }
}

ExitRule exitRule(State state) {
    switch (state) {
        case State::Recording:  // 录制中：确认后丢弃
        case State::Paused:     // 暂停：画面还没保存，同样确认后丢弃
        case State::Failed:     // 失败待重试：确认丢弃
            return ExitRule::ConfirmDiscard;
        case State::Encoding:
            return ExitRule::Refused;  // 正在生成，拒绝退出
        default:
            return ExitRule::Allowed;
    }
}

// ---- 视频 ----

bool canPause(State state, Kind kind) {
    // GIF 和视频都能暂停（录制辅助设计文档 5.2）。两种同一套状态，参数留着只是让调用处读起来顺
    (void)kind;
    return state == State::Recording || state == State::Paused;
}

ULONGLONG elapsedExcludingPauses(ULONGLONG started, ULONGLONG pausedTotal, ULONGLONG pausedSince, ULONGLONG now) {
    if (now <= started) return 0;
    const ULONGLONG elapsed = now - started;
    ULONGLONG total = pausedTotal;
    if (pausedSince > started) {
        // 现在正暂停着：算到暂停开始的那一刻为止
        total += now > pausedSince ? now - pausedSince : 0;
    }
    return elapsed > total ? elapsed - total : 0;
}

void videoSize(int width, int height, int percent, int* outWidth, int* outHeight) {
    scaledSize(width, height, percent, outWidth, outHeight);
    // H.264 的 4:2:0 采样要求每边是偶数：向下取偶。1×1 缩出来是 0×0，调用方要自己判
    *outWidth &= ~1;
    *outHeight &= ~1;
}

VideoRate presetRate(int quality, int width, int height, int fps) {
    // 每像素比特，单位是 1/100 bit：体积小 0.05、平衡 0.08、画质高 0.12、极高 0.20。
    // 0 是「自定义」（走 customRate），不认识的档位一律按「平衡」
    int bitsHundredths = 8;
    if (quality == kQualitySmall) bitsHundredths = 5;
    else if (quality == kQualityHigh) bitsHundredths = 12;
    else if (quality == kQualityUltra) bitsHundredths = 20;
    // 中间量按 64 位算：0x7ffe × 0x7ffe × 30 × 20 已经超出 int
    const long long w = width < 1 ? 1 : (width > 0x7fff ? 0x7fff : width);
    const long long h = height < 1 ? 1 : (height > 0x7fff ? 0x7fff : height);
    const long long rate = fps < 1 ? 1 : (fps > 0x7fff ? 0x7fff : fps);
    long long bitrate = w * h * rate * bitsHundredths / 100;
    if (bitrate < 400000) bitrate = 400000;  // 小画面别压得太惨
    if (bitrate > 1000000000) bitrate = 1000000000;
    VideoRate out;  // gopSeconds 的默认值就是 2
    out.bitrate = (int)bitrate;
    out.maxBitrate = (int)(bitrate * 3 / 2);  // 上限是目标的 1.5 倍（整数运算，向下取整）
    return out;
}

VideoRate customRate(int width, int height, int fps, int bitrateKbps, int maxBitrateKbps, int gopSeconds) {
    VideoRate out;
    // 目标码率：填了合法的 kbit/s（500–50000）就用它，没填或越界按「平衡」那一档换算
    if (bitrateKbps >= 500 && bitrateKbps <= 50000) {
        out.bitrate = bitrateKbps * 1000;
    } else {
        out.bitrate = presetRate(kQualityBalanced, width, height, fps).bitrate;
    }
    // 上限：不小于目标、又不超过 100000 kbit/s 时用填的值，不然按目标的 1.5 倍。
    // 按 bit/s 比，不按 kbit/s：目标码率来自预设时不是整千（4147200），4147 kbit/s 换过去是 4147000，小于目标，
    // 照 kbit/s 比会放过去，videnc 那头就判「视频参数无效」
    if ((long long)maxBitrateKbps * 1000 >= out.bitrate && maxBitrateKbps <= 100000) {
        out.maxBitrate = maxBitrateKbps * 1000;
    } else {
        out.maxBitrate = out.bitrate * 3 / 2;
    }
    // 关键帧间隔 1–10 秒，越界按默认的 2 秒
    out.gopSeconds = (gopSeconds >= 1 && gopSeconds <= 10) ? gopSeconds : 2;
    return out;
}

long long framesToFill(long long previousTick, long long tick, int fps) {
    if (tick <= previousTick || fps <= 0) return 0;
    // 抓帧停顿留下的空缺按节拍间隔补上，最多补 2 秒：更长的停顿多半是系统卡了，
    // 补出来的帧全是同一个画面，宁可让画面停一拍
    const long long missing = tick - previousTick - 1;
    return missing <= 2 * (long long)fps ? missing : 0;
}

void formatSize(unsigned long long bytes, wchar_t* text, size_t textChars) {
    if (!text || textChars == 0) return;
    const unsigned long long kb = 1024;
    const unsigned long long mb = kb * 1024;
    const unsigned long long gb = mb * 1024;
    // 用整数算出「十分位」，避免为了 %.1f 链入浮点格式化代码
    if (bytes < kb) {
        _snwprintf_s(text, textChars, _TRUNCATE, L"%llu B", bytes);
    } else {
        const unsigned long long unit = bytes < mb ? kb : (bytes < gb ? mb : gb);
        const wchar_t* const suffix = bytes < mb ? L"KB" : (bytes < gb ? L"MB" : L"GB");
        const unsigned long long tenths = (bytes * 10 + unit / 2) / unit;
        _snwprintf_s(text, textChars, _TRUNCATE, L"%llu.%llu %s", tenths / 10, tenths % 10, suffix);
    }
}

void formatDuration(long long milliseconds, wchar_t* text, size_t textChars) {
    if (!text || textChars == 0) return;
    const long long totalSeconds = (milliseconds + 500) / 1000;
    if (totalSeconds < 3600) {
        _snwprintf_s(text, textChars, _TRUNCATE, L"%02lld:%02lld", totalSeconds / 60, totalSeconds % 60);
    } else {  // 到了一小时：「时:分:秒」，小时不补零
        _snwprintf_s(text, textChars, _TRUNCATE, L"%lld:%02lld:%02lld", totalSeconds / 3600,
                     totalSeconds / 60 % 60, totalSeconds % 60);
    }
}

// ---- 播放器的状态机 ----

namespace {

// 一帧比该显示的时刻晚了这么多个毫秒，就算解码跟不上：把起点挪到它上面
constexpr long long kPlaybackLateMs = 40;

}  // namespace

void playbackOpen(Playback* p, double duration) {
    if (!p) return;
    *p = Playback();
    // NaN 和负数都比不了大小：过不了下面这一句的都按 0 算
    if (duration > 0) p->duration = duration;
}

double playbackPosition(const Playback* p, long long nowMs) {
    if (!p->playing) return p->position;
    double at = p->position + (double)(nowMs - p->clockMs) * p->speed / 1000;
    if (p->step > 0 && at > p->shown + p->step) at = p->shown + p->step;
    return at;
}

long long playbackDueMs(const Playback* p, double frame) {
    // 四舍五入到毫秒：直接截断的话 10.04 − 10 算出来是 39.999…，成了 39
    const double ms = (frame - p->position) * 1000 / p->speed;
    return p->clockMs + (long long)(ms >= 0 ? ms + 0.5 : ms - 0.5);
}

void playbackShown(Playback* p, long long nowMs, double frame) {
    // 一帧接一帧才拿来估；差得更多的中间跳过了（跳转过来、或者时钟追上了画面）
    const double gap = frame - p->shown;
    if (gap > 0 && gap <= 0.5) p->step = gap;
    if (p->playing && nowMs - playbackDueMs(p, frame) > kPlaybackLateMs) {
        p->position = frame;
        p->clockMs = nowMs;
    }
    p->shown = frame;
}

bool playbackToggle(Playback* p, long long nowMs) {
    if (p->playing) {
        playbackPause(p, nowMs);
        return false;
    }
    const bool restart = p->ended;
    if (restart) {
        p->ended = false;
        p->position = 0;
    }
    p->clockMs = nowMs;
    p->playing = true;
    return restart;
}

void playbackPause(Playback* p, long long nowMs) {
    p->position = playbackPosition(p, nowMs);
    p->playing = false;
}

double playbackSeek(Playback* p, double target, long long nowMs) {
    // NaN 和谁比都是假：过不了第一句的（负数、NaN）按开头算
    if (!(target > 0)) target = 0;
    if (p->duration > 0 && target > p->duration) target = p->duration;
    p->position = target;
    p->clockMs = nowMs;
    p->ended = false;
    p->shown = target;  // 接下来画面就是这一帧：时间从目标起算，不等它解出来
    p->step = 0;        // 它停多久要等再下一帧来了才知道
    return target;
}

void playbackSetSpeed(Playback* p, double speed, long long nowMs) {
    if (!(speed > 0)) speed = 1;
    p->position = playbackPosition(p, nowMs);
    p->clockMs = nowMs;
    p->speed = speed;
}

bool playbackPastEnd(const Playback* p, long long nowMs, bool noMoreFrames) {
    if (!p->playing || !noMoreFrames) return false;
    // 画面上这一帧该停多久：知道帧的间隔就停一帧；不知道（只有这一帧）就停到文件写的时长
    const double hold = p->step > 0 ? p->step : (p->duration > p->shown ? p->duration - p->shown : 0);
    return playbackPosition(p, nowMs) >= p->shown + hold - 1e-9;
}

void playbackFinish(Playback* p) {
    p->playing = false;
    p->ended = true;
    p->position = p->duration > 0 ? p->duration : p->shown;
}

bool playbackSeekDue(long long lastSeekMs, long long nowMs) {
    return nowMs - lastSeekMs >= 100;
}

bool playbackFollow(Playback* p, long long nowMs, double audioSeconds) {
    // NaN 和谁比都是假：过不了第一句的（不是播放中、没有声音）都不动
    if (!p->playing || !(audioSeconds >= 0)) return false;
    const double difference = audioSeconds - playbackPosition(p, nowMs);
    if (difference < kPlaybackLateMs / 1000.0 && difference > -kPlaybackLateMs / 1000.0) return false;
    p->position = audioSeconds;
    p->clockMs = nowMs;
    return true;
}

long long audioPacketStart(bool seen, long long end, double measured) {
    // 量到的不是数（调用方算错了）：接着上一个包；这一路还没来过包就放在开头
    if (!(measured == measured)) return seen ? end : 0;
    if (!seen) return llround(measured);
    // 差不到 kAudioSnapFrames 就算连着的
    const double gap = measured - (double)end;
    return gap >= -(double)kAudioSnapFrames && gap <= (double)kAudioSnapFrames ? end : llround(measured);
}

int placeAudio(float* out, int channels, const float* packet, long long start, int frames, long long pos,
               long long to, int* used) {
    if (used) *used = 0;
    if (!out || !packet || channels <= 0 || frames <= 0 || to <= pos) return 0;
    int drop = 0;  // 包里丢掉的和用掉的
    if (start + frames <= pos) {  // 整包都在前面
        if (used) *used = frames;
        return 0;
    }
    if (start < pos) {  // 重叠：丢掉包的前 (pos - start) 帧
        drop = (int)(pos - start);
        start = pos;
    }
    long long at = pos;
    if (start > pos) {  // 补静音
        at = start < to ? start : to;
        memset(out, 0, (size_t)(at - pos) * channels * sizeof(float));
        if (at < start) return (int)(at - pos);  // 这一段全是静音，包还轮不到
    }
    long long count = to - at;
    if (count > frames - drop) count = frames - drop;
    memcpy(out + (size_t)(at - pos) * channels, packet + (size_t)drop * channels,
           (size_t)count * channels * sizeof(float));
    if (used) *used = (int)(drop + count);
    return (int)(at + count - pos);
}

int placeSoundPacket(float* out, int channels, SoundPacket& packet, long long pos, long long to) {
    int used = 0;
    const int advanced = placeAudio(out, channels, packet.data, packet.start, packet.frames, pos, to, &used);
    packet.data += (size_t)used * channels;
    packet.start += used;
    packet.frames -= used;
    return advanced;
}

void mixAudio(short* out, const float* const* tracks, int trackCount, int channels, int frames) {
    if (!out || frames <= 0 || channels <= 0) return;
    if (!tracks || trackCount <= 0) {
        memset(out, 0, (size_t)frames * channels * sizeof(short));
        return;
    }
    const size_t count = (size_t)frames * channels;
    for (size_t i = 0; i < count; ++i) {
        double sum = 0;
        for (int t = 0; t < trackCount; ++t) {
            if (tracks[t]) sum += tracks[t][i];
        }
        // 超出 ±1 的夹住；四舍五入：正的加 0.5、负的减 0.5 再截断
        const double clipped = sum < -1.0 ? -1.0 : (sum > 1.0 ? 1.0 : sum);
        out[i] = (short)(clipped * 32767.0 + (clipped >= 0 ? 0.5 : -0.5));
    }
}

void fitInside(int width, int height, int maxWidth, int maxHeight, int* outWidth, int* outHeight) {
    if (width < 1) width = 1;
    if (height < 1) height = 1;
    if (maxWidth < 1) maxWidth = 1;
    if (maxHeight < 1) maxHeight = 1;
    int scale = 1000;
    if (width > maxWidth || height > maxHeight) {
        scale = maxWidth * 1000 / width;
        const int byHeight = maxHeight * 1000 / height;
        if (byHeight < scale) scale = byHeight;
        if (scale < 1) scale = 1;
    }
    int fittedWidth = width * scale / 1000;
    int fittedHeight = height * scale / 1000;
    if (fittedWidth < 1) fittedWidth = 1;
    if (fittedHeight < 1) fittedHeight = 1;
    if (outWidth) *outWidth = fittedWidth;
    if (outHeight) *outHeight = fittedHeight;
}

void fitArea(int width, int height, int boxWidth, int boxHeight, int* outWidth, int* outHeight) {
    if (width < 1) width = 1;
    if (height < 1) height = 1;
    if (boxWidth < 1) boxWidth = 1;
    if (boxHeight < 1) boxHeight = 1;
    int fittedWidth = width;
    int fittedHeight = height;
    // 缩放比取两条边里较小的那个：哪条边先到头就按它缩，另一条边按比例跟着
    if ((long long)boxWidth * height <= (long long)boxHeight * width) {
        fittedWidth = boxWidth;
        fittedHeight = MulDiv(height, boxWidth, width);
    } else {
        fittedWidth = MulDiv(width, boxHeight, height);
        fittedHeight = boxHeight;
    }
    // 差不到 1 像素的不算缩放：原样显示（1:1 的画面走原样拷贝，也不被重采样弄糊）
    const int widthDiff = fittedWidth > width ? fittedWidth - width : width - fittedWidth;
    const int heightDiff = fittedHeight > height ? fittedHeight - height : height - fittedHeight;
    if (widthDiff <= 1 && heightDiff <= 1) {
        fittedWidth = width;
        fittedHeight = height;
    }
    if (outWidth) *outWidth = fittedWidth;
    if (outHeight) *outHeight = fittedHeight;
}

// ---- 选区器的纯逻辑 ----

bool pickRegion(const RECT* candidates, int count, POINT cursor, bool onDesktop, RECT screen,
                RECT monitor, int minSize, RECT* out) {
    if (!out) return false;
    for (int i = 0; !onDesktop && candidates && i < count; ++i) {
        const RECT& candidate = candidates[i];
        if (cursor.x < candidate.left || cursor.x >= candidate.right || cursor.y < candidate.top ||
            cursor.y >= candidate.bottom) {
            continue;
        }
        // 夹取后太小的窗口（例如只露出一条边）忽略，看下一个
        if (normalizeRegion(candidate.left, candidate.top, candidate.right, candidate.bottom, screen, minSize,
                            out)) {
            return true;
        }
    }
    // 桌面、任务栏，或者没有合适的窗口：整个显示器
    return normalizeRegion(monitor.left, monitor.top, monitor.right, monitor.bottom, screen, minSize, out);
}

POINT placeControlBlock(RECT selection, int blockW, int blockH, int margin, RECT bounds) {
    POINT position = {selection.right - blockW - margin, selection.bottom - blockH - margin};
    if (position.x + blockW > bounds.right) position.x = bounds.right - blockW;
    if (position.y + blockH > bounds.bottom) position.y = bounds.bottom - blockH;
    if (position.x < bounds.left) position.x = bounds.left;
    if (position.y < bounds.top) position.y = bounds.top;
    return position;
}

int viewfinderCorners(RECT selection, int arm, int width, RECT out[4]) {
    if (!out) return 0;
    const long wide = selection.right - selection.left;
    const long tall = selection.bottom - selection.top;
    // 有一条边短于臂长的 3 倍：四个角会叠到一起，放不下
    if (arm <= 0 || wide < arm * 3 || tall < arm * 3) return 0;
    const RECT corners[4] = {
        RECT{selection.left - width, selection.top - width, selection.left - width + arm, selection.top - width + arm},
        RECT{selection.right + width - arm, selection.top - width, selection.right + width,
             selection.top - width + arm},
        RECT{selection.right + width - arm, selection.bottom + width - arm, selection.right + width,
             selection.bottom + width},
        RECT{selection.left - width, selection.bottom + width - arm, selection.left - width + arm,
             selection.bottom + width},
    };
    for (int i = 0; i < 4; ++i) out[i] = corners[i];
    return 4;
}

void pauseBars(RECT box, RECT* first, RECT* second) {
    // 96 DPI 时方框 9 像素宽：3、3、3。除不尽多出来的那一像素分给竖条（4、3、4），比分给留白（3、5、3）匀称
    const int bar = (box.right - box.left + 1) / 3;
    if (first) *first = RECT{box.left, box.top, box.left + bar, box.bottom};
    if (second) *second = RECT{box.right - bar, box.top, box.right, box.bottom};
}

int edgesUnderCursor(RECT selection, POINT cursor, int tolerance) {
    if (tolerance < 0) tolerance = 0;
    // 沿着这条边要落在两端各外伸 tolerance 的范围之内
    if (cursor.x < selection.left - tolerance || cursor.x > selection.right + tolerance ||
        cursor.y < selection.top - tolerance || cursor.y > selection.bottom + tolerance) {
        return 0;
    }
    int edges = 0;
    // 左右两条边离得开：各看各的。挤在一起（宽度不到两个 tolerance）：只算离得近的那一条
    if (selection.right - selection.left > tolerance * 2) {
        if (cursor.x - selection.left <= tolerance) edges |= kEdgeLeft;
        if (selection.right - cursor.x <= tolerance) edges |= kEdgeRight;
    } else {
        edges |= cursor.x - selection.left <= selection.right - cursor.x ? kEdgeLeft : kEdgeRight;
    }
    if (selection.bottom - selection.top > tolerance * 2) {
        if (cursor.y - selection.top <= tolerance) edges |= kEdgeTop;
        if (selection.bottom - cursor.y <= tolerance) edges |= kEdgeBottom;
    } else {
        edges |= cursor.y - selection.top <= selection.bottom - cursor.y ? kEdgeTop : kEdgeBottom;
    }
    return edges;
}

RECT resizeRegion(RECT selection, int edges, POINT delta, RECT bounds, int minSize) {
    RECT out = selection;
    if (edges & kEdgeLeft) out.left += delta.x;
    if (edges & kEdgeTop) out.top += delta.y;
    if (edges & kEdgeRight) out.right += delta.x;
    if (edges & kEdgeBottom) out.bottom += delta.y;
    if (out.left < bounds.left) out.left = bounds.left;
    if (out.top < bounds.top) out.top = bounds.top;
    if (out.right > bounds.right) out.right = bounds.right;
    if (out.bottom > bounds.bottom) out.bottom = bounds.bottom;
    // 被拖的边拖过了头（穿过了对面的边，或者被范围的边挡住了）：停在不小于 minSize 的地方，对面的边不动
    if (out.right - out.left < minSize) {
        if (edges & kEdgeLeft) out.left = out.right - minSize;
        else out.right = out.left + minSize;
    }
    if (out.bottom - out.top < minSize) {
        if (edges & kEdgeTop) out.top = out.bottom - minSize;
        else out.bottom = out.top + minSize;
    }
    return out;
}

const wchar_t* resizeCursor(int edges) {
    const bool sideways = (edges & (kEdgeLeft | kEdgeRight)) != 0;
    const bool upright = (edges & (kEdgeTop | kEdgeBottom)) != 0;
    if (sideways && upright) {
        // 左上、右下两个角在「从左上到右下」的斜线上，另外两个角方向相反
        const bool descending = ((edges & kEdgeLeft) && (edges & kEdgeTop)) ||
                                ((edges & kEdgeRight) && (edges & kEdgeBottom));
        return descending ? IDC_SIZENWSE : IDC_SIZENESW;
    }
    return upright ? IDC_SIZENS : IDC_SIZEWE;
}

bool isDesktopClass(const wchar_t* className) {
    return !wcscmp(className, L"Progman") || !wcscmp(className, L"WorkerW") ||
           !wcscmp(className, L"Shell_TrayWnd") || !wcscmp(className, L"Shell_SecondaryTrayWnd");
}

bool isAuxiliaryClass(const wchar_t* className) {
    return !wcscmp(className, L"tooltips_class32") || !wcscmp(className, L"SysShadow");
}

// ---- 输出文件 ----

bool buildOutputPath(const wchar_t* directory, const SYSTEMTIME& now, const wchar_t* extension,
                     wchar_t* path, size_t pathChars, const wchar_t* prefix) {
    if (!directory || !directory[0] || !extension || !extension[0] || !prefix || !prefix[0]) return false;
    if (!path || pathChars < 16) return false;
    const size_t length = wcslen(directory);
    if (length >= MAX_PATH - 40) return false;
    wchar_t base[MAX_PATH] = {};
    // 去掉结尾的反斜杠（盘符根目录的留着，例如 C:\）
    size_t end = length;
    while (end > 1 && directory[end - 1] == L'\\') --end;
    wcsncpy(base, directory, end);
    base[end] = 0;
    const unsigned year = now.wYear, month = now.wMonth, day = now.wDay;
    const unsigned hour = now.wHour, minute = now.wMinute, second = now.wSecond;
    for (int attempt = 1; attempt <= 999; ++attempt) {
        wchar_t name[64] = {};
        if (attempt == 1) {
            _snwprintf_s(name, 64, _TRUNCATE, L"%ls_%04u%02u%02u_%02u%02u%02u.%ls", prefix, year, month, day, hour,
                         minute, second, extension);
        } else {
            _snwprintf_s(name, 64, _TRUNCATE, L"%ls_%04u%02u%02u_%02u%02u%02u_%d.%ls", prefix, year, month, day, hour,
                         minute, second, attempt, extension);
        }
        if (_snwprintf_s(path, pathChars, _TRUNCATE, L"%ls\\%ls", base, name) < 0) return false;
        if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) return true;  // 这个名字还没人用
    }
    return false;
}

bool ensureDirectory(const wchar_t* directory) {
    const DWORD attributes = GetFileAttributesW(directory);
    if (attributes != INVALID_FILE_ATTRIBUTES) return (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    if (CreateDirectoryW(directory, nullptr)) return true;
    // 没建成。多半是别的进程刚好建了（ERROR_ALREADY_EXISTS）：是目录才算成功，同名的是文件不算
    const DWORD existing = GetFileAttributesW(directory);
    return existing != INVALID_FILE_ATTRIBUTES && (existing & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool canCreateFile(const wchar_t* path) {
    const HANDLE file =
        CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    CloseHandle(file);
    DeleteFileW(path);
    return true;
}

// ---- 系统相关的小工具 ----

namespace {

wchar_t g_logPath[MAX_PATH + 1] = {};

}  // namespace

void logOpen() {
    if (g_logPath[0]) return;
    wchar_t localAppData[MAX_PATH + 1] = {};
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, MAX_PATH + 1);
    if (length == 0 || length > MAX_PATH + 1) return;
    wchar_t directory[MAX_PATH + 1] = {};
    _snwprintf_s(directory, MAX_PATH + 1, _TRUNCATE, L"%ls\\XRec", localAppData);
    CreateDirectoryW(directory, nullptr);
    _snwprintf_s(g_logPath, MAX_PATH + 1, _TRUNCATE, L"%ls\\log.txt", directory);

    // 旧日志过大就清掉，免得无限增长
    HANDLE file = CreateFileW(g_logPath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                              OPEN_EXISTING, 0, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        LARGE_INTEGER size = {};
        const bool oversized = GetFileSizeEx(file, &size) && size.QuadPart > 1024 * 1024;
        CloseHandle(file);
        if (oversized) DeleteFileW(g_logPath);
    }
}

void logPrint(const char* line) {
    if (!g_logPath[0] || !line) return;
    // FILE_APPEND_DATA：多个线程同时写也各自是完整的一行
    HANDLE file = CreateFileW(g_logPath, FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(file, line, (DWORD)strlen(line), &written, nullptr);
    WriteFile(file, "\r\n", 2, &written, nullptr);
    CloseHandle(file);
}

const wchar_t* logPath() {
    return g_logPath;
}

bool primaryMonitorRect(RECT* rect) {
    if (!rect) return false;
    MONITORINFO info = {};
    info.cbSize = sizeof(info);
    const POINT origin = {0, 0};  // 主显示器的左上角恒为 (0,0)
    if (!GetMonitorInfoW(MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY), &info)) return false;
    *rect = info.rcMonitor;
    return true;
}

bool monitorFromRect(RECT rect, MONITORINFO* info) {
    if (!info) return false;
    info->cbSize = sizeof(MONITORINFO);
    return GetMonitorInfoW(MonitorFromRect(&rect, MONITOR_DEFAULTTONEAREST), info) != FALSE;
}

bool monitorRectAt(POINT point, RECT* rect) {
    if (!rect) return false;
    MONITORINFO info = {};
    info.cbSize = sizeof(MONITORINFO);
    if (!GetMonitorInfoW(MonitorFromPoint(point, MONITOR_DEFAULTTONEAREST), &info)) return false;
    *rect = info.rcMonitor;
    return true;
}

bool setCaptureExcluded(HWND window, bool excluded) {
    if (!window) return false;
    using SetAffinity = BOOL(WINAPI*)(HWND, DWORD);
    const HMODULE user32 = GetModuleHandleW(L"user32.dll");
    const SetAffinity setAffinity =
        user32 ? (SetAffinity)GetProcAddress(user32, "SetWindowDisplayAffinity") : nullptr;
    // 0x11 = WDA_EXCLUDEFROMCAPTURE（Win10 2004 起才有），0 = WDA_NONE
    return setAffinity && setAffinity(window, excluded ? 0x11u : 0u);
}

bool excludeFromCapture(HWND window) {
    return setCaptureExcluded(window, true);
}

bool captureExclusionSupported() {
    // 用系统自带的 STATIC 类建一个不显示的小窗口试，试完就销毁（同 ui_smoke 里的探测）
    const HWND probe = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr,
                                        GetModuleHandleW(nullptr), nullptr);
    if (!probe) return false;
    const bool supported = setCaptureExcluded(probe, true);
    setCaptureExcluded(probe, false);
    DestroyWindow(probe);
    return supported;
}

void waitCaptureAffinityApplied() {
    // 连续等待两次桌面合成刷新（60Hz 下约 16–33ms），确保属性切换或显隐已提交到合成表面
    DwmFlush();
    DwmFlush();
}

void utf8ToWide(const char* utf8, wchar_t* text, size_t textChars) {
    if (!text || textChars == 0) return;
    if (!utf8 || !MultiByteToWideChar(CP_UTF8, 0, utf8, -1, text, (int)textChars)) text[0] = 0;
    text[textChars - 1] = 0;
}

long long lastInputTick() {
    LASTINPUTINFO info = {};
    info.cbSize = sizeof(info);
    if (!GetLastInputInfo(&info)) return 0;
    // dwTime 是 32 位的 GetTickCount，运行久了会回绕。先算「距今多久」（减法对回绕是安全的），
    // 再换算到 64 位时钟上
    const long long idle = (long long)(GetTickCount() - info.dwTime);
    const long long now = (long long)GetTickCount64();
    return now > idle ? now - idle : 0;
}

bool closedWithoutUserInput(long long openedInput, long long closedInput) {
    return openedInput > 0 && closedInput == openedInput;
}

bool messageFontLogic(LOGFONTW* logic) {
    NONCLIENTMETRICSW metrics = {};
    metrics.cbSize = sizeof(metrics);
    if (!SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0)) return false;
    *logic = metrics.lfMessageFont;
    return true;
}

HFONT messageFont(UINT dpi) { return messageFont(dpi, 0, false); }

HFONT messageFont(UINT dpi, int pixels, bool bold, bool grayscale) {
    for (int i = 0; i < g_fontCount; ++i) {
        if (g_fonts[i].dpi == dpi && g_fonts[i].pixels == pixels && g_fonts[i].bold == bold &&
            g_fonts[i].grayscale == grayscale) {
            return g_fonts[i].font;
        }
    }
    LOGFONTW logic = {};
    if (!messageFontLogic(&logic)) return nullptr;
    if (pixels > 0) {
        logic.lfHeight = -MulDiv(pixels, (int)dpi, 96);  // 指定了字号：按窗口 DPI 换成像素高度
    } else {
        // 取到的是系统 DPI 下的字号，换算到窗口所在的那块显示器
        const UINT systemDpi = GetDpiForSystem();
        if (systemDpi) logic.lfHeight = MulDiv(logic.lfHeight, (int)dpi, (int)systemDpi);
    }
    if (bold) logic.lfWeight = FW_BOLD;
    if (grayscale) logic.lfQuality = ANTIALIASED_QUALITY;
    HFONT font = CreateFontIndirectW(&logic);
    if (font) {
        // 缓存满了（用了 24 种以上组合，极少见）就顶掉最早放进去的那个，不白白漏一份字体。
        // 顶掉的那份要是还挂在控件上（WM_SETFONT），控件之后只能用默认字体画字，所以缓存给得比较宽
        int slot = g_fontCount;
        if (slot < kFontCache) {
            ++g_fontCount;
        } else {
            slot = g_fontOldest;
            g_fontOldest = (g_fontOldest + 1) % kFontCache;
            if (g_fonts[slot].font) DeleteObject(g_fonts[slot].font);
        }
        g_fonts[slot].dpi = dpi;
        g_fonts[slot].pixels = pixels;
        g_fonts[slot].bold = bold;
        g_fonts[slot].grayscale = grayscale;
        g_fonts[slot].font = font;
    }
    return font;
}

// 一段文字在 width 像素宽里按静态控件（SS_LEFT）的规矩折行之后占几行（util.h 里有完整的说明）：
// 用 DrawTextW 带 DT_CALCRECT | DT_WORDBREAK 量总高，除以一行的高的 CEILING。和状态行控件折行用的是
// 同一个 GDI 调用，同一份字体量出来的行数和控件自己折出来的一致
int wrappedLineCount(HDC dc, const wchar_t* text, int width) {
    if (!dc || width <= 0) return 1;
    // 一行多高：量一个空格。DrawTextW 带 DT_CALCRECT 时返回值就是文字的高
    RECT line = {0, 0, width, 0};
    const int oneLine = DrawTextW(dc, L" ", 1, &line, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
    if (oneLine <= 0) return 1;
    if (!text || !text[0]) return 1;
    RECT all = {0, 0, width, 0};
    const int height = DrawTextW(dc, text, -1, &all, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
    if (height <= 0) return 1;
    return (height + oneLine - 1) / oneLine;
}

int shadowAlpha(int distance16) {
    if (distance16 <= 0) return 23;
    if (distance16 >= 160) return 0;
    // 23 × (1 - d/160)²，四舍五入；全程整数运算
    const int rest = 160 - distance16;
    return (23 * rest * rest + 12800) / 25600;
}

namespace detail {

// 走进程堆：和帧缓存、遮罩位图用的是同一个堆，并且不经过 C 运行库的 malloc。
void* allocObject(size_t size) {
    // HeapAlloc 给出的地址按 16 字节对齐，放得下程序里的所有类型
    return HeapAlloc(GetProcessHeap(), 0, size);
}

void freeObject(void* memory) noexcept {
    HeapFree(GetProcessHeap(), 0, memory);
}

}  // namespace detail

}  // namespace util
