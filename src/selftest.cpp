// 无界面自测：录指定秒数，按输出文件的扩展名写成 GIF（.gif）或视频（.mp4），结果写进日志，用退出码表示成败。
// 用法：XRec.exe --selftest <秒数> <输出文件> [--fps N] [--percent N] [--region x,y,w,h] [--audio system|mic|both]
#include "app.h"

#include <process.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#include "avlog.h"
#include "encodejob.h"
#include "framestore.h"
#include "gifenc.h"
#include "recorder.h"
#include "util.h"
#include "viddec.h"
#include "videnc.h"
#include "videorec.h"

namespace {

struct StopSignal {
    HANDLE event = nullptr;
};

void recordingStopped(void* ctx) {
    SetEvent(((StopSignal*)ctx)->event);
}

// 等录制线程停下（最多 15 秒）。等不到就别去取结果：线程还在跑，取到的是空的错误，日志里就成了
// 「FAILED during recording:」后面什么都没有（以前偶尔出现、原因没查明的那一条多半是它）
bool waitStopped(HANDLE event) {
    if (WaitForSingleObject(event, 15000) == WAIT_OBJECT_0) return true;
    util::logPrint("selftest: FAILED waiting for the recorder to stop timed out after 15 s");
    return false;
}

// 解析 "x,y,w,h"（逗号或空格分隔）。成功返回 true。
bool parseRegion(const wchar_t* text, RECT* region) {
    long values[4] = {};
    const wchar_t* p = text;
    for (int i = 0; i < 4; ++i) {
        wchar_t* end = nullptr;
        values[i] = wcstol(p, &end, 10);
        if (end == p) return false;
        p = end;
        while (*p == L',' || *p == L' ') ++p;
    }
    if (values[2] <= 0 || values[3] <= 0) return false;
    *region = RECT{values[0], values[1], values[0] + values[2], values[1] + values[3]};
    return true;
}

void toUtf8(const wchar_t* text, char* out, size_t outChars) {
    out[0] = 0;
    if (text) WideCharToMultiByte(CP_UTF8, 0, text, -1, out, (int)outChars, nullptr, nullptr);
}

// 输出文件的扩展名是 .mp4 就录成视频，别的（.gif）照旧是 GIF。点必须落在最后一个路径分隔符之后：
// 目录名里的点（D:\dir.mp4\file）不算扩展名
bool wantsVideo(const wchar_t* path) {
    const wchar_t* dot = nullptr;
    for (const wchar_t* p = path; *p; ++p) {
        if (*p == L'.') {
            dot = p;
        } else if (*p == L'\\' || *p == L'/') {
            dot = nullptr;
        }
    }
    return dot && _wcsicmp(dot, L".mp4") == 0;
}

unsigned long long fileSize(const wchar_t* path) {
    WIN32_FILE_ATTRIBUTE_DATA attributes = {};
    return GetFileAttributesExW(path, GetFileExInfoStandard, &attributes)
               ? (((unsigned long long)attributes.nFileSizeHigh << 32) | attributes.nFileSizeLow)
               : 0;
}

const char* videoBackendName(videnc::Backend backend) {
    if (backend == videnc::Backend::Hardware) return "hardware";
    if (backend == videnc::Backend::Software) return "software";
    return "none";
}

// ---- 视频 ----

// 自测里视频的读回核对：打开录出来的临时文件，每一帧都取出来，只数数
struct VideoCheck {
    const wchar_t* path = nullptr;
    long long frames = 0;   // 写进文件的帧数（recorder.frames()）
    long long decoded = 0;  // 读回来的帧数
    bool ok = false;
    char error[512] = {};
};

// viddec 要在一条工作线程上用（COM 不能是单线程套间）
unsigned __stdcall videoCheckThreadMain(void* parameter) {
    VideoCheck* check = (VideoCheck*)parameter;
    viddec::Info info = {};
    viddec::Reader* reader =
        viddec::open(check->path, false, nullptr, &info, check->error, sizeof(check->error));
    if (!reader) return 0;
    unsigned char* bgrx = (unsigned char*)HeapAlloc(GetProcessHeap(), 0, (size_t)info.width * info.height * 4);
    bool ok = bgrx != nullptr;
    if (!ok) snprintf(check->error, sizeof(check->error), "内存不足");
    while (ok) {
        double time = 0;
        const int got = viddec::nextFrame(reader, bgrx, &time, check->error, sizeof(check->error));
        if (got < 0) ok = false;
        if (got <= 0) break;
        ++check->decoded;
    }
    viddec::close(reader);
    HeapFree(GetProcessHeap(), 0, bgrx);
    check->ok = ok;
    return 0;
}

}  // namespace

namespace app {

int runSelfTest(const wchar_t* const* args, int count) {
    avlog::hook();  // 日志回调是全局的：进程启动的地方装一次（设计文档第 14 节第 2 条）
    util::logOpen();
    const double seconds = count > 0 ? _wtof(args[0]) : 0.0;
    const wchar_t* outPath = count > 1 ? args[1] : nullptr;
    RECT region = {};
    bool haveRegion = false;
    int fps = 10;
    int percent = 100;
    audiocap::Config audio;  // 声音：--audio system / mic / both。不给就不录声音（只有输出 .mp4 时用得上）
    for (int i = 2; i + 1 < count; i += 2) {
        if (!wcscmp(args[i], L"--fps")) {
            fps = _wtoi(args[i + 1]);
        } else if (!wcscmp(args[i], L"--percent")) {
            percent = _wtoi(args[i + 1]);
        } else if (!wcscmp(args[i], L"--region")) {
            haveRegion = parseRegion(args[i + 1], &region);
        } else if (!wcscmp(args[i], L"--audio")) {
            if (!wcscmp(args[i + 1], L"system")) {
                audio.system = true;
            } else if (!wcscmp(args[i + 1], L"mic")) {
                audio.microphone = true;
            } else if (!wcscmp(args[i + 1], L"both")) {
                audio.system = audio.microphone = true;
            } else {
                util::logPrint("selftest: --audio wants system, mic or both");
                return 2;
            }
        }
    }
    if (!(seconds > 0.0) || seconds > 3600.0 || !outPath || !outPath[0] || fps <= 0 || fps > 100 ||
        percent < 10 || percent > 100) {
        util::logPrint("selftest: invalid arguments");
        return 2;
    }
    if (!haveRegion && !util::primaryMonitorRect(&region)) {
        util::logPrint("selftest: cannot find the primary monitor");
        return 2;
    }

    // 输出文件的扩展名是 .mp4 就走视频：真的用 VideoRecorder 边录边编 seconds 秒，不再借 GIF 的帧缓存
    if (wantsVideo(outPath)) {
        VideoRecorder recorder;
        VideoRecorder::Config config;
        config.region = region;
        config.fps = fps;
        config.percent = percent;
        config.audio = audio;  // 两个都假时不碰声音
        int width = 0;
        int height = 0;
        util::videoSize(region.right - region.left, region.bottom - region.top, percent, &width, &height);
        // 码率照「平衡」一档算（设计文档第 5 节），宽高用输出画面的尺寸
        const util::VideoRate rate = util::presetRate(util::kQualityBalanced, width, height, fps);
        config.options.bitrate = rate.bitrate;
        config.options.maxBitrate = rate.maxBitrate;
        config.options.gopSeconds = rate.gopSeconds;
        StopSignal signal;
        signal.event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        VideoRecorder::Hooks hooks;
        hooks.ctx = &signal;
        hooks.onStopped = &recordingStopped;
        wchar_t error[256] = {};
        if (!signal.event || !recorder.start(config, hooks, error, 256)) {
            char log[1024] = {};
            char errorUtf8[768] = {};
            WideCharToMultiByte(CP_UTF8, 0, error, -1, errorUtf8, sizeof(errorUtf8), nullptr, nullptr);
            snprintf(log, sizeof(log), "selftest: FAILED to start recording: %s", errorUtf8);
            util::logPrint(log);
            if (signal.event) CloseHandle(signal.event);  // 事件建成了、录制没起来
            return 3;
        }

        char sound[96] = {};
        snprintf(sound, sizeof(sound), "selftest: audio system=%d microphone=%d", config.audio.system ? 1 : 0,
                 config.audio.microphone ? 1 : 0);
        util::logPrint(sound);

        Sleep((DWORD)(seconds * 1000.0));
        recorder.requestStop();
        if (!waitStopped(signal.event)) {
            CloseHandle(signal.event);
            return 4;
        }

        wchar_t tempFile[MAX_PATH] = {};
        if (!recorder.takeResult(tempFile, MAX_PATH)) {
            char log[1024] = {};
            char errorUtf8[768] = {};
            WideCharToMultiByte(CP_UTF8, 0, recorder.error(), -1, errorUtf8, sizeof(errorUtf8), nullptr, nullptr);
            snprintf(log, sizeof(log), "selftest: FAILED during recording: %s", errorUtf8);
            util::logPrint(log);
            CloseHandle(signal.event);
            return 4;
        }

        // 读回核对：读回的帧数要和交进编码器的相等。读文件放在工作线程上（viddec 的 COM 要求）
        VideoCheck check;
        check.path = tempFile;
        check.frames = recorder.frames();
        const uintptr_t thread = _beginthreadex(nullptr, 0, &videoCheckThreadMain, &check, 0, nullptr);
        bool ok = thread != 0;
        if (!ok) snprintf(check.error, sizeof(check.error), "起不了读回线程");
        if (ok) {
            WaitForSingleObject((HANDLE)thread, INFINITE);
            CloseHandle((HANDLE)thread);
            ok = check.ok;
        }
        if (ok && check.decoded != check.frames) {
            snprintf(check.error, sizeof(check.error), "读回 %lld 帧，写进去的是 %lld 帧", check.decoded,
                     check.frames);
            ok = false;
        }
        // 核对过了才把临时文件挪到输出位置（可能在另一个盘上，所以要 COPY_ALLOWED）
        if (ok && !MoveFileExW(tempFile, outPath, MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED)) {
            snprintf(check.error, sizeof(check.error), "挪不动文件（GetLastError=%lu）", GetLastError());
            ok = false;
        }
        if (!ok) DeleteFileW(tempFile);  // 核对没过、挪不动：这一段不要了，别把临时文件留到下次启动才清（设计 4.5）

        char pathUtf8[MAX_PATH * 3] = {};
        toUtf8(outPath, pathUtf8, sizeof(pathUtf8));
        char log[MAX_PATH * 3 + 768] = {};  // 768：路径贴着上限、报错又有 511 字节时也放得下，不截尾
        snprintf(log, sizeof(log),
                 "selftest: %s seconds=%.1f fps=%d frames=%lld decoded=%lld file_bytes=%llu encoder=%s "
                 "path=%s %s%s",
                 ok ? "ok" : "FAILED", seconds, fps, check.frames, check.decoded, fileSize(outPath),
                 videoBackendName(recorder.backend()), pathUtf8, ok ? "" : "error=", ok ? "" : check.error);
        util::logPrint(log);
        CloseHandle(signal.event);
        return ok ? 0 : 5;
    }

    Recorder recorder;
    Recorder::Config config;
    config.region = region;
    config.fps = fps;
    config.percent = percent;
    StopSignal signal;
    signal.event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    Recorder::Hooks hooks;
    hooks.ctx = &signal;
    hooks.onStopped = &recordingStopped;
    wchar_t error[256] = {};
    if (!signal.event || !recorder.start(config, hooks, error, 256)) {
        char log[1024] = {};
        char errorUtf8[768] = {};
        WideCharToMultiByte(CP_UTF8, 0, error, -1, errorUtf8, sizeof(errorUtf8), nullptr, nullptr);
        snprintf(log, sizeof(log), "selftest: FAILED to start recording: %s", errorUtf8);
        util::logPrint(log);
        if (signal.event) CloseHandle(signal.event);  // 事件建成了、录制没起来
        return 3;
    }

    Sleep((DWORD)(seconds * 1000.0));
    recorder.requestStop();
    if (!waitStopped(signal.event)) {
        CloseHandle(signal.event);
        return 4;
    }

    FrameStore* store = nullptr;
    gifenc::Encoder* encoder = nullptr;
    if (!recorder.takeResult(&store, &encoder)) {
        char log[1024] = {};
        char errorUtf8[768] = {};
        WideCharToMultiByte(CP_UTF8, 0, recorder.error(), -1, errorUtf8, sizeof(errorUtf8), nullptr, nullptr);
        snprintf(log, sizeof(log), "selftest: FAILED during recording: %s", errorUtf8);
        util::logPrint(log);
        CloseHandle(signal.event);
        return 4;
    }

    // 写文件。GIF 在一条工作线程上编码
    EncodeJob gifJob(store, encoder, fps, outPath);
    char gifError[512] = {};
    const bool ok = gifJob.start(nullptr, 0, gifError, sizeof(gifError)) && gifJob.wait();

    char pathUtf8[MAX_PATH * 3] = {};
    toUtf8(outPath, pathUtf8, sizeof(pathUtf8));
    char log[MAX_PATH * 3 + 768] = {};  // 768：路径贴着上限、报错又有 511 字节时也放得下，不截尾
    snprintf(log, sizeof(log),
             "selftest: %s seconds=%.1f fps=%d percent=%d ticks=%lld frames=%lld file_bytes=%llu "
             "path=%s %s%s",
             ok ? "ok" : "FAILED", seconds, fps, percent, recorder.ticks(), recorder.frames(),
             fileSize(outPath), pathUtf8, ok ? "" : "error=", ok ? "" : gifError);
    util::logPrint(log);

    store->discard();
    util::destroy(store);
    gifenc::destroy(encoder);
    CloseHandle(signal.event);
    return ok ? 0 : 5;
}

}  // namespace app
