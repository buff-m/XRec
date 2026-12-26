// ffmpeg 的日志回调（记下最后一条报错）和报错的格式化。gifenc、videnc、viddec 共用：
// av_log_set_callback 是全局的，各设各的会互相覆盖，另一个模块的报错就抓不到了。
// 这个头文件不暴露任何 ffmpeg 的类型。
#pragma once

#include <stddef.h>

namespace avlog {

// 装上日志回调（只装一次）。回调只记 ERROR 及以上的最后一行，别的都丢掉。
void hook();

// 把 what 和最后一条 ffmpeg 报错拼成一句话（UTF-8）写进 out。avError 小于 0 时附上 ffmpeg 对它的说明。
void formatError(char* out, size_t outChars, const char* what, int avError);

// 只写 what。
void setPlainError(char* out, size_t outChars, const char* what);

// 丢掉记着的最后一条报错。一次操作中途失败又退回另一条路走通了，之后报错时别把前一条路的原因带上
void clearError();

// beginVerbose / endVerbose 之间，回调认出「MFT name: '%ls'」那一行就把编码器的名字记下来：
// Media Foundation 的封装在打开编码器时以 INFO 记这一行（libavcodec/mf_utils.c），回调按整条格式串
// 比对，对上了才读第一个可变参数。日志级别帮不上忙——av_log_set_level 只对默认回调有效，自定义回调
// 每条都收得到（beginVerbose / endVerbose 里那两句 av_log_set_level 实际是空操作，留着只是和旧代码一致）。
// 两个要配对，中间不要夹别的 ffmpeg 调用。
void beginVerbose();
void endVerbose();

// beginVerbose 之后抓到的编码器名字（UTF-8）。没抓到是空串。
void copyEncoderName(char* out, size_t outChars);

}  // namespace avlog
