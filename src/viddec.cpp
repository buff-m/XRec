// 视频文件的读取与解码（播放器用）的实现。ffmpeg 的头文件只在这个文件里引入，对外全部是不透明句柄。
#include "viddec.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>  // 路径转换（WideCharToMultiByte）；viddec.h 自己不带 windows.h

#include "avlog.h"
#include "i18n.h"
#include "util.h"
#include "yuv.h"

#pragma warning(push)
#pragma warning(disable : 4100 4201 4255 4324 4456 4457 4458 4459 4701 4702 4706 4996)
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/error.h>
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
#include <libavutil/pixdesc.h>
#include <libavutil/rational.h>
}
#pragma warning(pop)

namespace viddec {

struct Reader {
    AVFormatContext* format = nullptr;
    AVCodecContext* codecCtx = nullptr;
    AVBufferRef* device = nullptr;  // 硬件解码用的 Direct3D 11 设备。软解时是空
    AVBufferRef* frames = nullptr;  // 硬件帧上下文：解码器建的那一份，我们多留一个引用（见 pickFormat）
    int framesWidth = 0;            // 那一份是按多大的编码画面建的（像素）。画面的尺寸变了就不能再用它
    int framesHeight = 0;
    AVFrame* frame = nullptr;       // 解码器交出来的帧
    AVFrame* swFrame = nullptr;     // 硬件解出来的那一帧读回内存之后的那一份
    AVFrame* held = nullptr;        // 已经解出来、还没交出去的那一帧（open 和 seek 之后的第一帧）
    AVPacket* packet = nullptr;
    int streamIndex = -1;
    bool draining = false;          // 文件读完了，正在冲刷解码器
    bool hardware = false;          // 现在用的是硬件解码
    int width = 0;                  // 画面的宽高（像素）
    int height = 0;
    double lastTime = 0;            // 最近交出去的一帧的时刻（秒）
    yuv::Matrix matrix = yuv::Matrix::Bt601;
    // 声音。文件里有能解的 AAC 音轨时 audioCtx 才非空；audioLock 在 open 里建、close 里删，中间一直可用
    AVCodecContext* audioCtx = nullptr;
    AVFrame* audioFrame = nullptr;
    int audioIndex = -1;
    int audioRate = 0;
    int audioChannels = 0;
    double audioLastTime = 0;     // 最近一个声音帧的末尾时刻（秒）：没有时间戳的帧按它算
    double audioSkipUntil = -1;   // 跳转之后：丢掉时刻早于它的样本；-1 表示不在跳转之后
    CRITICAL_SECTION audioLock = {};
    short* audioBuffer = nullptr;  // 交错的 16 位样本，环形队列：最多存 2 秒
    int audioCapacity = 0;         // audioBuffer 放得下几帧
    int audioHead = 0;             // 队头在 audioBuffer 的哪儿
    int audioCount = 0;            // 存了几帧（后面三个都要拿 audioLock）
    double audioHeadTime = 0;      // 队头那一帧的时刻（秒）
    bool audioOverflowLogged = false;  // 队列满过、丢过声音：日志只记一条（只有解码线程碰它）
};

namespace {

// ---- 声音 ----

constexpr int kAudioSeconds = 2;  // 解出来的声音最多存这么多秒

// 声音解不了了（解码器打不开、解到一半出错、格式不认）：当文件没有声音，记一条日志。画面照常。
// 调用方在解码线程上
void disableAudio(Reader* r, const char* what, int reason) {
    if (what) {
        char text[512] = {};
        avlog::formatError(text, sizeof(text), what, reason);
        util::logPrint(text);
    }
    // 播放器的界面线程可能正在 takeAudio 里从队列往外拷：关解码器、放缓冲、清计数都要拿着锁（采样率和声道数也是
    // takeAudio 在锁里读的）。调用它的几处（openAudio、pushAudio、receiveAudio、teardown）都不带着锁
    EnterCriticalSection(&r->audioLock);
    avcodec_free_context(&r->audioCtx);
    av_frame_free(&r->audioFrame);
    if (r->audioBuffer) util::detail::freeObject(r->audioBuffer);
    r->audioBuffer = nullptr;
    r->audioCapacity = r->audioHead = r->audioCount = 0;
    r->audioRate = r->audioChannels = 0;
    LeaveCriticalSection(&r->audioLock);
    r->audioIndex = -1;
}

// 打开第 index 条流的声音（调用方已经看过它是 AAC）。打不开不算文件的错：当没有声音，记日志
void openAudio(Reader* r, int index) {
    const AVCodecParameters* par = r->format->streams[index]->codecpar;
    const AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_AAC);
    r->audioCtx = codec ? avcodec_alloc_context3(codec) : nullptr;
    int ret = r->audioCtx ? 0 : AVERROR(codec ? ENOMEM : ENOSYS);
    if (ret >= 0) ret = avcodec_parameters_to_context(r->audioCtx, par);
    if (ret >= 0) ret = avcodec_open2(r->audioCtx, codec, nullptr);
    if (ret >= 0 && (r->audioCtx->sample_rate <= 0 || r->audioCtx->sample_rate > 192000 ||
                     r->audioCtx->ch_layout.nb_channels < 1 || r->audioCtx->ch_layout.nb_channels > 8)) {
        ret = AVERROR_INVALIDDATA;
    }
    if (ret >= 0) r->audioFrame = av_frame_alloc();
    if (ret >= 0 && !r->audioFrame) ret = AVERROR(ENOMEM);
    if (ret >= 0) {
        r->audioRate = r->audioCtx->sample_rate;
        r->audioChannels = r->audioCtx->ch_layout.nb_channels;
        r->audioCapacity = kAudioSeconds * r->audioRate;
        r->audioBuffer =
            (short*)util::detail::allocObject((size_t)r->audioCapacity * sizeof(short) * r->audioChannels);
        if (!r->audioBuffer) ret = AVERROR(ENOMEM);
    }
    if (ret < 0) {
        disableAudio(r, ret == AVERROR(ENOMEM) ? nullptr : i18n::trU8(i18n::U8Id::DecAudioOpenFailed), ret);
        if (ret == AVERROR(ENOMEM)) util::logPrint("player audio: out of memory, playing without sound");
        return;
    }
    r->audioIndex = index;
}

// 解码器交出来的一个声音帧（平面浮点）转成交错的 16 位样本放进队列。跳转之后早于目标的样本丢掉。
// 队列满了就丢掉这一帧（记一条日志），不等：解码线程不能在这儿堵住，见头文件 takeAudio 的说明。
// 日志只记第一次：只读画面不取声音的用法（selftest --audio 的读回核对）每一帧都会满，每帧记一条能刷几十行
void pushAudio(Reader* r) {
    const AVFrame* frame = r->audioFrame;
    if (frame->format != AV_SAMPLE_FMT_FLTP || frame->ch_layout.nb_channels != r->audioChannels ||
        frame->nb_samples <= 0) {
        disableAudio(r, i18n::trU8(i18n::U8Id::DecAudioFmtUnsupported), AVERROR_INVALIDDATA);
        return;
    }
    // 解码器交出来的帧，时刻是 1 / 采样率那个时间基下的样本序号
    double time = frame->pts != AV_NOPTS_VALUE ? (double)frame->pts / r->audioRate : r->audioLastTime;
    int offset = 0;
    if (r->audioSkipUntil >= 0) {
        const double end = time + (double)frame->nb_samples / r->audioRate;
        if (end <= r->audioSkipUntil) {
            r->audioLastTime = end;
            return;  // 整帧都早于跳转的目标
        }
        if (time < r->audioSkipUntil) {
            offset = (int)((r->audioSkipUntil - time) * r->audioRate);
            time = r->audioSkipUntil;
        }
        r->audioSkipUntil = -1;
    }
    r->audioLastTime = time + (double)frame->nb_samples / r->audioRate;
    const int frames = frame->nb_samples - offset;
    bool dropped = false;
    EnterCriticalSection(&r->audioLock);
    if (r->audioCount + frames > r->audioCapacity) {
        dropped = true;  // 声音排在了画面前面（外部文件）：放不下就不要了
    } else {
        if (r->audioCount == 0) r->audioHeadTime = time;
        const int tail = (r->audioHead + r->audioCount) % r->audioCapacity;
        for (int c = 0; c < r->audioChannels; ++c) {
            const float* plane = (const float*)frame->data[c] + offset;
            for (int i = 0; i < frames; ++i) {
                const double value = plane[i];
                const double clipped = value < -1.0 ? -1.0 : (value > 1.0 ? 1.0 : value);
                r->audioBuffer[((size_t)((tail + i) % r->audioCapacity)) * r->audioChannels + c] =
                    (short)(clipped * 32767.0 + (clipped >= 0 ? 0.5 : -0.5));
            }
        }
        r->audioCount += frames;
    }
    LeaveCriticalSection(&r->audioLock);
    if (dropped && !r->audioOverflowLogged) {
        r->audioOverflowLogged = true;
        util::logPrint("player audio: the sound queue is full, dropping sound (logged once)");
    }
}

// 把声音解码器里就绪的帧都收进队列。出错就关掉声音
void receiveAudio(Reader* r) {
    for (;;) {
        const int ret = avcodec_receive_frame(r->audioCtx, r->audioFrame);
        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) return;
        if (ret < 0) {
            disableAudio(r, i18n::trU8(i18n::U8Id::DecAudioFailed), ret);
            return;
        }
        pushAudio(r);
        if (!r->audioCtx) return;  // pushAudio 里关掉了（帧也已经放掉）
        av_frame_unref(r->audioFrame);
    }
}

// 让解码器从列表里挑像素格式：建了硬件设备就挑列表里第一个硬件格式（像素格式带 AV_PIX_FMT_FLAG_HWACCEL
// 的，现在启用的是 D3D11 那个），否则挑第一个非硬件的（软解只交出平面的 YUV420P）。
// 没建设备时不选硬件格式：那会是老式的那条路（解码器自己建设备），按现在的写法一帧也解不出来。
// 挑中硬件格式的同时把上次那份硬件帧上下文还给解码器。每次跳转之后的第一次解码它都重新协商格式：先把自己
// 拿着的帧上下文放掉，再建一份新的（二十个表面的纹理数组），而放掉的那一份并不真的还回去——这台机器上
// 每跳一次涨几十 KB，关掉解码器也不还。调用方先给了帧上下文，它见到有了就不建（ff_decode_get_hw_frames_ctx）
enum AVPixelFormat pickFormat(AVCodecContext* ctx, const enum AVPixelFormat* formats) {
    const enum AVPixelFormat* hardware = nullptr;
    const enum AVPixelFormat* software = nullptr;
    for (const enum AVPixelFormat* p = formats; *p != AV_PIX_FMT_NONE; ++p) {
        const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(*p);
        if (desc && (desc->flags & AV_PIX_FMT_FLAG_HWACCEL)) {
            if (!hardware) hardware = p;
        } else if (!software) {
            software = p;
        }
    }
    if (ctx->hw_device_ctx && hardware) {
        Reader* r = (Reader*)ctx->opaque;  // setup 里放的
        if (r->frames) {
            if (r->framesWidth != ctx->coded_width || r->framesHeight != ctx->coded_height) {
                av_buffer_unref(&r->frames);  // 流中途改了画面尺寸：旧的表面不够大，放掉让它重建
            } else {
                ctx->hw_frames_ctx = av_buffer_ref(r->frames);
            }
        }
        return *hardware;
    }
    return software ? *software : formats[0];
}

// 一帧在文件里的时刻（秒）。没有时间戳的帧（很少见）按上一帧的时刻算
double timeOf(const Reader* r, const AVFrame* frame) {
    const int64_t pts =
        frame->best_effort_timestamp != AV_NOPTS_VALUE ? frame->best_effort_timestamp : frame->pts;
    if (pts == AV_NOPTS_VALUE) return r->lastTime;
    return (double)pts * av_q2d(r->format->streams[r->streamIndex]->time_base);
}

// 色彩矩阵：文件里写了的按文件里写的（MP4 的 colr）。没写、或者写的是不认得的，按尺寸猜
yuv::Matrix matrixOf(const Reader* r) {
    switch (r->codecCtx->colorspace) {
    case AVCOL_SPC_BT709:
        return yuv::Matrix::Bt709;
    case AVCOL_SPC_BT470BG:
    case AVCOL_SPC_SMPTE170M:
        return yuv::Matrix::Bt601;
    default:
        return yuv::matrixForSize(r->width, r->height);
    }
}

// 把解码器手里那份硬件帧上下文记下来（多留一个引用，为什么要留着见 pickFormat）
void keepFrames(Reader* r) {
    AVBufferRef* old = r->frames;
    r->frames = r->codecCtx->hw_frames_ctx ? av_buffer_ref(r->codecCtx->hw_frames_ctx) : nullptr;
    r->framesWidth = r->codecCtx->coded_width;
    r->framesHeight = r->codecCtx->coded_height;
    av_buffer_unref(&old);
}

// 解出下一帧，放在 r->frame 里。返回 1：有一帧；0：文件读完了、解码器也交空了；负数：出错了（ffmpeg 的错误码）
int readFrame(Reader* r) {
    for (;;) {
        int ret = avcodec_receive_frame(r->codecCtx, r->frame);
        if (ret >= 0) {
            // 解码器手里换了别的帧上下文（第一次解出画面，或者重新协商之后的另一份）就跟上。
            // 比底下的对象（data），不是包装的引用指针：我们留的那份是从解码器那份 av_buffer_ref
            // 出来的另一个引用，同一个对象两个引用，比指针会把没换当成换了，硬解下每一帧都白做一次
            // 加引用、放引用
            const AVBufferRef* live = r->codecCtx->hw_frames_ctx;
            const bool same = (live == nullptr) == (r->frames == nullptr) && (!live || live->data == r->frames->data);
            if (!same) keepFrames(r);
            return 1;
        }
        if (ret == AVERROR_EOF) return 0;
        if (ret != AVERROR(EAGAIN)) return ret;
        // 解码器还要包。文件读完了（或者读到一半读不动了：文件被截短、盘上出错）就冲刷它，
        // 它把攒着的帧交出来，之后报 EOF
        if (r->draining) return 0;
        ret = av_read_frame(r->format, r->packet);
        if (ret < 0) {
            r->draining = true;
            ret = avcodec_send_packet(r->codecCtx, nullptr);
            if (ret < 0 && ret != AVERROR_EOF) return ret;
            continue;
        }
        if (r->audioCtx && r->packet->stream_index == r->audioIndex) {
            // 声音的包：交给声音解码器，收出来的帧进队列。包交给解码器之后归它所有。声音出错只关掉声音（disableAudio）
            ret = avcodec_send_packet(r->audioCtx, r->packet);
            av_packet_unref(r->packet);
            if (ret < 0 && ret != AVERROR(EAGAIN)) {
                disableAudio(r, i18n::trU8(i18n::U8Id::DecAudioSendFailed), ret);
            } else if (r->audioCtx) {
                receiveAudio(r);
            }
            continue;
        }
        if (r->packet->stream_index == r->streamIndex) {
            // 包交给解码器之后归解码器所有（引用被拿走），unref 只是把包恢复成空白。
            // send_packet 报 EAGAIN 只有「上一个包还压在解码器的入口缓冲里」一种情况（decode.c 的
            // buffer_pkt），而它压着的前提是 receive_frame 没把它解掉——能走到这里，说明上面的
            // receive_frame 已经报过 EAGAIN、入口是空的，所以那个分支到不了；留个判断只是防御
            ret = avcodec_send_packet(r->codecCtx, r->packet);
            if (ret < 0 && ret != AVERROR(EAGAIN)) {
                av_packet_unref(r->packet);
                return ret;
            }
        }
        av_packet_unref(r->packet);
    }
}

// 把 r->held 里的那一帧转成 BGRX 交给调用方
bool deliver(Reader* r, unsigned char* bgrx, double* time, char* error, size_t errorChars) {
    // 流中途改了画面尺寸（合法的 H.264：前后两段的 SPS 不同）时，r->width / height 还是打开时的旧值，
    // 按旧尺寸转换会越界读新尺寸的画面（旧的大就是读出分配的平面，旧的小只会转出左上角）。
    // pickFormat 为帧上下文处理了尺寸变化，这里也得跟上；报错并放掉手里这一帧，让调用方重新打开
    if (r->held->width != r->width || r->held->height != r->height) {
        av_frame_unref(r->held);
        avlog::setPlainError(error, errorChars, i18n::trU8(i18n::U8Id::DecSizeChangedMidway));
        return false;
    }
    // 尺寸不对转换没法做：4:2:0 的采样要求每边是 2 的倍数，尺寸也有 yuv 的 0x7fff 上限
    if (r->width <= 0 || r->height <= 0 || r->width > 0x7fff || r->height > 0x7fff) {
        av_frame_unref(r->held);
        avlog::setPlainError(error, errorChars, i18n::trU8(i18n::U8Id::DecSizeOutOfRange));
        return false;
    }
    if ((r->width & 1) || (r->height & 1)) {
        av_frame_unref(r->held);
        avlog::setPlainError(error, errorChars, i18n::trU8(i18n::U8Id::DecSizeOdd));
        return false;
    }
    const AVFrame* yuvFrame = r->held;
    // 硬件解出来的画面在显卡里，先读回内存（NV12）。读回是这条路里最慢的一步：硬件解码省的是 CPU，不是时间
    if (yuvFrame->format == AV_PIX_FMT_D3D11) {
        const int ret = av_hwframe_transfer_data(r->swFrame, r->held, 0);
        if (ret < 0) {
            avlog::formatError(error, errorChars, i18n::trU8(i18n::U8Id::DecHwTransferFailed), ret);
            av_frame_unref(r->held);
            return false;
        }
        yuvFrame = r->swFrame;
    }
    bool ok = false;
    if (yuvFrame->format == AV_PIX_FMT_NV12) {
        ok = yuv::nv12ToBgrx(yuvFrame->data[0], yuvFrame->linesize[0], yuvFrame->data[1], yuvFrame->linesize[1],
                             r->width, r->height, bgrx, r->width * 4, r->matrix);
    } else if (yuvFrame->format == AV_PIX_FMT_YUV420P) {
        ok = yuv::i420ToBgrx(yuvFrame->data[0], yuvFrame->linesize[0], yuvFrame->data[1], yuvFrame->linesize[1],
                             yuvFrame->data[2], yuvFrame->linesize[2], r->width, r->height, bgrx, r->width * 4,
                             r->matrix);
    }
    if (!ok) avlog::setPlainError(error, errorChars, i18n::trU8(i18n::U8Id::DecPixelFmtUnsupported));
    *time = r->lastTime = timeOf(r, r->held);  // 记下时刻：没有时间戳的帧按上一帧的时刻算
    if (yuvFrame == r->swFrame) av_frame_unref(r->swFrame);
    av_frame_unref(r->held);
    return ok;
}

// 收摊
void teardown(Reader* r) {
    avcodec_free_context(&r->codecCtx);  // 连它拿着的那份硬件设备和帧上下文的引用一起放掉
    disableAudio(r, nullptr, 0);         // 声音的解码器、帧、队列（不记日志）
    r->audioLastTime = 0;
    r->audioSkipUntil = -1;
    av_frame_free(&r->frame);
    av_frame_free(&r->swFrame);
    av_frame_free(&r->held);
    av_packet_free(&r->packet);
    av_buffer_unref(&r->frames);
    r->framesWidth = r->framesHeight = 0;
    av_buffer_unref(&r->device);
    if (r->format) avformat_close_input(&r->format);
    r->streamIndex = -1;
    r->draining = false;
    r->hardware = false;
    r->width = r->height = 0;
    r->lastTime = 0;
}

// 打开文件、建解码器、解出第一帧。tryHardware 为真时先建 Direct3D 11 的设备试硬件解码。
// 成功时第一帧在 r->held 里，返回 true；失败时收拾干净，原因写进 error
bool setup(Reader* r, const wchar_t* path, bool tryHardware, char* error, size_t errorChars) {
    bool ok = false;
    int ret = AVERROR(ENOMEM);
    const char* what = i18n::trU8(i18n::U8Id::OutOfMemory);
    char pathUtf8[MAX_PATH * 3 + 1] = {};
    const AVCodecParameters* par = nullptr;  // 视频流的参数
    const AVCodec* codec = nullptr;
    int audioStream = -1;  // 声音流是第几条（没有、或者不是 AAC 的是 -1）
    avlog::clearError();  // 上一次失败留下的报错和这一次无关

    what = i18n::trU8(i18n::U8Id::DecOpenVideoFailed);
    if (!WideCharToMultiByte(CP_UTF8, 0, path, -1, pathUtf8, sizeof(pathUtf8), nullptr, nullptr)) {
        ret = AVERROR(EINVAL);
        goto cleanup;
    }
    if ((ret = avformat_open_input(&r->format, pathUtf8, nullptr, nullptr)) < 0) goto cleanup;
    what = i18n::trU8(i18n::U8Id::DecReadInfoFailed);
    if ((ret = avformat_find_stream_info(r->format, nullptr)) < 0) goto cleanup;
    what = i18n::trU8(i18n::U8Id::DecNoVideoStream);
    ret = av_find_best_stream(r->format, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (ret < 0) goto cleanup;
    r->streamIndex = ret;
    par = r->format->streams[r->streamIndex]->codecpar;
    what = i18n::trU8(i18n::U8Id::DecNotH264);
    codec = par->codec_id == AV_CODEC_ID_H264 ? avcodec_find_decoder(AV_CODEC_ID_H264) : nullptr;
    r->codecCtx = codec ? avcodec_alloc_context3(codec) : nullptr;
    if (!r->codecCtx) {
        ret = AVERROR(codec ? ENOMEM : ENOSYS);
        goto cleanup;
    }
    r->codecCtx->opaque = r;  // 挑格式的回调靠它找到我们（见 pickFormat）
    what = i18n::trU8(i18n::U8Id::DecReadStreamParamsFailed);
    if ((ret = avcodec_parameters_to_context(r->codecCtx, par)) < 0) goto cleanup;
    // 设备建不出来就不设：挑格式的回调会选软件的格式，照常软解
    if (tryHardware && av_hwdevice_ctx_create(&r->device, AV_HWDEVICE_TYPE_D3D11VA, nullptr, nullptr, 0) >= 0) {
        r->codecCtx->hw_device_ctx = av_buffer_ref(r->device);  // 解码器自己拿一份引用
        r->codecCtx->get_format = &pickFormat;
    }
    what = i18n::trU8(i18n::U8Id::DecOpenCodecFailed);
    if ((ret = avcodec_open2(r->codecCtx, codec, nullptr)) < 0) goto cleanup;
    r->frame = av_frame_alloc();
    r->swFrame = av_frame_alloc();
    r->held = av_frame_alloc();
    r->packet = av_packet_alloc();
    if (!r->frame || !r->swFrame || !r->held || !r->packet) goto cleanup;
    // 声音：有 AAC 音轨才解。没有音轨、音轨是别的编码、解码器打不开，都只是「没有声音」，不是错
    audioStream = av_find_best_stream(r->format, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    if (audioStream >= 0 && r->format->streams[audioStream]->codecpar->codec_id != AV_CODEC_ID_AAC) {
        audioStream = -1;
    }
    if (audioStream >= 0) openAudio(r, audioStream);
    what = i18n::trU8(i18n::U8Id::DecNoFrameDecoded);
    ret = readFrame(r);
    if (ret <= 0) {
        if (ret == 0) ret = AVERROR_INVALIDDATA;
        goto cleanup;
    }
    // 第一帧带着 D3D11 的格式来了才算硬件解码。显卡没被选中时 ffmpeg 自己退回软件的格式，不报错
    r->hardware = r->frame->format == AV_PIX_FMT_D3D11;
    r->width = r->frame->width;
    r->height = r->frame->height;
    r->matrix = matrixOf(r);
    av_frame_move_ref(r->held, r->frame);
    ok = true;

cleanup:
    if (!ok) {
        avlog::formatError(error, errorChars, what, ret);
        teardown(r);
    }
    return ok;
}

}  // namespace

Reader* open(const wchar_t* path, bool softwareOnly, Backend* backend, Info* info, char* error, size_t errorChars) {
    if (error && errorChars) error[0] = 0;
    if (backend) *backend = Backend::None;
    if (info) *info = Info();
    if (!path || !path[0] || wcslen(path) >= MAX_PATH) {
        avlog::setPlainError(error, errorChars, i18n::trU8(i18n::U8Id::DecInvalidPath));
        return nullptr;
    }
    avlog::hook();

    Reader* r = util::construct<Reader>();
    if (!r) {
        avlog::setPlainError(error, errorChars, i18n::trU8(i18n::U8Id::OutOfMemory));
        return nullptr;
    }
    InitializeCriticalSection(&r->audioLock);  // takeAudio 从别的线程取声音要用；close 里删
    // 先试硬件。第一帧都解不出来（显卡不接受这个码流、驱动出错）就关掉重来一遍，按软解。
    // 硬件那一次为什么不行不报给用户，重试之前把它留下的报错清掉；软解也不行才是错误，
    // 那时记下的是软解那一次的原因
    bool ok = false;
    if (softwareOnly) {
        ok = setup(r, path, false, error, errorChars);
    } else {
        ok = setup(r, path, true, error, errorChars);
        if (!ok) {
            if (error && errorChars) error[0] = 0;
            ok = setup(r, path, false, error, errorChars);
        }
    }
    if (!ok) {
        DeleteCriticalSection(&r->audioLock);
        util::destroy(r);
        return nullptr;
    }
    if (backend) *backend = r->hardware ? Backend::Hardware : Backend::Software;
    if (info) {
        info->width = r->width;
        info->height = r->height;
        const AVStream* stream = r->format->streams[r->streamIndex];
        // 分母也得是正的：num > 0、den = 0 会算出 +inf，同样不是我们想给的「没写就是 0」
        if (stream->avg_frame_rate.num > 0 && stream->avg_frame_rate.den > 0) {
            info->fps = av_q2d(stream->avg_frame_rate);  // 没写的是 0，不是 NaN
        }
        // 时长：流里记了就用它的；没记（有的封装器不写）用整个文件的
        if (stream->duration >= 0) {
            info->duration = (double)stream->duration * av_q2d(stream->time_base);
        } else if (r->format->duration >= 0) {
            info->duration = (double)r->format->duration / AV_TIME_BASE;
        }
        info->audio = r->audioCtx != nullptr;
        info->audioRate = r->audioRate;
        info->audioChannels = r->audioChannels;
    }
    return r;
}

int nextFrame(Reader* r, unsigned char* bgrx, double* time, char* error, size_t errorChars) {
    if (error && errorChars) error[0] = 0;
    if (!r || !r->codecCtx || !bgrx || !time) {
        avlog::setPlainError(error, errorChars, i18n::trU8(i18n::U8Id::DecNotOpen));
        return -1;
    }
    // open、seek 之后手里已经有一帧了
    if (!r->held->data[0]) {
        const int got = readFrame(r);
        if (got < 0) {
            avlog::formatError(error, errorChars, i18n::trU8(i18n::U8Id::DecDecodeFrameFailed), got);
            return -1;
        }
        if (got == 0) return 0;
        av_frame_move_ref(r->held, r->frame);
    }
    return deliver(r, bgrx, time, error, errorChars) ? 1 : -1;
}

int seek(Reader* r, double time, bool (*keepGoing)(void*), void* ctx, char* error, size_t errorChars) {
    if (error && errorChars) error[0] = 0;
    if (!r || !r->codecCtx) {
        avlog::setPlainError(error, errorChars, i18n::trU8(i18n::U8Id::DecNotOpen));
        return -1;
    }
    av_frame_unref(r->held);
    const AVStream* stream = r->format->streams[r->streamIndex];
    // 时刻换成流的时间基（整数个刻度）。超过结尾的按结尾算。
    // time 是 NaN / 无穷大时 llround 的行为没有定义（这台机器上无穷大会得出一个负值），不往 llround 里送：
    // NaN 按 0 算（跳到开头），无穷大交给下面的夹取——+inf 夹到最后一帧，-inf 夹到第 0 帧
    int64_t target;
    if (!isfinite(time)) {
        target = time > 0 ? INT64_MAX : 0;
    } else {
        target = (int64_t)llround(time * (double)stream->time_base.den / (double)stream->time_base.num);
    }
    if (target < 0) target = 0;
    if (stream->duration >= 0 && target > stream->duration) target = stream->duration;
    // 落到不晚于目标的最近一个关键帧上
    int ret = avformat_seek_file(r->format, r->streamIndex, INT64_MIN, target, target, 0);
    if (ret < 0) {
        avlog::formatError(error, errorChars, i18n::trU8(i18n::U8Id::DecSeekFailed), ret);
        return -1;
    }
    avcodec_flush_buffers(r->codecCtx);
    r->draining = false;
    // 声音也从头解：冲刷解码器、清空队列。跳到目标之前解出来的声音帧丢掉（pushAudio 看 audioSkipUntil）
    if (r->audioCtx) {
        avcodec_flush_buffers(r->audioCtx);
        EnterCriticalSection(&r->audioLock);
        r->audioHead = r->audioCount = 0;
        LeaveCriticalSection(&r->audioLock);
        r->audioSkipUntil = r->audioLastTime = (double)target * av_q2d(stream->time_base);
    }
    // lastTime 也跟上目标：之后遇到完全没有时间戳的帧，报的是跳转之后的时刻而不是跳转之前的
    r->lastTime = (double)target * av_q2d(stream->time_base);
    // 从关键帧一路解过来。中间的帧只解不显示；都先留在手里，目标超过最后一帧时留在手里的就是最后一帧
    for (;;) {
        if (keepGoing && !keepGoing(ctx)) return 0;
        const int got = readFrame(r);
        if (got < 0) {
            avlog::formatError(error, errorChars, i18n::trU8(i18n::U8Id::DecDecodeFrameFailed), got);
            return -1;
        }
        if (got == 0) break;
        const int64_t pts =
            r->frame->best_effort_timestamp != AV_NOPTS_VALUE ? r->frame->best_effort_timestamp : r->frame->pts;
        // av_frame_move_ref 只是覆盖目标，不放掉目标原来拿着的引用：挪进去之前先放掉手里那一帧，
        // 不然中间这些只解不显示的帧全漏了（软解漏内存，硬解漏显卡的表面，漏满之后解码就失败）
        av_frame_unref(r->held);
        av_frame_move_ref(r->held, r->frame);
        if (pts == AV_NOPTS_VALUE || pts >= target) return 1;
    }
    if (!r->held->data[0]) {
        avlog::setPlainError(error, errorChars, i18n::trU8(i18n::U8Id::DecNoFrameDecoded));
        return -1;
    }
    return 1;
}

int takeAudio(Reader* r, short* out, int frames, double* time) {
    if (!r || !out || frames <= 0) return 0;
    int count = 0;
    EnterCriticalSection(&r->audioLock);
    // 声音还开着、缓冲还在，才取——要在锁里看：解码线程关声音（disableAudio）是在这把锁里放缓冲、把容量和计数清成 0 的。
    // 在锁外先看一眼 audioCtx 再拿锁的话，中间它可能刚好被关掉，下面就是 0 % 0（整数除零，进程直接没）
    if (r->audioCtx && r->audioCapacity > 0) {
        count = r->audioCount < frames ? r->audioCount : frames;
        if (time) *time = r->audioHeadTime;
        // 环形队列：从队头起到末尾是第一段，绕回开头的部分是第二段
        int first = r->audioCapacity - r->audioHead;
        if (first > count) first = count;
        const int channels = r->audioChannels;
        memcpy(out, r->audioBuffer + (size_t)r->audioHead * channels, (size_t)first * channels * sizeof(short));
        if (count > first) {
            memcpy(out + (size_t)first * channels, r->audioBuffer,
                   (size_t)(count - first) * channels * sizeof(short));
        }
        r->audioHead = (r->audioHead + count) % r->audioCapacity;
        r->audioCount -= count;
        r->audioHeadTime += (double)count / r->audioRate;
    }
    LeaveCriticalSection(&r->audioLock);
    return count;
}

void close(Reader* r) {
    if (!r) return;
    teardown(r);
    DeleteCriticalSection(&r->audioLock);
    util::destroy(r);
}

}  // namespace viddec
