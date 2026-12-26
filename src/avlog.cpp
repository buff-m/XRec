// ffmpeg 的日志回调。ffmpeg 的头文件只在这个文件（取日志和错误码的两个）和各个编解码模块里引入。
#include "avlog.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>  // 转宽字符（WideCharToMultiByte）和读写锁；avlog.h 自己不带 windows.h

#include "i18n.h"

#pragma warning(push)
#pragma warning(disable : 4100 4201 4255 4324 4456 4457 4458 4459 4701 4702 4706 4996)
extern "C" {
#include <libavutil/error.h>
#include <libavutil/log.h>
}
#pragma warning(pop)

namespace avlog {
namespace {

SRWLOCK g_lock = SRWLOCK_INIT;
char g_lastError[512] = {};   // ffmpeg 的最后一条报错
char g_encoderName[256] = {}; // beginVerbose 之后抓到的编码器名字
bool g_hooked = false;        // 读它不加锁：两个线程第一次同时 hook() 最多把同一个函数指针装两遍，幂等无害
bool g_verbose = false;       // 正在抓编码器的名字

// Media Foundation 的封装以 INFO 记编码器的名字，格式串就是这一条（libavcodec/mf_utils.c）
const char kMftName[] = "MFT name: '%ls'";

void logCallback(void*, int level, const char* fmt, va_list args) {
    if (level > AV_LOG_ERROR) {
        // 这一行不能交给 vsnprintf：它按当前的代码页（中文系统上是 GBK）转宽字符，名字里的 ® 会变成乱码，
        // 自己用 WideCharToMultiByte 转成 UTF-8。按整条格式串比对，对上了第一个可变参数才是那个名字：
        // ffmpeg 换版本改了措辞，结果只是抓不到名字，不会把别的参数当成指针去读。
        // g_verbose 在锁内判断（beginVerbose / endVerbose 在锁内写它）：先转好 UTF-8，进了锁再看要不要
        if (strncmp(fmt, kMftName, sizeof(kMftName) - 1) == 0) {
            const wchar_t* name = va_arg(args, const wchar_t*);
            char utf8[sizeof(g_encoderName)] = {};
            if (name && WideCharToMultiByte(CP_UTF8, 0, name, -1, utf8, sizeof(utf8), nullptr, nullptr)) {
                AcquireSRWLockExclusive(&g_lock);
                if (g_verbose) memcpy(g_encoderName, utf8, sizeof(g_encoderName));
                ReleaseSRWLockExclusive(&g_lock);
            }
        }
        return;
    }
    char line[sizeof(g_lastError)] = {};
    vsnprintf(line, sizeof(line), fmt, args);
    char* newline = strchr(line, '\n');
    if (newline) *newline = 0;
    AcquireSRWLockExclusive(&g_lock);
    memcpy(g_lastError, line, sizeof(g_lastError));
    ReleaseSRWLockExclusive(&g_lock);
}

}  // namespace

void hook() {
    // 下面那句 av_log_set_level 对自定义回调不起作用（av_vlog 把每条日志无条件下发给回调，级别过滤在
    // av_log_default_callback 里），实际是空操作。保留它：和旧的 gifenc 一致，将来回调换回默认时
    // 级别设置就又有意义了
    if (g_hooked) return;
    av_log_set_callback(&logCallback);
    av_log_set_level(AV_LOG_ERROR);
    g_hooked = true;
}

void formatError(char* out, size_t outChars, const char* what, int avError) {
    if (!out || outChars == 0) return;
    if (!what) what = "";  // 空指针按空串处理：它会被交给 CRT，不给空串会触发无效参数处理
    char detail[AV_ERROR_MAX_STRING_SIZE] = {};
    char log[sizeof(g_lastError)] = {};
    if (avError < 0) av_strerror(avError, detail, sizeof(detail));
    AcquireSRWLockShared(&g_lock);
    memcpy(log, g_lastError, sizeof(log));
    ReleaseSRWLockShared(&g_lock);
    log[sizeof(log) - 1] = 0;
    _snprintf_s(out, outChars, _TRUNCATE, "%s%s%s%s%s%s", what, detail[0] ? " (" : "", detail,
                detail[0] ? ")" : "", log[0] ? i18n::currentMeta().colonUtf8 : "", log);
}

void setPlainError(char* out, size_t outChars, const char* what) {
    if (!out || outChars == 0) return;
    if (!what) what = "";  // 空指针按空串处理，理由同 formatError
    _snprintf_s(out, outChars, _TRUNCATE, "%s", what);
}

void clearError() {
    AcquireSRWLockExclusive(&g_lock);
    g_lastError[0] = 0;
    ReleaseSRWLockExclusive(&g_lock);
}

void beginVerbose() {
    hook();
    AcquireSRWLockExclusive(&g_lock);
    g_encoderName[0] = 0;
    g_verbose = true;
    ReleaseSRWLockExclusive(&g_lock);
    av_log_set_level(AV_LOG_INFO);
}

void endVerbose() {
    av_log_set_level(AV_LOG_ERROR);
    AcquireSRWLockExclusive(&g_lock);
    g_verbose = false;
    ReleaseSRWLockExclusive(&g_lock);
}

void copyEncoderName(char* out, size_t outChars) {
    if (!out || outChars == 0) return;
    AcquireSRWLockShared(&g_lock);
    strncpy(out, g_encoderName, outChars - 1);
    ReleaseSRWLockShared(&g_lock);
    out[outChars - 1] = 0;
}

}  // namespace avlog
