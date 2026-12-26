// 声音的采集（WASAPI）：麦克风、一台输出设备的环回（录系统声音）。采到的包按时刻放到时间轴上，混成一条
// 16 位的 PCM 放进环形缓冲，编码线程来取（「录视频的声音」设计文档 4.2、4.3）。
// 只管采集：不碰 ffmpeg、不碰界面。open、pump、pause、resume、stop 只在抓帧线程上调用；take 在编码线程上调
// （里面有一把锁、只动环形缓冲）；close 在编码线程上、抓帧线程退出之后调（只放内存）。列设备例外，是界面线程调的。
// 别在带窗口的线程上 open、pump、close：open 会把这条线程变成多线程套间、close 再收掉，中间这条线程
// 画的窗口（Direct2D 的对象）所在的套间跟着没了；要采集就自己起一条线程（videorec 的抓帧线程、
// 单元测试里的环回探针都是）
#pragma once

#include <stddef.h>

namespace audiocap {

constexpr int kRate = 48000;  // 录下来的声音一律 48 kHz
constexpr int kIdleMs = 60;    // 一路这么久没有新包、手里也空着，就当这一段是空的（设计文档 4.3）
constexpr int kIdChars = 200;  // 设备编号的缓冲放得下几个字（列设备、录制的 Config、videorec 留的副本都按它）

struct Config {
    bool system = false;                    // 录系统声音：所选输出设备的环回
    bool microphone = false;                // 录麦克风
    const wchar_t* microphoneId = nullptr;  // 设备编号；空 = 默认录音设备
    const wchar_t* outputId = nullptr;      // 设备编号；空 = 默认输出设备
};

// 打不开是哪一种。主窗口按它换说明；Other 用 error 里的话（设计文档 7.1）
enum class Problem { None, NoMicrophone, MicrophoneBlocked, DeviceMissing, NoOutputDevice, Other };

struct Device {
    wchar_t id[kIdChars];
    wchar_t name[128];
};

// 列出现在接着的设备（capture 为真列麦克风，为假列输出）。返回个数，装不下的不列。
// 界面线程上调用；COM 由调用方初始化过（没初始化过时这里临时初始化一下）
int listDevices(bool capture, Device* out, int max);

class Capture;  // 不透明

// 打开并开始采集。失败返回空指针：problem 说哪一种（可以为空），error（UTF-16，可以为空）是给用户看的一句话。
// 两个都勾着时混成一条：只勾麦克风是单声道，勾了系统声音是立体声（麦克风那一路也按立体声向设备要）。
// 抓帧线程上的 COM 没初始化过时这里按多线程套间初始化，close 时收掉；已经初始化过的（videorec 的抓帧线程就是，
// 这里得到 S_FALSE）当场配平、不算自己的——COM 的账是「谁初始化、谁收」，不跟着采集对象走到别的线程上去
Capture* open(const Config& config, Problem* problem, wchar_t* error, size_t errorChars);

// 这一拍：刚抓完的是第 frame 帧（帧率 fps），抓完那一瞬间的 QueryPerformanceCounter 是 qpc。
// 把这一拍里到的包取走，按时刻放到时间轴上（第 k 帧在 k / fps 秒，设计文档 4.3），混好写进环形缓冲。
// 抓帧线程在每一拍抓完画面之后调用一次；暂停中调用什么都不做
void pump(Capture* capture, long long frame, int fps, long long qpc);

// 从环形缓冲取走声音（交错的 16 位样本），返回取了几帧（没有可取的是 0）。编码线程调用，和 pump 之间有锁。
// 缓冲里最多存 1 秒，满了再写会丢掉最旧的（记一条日志）
int take(Capture* capture, short* out, int frames);

// 混出来的声道数：只勾了麦克风是 1，勾了系统声音是 2
int channels(const Capture* capture);

// 第 index 路是不是麦克风（不是就是输出设备的环回）。路是按勾了哪几个紧缩着排的：只勾系统声音时第 0 路就是
// 输出设备。设备中途没了记到麦克风还是系统声音的账上看的是它，不是序号；越界返回假
bool trackIsMicrophone(const Capture* capture, int index);

// 暂停：停掉采集。继续：丢掉攒着的，重新启动。时间轴上暂停的那一段既没有画面也没有声音
void pause(Capture* capture);
void resume(Capture* capture);

// 录制中麦克风 / 输出设备没了：那一路从那以后是静音，录制照常
bool microphoneLost(const Capture* capture);
bool systemLost(const Capture* capture);

// 停掉采集、放掉设备的接口。抓帧线程在最后一次 pump 之后、退出之前调（设备的接口是在这条线程上建的，
// 这条线程的 COM 还初始化着）：环形缓冲和「设备中途没了」的标志留着，编码线程还要取走最后一段、主窗口要读标志。
// 之后不能再 pump / pause / resume；take 照常。可以反复调用
void stop(Capture* capture);

// 停掉、释放（抓帧线程退出之后调，只放内存；没 stop 过的在这里 stop——同一条线程上 open、pump、close 的用法）。
// 传空指针什么也不做
void close(Capture* capture);

}  // namespace audiocap
