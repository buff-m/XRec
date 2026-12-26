#include "recorder.h"

#include <process.h>
#include <stdio.h>

#include "capture.h"
#include "i18n.h"
#include "util.h"

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

namespace {

void setError(wchar_t* error, size_t errorChars, const wchar_t* text) {
    if (!error || errorChars == 0) return;
    wcsncpy(error, text, errorChars - 1);
    error[errorChars - 1] = 0;
}

// ffmpeg 的错误信息是 UTF-8，转成宽字符
void setErrorFromUtf8(wchar_t* error, size_t errorChars, const char* utf8) {
    if (!error || errorChars == 0) return;
    if (!MultiByteToWideChar(CP_UTF8, 0, utf8, -1, error, (int)errorChars)) error[0] = 0;
    error[errorChars - 1] = 0;
}

}  // namespace

Recorder::Recorder() {
    InitializeCriticalSection(&grabLock_);
}

Recorder::~Recorder() {
    // 回调的对象可能先于本对象销毁，析构时不再通知
    hooks_.onStopped = nullptr;
    requestStop();
    releaseThread();
    FrameStore* store = nullptr;
    gifenc::Encoder* encoder = nullptr;
    if (takeResult(&store, &encoder)) {
        store->discard();
        util::destroy(store);
        gifenc::destroy(encoder);
    }
    DeleteCriticalSection(&grabLock_);
}

void Recorder::releaseThread() {
    if (thread_) {
        // 正常情况下这里只会在上一段已经结束之后被调用（下一次 start 在结果取走之后）。
        // 万一调用方没等上一段结束就又 start 了：先让它停下来，再等它退出
        if (WaitForSingleObject(thread_, 0) != WAIT_OBJECT_0 && stopEvent_) SetEvent(stopEvent_);
        WaitForSingleObject(thread_, INFINITE);
        CloseHandle(thread_);
        thread_ = nullptr;
    }
    if (stopEvent_) {
        CloseHandle(stopEvent_);
        stopEvent_ = nullptr;
    }
    if (pauseEvent_) {
        CloseHandle(pauseEvent_);
        pauseEvent_ = nullptr;
    }
    if (resumeEvent_) {
        CloseHandle(resumeEvent_);
        resumeEvent_ = nullptr;
    }
}

bool Recorder::start(const Config& config, const Hooks& hooks, wchar_t* error, size_t errorChars) {
    if (error && errorChars) error[0] = 0;
    if (config.fps <= 0 || config.fps > 100) {
        setError(error, errorChars, i18n::tr(i18n::Id::CoreErrInvalidFps));
        return false;
    }
    const LONG regionWidth = config.region.right - config.region.left;
    const LONG regionHeight = config.region.bottom - config.region.top;
    if (regionWidth <= 0 || regionHeight <= 0) {
        setError(error, errorChars, i18n::tr(i18n::Id::CoreErrEmptyRegion));
        return false;
    }
    // 上一段的线程早已结束：把它留下的句柄关掉。程序常驻托盘、反复录制，不关的话每段都会漏两个
    releaseThread();

    // 产物在启动线程之前创建，出错可以直接返回
    FrameStore* store = util::construct<FrameStore>();
    gifenc::Encoder* encoder = nullptr;
    wchar_t failure[256] = {};
    int width = 0;
    int height = 0;
    util::scaledSize((int)regionWidth, (int)regionHeight, config.percent, &width, &height);
    if (!store || !store->open(width, height, failure, 256)) {
        if (!store) setError(failure, 256, i18n::tr(i18n::Id::CoreOutOfMemory));
    } else {
        char utf8[512] = {};
        encoder = gifenc::create(width, height, utf8, sizeof(utf8));
        if (!encoder) setErrorFromUtf8(failure, 256, utf8);
    }

    stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);   // 手动复位：停止 / 放弃都设它
    pauseEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);  // 手动复位：置位表示「暂停着」
    resumeEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);  // 自动复位：叫醒等「继续」的抓帧线程
    if (encoder && stopEvent_ && pauseEvent_ && resumeEvent_) {
        config_ = config;
        hooks_ = hooks;
        store_ = store;
        encoder_ = encoder;
        succeeded_ = false;
        error_[0] = 0;
        ticks_ = 0;
        frames_ = 0;
        paused_ = 0;
        thread_ = (HANDLE)_beginthreadex(nullptr, 0, &Recorder::threadEntry, this, 0, nullptr);
        if (thread_) return true;
        setError(failure, 256, i18n::tr(i18n::Id::CoreErrStartRecordThread));
        store_ = nullptr;
        encoder_ = nullptr;
    } else if (!failure[0]) {
        setError(failure, 256, i18n::tr(i18n::Id::CoreErrInitRecord));
    }

    if (store) {
        store->discard();
        util::destroy(store);
    }
    gifenc::destroy(encoder);
    setError(error, errorChars, failure);
    return false;
}

void Recorder::requestPause() {
    // 抓帧线程在下一个节拍之前停下来；没在录制时没有线程读这个标志
    InterlockedExchange(&paused_, 1);
    ResetEvent(resumeEvent_);  // 抹掉还没被取走的「继续」，免得下一次暂停立刻被它放掉
    if (pauseEvent_) SetEvent(pauseEvent_);  // 打断节拍之间的等待
    // 若抓帧线程正好在做当前帧的抓屏，等这一帧抓完再返回；休眠时立刻通过
    EnterCriticalSection(&grabLock_);
    LeaveCriticalSection(&grabLock_);
}

void Recorder::requestResume() {
    // 只有真的暂停过才发信号：没暂停时的「继续」会留下一个已置位的事件，错过下一次暂停
    if (InterlockedExchange(&paused_, 0)) {
        if (pauseEvent_) ResetEvent(pauseEvent_);
        if (resumeEvent_) SetEvent(resumeEvent_);
    }
}

void Recorder::requestStop() {
    if (stopEvent_) SetEvent(stopEvent_);
    // 等抓帧线程完成正在进行的那一次 BitBlt（若未在抓屏则立刻通过），保证返回后不会再抓新帧
    EnterCriticalSection(&grabLock_);
    LeaveCriticalSection(&grabLock_);
}

bool Recorder::takeResult(FrameStore** store, gifenc::Encoder** encoder) {
    if (store) *store = nullptr;
    if (encoder) *encoder = nullptr;
    if (!succeeded_ || !store_ || !encoder_) return false;
    if (store) *store = store_;
    if (encoder) *encoder = encoder_;
    store_ = nullptr;
    encoder_ = nullptr;
    succeeded_ = false;
    return true;
}

unsigned __stdcall Recorder::threadEntry(void* self) {
    static_cast<Recorder*>(self)->run();
    return 0;
}

void Recorder::run() {
    wchar_t failure[256] = {};
    ScreenCapture capture;
    bool ok = capture.begin(config_.region, failure, 256);
    if (ok) {
        LARGE_INTEGER frequency = {};
        LARGE_INTEGER base = {};
        LARGE_INTEGER now = {};
        QueryPerformanceFrequency(&frequency);
        QueryPerformanceCounter(&base);
        // 负值的到期时间是相对时间，单位 100 纳秒；用它把「还剩多久」换算出来
        const LONGLONG hundredNsPerSecond = 10000000;
        HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                              TIMER_MODIFY_STATE);
        bool stopping = false;
        bool wasPaused = false;
        long long tick = 0;
        long long frames = 0;
        ClickTracker clickTracker = {};
        if (config_.clickHighlight) {
            // 同步开录前的按键状态，避免开始前已按住的鼠标在第一帧被当成新的点击上升沿
            clickTracker.leftDown = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
            clickTracker.rightDown = (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
        }
        if (config_.keyDisplay) {
            // 开始录制：现在按着的键记成「已经按着」（倒计时里按着的热键不算，设计 5.3）
            keydisp::poll(&keyState_, GetTickCount64(), config_.ownHotkeys, config_.ownHotkeyCount, true);
        }
        while (!stopping) {
            // 每一轮都看一眼停止事件：下面「已经落后」的那一支不做任何等待，每一轮都超过一个节拍的话，
            // 循环一次等待都走不到，停止就永远没人理（videorec 有同一个结构，一起改了；那边写了详细的）
            if (WaitForSingleObject(stopEvent_, 0) == WAIT_OBJECT_0) break;
            // 暂停：节拍序号不往前数（暂停的这段时间既没有画面也不占时长），等「继续」或「停止」。
            // 停止事件是手动复位的、也没人来清 paused_：不 break 出这个 while 的话条件还是真，
            // 置位的等待立刻返回，这里就成了原地空转（「暂停之中结束」走的正是这条路）
            while (paused_) {
                wasPaused = true;
                HANDLE pauseWaits[2] = {stopEvent_, resumeEvent_};
                if (WaitForMultipleObjects(2, pauseWaits, FALSE, INFINITE) == WAIT_OBJECT_0) {
                    stopping = true;
                    break;
                }
            }
            if (stopping) break;
            if (wasPaused && config_.clickHighlight) {
                // 暂停期间丢掉旧涟漪并重新对齐按键状态，避免恢复第一帧误触发或残留旧圆环（同 videorec）
                clickTracker.count = 0;
                clickTracker.leftDown = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
                clickTracker.rightDown = (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
            }
            if (wasPaused && config_.keyDisplay) {
                // 暂停之后继续的第一拍：现在按着的键重新记成「已经按着」（暂停热键的 Ctrl+Alt 不算，设计 5.3）
                keydisp::poll(&keyState_, GetTickCount64(), config_.ownHotkeys, config_.ownHotkeyCount, true);
            }
            wasPaused = false;
            EnterCriticalSection(&grabLock_);
            const bool skip = paused_ != 0;
            const unsigned char* frame = nullptr;
            wchar_t keyLabel[48] = {};
            if (!skip) {
                ULONGLONG rippleTick = 0;
                if (config_.clickHighlight) {
                    rippleTick = GetTickCount64();
                    const bool leftDown = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
                    const bool rightDown = (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
                    POINT cursor = {};
                    GetCursorPos(&cursor);
                    pollClickTracker(&clickTracker, rippleTick, leftDown, rightDown, cursor);
                }
                if (config_.keyDisplay) {
                    // 按键显示：这一拍按着哪些键（只在开关开着时轮询，设计 5.3）
                    const ULONGLONG keyNow = GetTickCount64();
                    keydisp::poll(&keyState_, keyNow, config_.ownHotkeys, config_.ownHotkeyCount);
                    if (keydisp::visible(&keyState_, keyNow)) {
                        wcsncpy_s(keyLabel, keyState_.text, _TRUNCATE);
                    }
                }
                PointerStyle pointerStyle;
                pointerStyle.halo = config_.pointerHalo;
                pointerStyle.scalePercent = config_.pointerScale;
                frame = capture.grabWithOptions(config_.percent, config_.recordPointer,
                                                config_.clickHighlight ? clickTracker.items : nullptr,
                                                config_.clickHighlight ? clickTracker.count : 0, rippleTick,
                                                keyLabel[0] ? keyLabel : nullptr, pointerStyle);
            }
            LeaveCriticalSection(&grabLock_);
            if (skip) continue;  // 回循环开头等「继续」（顶上的停止检查还在）
            if (!frame) {
                setError(failure, 256, i18n::tr(i18n::Id::CoreErrGrabScreen));
                ok = false;
                break;
            }
            const int added = store_->add(frame);
            if (added < 0) {
                setError(failure, 256, i18n::tr(i18n::Id::CoreErrWriteTempFile));
                ok = false;
                break;
            }
            if (added == 1) {  // 新画面：顺带计入调色板统计
                if (!gifenc::addFrame(encoder_, frame)) {
                    setError(failure, 256, i18n::tr(i18n::Id::CoreErrPaletteStats));
                    ok = false;
                    break;
                }
                ++frames;
            }
            ++tick;
            ticks_ = tick;
            frames_ = frames;

            // 下一帧的目标时刻 = 起点 + 节拍序号 × 每帧时长
            const LONGLONG frameTicks = frequency.QuadPart / config_.fps;
            const LONGLONG target = base.QuadPart + tick * frameTicks;
            QueryPerformanceCounter(&now);
            if (now.QuadPart >= target) {
                // 已经落后（暂停之后继续也会走到这儿）：以当前时刻重新对齐，不连发补帧
                base.QuadPart = now.QuadPart - tick * frameTicks;
                continue;
            }
            const LONGLONG remaining = target - now.QuadPart;
            const LONGLONG due = remaining * hundredNsPerSecond / frequency.QuadPart;
            if (timer && due > 0) {
                LARGE_INTEGER relative = {};
                relative.QuadPart = -due;
                if (SetWaitableTimer(timer, &relative, 0, nullptr, nullptr, FALSE)) {
                    HANDLE handles[3] = {stopEvent_, pauseEvent_, timer};
                    const DWORD wake = WaitForMultipleObjects(3, handles, FALSE, INFINITE);
                    if (wake == WAIT_OBJECT_0) {
                        stopping = true;
                        break;
                    }
                    // pauseEvent_（WAIT_OBJECT_0 + 1）：回循环开头等「继续」；timer：到点了
                }
            }
            // 定时器精度有限，最后一小段用短自旋对齐到目标时刻
            for (;;) {
                if (WaitForSingleObject(stopEvent_, 0) == WAIT_OBJECT_0) {
                    stopping = true;
                    break;
                }
                if (paused_) break;  // 暂停了：回循环开头等「继续」
                QueryPerformanceCounter(&now);
                if (now.QuadPart >= target) break;
                YieldProcessor();
            }
        }
        if (timer) CloseHandle(timer);
    }
    if (ok) {
        store_->close();
        char utf8[512] = {};
        ok = gifenc::finishPalette(encoder_, utf8, sizeof(utf8));
        if (!ok) setErrorFromUtf8(failure, 256, utf8);
    }
    succeeded_ = ok;
    if (ok) {
        error_[0] = 0;
    } else {
        setError(error_, 256, failure);
        store_->discard();  // 失败的录制不留临时文件
        util::destroy(store_);
        store_ = nullptr;
        gifenc::destroy(encoder_);
        encoder_ = nullptr;
    }
    if (hooks_.onStopped) hooks_.onStopped(hooks_.ctx);
}
