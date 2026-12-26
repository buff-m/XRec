#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <stddef.h>

#include "framestore.h"
#include "gifenc.h"
#include "keydisp.h"

// 一次录制：后台线程按固定帧率抓屏，把有变化的画面写进帧缓存，同时累计调色板。
// 内存占用与录制时长无关。
class Recorder {
public:
    struct Config {
        RECT region = {};  // 虚拟屏幕坐标，物理像素
        int fps = 10;
        int percent = 100;  // 100 / 75 / 50
        bool recordPointer = true;    // 录制鼠标指针
        bool clickHighlight = false;  // 点击高亮（左右键涟漪）
        bool keyDisplay = false;      // 把按下的键画进画面（录制辅助设计文档 5.3）
        hotkey::Combo ownHotkeys[keydisp::kMaxOwnHotkeys];  // 程序自己的热键，按键显示不显示它们
        int ownHotkeyCount = 0;
        bool pointerHalo = false;  // 指针高亮圈（要 recordPointer 才生效）
        int pointerScale = 100;    // 指针放大：100 / 200
    };

    struct Hooks {
        void* ctx = nullptr;
        // 录制线程完全结束后，在录制线程上调用一次
        void (*onStopped)(void* ctx) = nullptr;
    };

    Recorder();
    ~Recorder();
    Recorder(const Recorder&) = delete;
    Recorder& operator=(const Recorder&) = delete;

    // 启动录制线程。失败返回 false，原因写进 error。
    // 可以反复调用（程序常驻托盘，每录一段调用一次）：上一段留下的线程句柄会被关掉。
    bool start(const Config& config, const Hooks& hooks, wchar_t* error, size_t errorChars);

    // 暂停 / 继续。任何线程都可以调用。抓帧线程在下一个节拍之前停下来，节拍序号不往前数（暂停的那段时间
    // 既没有画面也不占时长，恢复之后走「已经落后、以当前时刻重新对齐」的那一支，暂停的时长不进时间轴）。
    // requestPause 返回前会同步等待正在进行的那一次抓屏（capture.grab）完成，保证返回后在恢复前不再抓取新帧；
    // 没在录制时调用什么也不发生
    void requestPause();
    void requestResume();

    // 请求停止。任何线程都可以调用；返回前会同步等待正在进行的那一次抓屏（capture.grab）完成，
    // 保证返回后不再抓取新帧；线程真正结束由 hooks.onStopped 通知。
    void requestStop();

    // 录制结束后取出产物，调用方接管所有权（成功返回 true）。
    // 录制失败时产物会被丢弃，返回 false，原因见 error()。
    bool takeResult(FrameStore** store, gifenc::Encoder** encoder);

    const wchar_t* error() const { return error_; }

    // 录制过程中可以随时读取的进度（x64 上对齐的 64 位读取本身是原子的）
    long long ticks() const { return ticks_; }
    long long frames() const { return frames_; }

private:
    static unsigned __stdcall threadEntry(void* self);
    void run();
    void releaseThread();  // 关掉上一段留下的线程句柄和停止事件

    Config config_ = {};
    Hooks hooks_ = {};
    HANDLE thread_ = nullptr;
    HANDLE stopEvent_ = nullptr;
    HANDLE pauseEvent_ = nullptr;   // 手动复位：置位表示「暂停着」，打断节拍之间的等待
    HANDLE resumeEvent_ = nullptr;  // 自动复位：叫醒等「继续」的抓帧线程
    volatile LONG paused_ = 0;
    CRITICAL_SECTION grabLock_ = {};
    FrameStore* store_ = nullptr;      // 录制结束后移交给调用方
    gifenc::Encoder* encoder_ = nullptr;
    keydisp::State keyState_;          // 按键显示的状态（录制线程上用）
    bool succeeded_ = false;
    wchar_t error_[256] = {};
    volatile LONG64 ticks_ = 0;
    volatile LONG64 frames_ = 0;
};
