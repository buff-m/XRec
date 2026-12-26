// 视频编码（MP4 / H.264）：显卡的硬件编码器优先，用不了就退回 Windows 自带的软编码器。边录边写文件。
// ffmpeg 的头文件只在 videnc.cpp 里包含，对外全部是不透明句柄。
// 所有的函数都要在同一条工作线程上调用：Media Foundation 的编码器要求这条线程的 COM 不能是单线程套间
//（STA）——界面线程通常就是 STA。没初始化时 ffmpeg 会自己按多线程套间（MTA）初始化
//（libavcodec/mf_utils.c 的 init_com_mf），要担心的只是「已经按 STA 初始化过的线程」。
// 打开和关闭都比较慢（各要几十到四百多毫秒），别放在界面线程上。
#pragma once

#include <stddef.h>

namespace videnc {

struct Encoder;  // 不透明句柄

enum class Backend { None, Hardware, Software };

struct Options {
    int fps = 25;               // 恒定帧率
    int bitrate = 0;            // 目标平均码率，bit/s，必须大于 0
    int maxBitrate = 0;         // 码率上限，bit/s。不大于 0 时按目标码率算
    int gopSeconds = 2;         // 关键帧间隔（秒），必须大于 0
    bool softwareOnly = false;  // 「强制软件编码」：跳过硬件
    // 音轨：0 不带声音（文件和没有这个选项时一模一样）；1 单声道（64 kbit/s）；2 立体声（128 kbit/s）。
    // 带了音轨时声音一律 48 kHz，用 Media Foundation 的 AAC 编码器（aac_mf）
    int audioChannels = 0;
};

// 打开编码器并建好输出文件。硬件打不开（或者 options.softwareOnly）就用软编码器；都打不开返回 nullptr。
// 失败的原因（UTF-8）写进 error。成功时：
//   *backend   用上了哪一个（可以为空）。硬件编码器打开成功不代表能用：它收不下第一帧时会换成
//              软编码器从头来，所以这个值要到第一帧交出去之后才作数（之后用 backendOf 问）
//   name       编码器的名字（UTF-8，抓不到是空串；name 可以为空）
// 失败时 *noEncoder（可以为空）说清楚败在哪一步：真 = 硬件和软件两个编码器都打不开（例如 Windows N 版
// 没装媒体功能包）；假 = 别的原因（参数不对、内存不足、输出文件建不出来），这些和编码器装没装无关，
// 调用方要把 error 里的原因给用户看，别换成「没有编码器」的说明
// 失败时不留下文件。
Encoder* open(int width, int height, const Options& options, const wchar_t* path, Backend* backend,
              char* name, size_t nameChars, char* error, size_t errorChars, bool* noEncoder = nullptr);

// 现在用的是哪一个。编码器没打开是 None。
Backend backendOf(const Encoder* enc);

// 编码器的名字（UTF-8），和 open 时给的 name 是同一个（换成软编码器之后跟着变）。
void copyEncoderName(const Encoder* enc, char* out, size_t outChars);

// 交出一帧 NV12。帧按交出的顺序编号，每帧的时长相同。画面在调用返回之前就被拷走了，调用方的缓冲可以马上复用。
// 失败返回 false，原因写进 error；之后这一段已经坏了，只能 close（finish 会直接失败，
// 不可能再写出一个帧数变少的合法文件）。
bool addFrame(Encoder* enc, const unsigned char* yPlane, int yStride, const unsigned char* uvPlane, int uvStride,
              char* error, size_t errorChars);

// 交出一段声音：交错的 16 位 PCM，audioChannels 路、48 kHz，frames 是帧数。调用方按顺序给连续的声音，
// 一段的长度随意（内部攒够 1024 帧交一次）。和 addFrame 一样，失败之后这一段只能 close。
// 第一帧画面交成功之前不要交声音：硬件编码器收不下第一帧时整个文件会从头重建（见 addFrame）。
// 没带音轨的编码器上调用返回 false
bool addAudio(Encoder* enc, const short* pcm, int frames, char* error, size_t errorChars);

// 结束：先冲刷声音、再冲刷画面、写文件尾。之后还要调 close。一帧都没交过就 finish 是失败的；
// addFrame 失败过之后 finish 也直接失败（报「前面有一帧没交进去」）。finish 失败之后（或者
// addFrame 失败之后）只能 close。
// 失败返回 false，原因写进 error，close 时不留下文件。重复调用直接成功。
bool finish(Encoder* enc, char* error, size_t errorChars);

// 释放（关编码器、关文件）。没成功 finish 过（放弃、出错）就把输出文件删掉。传空指针什么也不做。
void close(Encoder* enc);

}  // namespace videnc
