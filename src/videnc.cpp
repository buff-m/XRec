// 视频编码（MP4 / H.264）的实现。ffmpeg 的头文件只在这个文件里引入，对外全部是不透明句柄。
#include "videnc.h"

#include <stdio.h>
#include <string.h>
#include <windows.h>  // 路径转换（WideCharToMultiByte）、删文件；videnc.h 自己不带 windows.h

#include "avlog.h"
#include "i18n.h"
#include "util.h"
#include "yuv.h"

#pragma warning(push)
#pragma warning(disable : 4100 4201 4255 4324 4456 4457 4458 4459 4701 4702 4706 4996)
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/error.h>
#include <libavutil/frame.h>
#include <libavutil/opt.h>
#include <libavutil/pixfmt.h>
#include <libavutil/rational.h>
}
#pragma warning(pop)

namespace videnc {

struct Encoder {
    int width = 0;
    int height = 0;
    Options options;          // 第一帧交不进硬件编码器、换软编码器从头来的时候还要用
    AVCodecContext* codecCtx = nullptr;
    AVFormatContext* format = nullptr;
    AVStream* stream = nullptr;
    AVFrame* frame = nullptr;  // 交给编码器的帧。每回借用调用方的画面，自己不存像素
    AVPacket* packet = nullptr;
    bool fileOpened = false;   // 文件已经打开：收摊时要关
    bool finished = false;     // finish 成功过：收摊时不删文件
    bool broken = false;       // addFrame 失败过：finish 直接失败，免得写出一段悄悄截短的视频
    bool hardware = false;     // 现在用的是硬件编码器
    long long frames = 0;      // 已经交出去的帧数
    // 声音。只有 options.audioChannels 大于 0 时才有
    AVCodecContext* audioCtx = nullptr;
    AVStream* audioStream = nullptr;
    AVFrame* audioFrame = nullptr;  // 交给编码器的一块（1024 帧）。数据是 audioPcm 的
    short* audioPcm = nullptr;      // 攒着的样本：最多一块
    int audioFilled = 0;            // audioPcm 里攒了几帧
    long long audioSamples = 0;     // 已经交给编码器的帧数：块的 pts 就是它
    bool audioBroken = false;       // addAudio 失败过：finish 直接失败
    char name[256] = {};       // 编码器的名字
    wchar_t path[MAX_PATH] = {};
};

namespace {

constexpr int kAudioRate = 48000;    // 带音轨时声音一律 48 kHz
constexpr int kAudioFrames = 1024;   // 一块的帧数（AAC 一帧）
constexpr int kAudioBitrateMono = 64000;
constexpr int kAudioBitrateStereo = 128000;

// 打开 aac_mf（和 h264_mf 在同一个目标文件里）。成功时返回 0；失败返回负的错误码
int openAudioCodec(Encoder* e) {
    const AVCodec* codec = avcodec_find_encoder_by_name("aac_mf");
    AVCodecContext* ctx = codec ? avcodec_alloc_context3(codec) : nullptr;
    int ret = ctx ? 0 : (codec ? AVERROR(ENOMEM) : AVERROR_ENCODER_NOT_FOUND);
    if (ctx) {
        ctx->sample_fmt = AV_SAMPLE_FMT_S16;
        ctx->sample_rate = kAudioRate;
        av_channel_layout_default(&ctx->ch_layout, e->options.audioChannels);
        ctx->bit_rate = e->options.audioChannels == 1 ? kAudioBitrateMono : kAudioBitrateStereo;
        ctx->time_base.num = 1;  // 块的时间戳是样本序号
        ctx->time_base.den = kAudioRate;
        ret = avcodec_open2(ctx, codec, nullptr);
    }
    if (ret < 0) avcodec_free_context(&ctx);
    else e->audioCtx = ctx;
    return ret;
}

// 把声音编码器里就绪的包全部写进文件。返回 0 或者负的错误码
int drainAudio(Encoder* e) {
    for (;;) {
        const int ret = avcodec_receive_packet(e->audioCtx, e->packet);
        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) return 0;
        if (ret < 0) return ret;
        // aac_mf 交出来的包 duration 是 0：填成一块的帧数，不然 MP4 里声音流少最后一块的时长
        if (e->packet->duration <= 0) e->packet->duration = kAudioFrames;
        av_packet_rescale_ts(e->packet, e->audioCtx->time_base, e->audioStream->time_base);
        e->packet->stream_index = e->audioStream->index;
        const int written = av_interleaved_write_frame(e->format, e->packet);
        av_packet_unref(e->packet);
        if (written < 0) return written;
    }
}

// 把攒满的一块（audioPcm 里 kAudioFrames 帧）交给编码器，收包。返回 0 或者负的错误码
int feedAudioBlock(Encoder* e) {
    AVFrame* frame = e->audioFrame;
    av_frame_unref(frame);
    frame->format = AV_SAMPLE_FMT_S16;
    frame->sample_rate = kAudioRate;
    av_channel_layout_default(&frame->ch_layout, e->options.audioChannels);
    frame->nb_samples = e->audioFilled;
    frame->data[0] = (uint8_t*)e->audioPcm;
    frame->linesize[0] = e->audioFilled * (int)sizeof(short) * e->options.audioChannels;
    frame->pts = e->audioSamples;
    // 和画面一样：这一块没有引用计数，send_frame 里会复制一份，返回之后 audioPcm 就能复用
    int ret = avcodec_send_frame(e->audioCtx, frame);
    frame->data[0] = nullptr;
    frame->linesize[0] = 0;
    if (ret < 0) return ret;
    e->audioSamples += e->audioFilled;
    return drainAudio(e);
}

// 打开 h264_mf：hardware 为真时用显卡的（找不到就是失败），为假时用 Windows 自带的软编码器。
// globalHeader 为真时要求编码器把参数集（SPS / PPS）单独交出来（MP4 要求参数集放在文件头里）。
// 成功时返回 0；失败返回负的错误码
int openCodec(Encoder* e, bool hardware, bool globalHeader) {
    const Options& options = e->options;
    avlog::beginVerbose();  // 抓编码器的名字（ffmpeg 以 INFO 记一行 MFT name）
    const AVCodec* codec = avcodec_find_encoder_by_name("h264_mf");
    AVCodecContext* ctx = codec ? avcodec_alloc_context3(codec) : nullptr;
    int ret = ctx ? 0 : (codec ? AVERROR(ENOMEM) : AVERROR_ENCODER_NOT_FOUND);
    if (ctx) {
        ctx->width = e->width;
        ctx->height = e->height;
        ctx->pix_fmt = AV_PIX_FMT_NV12;
        // 每帧的时间戳就是帧号，时长都是 1（单位是 1/fps 秒）
        ctx->time_base.num = 1;
        ctx->time_base.den = options.fps;
        // 帧率是时间基的倒数。别写成时间基：那是每秒不到一帧，软编码器会打不开
        //（could not set output type）
        ctx->framerate.num = options.fps;
        ctx->framerate.den = 1;
        ctx->profile = AV_PROFILE_H264_MAIN;
        ctx->bit_rate = options.bitrate;
        ctx->rc_max_rate = options.maxBitrate > 0 ? options.maxBitrate : options.bitrate;
        ctx->gop_size = options.gopSeconds * options.fps;
        // 不用 B 帧：停止时不用等它的延迟，时间戳也简单
        ctx->max_b_frames = 0;
        // 色彩标记。封装器把它写进 MP4 的 colr，播放的时候按它选矩阵（设计文档第 5 节）
        ctx->color_range = AVCOL_RANGE_MPEG;
        ctx->colorspace = yuv::matrixForSize(e->width, e->height) == yuv::Matrix::Bt709 ? AVCOL_SPC_BT709
                                                                                         : AVCOL_SPC_BT470BG;
        ctx->color_primaries = AVCOL_PRI_BT709;
        ctx->color_trc = AVCOL_TRC_BT709;
        if (globalHeader) ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        // h264_mf 设参数时不看结果，编码器不认的项悄悄地不生效。下面两项是逐项核对过的（设计文档第 9.2 节）。
        // 硬件模式只找显卡的编码器，找不到直接报错，不会自己退回软编码：退路得自己留（见 setup、addFrame）
        av_opt_set_int(ctx->priv_data, "hw_encoding", hardware ? 1 : 0, 0);
        // 峰值受限的 VBR。不设的话两个编码器都按 CBR 走，静止的画面硬凑码率
        av_opt_set(ctx->priv_data, "rate_control", "pc_vbr", 0);
        ret = avcodec_open2(ctx, codec, nullptr);
    }
    avlog::endVerbose();
    if (ret < 0) avcodec_free_context(&ctx);
    else e->codecCtx = ctx;
    return ret;
}

// 收摊：关编码器、关文件、释放封装器。removeFile 为真时删掉输出文件
void teardown(Encoder* e, bool removeFile) {
    avcodec_free_context(&e->codecCtx);  // 关编码器。硬件的要三百多毫秒
    avcodec_free_context(&e->audioCtx);
    av_frame_free(&e->frame);
    av_frame_free(&e->audioFrame);
    if (e->audioPcm) util::detail::freeObject(e->audioPcm);
    e->audioPcm = nullptr;
    e->audioFilled = 0;
    e->audioSamples = 0;
    e->audioBroken = false;
    av_packet_free(&e->packet);
    if (e->format) {
        if (e->fileOpened) avio_closep(&e->format->pb);
        avformat_free_context(e->format);
        e->format = nullptr;
        e->stream = nullptr;
        e->audioStream = nullptr;
        e->fileOpened = false;
    }
    if (removeFile) DeleteFileW(e->path);
}

// 从头建一遍：封装器、编码器（softwareOnly 为真时不试硬件）、视频流、文件。
// 失败时收拾干净（文件也删掉），原因写进 error，返回 false。
// 败在「硬件和软件两个 H.264 编码器都打不开」、或者「要音轨而 AAC 编码器打不开」时把 *noEncoder（可以为空）置成真；
// 别处的失败不动它
bool setup(Encoder* e, bool softwareOnly, char* error, size_t errorChars, bool* noEncoder) {
    bool ok = false;
    int ret = AVERROR(ENOMEM);
    const char* what = i18n::trU8(i18n::U8Id::OutOfMemory);
    bool globalHeader = false;  // 封装器要求参数集放在文件头里
    char pathUtf8[MAX_PATH * 3 + 1] = {};
    avlog::clearError();  // 上一次失败留下的报错和这一次无关

    // 1. 输出的格式。只是描述，还没碰文件
    what = i18n::trU8(i18n::U8Id::VidCreateOutputFailed);
    if ((ret = avformat_alloc_output_context2(&e->format, nullptr, "mp4", nullptr)) < 0) goto cleanup;
    globalHeader = (e->format->oformat->flags & AVFMT_GLOBALHEADER) != 0;

    // 2. 编码器：硬件优先，打不开就软编码。硬件为什么打不开不报给用户（那是正常的退路）；
    //    连软编码器也打不开（例如 Windows N 版没装媒体功能包）才是错误，这时记下的是软编码器那一次的原因。
    //    只有这一种失败是「没有编码器」：输出文件建不出来（%TEMP% 满了）之类和编码器装没装无关
    e->hardware = !softwareOnly && openCodec(e, true, globalHeader) >= 0;
    if (!e->hardware) {
        what = i18n::trU8(i18n::U8Id::VidNoH264Encoder);
        ret = openCodec(e, false, globalHeader);
        if (ret < 0) {
            if (noEncoder) *noEncoder = true;
            goto cleanup;
        }
    }
    // 走到这儿编码器已经打开。硬件那一次打不开时留下的报错和后面的步骤无关，别带到以后的信息里
    avlog::clearError();
    avlog::copyEncoderName(e->name, sizeof(e->name));

    // 3. 视频流。流的时间基先和编码器的一样（1/fps）；封装器写文件头时会换成它自己的，包在写的时候换算
    what = i18n::trU8(i18n::U8Id::VidCreateVideoStreamFailed);
    e->stream = avformat_new_stream(e->format, nullptr);
    ret = e->stream ? avcodec_parameters_from_context(e->stream->codecpar, e->codecCtx) : AVERROR(ENOMEM);
    if (ret < 0) goto cleanup;
    e->stream->time_base = e->codecCtx->time_base;
    e->stream->avg_frame_rate.num = e->options.fps;
    e->stream->avg_frame_rate.den = 1;

    // 3b. 声音（要音轨时才有）：AAC 编码器和一条声音流。缺它的机器缺的也是 H.264 的编码器，上面就败了；
    //     真走到这儿打不开，同样算「没有编码器」
    if (e->options.audioChannels > 0) {
        what = i18n::trU8(i18n::U8Id::VidNoAacEncoder);
        if ((ret = openAudioCodec(e)) < 0) {
            if (noEncoder) *noEncoder = true;
            goto cleanup;
        }
        what = i18n::trU8(i18n::U8Id::VidCreateAudioStreamFailed);
        e->audioStream = avformat_new_stream(e->format, nullptr);
        ret = e->audioStream ? avcodec_parameters_from_context(e->audioStream->codecpar, e->audioCtx)
                             : AVERROR(ENOMEM);
        if (ret < 0) goto cleanup;
        e->audioStream->time_base = e->audioCtx->time_base;
    }

    // 4. 文件
    what = i18n::trU8(i18n::U8Id::InvalidOutputPath);
    if (!WideCharToMultiByte(CP_UTF8, 0, e->path, -1, pathUtf8, sizeof(pathUtf8), nullptr, nullptr)) {
        ret = AVERROR(EINVAL);
        goto cleanup;
    }
    what = i18n::trU8(i18n::U8Id::CreateOutputFileFailed);
    if ((ret = avio_open(&e->format->pb, pathUtf8, AVIO_FLAG_WRITE)) < 0) goto cleanup;
    e->fileOpened = true;
    what = i18n::trU8(i18n::U8Id::VidWriteHeaderFailed);
    if ((ret = avformat_write_header(e->format, nullptr)) < 0) goto cleanup;
    e->frame = av_frame_alloc();
    e->packet = av_packet_alloc();
    if (!e->frame || !e->packet) {
        what = i18n::trU8(i18n::U8Id::OutOfMemory);
        ret = AVERROR(ENOMEM);
        goto cleanup;
    }
    if (e->options.audioChannels > 0) {
        e->audioPcm =
            (short*)util::detail::allocObject((size_t)kAudioFrames * sizeof(short) * e->options.audioChannels);
        e->audioFrame = e->audioPcm ? av_frame_alloc() : nullptr;
        if (!e->audioFrame) {
            what = i18n::trU8(i18n::U8Id::OutOfMemory);
            ret = AVERROR(ENOMEM);
            goto cleanup;
        }
    }
    ok = true;

cleanup:
    if (!ok) {
        if (ret >= 0) ret = AVERROR(EIO);
        avlog::formatError(error, errorChars, what, ret);
        teardown(e, true);
    }
    return ok;
}

// 把编码器里已经就绪的包全部写进文件。返回 0 或者负的错误码
int drain(Encoder* e) {
    for (;;) {
        const int ret = avcodec_receive_packet(e->codecCtx, e->packet);
        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) return 0;
        if (ret < 0) return ret;
        // h264_mf 交出来的包 duration 是 0。不填的话 MP4 里最后一帧的时长是 0，读回来会少一帧。
        // 单位是编码器的时间基，1 就是一帧
        e->packet->duration = 1;
        av_packet_rescale_ts(e->packet, e->codecCtx->time_base, e->stream->time_base);
        e->packet->stream_index = e->stream->index;
        // 交出去之后包归封装器所有（它的引用被拿走），unref 只是把包恢复成空白
        const int written = av_interleaved_write_frame(e->format, e->packet);
        av_packet_unref(e->packet);
        if (written < 0) return written;
    }
}

// 交出一帧 NV12，把编码器里就绪的包写进文件。返回 0 或者负的错误码；失败在哪一步写进 what
int feedFrame(Encoder* e, const unsigned char* yPlane, int yStride, const unsigned char* uvPlane, int uvStride,
              const char** what) {
    // 借用调用方的画面：这一帧没有引用计数，avcodec_send_frame 里的 av_frame_ref 见状会复制一份，
    // 所以调用返回时画面已经被拷走，调用方的缓冲可以马上复用
    AVFrame* frame = e->frame;
    av_frame_unref(frame);
    frame->format = AV_PIX_FMT_NV12;
    frame->width = e->width;
    frame->height = e->height;
    frame->data[0] = (uint8_t*)yPlane;
    frame->data[1] = (uint8_t*)uvPlane;
    frame->linesize[0] = yStride;
    frame->linesize[1] = uvStride;
    frame->pts = e->frames;
    *what = i18n::trU8(i18n::U8Id::EncodeFrameFailed);
    int ret = avcodec_send_frame(e->codecCtx, frame);
    // 指针不能留到下一次（下次调用方可能给别的缓冲）
    frame->data[0] = frame->data[1] = nullptr;
    frame->linesize[0] = frame->linesize[1] = 0;
    if (ret < 0) return ret;
    *what = i18n::trU8(i18n::U8Id::VidWriteVideoFailed);
    return drain(e);
}

}  // namespace

Encoder* open(int width, int height, const Options& options, const wchar_t* path, Backend* backend,
              char* name, size_t nameChars, char* error, size_t errorChars, bool* noEncoder) {
    if (error && errorChars) error[0] = 0;
    copyEncoderName(nullptr, name, nameChars);
    if (backend) *backend = Backend::None;
    if (noEncoder) *noEncoder = false;  // 只有 setup 里「两个 H.264 编码器都打不开」「AAC 编码器打不开」两处会把它置成真
    // H.264 的 4:2:0 采样要求每边是 2 的倍数
    if (width < 2 || height < 2 || (width & 1) || (height & 1) || width > 0x7fff || height > 0x7fff ||
        options.fps <= 0 || options.fps > 120 || options.bitrate <= 0 || options.gopSeconds <= 0 ||
        // 关键帧数的上限先除后比：先乘的话 gopSeconds 很大时是有符号溢出（未定义行为）
        options.gopSeconds > 0x7fff / options.fps ||
        // 码率上限不能低于目标码率：rc_max_rate 比 bit_rate 还低是自相矛盾的参数，h264_mf 设参数不看结果，
        // 这种组合的行为没有定义
        (options.maxBitrate > 0 && options.maxBitrate < options.bitrate) || options.audioChannels < 0 ||
        options.audioChannels > 2 || !path || !path[0] || wcslen(path) >= MAX_PATH) {
        avlog::setPlainError(error, errorChars, i18n::trU8(i18n::U8Id::VidInvalidParams));
        return nullptr;
    }
    avlog::hook();

    Encoder* e = util::construct<Encoder>();
    if (!e) {
        avlog::setPlainError(error, errorChars, i18n::trU8(i18n::U8Id::OutOfMemory));
        return nullptr;
    }
    e->width = width;
    e->height = height;
    e->options = options;
    wcscpy(e->path, path);
    if (!setup(e, options.softwareOnly, error, errorChars, noEncoder)) {
        util::destroy(e);
        return nullptr;
    }
    if (backend) *backend = backendOf(e);
    copyEncoderName(e, name, nameChars);
    return e;
}

bool addFrame(Encoder* e, const unsigned char* yPlane, int yStride, const unsigned char* uvPlane, int uvStride,
              char* error, size_t errorChars) {
    if (error && errorChars) error[0] = 0;
    if (!e || !e->codecCtx || !yPlane || !uvPlane || yStride < e->width || uvStride < e->width) {
        if (e) e->broken = true;  // 没交进去的这一帧同样让这一段作废：不置位的话，之后 finish 会写出一段少一帧的合法文件
        avlog::setPlainError(error, errorChars, i18n::trU8(i18n::U8Id::VidInvalidFrame));
        return false;
    }
    const char* what = i18n::trU8(i18n::U8Id::EncodeFrameFailed);
    int ret = feedFrame(e, yPlane, yStride, uvPlane, uvStride, &what);
    if (ret < 0 && e->frames == 0 && e->hardware) {
        // 硬件编码器打开成功不代表能用：有的尺寸它收不下（开发机的 Intel 显卡不要高度不到 64 的帧），
        // 要到交第一帧时才报错。文件里才写了文件头，干脆换软编码器从头来，这一帧照常是第一帧。
        // 条件刻意放得宽——第一帧上任何一步失败（交帧的 send_frame，或者收第一个包、写文件的 drain）都退回：
        // 硬件编码器的毛病也可能到收包那一步才报出来，收窄成「只在交帧那一步失败时退回」会让别的显卡上
        // 这条退路失效；最坏的情况只是磁盘满时白开一次软编码器（几百毫秒）
        teardown(e, true);
        if (!setup(e, true, error, errorChars, nullptr)) return false;
        ret = feedFrame(e, yPlane, yStride, uvPlane, uvStride, &what);
    }
    if (ret < 0) {
        e->broken = true;  // 这一段坏了：finish 从这里起直接失败
        avlog::formatError(error, errorChars, what, ret);
        return false;
    }
    ++e->frames;
    return true;
}

bool addAudio(Encoder* e, const short* pcm, int frames, char* error, size_t errorChars) {
    if (error && errorChars) error[0] = 0;
    if (!e || !e->audioCtx || !pcm || frames < 0 || (frames > 0 && e->audioBroken)) {
        if (e && e->audioCtx) e->audioBroken = true;  // 同 addFrame：没交进去的这一段让这一段作废
        avlog::setPlainError(error, errorChars, i18n::trU8(i18n::U8Id::VidInvalidAudio));
        return false;
    }
    const int channels = e->options.audioChannels;
    int ret = 0;
    int offset = 0;  // pcm 里用到哪儿了
    while (offset < frames && ret == 0) {
        const int room = kAudioFrames - e->audioFilled;
        const int count = frames - offset < room ? frames - offset : room;
        memcpy(e->audioPcm + (size_t)e->audioFilled * channels, pcm + (size_t)offset * channels,
               (size_t)count * channels * sizeof(short));
        e->audioFilled += count;
        offset += count;
        if (e->audioFilled == kAudioFrames) {
            ret = feedAudioBlock(e);
            e->audioFilled = 0;
        }
    }
    if (ret < 0) {
        e->audioBroken = true;
        avlog::formatError(error, errorChars, i18n::trU8(i18n::U8Id::VidEncodeAudioFailed), ret);
        return false;
    }
    return true;
}

bool finish(Encoder* e, char* error, size_t errorChars) {
    if (error && errorChars) error[0] = 0;
    if (!e || !e->codecCtx) {
        avlog::setPlainError(error, errorChars, i18n::trU8(i18n::U8Id::VidEncoderNotOpen));
        return false;
    }
    if (e->finished) return true;
    if (e->broken) {
        // addFrame 失败过的段不能再收尾：写出来的是一段帧数变少的合法 MP4，用户看不出它缺了内容
        avlog::setPlainError(error, errorChars, i18n::trU8(i18n::U8Id::VidPreviousFrameFailed));
        return false;
    }
    if (e->frames == 0) {
        avlog::setPlainError(error, errorChars, i18n::trU8(i18n::U8Id::NoFramesToEncode));
        return false;
    }
    if (e->audioCtx && e->audioBroken) {
        avlog::setPlainError(error, errorChars, i18n::trU8(i18n::U8Id::VidPreviousAudioFailed));
        return false;
    }
    if (e->audioCtx) {
        // 声音先收尾：不满一块的那一点也交出去（编码器收得下不满一块的），再交一个空帧把它攒着的包冲出来
        int ret = 0;
        if (e->audioFilled > 0) {
            ret = feedAudioBlock(e);
            e->audioFilled = 0;
        }
        if (ret >= 0) ret = avcodec_send_frame(e->audioCtx, nullptr);
        if (ret < 0) {
            avlog::formatError(error, errorChars, i18n::trU8(i18n::U8Id::VidFinishAudioFailed), ret);
            return false;
        }
        ret = drainAudio(e);
        if (ret < 0) {
            avlog::formatError(error, errorChars, i18n::trU8(i18n::U8Id::VidWriteAudioFailed), ret);
            return false;
        }
    }
    // 冲刷编码器：硬件编码器自己攒着几帧，这时候才交出来
    int ret = avcodec_send_frame(e->codecCtx, nullptr);
    if (ret < 0) {
        avlog::formatError(error, errorChars, i18n::trU8(i18n::U8Id::VidFinishVideoFailed), ret);
        return false;
    }
    ret = drain(e);
    if (ret < 0) {
        avlog::formatError(error, errorChars, i18n::trU8(i18n::U8Id::VidWriteVideoFailed), ret);
        return false;
    }
    ret = av_write_trailer(e->format);
    if (ret < 0) {
        avlog::formatError(error, errorChars, i18n::trU8(i18n::U8Id::VidFinishMp4Failed), ret);
        return false;
    }
    e->finished = true;
    return true;
}

void close(Encoder* e) {
    if (!e) return;
    teardown(e, !e->finished);  // 放弃或者出错：不留写坏的文件
    util::destroy(e);
}

Backend backendOf(const Encoder* e) {
    if (!e || !e->codecCtx) return Backend::None;
    return e->hardware ? Backend::Hardware : Backend::Software;
}

void copyEncoderName(const Encoder* e, char* out, size_t outChars) {
    if (!out || outChars == 0) return;
    strncpy(out, e ? e->name : "", outChars - 1);
    out[outChars - 1] = 0;
}

}  // namespace videnc
