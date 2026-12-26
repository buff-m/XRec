// GIF 编码实现。对外全部是不透明句柄；ffmpeg 的头文件只在各个编解码模块（gifenc、videnc、viddec）和 avlog 里引入。
#include "gifenc.h"

#include <stdio.h>

#include "avlog.h"
#include "framestore.h"
#include "i18n.h"
#include "util.h"

#pragma warning(push)
#pragma warning(disable : 4100 4201 4255 4324 4456 4457 4458 4459 4701 4702 4706 4996)
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavformat/avformat.h>
#include <libavutil/error.h>
#include <libavutil/frame.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#include <libavutil/rational.h>
}
#pragma warning(pop)

namespace gifenc {

struct Encoder {
    int width = 0;
    int height = 0;
    long long frames = 0;               // 已统计的画面数
    AVFilterGraph* statsGraph = nullptr;  // 录制期间的 palettegen 滤镜图
    AVFilterContext* statsSrc = nullptr;
    AVFilterContext* statsSink = nullptr;
    AVFrame* palette = nullptr;         // finishPalette 之后有效
};

namespace {

// GIF 的时间单位是厘秒，全链路统一用 1/100 秒
const AVRational kTimeBase = {1, 100};

// 画面是抓屏得到的 BGRX。小端机器上 AV_PIX_FMT_RGB32 的内存布局正好是 B,G,R,第 4 字节，
// 所以不需要任何转换；两个调色板滤镜也只认这一种格式。
// 第 4 字节（相当于 alpha）是无意义的，下面让滤镜把它忽略掉。
const AVPixelFormat kFrameFormat = AV_PIX_FMT_RGB32;

// 调色板滤镜的参数：
//   alpha_threshold=0   —— 不把 alpha 小于阈值的像素当成透明色（抓屏帧的 alpha 字节没有意义）
//   reserve_transparent=0 —— 不为透明预留颜色位，256 个颜色全部留给画面
const char* const kPaletteGenArgs = "reserve_transparent=0";
const char* const kPaletteUseArgs = "dither=sierra2_4a:diff_mode=rectangle:alpha_threshold=0";

const int kPushFlags = AV_BUFFERSRC_FLAG_KEEP_REF | AV_BUFFERSRC_FLAG_PUSH;

// ffmpeg 的日志回调（记下最后一条报错）在 avlog 里：videnc、viddec 也要用，而 av_log_set_callback 是全局的
void hookLog() { avlog::hook(); }

void setError(char* error, size_t errorChars, const char* text, int avError) {
    avlog::formatError(error, errorChars, text, avError);
}

// 创建一个接收 32 位像素的输入端
int createBufferSource(AVFilterGraph* graph, const char* name, int width, int height,
                       enum AVPixelFormat format, AVFilterContext** out) {
    char args[160] = {};
    _snprintf_s(args, sizeof(args), _TRUNCATE,
                "video_size=%dx%d:pix_fmt=%s:time_base=%d/%d:pixel_aspect=1/1", width, height,
                av_get_pix_fmt_name(format), kTimeBase.num, kTimeBase.den);
    return avfilter_graph_create_filter(out, avfilter_get_by_name("buffer"), name, args, nullptr,
                                        graph);
}

// 把一帧送进输入端并立即向下处理。输入端会自己拷贝一份数据，调用方的缓冲可以马上复用。
int pushFrame(AVFilterContext* src, const unsigned char* bgrx, int width, int height,
              long long pts) {
    AVFrame* frame = av_frame_alloc();
    if (!frame) return AVERROR(ENOMEM);
    frame->format = kFrameFormat;
    frame->width = width;
    frame->height = height;
    frame->data[0] = (uint8_t*)bgrx;
    frame->linesize[0] = width * 4;
    frame->pts = pts;
    const int ret = av_buffersrc_add_frame_flags(src, frame, kPushFlags);
    av_frame_free(&frame);
    return ret;
}

int writePacket(AVPacket* packet, AVCodecContext* codecCtx, AVStream* stream,
                AVFormatContext* format) {
    av_packet_rescale_ts(packet, codecCtx->time_base, stream->time_base);
    packet->stream_index = stream->index;
    return av_interleaved_write_frame(format, packet);
}

// 把滤镜图里已经就绪的帧全部取出并编码写盘
int drain(AVFilterContext* sink, AVCodecContext* codecCtx, AVStream* stream,
          AVFormatContext* format, AVFrame* outFrame, AVPacket* packet) {
    for (;;) {
        int ret = av_buffersink_get_frame(sink, outFrame);
        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) return 0;
        if (ret < 0) return ret;
        // 滤镜图和编码器的时间基都是 1/100，时间戳可以直接用
        ret = avcodec_send_frame(codecCtx, outFrame);
        av_frame_unref(outFrame);
        if (ret < 0) return ret;
        while ((ret = avcodec_receive_packet(codecCtx, packet)) >= 0) {
            const int written = writePacket(packet, codecCtx, stream, format);
            av_packet_unref(packet);
            if (written < 0) return written;
        }
        if (ret != AVERROR(EAGAIN)) return ret;
    }
}

int readerNext(void* ctx, unsigned char* bgrx, unsigned* repeats) {
    FrameStoreReader::Record rec = {};
    if (!((FrameStoreReader*)ctx)->next(bgrx, &rec)) return 0;
    *repeats = rec.repeats;
    return 1;
}

}  // namespace

FrameSource makeFrameSource(FrameStoreReader* reader) {
    FrameSource source;
    source.ctx = reader;
    source.next = reader ? &readerNext : nullptr;
    return source;
}

Encoder* create(int width, int height, char* error, size_t errorChars) {
    if (error && errorChars) error[0] = 0;
    avlog::clearError();  // 每次操作开头清掉上一次的报错（和 finishPalette / encode 一样），参数不对而失败时提示里也不带上一次的日志
    if (width <= 0 || height <= 0 || width > 0x7fff || height > 0x7fff) {
        setError(error, errorChars, i18n::trU8(i18n::U8Id::GifInvalidFrameSize), 0);
        return nullptr;
    }
    hookLog();

    Encoder* e = util::construct<Encoder>();
    if (!e) {
        setError(error, errorChars, i18n::trU8(i18n::U8Id::OutOfMemory), 0);
        return nullptr;
    }
    e->width = width;
    e->height = height;

    // 录制期间只做一件事：palettegen 累计整段录制的颜色统计
    int ret = AVERROR(ENOMEM);
    AVFilterContext* paletteGen = nullptr;
    e->statsGraph = avfilter_graph_alloc();
    if (!e->statsGraph ||
        (ret = createBufferSource(e->statsGraph, "in", width, height, kFrameFormat,
                                  &e->statsSrc)) < 0 ||
        (ret = avfilter_graph_create_filter(&paletteGen, avfilter_get_by_name("palettegen"),
                                            "palettegen", kPaletteGenArgs, nullptr,
                                            e->statsGraph)) < 0 ||
        (ret = avfilter_graph_create_filter(&e->statsSink, avfilter_get_by_name("buffersink"),
                                            "out", nullptr, nullptr, e->statsGraph)) < 0 ||
        (ret = avfilter_link(e->statsSrc, 0, paletteGen, 0)) < 0 ||
        (ret = avfilter_link(paletteGen, 0, e->statsSink, 0)) < 0 ||
        (ret = avfilter_graph_config(e->statsGraph, nullptr)) < 0) {
        setError(error, errorChars, i18n::trU8(i18n::U8Id::GifInitPaletteFailed), ret);
        destroy(e);
        return nullptr;
    }
    return e;
}

bool addFrame(Encoder* e, const unsigned char* bgrx) {
    if (!e || !bgrx) return false;
    if (pushFrame(e->statsSrc, bgrx, e->width, e->height, e->frames) < 0) return false;
    ++e->frames;
    return true;
}

bool finishPalette(Encoder* e, char* error, size_t errorChars) {
    if (error && errorChars) error[0] = 0;
    if (!e) return false;
    if (e->palette && e->palette->data[0]) return true;  // 已经完成，重复调用直接成功
    hookLog();
    avlog::clearError();  // 每次操作开头清掉上一次的报错：失败时提示里只带这一次操作的 ffmpeg 日志
    int ret = av_buffersrc_close(e->statsSrc, AV_NOPTS_VALUE, AV_BUFFERSRC_FLAG_PUSH);
    if (ret < 0) {
        setError(error, errorChars, i18n::trU8(i18n::U8Id::GifPaletteStatsFailed), ret);
        return false;
    }
    if (!e->palette) e->palette = av_frame_alloc();
    if (!e->palette) {
        setError(error, errorChars, i18n::trU8(i18n::U8Id::OutOfMemory), 0);
        return false;
    }
    ret = av_buffersink_get_frame(e->statsSink, e->palette);
    if (ret < 0) {
        // 一个画面都没喂过时 palettegen 不会输出任何东西
        setError(error, errorChars,
                 i18n::trU8(e->frames == 0 ? i18n::U8Id::NoFramesToEncode : i18n::U8Id::GifGenPaletteFailed),
                 e->frames == 0 ? 0 : ret);
        return false;
    }
    return true;
}

bool encode(Encoder* e, const EncodeOptions& options, const wchar_t* path, char* error,
            size_t errorChars) {
    if (error && errorChars) error[0] = 0;
    avlog::clearError();  // 每次操作开头清掉上一次的报错：失败时提示里只带这一次操作的 ffmpeg 日志
    if (!e || !e->palette || !path || !path[0] || !options.source.next || options.fps <= 0 ||
        options.fps > 100) {
        setError(error, errorChars, i18n::trU8(i18n::U8Id::GifInvalidParams), 0);
        return false;
    }
    hookLog();
    char pathUtf8[MAX_PATH * 3 + 1] = {};
    if (!WideCharToMultiByte(CP_UTF8, 0, path, -1, pathUtf8, sizeof(pathUtf8), nullptr, nullptr)) {
        setError(error, errorChars, i18n::trU8(i18n::U8Id::InvalidOutputPath), 0);
        return false;
    }

    const int width = e->width;
    const int height = e->height;
    const int fps = options.fps;
    AVFormatContext* format = nullptr;
    const AVCodec* codec = nullptr;
    AVCodecContext* codecCtx = nullptr;
    AVStream* stream = nullptr;
    AVFilterGraph* graph = nullptr;
    AVFilterContext* frameSrc = nullptr;
    AVFilterContext* paletteSrc = nullptr;
    AVFilterContext* paletteUse = nullptr;
    AVFilterContext* sink = nullptr;
    AVFrame* outFrame = av_frame_alloc();
    AVPacket* packet = av_packet_alloc();
    unsigned char* frameBuf =
        (unsigned char*)HeapAlloc(GetProcessHeap(), 0, (size_t)width * height * 4);
    bool fileOpened = false;
    bool ok = false;
    int ret = AVERROR(ENOMEM);
    const char* what = i18n::trU8(i18n::U8Id::OutOfMemory);
    long long tick = 0;       // 已经回放的节拍数
    long long lastStart = 0;  // 最后一帧开始时的节拍数
    long long done = 0;       // 已编码的帧数

    if (!outFrame || !packet || !frameBuf) goto cleanup;
    what = i18n::trU8(i18n::U8Id::GifCreateOutputFailed);
    ret = avformat_alloc_output_context2(&format, nullptr, "gif", pathUtf8);
    if (ret < 0) goto cleanup;
    codec = avcodec_find_encoder(AV_CODEC_ID_GIF);
    codecCtx = codec ? avcodec_alloc_context3(codec) : nullptr;
    if (!codecCtx) {
        ret = AVERROR(ENOMEM);
        goto cleanup;
    }
    codecCtx->width = width;
    codecCtx->height = height;
    codecCtx->pix_fmt = AV_PIX_FMT_PAL8;
    codecCtx->time_base = kTimeBase;
    if (format->oformat->flags & AVFMT_GLOBALHEADER) {
        codecCtx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    }
    what = i18n::trU8(i18n::U8Id::GifOpenEncoderFailed);
    ret = avcodec_open2(codecCtx, codec, nullptr);
    if (ret < 0) goto cleanup;
    stream = avformat_new_stream(format, nullptr);
    if (stream) ret = avcodec_parameters_from_context(stream->codecpar, codecCtx);
    else ret = AVERROR(ENOMEM);
    if (ret < 0) goto cleanup;
    stream->time_base = kTimeBase;
    what = i18n::trU8(i18n::U8Id::CreateOutputFileFailed);
    ret = avio_open(&format->pb, pathUtf8, AVIO_FLAG_WRITE);
    if (ret < 0) goto cleanup;
    fileOpened = true;
    what = i18n::trU8(i18n::U8Id::GifWriteHeaderFailed);
    ret = avformat_write_header(format, nullptr);
    if (ret < 0) goto cleanup;

    // 滤镜图：画面 + 调色板 → paletteuse → 输出。只重新量化发生变化的矩形。
    // 画面和调色板都是滤镜原生支持的格式，不需要 scale 做转换（所以没用链入 swscale）。
    what = i18n::trU8(i18n::U8Id::GifInitFilterFailed);
    graph = avfilter_graph_alloc();
    if (!graph) {
        ret = AVERROR(ENOMEM);
        goto cleanup;
    }
    if ((ret = createBufferSource(graph, "frames", width, height, kFrameFormat, &frameSrc)) < 0 ||
        (ret = createBufferSource(graph, "palette", e->palette->width, e->palette->height,
                                  (enum AVPixelFormat)e->palette->format, &paletteSrc)) < 0 ||
        (ret = avfilter_graph_create_filter(&paletteUse, avfilter_get_by_name("paletteuse"),
                                            "paletteuse", kPaletteUseArgs, nullptr, graph)) < 0 ||
        (ret = avfilter_graph_create_filter(&sink, avfilter_get_by_name("buffersink"), "out",
                                            nullptr, nullptr, graph)) < 0 ||
        (ret = avfilter_link(frameSrc, 0, paletteUse, 0)) < 0 ||
        (ret = avfilter_link(paletteSrc, 0, paletteUse, 1)) < 0 ||
        (ret = avfilter_link(paletteUse, 0, sink, 0)) < 0 ||
        (ret = avfilter_graph_config(graph, nullptr)) < 0) {
        goto cleanup;
    }
    // paletteuse 按时间戳同步两路输入，调色板只有一帧：送进去后立刻关闭这一路，
    // 它才会把这一个调色板视为对之后所有画面都有效（否则会一直等下一个调色板帧）。
    ret = av_buffersrc_add_frame_flags(paletteSrc, e->palette, kPushFlags);
    if (ret >= 0) ret = av_buffersrc_close(paletteSrc, AV_NOPTS_VALUE, AV_BUFFERSRC_FLAG_PUSH);
    if (ret < 0) goto cleanup;

    for (;;) {
        unsigned repeats = 0;
        const int got = options.source.next(options.source.ctx, frameBuf, &repeats);
        if (got < 0) {
            what = i18n::trU8(i18n::U8Id::GifReadFrameFailed);
            ret = AVERROR(EIO);
            goto cleanup;
        }
        if (got == 0) break;  // 没有更多帧
        lastStart = tick;
        what = i18n::trU8(i18n::U8Id::EncodeFrameFailed);
        ret = pushFrame(frameSrc, frameBuf, width, height, util::tickToCentiseconds(tick, fps));
        if (ret < 0) goto cleanup;
        tick += repeats ? repeats : 1;
        ret = drain(sink, codecCtx, stream, format, outFrame, packet);
        if (ret < 0) goto cleanup;
        ++done;
        if (options.onProgress) options.onProgress(options.progressCtx, done, options.totalFrames);
    }
    if (done == 0) {
        what = i18n::trU8(i18n::U8Id::NoFramesToEncode);
        ret = AVERROR(EINVAL);
        goto cleanup;
    }

    // 最后一帧按真实时长停留。封装器在写文件尾时才读取这个选项，所以放到这里设置。
    av_opt_set_int(format->priv_data, "final_delay",
                   util::tickToCentiseconds(tick, fps) - util::tickToCentiseconds(lastStart, fps),
                   0);
    what = i18n::trU8(i18n::U8Id::GifFinishFailed);
    ret = av_buffersrc_close(frameSrc, AV_NOPTS_VALUE, AV_BUFFERSRC_FLAG_PUSH);
    if (ret >= 0) ret = drain(sink, codecCtx, stream, format, outFrame, packet);
    if (ret >= 0) ret = avcodec_send_frame(codecCtx, nullptr);  // 冲刷编码器
    while (ret >= 0 && (ret = avcodec_receive_packet(codecCtx, packet)) >= 0) {
        const int written = writePacket(packet, codecCtx, stream, format);
        av_packet_unref(packet);
        if (written < 0) {
            ret = written;
            break;
        }
    }
    if (ret == AVERROR_EOF) ret = 0;
    if (ret < 0) goto cleanup;
    ret = av_write_trailer(format);
    if (ret < 0) goto cleanup;
    ok = true;

cleanup:
    if (!ok) {
        if (ret >= 0) ret = AVERROR(EIO);
        setError(error, errorChars, what, ret);
        if (fileOpened) DeleteFileW(path);  // 不留下写坏的文件
    }
    avfilter_graph_free(&graph);
    if (codecCtx) avcodec_free_context(&codecCtx);
    av_frame_free(&outFrame);
    av_packet_free(&packet);
    if (frameBuf) HeapFree(GetProcessHeap(), 0, frameBuf);
    if (format) {
        if (!(format->oformat->flags & AVFMT_NOFILE)) avio_closep(&format->pb);
        avformat_free_context(format);
    }
    return ok;
}

void destroy(Encoder* e) {
    if (!e) return;
    avfilter_graph_free(&e->statsGraph);
    av_frame_free(&e->palette);
    util::destroy(e);
}

}  // namespace gifenc
