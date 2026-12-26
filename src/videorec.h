// 视频录制：抓帧线程按固定节拍抓屏、转成 NV12 放进一个最多 8 帧的队列；编码线程从队列取帧交给编码器，
// 压出来的数据直接写进临时文件（MP4 / H.264）。设计文档 4.1–4.5。
// 声音（「录视频的声音」设计文档 4.5）：Config 里要了声音时，抓帧线程在编码器打开之后开采集，每一拍抓完画面
// 调一次 audiocap::pump；编码线程每交完一帧画面，把采到的声音取走交给编码器（混成一条 AAC 音轨）
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <stddef.h>

#include "audiocap.h"
#include "keydisp.h"
#include "videnc.h"

class VideoRecorder {
public:
    struct Config {
        RECT region = {};         // 虚拟屏幕坐标，物理像素
        int fps = 25;
        int percent = 100;        // 100 / 75 / 50
        bool recordPointer = true;    // 录制鼠标指针
        bool clickHighlight = false;  // 点击高亮（左右键涟漪）
        bool keyDisplay = false;      // 把按下的键画进画面（录制辅助设计文档 5.3）
        hotkey::Combo ownHotkeys[keydisp::kMaxOwnHotkeys];  // 程序自己的热键，按键显示不显示它们
        int ownHotkeyCount = 0;
        bool pointerHalo = false;  // 指针高亮圈（要 recordPointer 才生效）
        int pointerScale = 100;    // 指针放大：100 / 200
        videnc::Options options;  // 码率、关键帧间隔、要不要强制软件编码。帧率以 fps 为准（options.fps 会被它盖掉）；
                                  // 音轨按 audio 定（audioChannels 也被它盖掉）
        audiocap::Config audio;   // 录不录声音、用哪个设备。两个都假时不碰声音，文件和没有这个选项时一模一样
    };

    struct Hooks {
        void* ctx = nullptr;
        void (*onStopped)(void* ctx) = nullptr;  // 两条线程都结束之后，在编码线程上调用一次
    };

    VideoRecorder();
    ~VideoRecorder();
    VideoRecorder(const VideoRecorder&) = delete;
    VideoRecorder& operator=(const VideoRecorder&) = delete;

    // 启动两条线程，写进 %TEMP% 下的一个临时文件。失败返回 false，原因写进 error。
    // 可以反复调用（程序常驻托盘，每录一段调用一次）：上一段留下的线程和句柄会被关掉。
    bool start(const Config& config, const Hooks& hooks, wchar_t* error, size_t errorChars);

    // 暂停 / 继续。任何线程都可以调用。抓帧线程在下一个节拍之前停下来，节拍序号不往前数（暂停的那段时间
    // 既没有画面也不占时长）；编码线程把队列里剩下的帧编完，在那儿等着。没在录制时调用什么也不发生。
    // requestPause 返回前会同步等待正在进行的那一次抓屏（capture.grab）完成，保证返回后在恢复前不再抓取新帧。
    void requestPause();
    void requestResume();

    // 结束：抓帧线程停下，返回前会同步等待正在进行的那一次抓屏（capture.grab）完成并保证之后不再抓取新帧；
    // 编码线程把队列里的帧编完、写文件尾，两条线程都退出后 onStopped。
    void requestStop();
    // 放弃：同 requestStop，但不写文件尾、不留文件，也更快。**现在只有测试在用**：程序里的放弃和退出走的是
    // requestStop——界面要照常收到「已停止」来收掉录制框和录制条，临时文件停了之后由调用方删（app->discardAfterStop、
    // quitAfterStop）；出错是线程自己发现、自己停下，也不用它
    void abort();

    // 录制结束后取出临时文件的路径，调用方接管这个文件（成功返回 true）。
    // 失败或放弃时返回 false，临时文件已经删掉，原因见 error()（放弃不是错误，error() 是空的）。
    bool takeResult(wchar_t* path, size_t pathChars);

    const wchar_t* error() const { return error_; }
    // 失败是因为一个编码器都打不开（例如 Windows N 版没装媒体功能包）：调用方按这个换一句说明
    bool noEncoder() const { return noEncoder_; }
    // 要了声音、采集却打不开：是哪一种（主窗口按它换说明，「录视频的声音」设计文档 7.1）。没要声音、
    // 打开成功了都是 None
    audiocap::Problem audioProblem() const { return audioProblem_; }
    // 录制中麦克风 / 输出设备没了：那一路从那以后是静音，文件照常生成。录制结束后读才有意义
    bool systemAudioLost() const { return systemAudioLost_; }
    bool microphoneAudioLost() const { return microphoneAudioLost_; }

    // 录制过程中可以随时读取的进度（x64 上对齐的 64 位读取本身是原子的）
    long long ticks() const { return ticks_; }    // 抓到了多少个节拍（暂停期间不涨）
    long long frames() const { return frames_; }  // 交给了编码器多少帧（含补的）
    // 用上了哪一个编码器。到第一帧交出去之后才作数（见 videnc::open）
    videnc::Backend backend() const { return backend_; }

private:
    static constexpr int kMaxQueued = 8;  // 队列最多 8 帧（设计文档 4.1）

    static unsigned __stdcall encoderEntry(void* self);
    static unsigned __stdcall captureEntry(void* self);
    void encodeRun();
    void captureRun();
    // 从队列取一帧交给编码器，两帧序号之间的空缺先把前一帧再交几遍（util::framesToFill）。
    // 失败返回 false：这一段已经坏了，只能 close。槽位编完才还给抓帧线程
    bool consumeOne(videnc::Encoder* encoder, long long* previousTick, char* utf8Error, size_t utf8Chars);
    bool deliverFrame(videnc::Encoder* encoder, const unsigned char* yPlane, const unsigned char* uvPlane,
                      char* utf8Error, size_t utf8Chars);
    // 把环形缓冲里现成的声音取走交给编码器。失败返回 false：这一段已经坏了，只能 close
    bool deliverAudio(videnc::Encoder* encoder, char* utf8Error, size_t utf8Chars);
    void recordFailure(const wchar_t* text);               // 只记第一条
    void failWith(const wchar_t* what, const char* utf8);  // videnc 的报错是 UTF-8，转成宽字符再记
    void releaseThread();                                  // 等线程退出、关句柄、放缓冲、删没被取走的临时文件

    Config config_ = {};
    Hooks hooks_ = {};
    int width_ = 0;   // 输出画面的尺寸（宽高向下取偶，H.264 的 4:2:0 要求）
    int height_ = 0;
    size_t frameBytes_ = 0;                 // 一帧 NV12 的字节数
    unsigned char* queueFrames_ = nullptr;  // kMaxQueued 个队列槽 + 1 块「上一帧」的副本，一块 HeapAlloc
    long long slotTicks_[kMaxQueued] = {};  // 每个槽里是第几个节拍
    int queueHead_ = 0;                     // 编码线程下一个要取的槽
    int queueCount_ = 0;                    // 队列里的帧数（抓帧线程加、编码线程减，都要拿锁）
    CRITICAL_SECTION queueMutex_ = {};
    CRITICAL_SECTION grabLock_ = {};
    HANDLE encoderThread_ = nullptr;
    HANDLE captureThread_ = nullptr;
    HANDLE stopEvent_ = nullptr;     // 手动复位：requestStop / abort / 一边失败都设它
    HANDLE pauseEvent_ = nullptr;    // 手动复位：置位表示「暂停着」，打断节拍之间的等待
    HANDLE resumeEvent_ = nullptr;   // 自动复位：叫醒等「继续」的抓帧线程
    HANDLE startEvent_ = nullptr;    // 手动复位：编码器打开成功，抓帧线程开始
    HANDLE queueNotFull_ = nullptr;  // 信号量：队列里有几帧
    wchar_t tempPath_[MAX_PATH] = {};  // 临时文件；takeResult 之后清空（文件归调用方）
    bool succeeded_ = false;
    bool noEncoder_ = false;
    // 声音：抓帧线程 open / pump / pause / resume / stop（放设备的接口），两条线程都结束之后编码线程 close
    // （它还要取最后一段；这里只放内存）
    audiocap::Capture* audio_ = nullptr;
    // 设备编号自己留一份（start 拷进来，config_.audio 指向它们）：抓帧线程要等编码器打开（几百毫秒）之后才读，
    // 到那时调用方的字符串不能已经改了（「声音设备」小窗一保存就改主窗口里的那一份）或者没了（栈上的缓冲）
    wchar_t audioMicId_[audiocap::kIdChars] = {};
    wchar_t audioOutputId_[audiocap::kIdChars] = {};
    audiocap::Problem audioProblem_ = audiocap::Problem::None;
    bool systemAudioLost_ = false;
    bool microphoneAudioLost_ = false;
    wchar_t error_[256] = {};
    volatile LONG paused_ = 0;
    volatile LONG abort_ = 0;
    volatile LONG64 ticks_ = 0;
    volatile LONG64 frames_ = 0;
    long long encodedCount_ = 0;  // 编码线程私有的计数，每交出一帧更新到 frames_
    videnc::Backend backend_ = videnc::Backend::None;
    keydisp::State keyState_;     // 按键显示的状态（抓帧线程上用）
};
