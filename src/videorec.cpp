// 视频录制线程的实现：抓帧线程按固定节拍抓屏转 NV12，编码线程从队列取帧交给 videnc，
// 压出来的数据直接写进 %TEMP% 下的临时文件。节拍、重新对齐和线程收摊的写法照 GIF 的 recorder.cpp。
// 声音（「录视频的声音」设计文档 4.5）：抓帧线程开了采集之后每一拍抓完画面 pump 一次，暂停时停、继续时再开；
// 编码线程每交完一帧画面把采到的声音取走交给编码器。
#include "videorec.h"

#include <objbase.h>
#include <process.h>
#include <stdio.h>
#include <string.h>

#include "capture.h"
#include "i18n.h"
#include "util.h"
#include "yuv.h"

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

namespace {

void setError(wchar_t* error, size_t errorChars, const wchar_t* text) {
    if (!error || errorChars == 0) return;
    wcsncpy(error, text, errorChars - 1);
    error[errorChars - 1] = 0;
}

// ffmpeg 那边的报错是 UTF-8，转成宽字符
void setErrorFromUtf8(wchar_t* error, size_t errorChars, const char* utf8) {
    if (!error || errorChars == 0) return;
    if (!MultiByteToWideChar(CP_UTF8, 0, utf8, -1, error, (int)errorChars)) error[0] = 0;
    error[errorChars - 1] = 0;
}

// 抓帧线程上的 COM（要录声音时）：这条线程自己初始化、自己在函数的任何出口收掉（析构配平）。
// result 是初始化的返回值；SUCCEEDED（含 S_FALSE）的收，没初始化过的不动
struct ThreadCom {
    HRESULT result = E_FAIL;
    bool init() {
        result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        return SUCCEEDED(result);
    }
    ~ThreadCom() {
        if (SUCCEEDED(result)) CoUninitialize();
    }
};

}  // namespace

VideoRecorder::VideoRecorder() {
    InitializeCriticalSection(&queueMutex_);
    InitializeCriticalSection(&grabLock_);
}

VideoRecorder::~VideoRecorder() {
    // 回调的对象可能先于本对象销毁，析构时不再通知
    hooks_.onStopped = nullptr;
    abort();
    releaseThread();
    DeleteCriticalSection(&grabLock_);
    DeleteCriticalSection(&queueMutex_);
}

void VideoRecorder::releaseThread() {
    // 正常情况下到这儿两条线程都已经结束（编码线程收尾时先等抓帧线程退出）。
    // 万一调用方没等 onStopped 就又 start / 析构了：先发停止事件，再等它们退出
    if (encoderThread_) {
        if (WaitForSingleObject(encoderThread_, 0) != WAIT_OBJECT_0 && stopEvent_) SetEvent(stopEvent_);
        WaitForSingleObject(encoderThread_, INFINITE);
        CloseHandle(encoderThread_);
        encoderThread_ = nullptr;
    }
    if (captureThread_) {
        if (WaitForSingleObject(captureThread_, 0) != WAIT_OBJECT_0 && stopEvent_) SetEvent(stopEvent_);
        WaitForSingleObject(captureThread_, INFINITE);
        CloseHandle(captureThread_);
        captureThread_ = nullptr;
    }
    // 正常是编码线程收尾时关（它要取走最后一段）。这条路上两条线程都退干净了，留着没关的在这儿关
    if (audio_) {
        audiocap::close(audio_);
        audio_ = nullptr;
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
    if (startEvent_) {
        CloseHandle(startEvent_);
        startEvent_ = nullptr;
    }
    if (queueNotFull_) {
        CloseHandle(queueNotFull_);
        queueNotFull_ = nullptr;
    }
    if (queueFrames_) {
        HeapFree(GetProcessHeap(), 0, queueFrames_);
        queueFrames_ = nullptr;
    }
    if (tempPath_[0]) {
        // 上一段的结果没被取走：留在这儿只会攒在临时目录里（启动时的清理只管超过一天的）
        DeleteFileW(tempPath_);
        tempPath_[0] = 0;
    }
}

bool VideoRecorder::start(const Config& config, const Hooks& hooks, wchar_t* error, size_t errorChars) {
    if (error && errorChars) error[0] = 0;
    // 这一段的错误从这一段算起：上一段留下的原因不带进来，参数没过、没开始录的时候 error() 也是空的。
    // 拿锁写：上一段的录制线程要是还没退干净，它记错误也要拿这把锁
    EnterCriticalSection(&queueMutex_);
    error_[0] = 0;
    LeaveCriticalSection(&queueMutex_);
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
    // 输出画面的宽高向下取偶（H.264 的 4:2:0 要求）：太小的选区取偶之后就是 0
    int width = 0;
    int height = 0;
    util::videoSize((int)regionWidth, (int)regionHeight, config.percent, &width, &height);
    if (width <= 0 || height <= 0) {
        setError(error, errorChars, i18n::tr(i18n::Id::CoreErrRegionTooSmall));
        return false;
    }

    // 上一段早已结束：把它留下的线程句柄、事件和没被取走的临时文件清掉（程序常驻托盘、反复录制）
    releaseThread();

    // 临时文件先建好（GetTempFileNameW 会顺手创建一个空文件），出错可以直接返回。
    // GetTempPathW 放得下时返回的是路径的长度（不含结尾的 0），最多 MAX_PATH；再大就是没放下，tempDir 里的内容不能用
    wchar_t tempDir[MAX_PATH + 1] = {};
    const DWORD tempLen = GetTempPathW(MAX_PATH + 1, tempDir);
    wchar_t tempFile[MAX_PATH] = {};
    if (tempLen == 0 || tempLen > MAX_PATH || !GetTempFileNameW(tempDir, L"xre", 0, tempFile)) {
        setError(error, errorChars, i18n::tr(i18n::Id::CoreErrCreateTempFile));
        return false;
    }

    stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);    // 手动复位：停止 / 放弃 / 一边失败都设它
    pauseEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);   // 手动复位：置位表示「暂停着」
    resumeEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr); // 自动复位：叫醒等「继续」的抓帧线程
    startEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);   // 手动复位：编码器打开成功
    queueNotFull_ = CreateSemaphoreW(nullptr, 0, kMaxQueued, nullptr);
    const size_t frameBytes = (size_t)width * height * 3 / 2;
    // kMaxQueued 个队列槽，外加一块「上一帧」的副本（补帧时把前一帧再交几遍）
    unsigned char* const frameBuffer = (unsigned char*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                                                                 frameBytes * (kMaxQueued + 1));

    config_ = config;
    // 设备编号拷一份自己的（见 audioMicId_ 的说明）：config_.audio 里的两个指针改指向这份副本，空的还是空
    if (config.audio.microphoneId) wcsncpy(audioMicId_, config.audio.microphoneId, audiocap::kIdChars - 1);
    else audioMicId_[0] = 0;
    audioMicId_[audiocap::kIdChars - 1] = 0;
    if (config.audio.outputId) wcsncpy(audioOutputId_, config.audio.outputId, audiocap::kIdChars - 1);
    else audioOutputId_[0] = 0;
    audioOutputId_[audiocap::kIdChars - 1] = 0;
    config_.audio.microphoneId = audioMicId_[0] ? audioMicId_ : nullptr;
    config_.audio.outputId = audioOutputId_[0] ? audioOutputId_ : nullptr;
    hooks_ = hooks;
    width_ = width;
    height_ = height;
    frameBytes_ = frameBytes;
    wcsncpy(tempPath_, tempFile, MAX_PATH - 1);
    tempPath_[MAX_PATH - 1] = 0;
    queueFrames_ = frameBuffer;
    queueHead_ = 0;
    queueCount_ = 0;
    for (int i = 0; i < kMaxQueued; ++i) slotTicks_[i] = 0;
    paused_ = 0;
    abort_ = 0;
    succeeded_ = false;
    noEncoder_ = false;
    audioProblem_ = audiocap::Problem::None;
    systemAudioLost_ = false;
    microphoneAudioLost_ = false;
    error_[0] = 0;  // 上一段的线程已经退干净（releaseThread 等过它们）：清得干净
    ticks_ = 0;
    frames_ = 0;
    encodedCount_ = 0;
    backend_ = videnc::Backend::None;

    if (!(stopEvent_ && pauseEvent_ && resumeEvent_ && startEvent_ && queueNotFull_ && queueFrames_)) {
        releaseThread();  // 把已经建出来的句柄和缓冲放掉，顺带删掉临时文件
        setError(error, errorChars, i18n::tr(i18n::Id::CoreErrInitRecord));
        return false;
    }

    // 编码线程先起（它一上来就打开编码器），抓帧线程等着它打开成功再抓
    encoderThread_ = (HANDLE)_beginthreadex(nullptr, 0, &VideoRecorder::encoderEntry, this, 0, nullptr);
    if (!encoderThread_) {
        releaseThread();
        setError(error, errorChars, i18n::tr(i18n::Id::CoreErrStartEncodeThread));
        return false;
    }
    captureThread_ = (HANDLE)_beginthreadex(nullptr, 0, &VideoRecorder::captureEntry, this, 0, nullptr);
    if (!captureThread_) {
        hooks_.onStopped = nullptr;  // 这次 start 已经失败，编码线程收摊时不要再回调
        abort_ = 1;                  // 也不许它把这一段当成正常的「停止后收尾」写文件尾
        releaseThread();
        setError(error, errorChars, i18n::tr(i18n::Id::CoreErrStartCaptureThread));
        return false;
    }
    return true;
}

void VideoRecorder::requestPause() {
    // 抓帧线程在下一个节拍之前停下来；没在录制时没有线程读这个标志
    InterlockedExchange(&paused_, 1);
    ResetEvent(resumeEvent_);  // 抹掉还没被取走的「继续」，免得下一次暂停立刻被它放掉
    if (pauseEvent_) SetEvent(pauseEvent_);  // 打断节拍之间的等待
    // 若抓帧线程正好在做当前帧的 BitBlt，等这一帧抓完再返回；还在开编码器/声音或休眠时立刻通过
    EnterCriticalSection(&grabLock_);
    LeaveCriticalSection(&grabLock_);
}

void VideoRecorder::requestResume() {
    // 只有真的暂停过才发信号：没暂停时的「继续」会留下一个已置位的事件，错过下一次暂停
    if (InterlockedExchange(&paused_, 0)) {
        if (pauseEvent_) ResetEvent(pauseEvent_);
        if (resumeEvent_) SetEvent(resumeEvent_);
    }
}

void VideoRecorder::requestStop() {
    if (stopEvent_) SetEvent(stopEvent_);
    EnterCriticalSection(&grabLock_);
    LeaveCriticalSection(&grabLock_);
}

void VideoRecorder::abort() {
    // 放弃不写文件尾、不留文件：编码线程看到这个标志就走失败那条路，但 error_ 保持为空
    InterlockedExchange(&abort_, 1);
    requestStop();
}

bool VideoRecorder::takeResult(wchar_t* path, size_t pathChars) {
    if (path && pathChars) path[0] = 0;
    if (!succeeded_ || !tempPath_[0]) return false;
    if (path && pathChars) {
        wcsncpy(path, tempPath_, pathChars - 1);
        path[pathChars - 1] = 0;
    }
    tempPath_[0] = 0;  // 文件归调用方了
    succeeded_ = false;
    return true;
}

void VideoRecorder::recordFailure(const wchar_t* text) {
    EnterCriticalSection(&queueMutex_);  // 两条线程都可能来记：拿锁防止写花
    if (error_[0] == 0) {                // 只记第一条：后面的多半是它引起的
        wcsncpy(error_, text, 255);
        error_[255] = 0;
    }
    LeaveCriticalSection(&queueMutex_);
}

void VideoRecorder::failWith(const wchar_t* what, const char* utf8) {
    // 放得下 utf8Error 整条（512 字节的 UTF-8）。缓冲小了的话放不下时 MultiByteToWideChar 整体失败，原因就成了空的，
    // 用户只看到「写入视频编码器失败（）」；后面的 text[256] 装不下时是截断，至少留着前半句
    wchar_t reason[512] = {};
    setErrorFromUtf8(reason, 512, utf8);
    wchar_t text[256] = {};
    i18n::format(text, 256, i18n::Id::CoreErrWithReason, what, reason);
    recordFailure(text);
}

unsigned __stdcall VideoRecorder::encoderEntry(void* self) {
    static_cast<VideoRecorder*>(self)->encodeRun();
    return 0;
}

bool VideoRecorder::deliverFrame(videnc::Encoder* encoder, const unsigned char* yPlane,
                                 const unsigned char* uvPlane, char* utf8Error, size_t utf8Chars) {
    if (!videnc::addFrame(encoder, yPlane, width_, uvPlane, width_, utf8Error, utf8Chars)) return false;
    ++encodedCount_;
    frames_ = encodedCount_;  // 交给编码器的帧数（含补的）
    // 硬件编码器第一帧交不进去时 videnc 会换成软编码器：open 时报的那个到这儿才作数
    backend_ = videnc::backendOf(encoder);
    return true;
}

bool VideoRecorder::deliverAudio(videnc::Encoder* encoder, char* utf8Error, size_t utf8Chars) {
    if (!audio_) return true;
    short block[2048 * 2];  // 环形缓冲里攒的通常是一拍（40 毫秒不到 2000 帧），分几次取也行
    for (;;) {
        const int got = audiocap::take(audio_, block, 2048);
        if (got <= 0) return true;
        if (!videnc::addAudio(encoder, block, got, utf8Error, utf8Chars)) return false;
    }
}

bool VideoRecorder::consumeOne(videnc::Encoder* encoder, long long* previousTick, char* utf8Error,
                               size_t utf8Chars) {
    EnterCriticalSection(&queueMutex_);
    const int slot = queueHead_;
    const long long tick = slotTicks_[slot];
    LeaveCriticalSection(&queueMutex_);
    unsigned char* const y = queueFrames_ + (size_t)slot * frameBytes_;
    unsigned char* const uv = y + (size_t)width_ * height_;
    unsigned char* const last = queueFrames_ + (size_t)kMaxQueued * frameBytes_;
    bool ok = true;
    // 两帧的序号中间有空缺（抓帧或编码没跟上）：把前一帧再交几遍补上（设计文档 4.2）。
    // 空缺超过 2 秒的不补——framesToFill 返回 0，直接从新的一帧接着走
    long long fill = *previousTick >= 0 ? util::framesToFill(*previousTick, tick, config_.fps) : 0;
    while (ok && fill-- > 0) {
        ok = deliverFrame(encoder, last, last + (size_t)width_ * height_, utf8Error, utf8Chars);
    }
    if (ok) {
        ok = deliverFrame(encoder, y, uv, utf8Error, utf8Chars);
        if (ok) {
            memcpy(last, y, frameBytes_);  // 记下这一帧，下一个空缺拿它补
            *previousTick = tick;
        }
    }
    // addFrame 返回时画面已经被拷走（videnc.h 的说明），槽位现在才能还给抓帧线程
    EnterCriticalSection(&queueMutex_);
    queueHead_ = (queueHead_ + 1) % kMaxQueued;
    --queueCount_;
    LeaveCriticalSection(&queueMutex_);
    return ok;
}

void VideoRecorder::encodeRun() {
    char utf8Error[512] = {};
    videnc::Options options = config_.options;
    options.fps = config_.fps;  // 帧率以 fps 为准（头文件里的约定）
    // 音轨按要了哪些声音定：勾了系统声音是立体声，只勾麦克风是单声道，都没勾不带音轨
    options.audioChannels = config_.audio.system ? 2 : (config_.audio.microphone ? 1 : 0);
    bool noEncoder = false;
    videnc::Encoder* encoder = videnc::open(width_, height_, options, tempPath_, nullptr, nullptr, 0,
                                            utf8Error, sizeof(utf8Error), &noEncoder);
    if (!encoder) {
        // 只有「硬件和软件两个编码器都打不开」才算没有编码器（Windows N 版要装媒体功能包，调用方换那句说明）。
        // 别的失败——%TEMP% 满了、输出文件建不出来——和编码器装没装无关，原因照 videnc 给的报。
        // 带音轨时 AAC 编码器打不开也算这一种（它和 h264_mf 一样是 Media Foundation 的）
        noEncoder_ = noEncoder;
        failWith(i18n::tr(noEncoder ? i18n::Id::CoreErrNoVideoAudioEncoder : i18n::Id::CoreErrOpenVideoEncoder),
                 utf8Error);
        SetEvent(stopEvent_);  // 抓帧线程还在等 startEvent_：让它退出
        DeleteFileW(tempPath_);  // 删掉空文件
        tempPath_[0] = 0;
    } else {
        // 先打开编码器再让抓帧线程开始：打开要几十到四百多毫秒，队列只有 8 帧，抓早了全被丢掉（设计文档 4.1）
        SetEvent(startEvent_);
    }

    long long previousTick = -1;  // 上一帧的节拍序号；-1 = 一帧都没交过
    if (encoder) {
        HANDLE waits[2] = {queueNotFull_, stopEvent_};
        for (;;) {
            const DWORD wake = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
            if (wake != WAIT_OBJECT_0) break;  // 停止（requestStop / abort / 一边失败）
            if (!consumeOne(encoder, &previousTick, utf8Error, sizeof(utf8Error))) {
                // addFrame 失败之后这段只能 close，不能 finish
                failWith(i18n::tr(i18n::Id::CoreErrWriteVideoEncoder), utf8Error);
                SetEvent(stopEvent_);  // 让抓帧线程停下来
                break;
            }
            // 这一帧交成功了（第一帧也一样：硬件编码器换软编码器重来是在 addFrame 里面做完了的），
            // 现在把这一拍期间采到的声音取走交给编码器
            if (!deliverAudio(encoder, utf8Error, sizeof(utf8Error))) {
                failWith(i18n::tr(i18n::Id::CoreErrWriteAudioEncoder), utf8Error);
                SetEvent(stopEvent_);
                break;
            }
        }
    }

    // 结束的顺序：抓帧线程退出 → 排空队列 → finish → close（设计文档 4.4）
    if (captureThread_) {
        WaitForSingleObject(captureThread_, INFINITE);
        CloseHandle(captureThread_);
        captureThread_ = nullptr;
    }

    bool finished = false;
    if (encoder && !abort_ && error_[0] == 0) {
        // 抓帧线程退出后不会再有新的帧，把队列里剩下的编完
        while (WaitForSingleObject(queueNotFull_, 0) == WAIT_OBJECT_0) {
            if (!consumeOne(encoder, &previousTick, utf8Error, sizeof(utf8Error))) {
                failWith(i18n::tr(i18n::Id::CoreErrWriteVideoEncoder), utf8Error);
                break;
            }
        }
        // 最后一段声音：抓帧线程退出前最后 pump 了一次，编码器里还有没取走的
        if (error_[0] == 0 && !deliverAudio(encoder, utf8Error, sizeof(utf8Error))) {
            failWith(i18n::tr(i18n::Id::CoreErrWriteAudioEncoder), utf8Error);
        }
        if (error_[0] == 0 && frames_ == 0) {
            // 一帧都没交过就结束了（开始之后马上按「结束」：编码器还没打开，抓帧线程还没开始）。文件里只有
            // 文件头，不拿去写文件尾（那会报「没有可编码的画面」，看不出毛病在哪），直接说没有录到画面
            recordFailure(i18n::tr(i18n::Id::CoreErrStoppedImmediately));
        } else if (error_[0] == 0) {
            finished = videnc::finish(encoder, utf8Error, sizeof(utf8Error));
            if (!finished) failWith(i18n::tr(i18n::Id::CoreErrFinishVideo), utf8Error);
        }
    }
    if (encoder) backend_ = videnc::backendOf(encoder);
    videnc::close(encoder);  // 没 finish 成（放弃、出错）会删掉输出文件
    // 声音采集到这儿才关：抓帧线程退出之前最后 pump 的那一段上面已经取走了。设备的接口它退出前已经放掉了
    // （audiocap::stop），这里放的只是内存，这条线程不用初始化过 COM
    if (audio_) {
        audiocap::close(audio_);
        audio_ = nullptr;
    }
    if (!finished) tempPath_[0] = 0;
    succeeded_ = finished;
    if (hooks_.onStopped) hooks_.onStopped(hooks_.ctx);  // 到这儿两条线程都已经退出
}

unsigned __stdcall VideoRecorder::captureEntry(void* self) {
    static_cast<VideoRecorder*>(self)->captureRun();
    return 0;
}

void VideoRecorder::captureRun() {
    ThreadCom com;  // 录声音时这条线程上的 COM：开了就收，函数的任何出口都配平
    wchar_t failure[256] = {};
    ScreenCapture capture;  // GDI 的设备上下文归创建它的线程：begin / grab 都得在这条线程上
    if (!capture.begin(config_.region, failure, 256)) {
        recordFailure(failure);
        SetEvent(stopEvent_);  // 让编码线程停下来
        return;
    }
    // 等编码器打开。打开失败时编码线程已经设了停止事件并记了原因
    HANDLE openWaits[2] = {startEvent_, stopEvent_};
    if (WaitForMultipleObjects(2, openWaits, FALSE, INFINITE) != WAIT_OBJECT_0) return;

    // 声音：编码器打开之后、抓第一帧之前开采集（打开要几十毫秒到一秒多，抓早了画面早就过去了）。
    // 打不开就记下原因和是哪一种、停下：编码线程照常收尾（不写文件尾、删掉临时文件、onStopped），
    // 主窗口拿 audioProblem() 换说明（「录视频的声音」设计文档 7.1）
    if (config_.audio.system || config_.audio.microphone) {
        // COM 由这条线程自己初始化、自己收（audiocap::open 看到 S_FALSE 当场配平，不算它的）
        if (!com.init()) {
            audioProblem_ = audiocap::Problem::Other;
            wchar_t hex[16] = {};
            _snwprintf_s(hex, 16, _TRUNCATE, L"%08lX", (unsigned long)com.result);
            wchar_t text[320] = {};
            i18n::format(text, 320, i18n::Id::CoreErrWithHex, i18n::tr(i18n::Id::CoreErrInitCom), hex);
            recordFailure(text);
            SetEvent(stopEvent_);  // 让编码线程停下来
            return;
        }
        audiocap::Problem problem = audiocap::Problem::None;
        wchar_t reason[256] = {};
        audio_ = audiocap::open(config_.audio, &problem, reason, 256);
        if (!audio_) {
            audioProblem_ = problem;
            wchar_t text[320] = {};
            i18n::format(text, 320, i18n::Id::CoreErrOpenAudioCapture, reason);
            recordFailure(text);
            SetEvent(stopEvent_);  // 让编码线程停下来
            return;
        }
    }

    LARGE_INTEGER frequency = {};
    LARGE_INTEGER base = {};
    LARGE_INTEGER now = {};
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&base);
    // 负值的到期时间是相对时间，单位 100 纳秒；用它把「还剩多久」换算出来
    const LONGLONG hundredNsPerSecond = 10000000;
    const LONGLONG frameTicks = frequency.QuadPart / config_.fps;
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                          TIMER_MODIFY_STATE);
    const yuv::Matrix matrix = yuv::matrixForSize(width_, height_);
    bool stopping = false;
    bool failed = false;
    bool soundPaused = false;  // 声音跟着画面一起停、一起走
    long long tick = 0;
    long long lastGrab = 0;    // 最后一帧抓完的时刻（退出循环后最后 pump 一次要用）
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
        // 每一轮都看一眼停止事件。下面「已经落后」的那一支不做任何等待、直接接着抓：每一轮都超过一个节拍的话
        // （30 帧、刷新率低的屏、机器忙），循环一次等待都走不到，停止就永远没人理，「结束」卡在「正在保存…」
        // （整体审查查出来的；GIF 的 Recorder 有同一个结构，一起改了）
        if (WaitForSingleObject(stopEvent_, 0) == WAIT_OBJECT_0) break;
        // 暂停：节拍序号不往前数（暂停的这段时间既没有画面也不占时长），等「继续」或「停止」。
        // 声音也停：进「等继续」之前停采，出来之后丢掉攒着的重新开始（设计文档 4.6）
        bool wasPaused = false;
        while (paused_) {
            wasPaused = true;
            if (audio_ && !soundPaused) {
                audiocap::pause(audio_);
                soundPaused = true;
            }
            HANDLE pauseWaits[2] = {stopEvent_, resumeEvent_};
            if (WaitForMultipleObjects(2, pauseWaits, FALSE, INFINITE) == WAIT_OBJECT_0) {
                // 停止事件是手动复位的，也没人来清 paused_：不 break 的话条件还是真，
                // 置位的等待立刻返回，这里就成了空转（「暂停之后放弃」走的正是这条路）
                stopping = true;
                break;
            }
        }
        if (stopping) break;
        if (wasPaused && config_.clickHighlight) {
            // 暂停期间丢掉旧涟漪并重新对齐按键状态，避免恢复第一帧误触发或残留旧圆环
            clickTracker.count = 0;
            clickTracker.leftDown = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
            clickTracker.rightDown = (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
        }
        if (wasPaused && config_.keyDisplay) {
            // 暂停之后继续的第一拍：现在按着的键重新记成「已经按着」（暂停热键的 Ctrl+Alt 不算，设计 5.3）
            keydisp::poll(&keyState_, GetTickCount64(), config_.ownHotkeys, config_.ownHotkeyCount, true);
        }
        if (soundPaused) {
            audiocap::resume(audio_);
            soundPaused = false;
        }

        EnterCriticalSection(&grabLock_);
        const bool skip = paused_ != 0 || WaitForSingleObject(stopEvent_, 0) == WAIT_OBJECT_0;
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
        if (skip) continue;
        if (!frame) {
            setError(failure, 256, i18n::tr(i18n::Id::CoreErrGrabScreen));
            failed = true;
            break;
        }
        if (audio_) {
            // 抓完这一瞬间的时刻：这一拍里到的声音包按它放到时间轴上（第 tick 帧在 tick / fps 秒，设计文档 4.3）
            QueryPerformanceCounter(&now);
            lastGrab = now.QuadPart;
            audiocap::pump(audio_, tick, config_.fps, lastGrab);
        }
        // 队列满了就丢掉这一帧：节拍照样往前数，编码线程会把空缺补上（设计文档 4.1）
        EnterCriticalSection(&queueMutex_);
        const int slot = queueCount_ < kMaxQueued ? (queueHead_ + queueCount_) % kMaxQueued : -1;
        LeaveCriticalSection(&queueMutex_);
        if (slot >= 0) {
            unsigned char* const y = queueFrames_ + (size_t)slot * frameBytes_;
            unsigned char* const uv = y + (size_t)width_ * height_;
            // 抓到的画面可能比输出大 1 像素（输出宽高向下取偶）：转换取左上角的 width_×height_
            if (!yuv::bgrxToNv12(frame, capture.width() * 4, width_, height_, y, width_, uv, width_, matrix)) {
                setError(failure, 256, i18n::tr(i18n::Id::CoreErrColorConvert));
                failed = true;
                break;
            }
            slotTicks_[slot] = tick;  // 槽还没进队列（没 ReleaseSemaphore），只有这条线程碰它
            EnterCriticalSection(&queueMutex_);
            ++queueCount_;
            LeaveCriticalSection(&queueMutex_);
            ReleaseSemaphore(queueNotFull_, 1, nullptr);
        }
        ++tick;
        ticks_ = tick;

        // 下一帧的目标时刻 = 起点 + 节拍序号 × 每帧时长（对齐绝对时间，和 GIF 的 Recorder 相同）
        const LONGLONG target = base.QuadPart + tick * frameTicks;
        QueryPerformanceCounter(&now);
        if (now.QuadPart >= target) {
            // 已经落后（暂停之后继续也会走到这儿）：以当前时刻重新对齐，不连发补帧
            base.QuadPart = now.QuadPart - tick * frameTicks;
            continue;
        }
        const LONGLONG due = (target - now.QuadPart) * hundredNsPerSecond / frequency.QuadPart;
        if (timer && due > 0) {
            LARGE_INTEGER relative = {};
            relative.QuadPart = -due;
            if (SetWaitableTimer(timer, &relative, 0, nullptr, nullptr, FALSE)) {
                HANDLE tickWaits[3] = {stopEvent_, pauseEvent_, timer};
                const DWORD wake = WaitForMultipleObjects(3, tickWaits, FALSE, INFINITE);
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
    if (audio_) {
        // 最后再取一次：之后才到的包不要了，音轨比画面短十几毫秒（设计文档 4.3）。按「下一拍本该在的时刻」
        // 算位置，这一段就接在最后一帧后面。暂停中停下来的不用：采集已经停了
        if (!soundPaused && tick > 0) {
            audiocap::pump(audio_, tick, config_.fps, lastGrab + frameTicks);
        }
        // 设备中途没了的标志留给主窗口（开播放器时写在信息行上）
        systemAudioLost_ = audiocap::systemLost(audio_);
        microphoneAudioLost_ = audiocap::microphoneLost(audio_);
        // 设备的接口在这条线程上放掉：它们是在这儿建的，这条线程的 COM 也还开着（函数出口才收）。
        // 环形缓冲留着给编码线程取最后一段，内存由编码线程上的 close 放
        audiocap::stop(audio_);
    }
    if (failed) {
        recordFailure(failure);  // 只记第一条
        SetEvent(stopEvent_);    // 让编码线程停下来：这一段已经失败了
    }
}
