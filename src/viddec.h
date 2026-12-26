// 视频文件的读取与解码（播放器用）：先试显卡的硬件解码，用不了就退回 ffmpeg 自带的软解，交出来的画面是 BGRX。
// ffmpeg 的头文件只在 viddec.cpp 里包含，对外全部是不透明句柄。
// 所有的函数都要在同一条工作线程上调用：Direct3D 11 的设备上下文不是给几个线程同时用的。
#pragma once

#include <stddef.h>

namespace viddec {

struct Reader;  // 不透明句柄

enum class Backend { None, Hardware, Software };

struct Info {
    int width = 0;        // 画面的宽高（像素），从解出来的第一帧上读的
    int height = 0;
    double fps = 0;       // 平均帧率（帧/秒）。文件里没写的是 0
    double duration = 0;  // 时长（秒）。文件里没写的是 0。按画面算
    bool audio = false;   // 文件里有能解的 AAC 音轨
    int audioRate = 0;    // 声音的采样率、声道数
    int audioChannels = 0;
};

// 打开文件并解出第一帧。先试硬件（softwareOnly 为真时不试）：显卡接不上时 ffmpeg 不报错、悄悄退回软解的格式，
// 所以硬件用上了没有要到第一帧解出来才知道；第一帧解不出来就关掉重来一遍，按软解。
// 都不行返回 nullptr，原因（UTF-8）写进 error：文件读不了、不是 MP4、里面的编码不是 H.264、画面解不出来。
// 成功时 *backend 是实际用上的那一种（可以为空），*info 是文件的元信息（可以为空）。
// 文件里有 AAC 音轨（info->audio 为真）时声音也解出来，用 takeAudio 取；别的编码的音轨、解不开的声音都当没有
Reader* open(const wchar_t* path, bool softwareOnly, Backend* backend, Info* info, char* error, size_t errorChars);

// 交出下一帧：画面（BGRX，每像素 4 个字节，每行 width * 4 个字节）写进 bgrx，*time 是这一帧在文件里的
// 时刻（秒）。缓冲由调用方准备，大小是 width * height * 4。
// 返回 1：交出了一帧；0：到结尾了（之后再调用还是 0，要 seek 才会再有）；-1：出错，原因在 error。
int nextFrame(Reader* reader, unsigned char* bgrx, double* time, char* error, size_t errorChars);

// 跳到 time（秒）。封装器先落到它之前最近的关键帧，再一路解过去，中间的帧只解不显示；解到第一帧不早于
// time 的就停下，它就是下一次 nextFrame 交出来的那一帧。time 超过结尾时停在最后一帧。
// keepGoing 不为空时，每解一帧之前（第一帧之前也是）在调用它的这条线程上同步问一次——播放器的解码线程，
// 回调里只读界面线程写进原子量的状态，不要碰窗口、不要等界面线程——返回假就半路停下（用户又拖到别处去了）；
// ctx 原样传给它。
// 返回 1：跳到了；0：半路停下了——第一帧解出来之前就停的话手里是空的，否则手里还留着最后解出来的
// 那一个中间帧（接着 nextFrame 会把它交出来），两种都不能当结果用，所以返回 0 之后必须重新 seek；
// -1：出错，原因在 error，出错之后的状态没有保证——要么 close 重开，要么再 seek 一次（再 seek 是安全的）。
int seek(Reader* reader, double time, bool (*keepGoing)(void*), void* ctx, char* error, size_t errorChars);

// 取走已经解出来的声音：交错的 16 位 PCM（info->audioChannels 路、info->audioRate 采样率），最多 frames 帧，
// 写进 out；*time 是取到的第一帧在文件里的时刻（秒）。返回取了几帧：0 是现在没有（还没解出来、到结尾了，或者文件没有声音）。
// 解码线程每读一个包就往里放，最多存 2 秒，满了就丢（记日志），不会阻塞解码线程。
// **这是 viddec 里唯一能在别的线程上调用的函数**（界面线程）：里面有一把锁，只动 PCM 的队列。
// 跳转之后队列是空的，要等解码线程重新解
int takeAudio(Reader* reader, short* out, int frames, double* time);

// 关掉。传空指针什么也不做。
void close(Reader* reader);

}  // namespace viddec
