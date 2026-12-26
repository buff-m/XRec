#include "settings.h"

#include "i18n.h"

#include <stdio.h>
#include <string.h>

#include <shlobj.h>

#pragma comment(lib, "shell32.lib")

namespace settings {
namespace {

constexpr UINT kKnownMods = MOD_ALT | MOD_CONTROL | MOD_SHIFT | MOD_WIN;

wchar_t g_path[MAX_PATH + 1] = {};

// 文件里的一小段字符。文件是 UTF-8，先按字节切行，用到的值再转成宽字符
struct Str {
    const char* p = "";
    int n = 0;
};

Str trim(Str s) {
    while (s.n > 0 && (s.p[0] == ' ' || s.p[0] == '\t' || s.p[0] == '\r' || s.p[0] == '\n')) {
        ++s.p;
        --s.n;
    }
    while (s.n > 0) {
        const char last = s.p[s.n - 1];
        if (last != ' ' && last != '\t' && last != '\r' && last != '\n') break;
        --s.n;
    }
    return s;
}

bool is(Str s, const char* text) {
    const int length = (int)strlen(text);
    return s.n == length && memcmp(s.p, text, (size_t)length) == 0;
}

// 字符串转整数（允许开头的负号）。含非数字或绝对值超过 limit 时返回 false。
bool toInt(Str s, int limit, int* out) {
    bool negative = false;
    if (s.n > 0 && s.p[0] == '-') {
        negative = true;
        ++s.p;
        --s.n;
    }
    if (s.n <= 0 || s.n > 9) return false;
    long long value = 0;
    for (int i = 0; i < s.n; ++i) {
        if (s.p[i] < '0' || s.p[i] > '9') return false;
        value = value * 10 + (s.p[i] - '0');
    }
    if (value > limit) return false;
    *out = negative ? -(int)value : (int)value;
    return true;
}

bool toBool(Str s, bool* out) {
    if (s.n == 1 && s.p[0] == '1') {
        *out = true;
        return true;
    }
    if (s.n == 1 && s.p[0] == '0') {
        *out = false;
        return true;
    }
    return false;
}

// UTF-8 转宽字符。编码不合法或放不下时返回 false。
bool toWide(Str s, wchar_t* out, size_t outChars) {
    if (s.n <= 0 || s.n >= MAX_PATH || outChars == 0) return false;  // 路径超长一律当非法
    wchar_t buffer[MAX_PATH] = {};
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.p, s.n, buffer, MAX_PATH) <= 0) return false;
    if (wcslen(buffer) >= outChars) return false;
    wcscpy(out, buffer);
    return true;
}

// 和 hotkey::valid 是同一条规则（settings 不依赖 hotkey 模块，所以各写了一份；改规则时两处一起改）
bool validHotkey(UINT mods, UINT vk) {
    return vk >= 1 && vk <= 0xFE && (mods & kKnownMods) != 0 && (mods & ~kKnownMods) == 0;
}

void useDefaultPath() {
    if (g_path[0]) return;
    wchar_t localAppData[MAX_PATH + 1] = {};
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, MAX_PATH + 1);
    if (length == 0 || length > MAX_PATH + 1) return;
    // 拼不下（路径被截断）就当没有设置文件：读写都会失败并如实报告，好过指向一个半截的路径
    if (_snwprintf_s(g_path, MAX_PATH + 1, _TRUNCATE, L"%ls\\XRec\\settings.ini", localAppData) < 0) {
        g_path[0] = 0;
    }
}

}  // namespace

void setPath(const wchar_t* path) {
    g_path[0] = 0;
    if (path && path[0]) wcsncpy(g_path, path, MAX_PATH);
}

const wchar_t* path() {
    useDefaultPath();
    return g_path;
}

bool defaultOutputDirectory(wchar_t* out, size_t outChars) {
    wchar_t root[MAX_PATH + 1] = {};
    if (!SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_MYPICTURES, nullptr, 0, root)) &&
        !GetEnvironmentVariableW(L"USERPROFILE", root, MAX_PATH + 1)) {
        return false;
    }
    root[MAX_PATH] = 0;
    // 拼不下就如实报告失败，不返回一个被截断的半截路径
    return _snwprintf_s(out, outChars, _TRUNCATE, L"%ls\\XRec", root) >= 0 && out[0] != 0;
}

bool load(Data* out) {
    if (!out) return false;
    Data data;  // 从默认值开始，文件里合法的值再盖上去
    defaultOutputDirectory(data.outputDir, MAX_PATH);
    useDefaultPath();

    HANDLE file = CreateFileW(g_path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                              OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        *out = data;
        return false;
    }
    // 设置文件只有十来行（正常不到 1 KB），一次读完。缓冲区放在静态存储区里，不占栈；
    // 文件比它还大（被塞了别的东西）时只读前面这一段
    constexpr DWORD kFileBytes = 8192;
    static char buffer[kFileBytes + 1] = {};
    DWORD read = 0;
    const bool ok = ReadFile(file, buffer, kFileBytes, &read, nullptr);
    CloseHandle(file);
    if (!ok) {
        *out = data;
        return false;
    }
    buffer[read] = 0;

    const char* p = buffer;
    if (read >= 3 && (unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB &&
        (unsigned char)p[2] == 0xBF) {
        p += 3;  // 跳过编辑器可能加上的 BOM
    }
    int version = 0;
    bool hasHudX = false;
    bool hasHudY = false;
    bool hasBoardX = false;
    bool hasBoardY = false;
    bool hasBoardWidthKey = false;  // 四个新粗细键有没有出现过
    int legacyBoardWidth = -1;      // 老版本的粗细档位（board_width = 0 / 1 / 2）
    while (*p) {
        const char* newline = strchr(p, '\n');
        const char* end = newline ? newline : p + strlen(p);
        const Str line = trim(Str{p, (int)(end - p)});
        p = newline ? newline + 1 : end;
        const char* equal = (const char*)memchr(line.p, '=', (size_t)line.n);
        if (!equal) continue;  // 坏行：跳过
        const Str key = trim(Str{line.p, (int)(equal - line.p)});
        const Str value = trim(Str{equal + 1, (int)(end - (equal + 1))});
        int number = 0;
        bool flag = false;
        if (is(key, "version")) {
            toInt(value, 1000000, &version);
        } else if (is(key, "fps") && toInt(value, 1000, &number) &&
                   (number == 5 || number == 10 || number == 15 || number == 20)) {
            data.fps = number;
        } else if (is(key, "percent") && toInt(value, 1000, &number) &&
                   (number == 100 || number == 75 || number == 50)) {
            data.percent = number;
        } else if (is(key, "output_dir")) {
            wchar_t directory[MAX_PATH] = {};
            if (toWide(value, directory, MAX_PATH)) wcscpy(data.outputDir, directory);
        } else if (is(key, "auto_copy") && toBool(value, &flag)) {
            data.autoCopy = flag;
        } else if (is(key, "ask_save_path") && toBool(value, &flag)) {
            data.askSavePath = flag;
        } else if (is(key, "close_hint_shown") && toBool(value, &flag)) {
            data.closeHintShown = flag;
        } else if (is(key, "hotkey_mods") && toInt(value, 0xFFFF, &number)) {
            data.hotkeyMods = (UINT)number;  // 合法性等读完后和 hotkey_vk 一起判断
        } else if (is(key, "hotkey_vk") && toInt(value, 0xFFFE, &number)) {
            data.hotkeyVk = (UINT)number;
        } else if (is(key, "video_fps") && toInt(value, 1000, &number) &&
                   (number == 15 || number == 20 || number == 25 || number == 30)) {
            data.videoFps = number;
        } else if (is(key, "video_percent") && toInt(value, 1000, &number) &&
                   (number == 100 || number == 75 || number == 50)) {
            data.videoPercent = number;
        } else if (is(key, "video_quality") && toInt(value, 1000, &number) &&
                   number >= 0 && number <= 4) {
            data.videoQuality = number;
        } else if (is(key, "video_bitrate_kbps") && toInt(value, 1000000, &number) &&
                   (number == 0 || (number >= 500 && number <= 50000))) {
            data.videoBitrateKbps = number;
        } else if (is(key, "video_max_bitrate_kbps") && toInt(value, 1000000, &number) &&
                   number >= 0 && number <= 100000) {
            data.videoMaxBitrateKbps = number;  // 和目标码率的关系等读完后统一判断
        } else if (is(key, "video_gop_seconds") && toInt(value, 1000, &number) &&
                   number >= 1 && number <= 10) {
            data.videoGopSeconds = number;
        } else if (is(key, "video_software_encoder") && toBool(value, &flag)) {
            data.videoSoftwareEncoder = flag;
        } else if (is(key, "video_hotkey_mods") && toInt(value, 0xFFFF, &number)) {
            data.videoHotkeyMods = (UINT)number;  // 合法性等读完后和 video_hotkey_vk 一起判断
        } else if (is(key, "video_hotkey_vk") && toInt(value, 0xFFFE, &number)) {
            data.videoHotkeyVk = (UINT)number;
        } else if (is(key, "hud_x") && toInt(value, 1000000, &number)) {
            data.hudX = number;
            hasHudX = true;
        } else if (is(key, "hud_y") && toInt(value, 1000000, &number)) {
            data.hudY = number;
            hasHudY = true;
        } else if (is(key, "audio_system") && toBool(value, &flag)) {
            data.audioSystem = flag;
        } else if (is(key, "audio_microphone") && toBool(value, &flag)) {
            data.audioMicrophone = flag;
        } else if (is(key, "audio_mic_id")) {
            // 值是空的（默认设备）时 toWide 返回假：保持默认的空串
            wchar_t id[200] = {};
            if (toWide(value, id, 200)) wcscpy(data.audioMicId, id);
        } else if (is(key, "audio_output_id")) {
            wchar_t id[200] = {};
            if (toWide(value, id, 200)) wcscpy(data.audioOutputId, id);
        } else if (is(key, "board_hotkey_mods") && toInt(value, 0xFFFF, &number)) {
            data.boardHotkeyMods = (UINT)number;  // 合法性等读完后和 board_hotkey_vk 一起判断
        } else if (is(key, "board_hotkey_vk") && toInt(value, 0xFFFE, &number)) {
            data.boardHotkeyVk = (UINT)number;
        } else if (is(key, "board_mod") && toInt(value, 100, &number) && number >= 0 && number <= 2) {
            data.boardModifier = number;
        } else if (is(key, "board_tool") && toInt(value, 100, &number) && number >= 0 && number <= 8) {
            data.boardTool = number;
        } else if (is(key, "board_color") && toInt(value, 100, &number) && number >= 0 && number <= 4) {
            data.boardColor = number;
        } else if (is(key, "board_line_width") && toInt(value, 100, &number) && number >= 1 && number <= 64) {
            data.boardLineWidth = number;
            hasBoardWidthKey = true;
        } else if (is(key, "board_highlighter_width") && toInt(value, 100, &number) && number >= 1 && number <= 64) {
            data.boardHighlighterWidth = number;
            hasBoardWidthKey = true;
        } else if (is(key, "board_text_size") && toInt(value, 100, &number) && number >= 1 && number <= 64) {
            data.boardTextSize = number;
            hasBoardWidthKey = true;
        } else if (is(key, "board_mosaic_width") && toInt(value, 100, &number) && number >= 1 && number <= 64) {
            data.boardMosaicWidth = number;
            hasBoardWidthKey = true;
        } else if (is(key, "board_width") && toInt(value, 100, &number) && number >= 0 && number <= 2) {
            legacyBoardWidth = number;  // 老版本的档位：新键一个都没有时才换算（读完后判断）
        } else if (is(key, "board_x") && toInt(value, 1000000, &number)) {
            data.boardX = number;
            hasBoardX = true;
        } else if (is(key, "board_y") && toInt(value, 1000000, &number)) {
            data.boardY = number;
            hasBoardY = true;
        } else if (is(key, "shot_hotkey_mods") && toInt(value, 0xFFFF, &number)) {
            data.shotHotkeyMods = (UINT)number;  // 合法性等读完后和 shot_hotkey_vk 一起判断
        } else if (is(key, "shot_hotkey_vk") && toInt(value, 0xFFFE, &number)) {
            data.shotHotkeyVk = (UINT)number;
        } else if (is(key, "record_pointer") && toBool(value, &flag)) {
            data.recordPointer = flag;
        } else if (is(key, "click_highlight") && toBool(value, &flag)) {
            data.clickHighlight = flag;
        } else if (is(key, "pointer_halo") && toBool(value, &flag)) {
            data.pointerHalo = flag;
        } else if (is(key, "pointer_scale") && toInt(value, 1000000, &number) &&
                   (number == 100 || number == 200)) {
            data.pointerScale = number;  // 只认 100 和 200，别的（含坏值）保持默认的 100
        } else if (is(key, "key_display") && toBool(value, &flag)) {
            data.keyDisplay = flag;
        } else if (is(key, "shot_lens") && toBool(value, &flag)) {
            data.shotLens = flag;
        } else if (is(key, "language") && value.n > 0 && value.n < (int)sizeof(data.language)) {
            char raw[sizeof(data.language)] = {};
            memcpy(raw, value.p, (size_t)value.n);
            raw[value.n] = 0;
            i18n::Lang lang = i18n::Lang::En;
            if (i18n::parseCode(raw, &lang)) {
                strcpy_s(data.language, sizeof(data.language), i18n::meta(lang).code);
            }
        } else if (is(key, "pin_hotkey_mods") && toInt(value, 0xFFFF, &number)) {
            data.pinHotkeyMods = (UINT)number;  // 合法性等读完后和 pin_hotkey_vk 一起判断
        } else if (is(key, "pin_hotkey_vk") && toInt(value, 0xFFFE, &number)) {
            data.pinHotkeyVk = (UINT)number;
        } else if (is(key, "pause_hotkey_mods") && toInt(value, 0xFFFF, &number)) {
            data.pauseHotkeyMods = (UINT)number;  // 合法性等读完后和 pause_hotkey_vk 一起判断
        } else if (is(key, "pause_hotkey_vk") && toInt(value, 0xFFFE, &number)) {
            data.pauseHotkeyVk = (UINT)number;
        }
    }

    if (version != kVersion) data = Data{};  // 不认识的版本：不乱读，整份按默认值
    // 老文件只有粗细的档位（board_width = 0 / 1 / 2）：换算一次。新键有过一个就不看它（滚轮设计文档 5.3）
    if (version == kVersion && legacyBoardWidth >= 0 && !hasBoardWidthKey) {
        static const int lines[3] = {3, 6, 10};
        static const int texts[3] = {18, 24, 32};
        static const int mosaics[3] = {14, 24, 36};
        data.boardLineWidth = lines[legacyBoardWidth];
        data.boardHighlighterWidth = 24;
        data.boardTextSize = texts[legacyBoardWidth];
        data.boardMosaicWidth = mosaics[legacyBoardWidth];
    }
    if (!validHotkey(data.hotkeyMods, data.hotkeyVk)) {
        data.hotkeyMods = MOD_CONTROL | MOD_ALT;
        data.hotkeyVk = 'G';
    }
    // 上限不能小于目标码率；目标是 0（按预设换算）时没法比，就不比
    if (data.videoBitrateKbps != 0 && data.videoMaxBitrateKbps != 0 &&
        data.videoMaxBitrateKbps < data.videoBitrateKbps) {
        data.videoMaxBitrateKbps = 0;
    }
    if (!validHotkey(data.videoHotkeyMods, data.videoHotkeyVk)) {
        data.videoHotkeyMods = MOD_CONTROL | MOD_ALT;
        data.videoHotkeyVk = 'V';
    }
    // 两个热键不能相同（设计 6.2）：相同时视频热键改回默认，GIF 的不动。
    // GIF 的恰好就是 Ctrl+Alt+V 的话，换回默认之后两个还是一样——这里不再折腾：注册的时候
    // hotkey::registerFirst 会依次往后退（Ctrl+Alt+Shift+V、Ctrl+Shift+V），退到哪个主窗口就把它写回设置文件
    if (data.videoHotkeyMods == data.hotkeyMods && data.videoHotkeyVk == data.hotkeyVk) {
        data.videoHotkeyMods = MOD_CONTROL | MOD_ALT;
        data.videoHotkeyVk = 'V';
    }
    // 白板的热键：不合法的回默认；和另外任何一个相同也回默认（三个热键不能相同）。默认值本身和别的热键撞上
    // 的话这里不再折腾：注册的时候 hotkey::buildCandidates 会避开它，退到的那个由主窗口写回设置文件
    if (!validHotkey(data.boardHotkeyMods, data.boardHotkeyVk) ||
        (data.boardHotkeyMods == data.hotkeyMods && data.boardHotkeyVk == data.hotkeyVk) ||
        (data.boardHotkeyMods == data.videoHotkeyMods && data.boardHotkeyVk == data.videoHotkeyVk)) {
        data.boardHotkeyMods = MOD_CONTROL | MOD_ALT;
        data.boardHotkeyVk = 'B';
    }
    // 截图的热键：不合法的回默认；和另外三个中任何一个相同也回默认（四个热键不能相同）。
    // 默认值本身和别的热键撞上时由启动注册的 hotkey::buildCandidates 自动回退并写回设置
    if (!validHotkey(data.shotHotkeyMods, data.shotHotkeyVk) ||
        (data.shotHotkeyMods == data.hotkeyMods && data.shotHotkeyVk == data.hotkeyVk) ||
        (data.shotHotkeyMods == data.videoHotkeyMods && data.shotHotkeyVk == data.videoHotkeyVk) ||
        (data.shotHotkeyMods == data.boardHotkeyMods && data.shotHotkeyVk == data.boardHotkeyVk)) {
        data.shotHotkeyMods = MOD_ALT;
        data.shotHotkeyVk = kShotHotkeyVk;
    }
    // 贴图的热键：不合法的回默认；和另外四个中任何一个相同也回默认（五个热键不能相同）。
    // 默认值本身和别的热键撞上时由启动注册的 hotkey::buildCandidates 自动回退并写回设置
    if (!validHotkey(data.pinHotkeyMods, data.pinHotkeyVk) ||
        (data.pinHotkeyMods == data.hotkeyMods && data.pinHotkeyVk == data.hotkeyVk) ||
        (data.pinHotkeyMods == data.videoHotkeyMods && data.pinHotkeyVk == data.videoHotkeyVk) ||
        (data.pinHotkeyMods == data.boardHotkeyMods && data.pinHotkeyVk == data.boardHotkeyVk) ||
        (data.pinHotkeyMods == data.shotHotkeyMods && data.pinHotkeyVk == data.shotHotkeyVk)) {
        data.pinHotkeyMods = MOD_ALT;
        data.pinHotkeyVk = kPinHotkeyVk;
    }
    // 暂停的热键：不合法的回默认；和前面五个中任何一个相同也回默认（六个热键不能相同）。
    // 默认值本身和别的热键撞上时由启动注册的 hotkey::buildCandidates 自动回退并写回设置
    if (!validHotkey(data.pauseHotkeyMods, data.pauseHotkeyVk) ||
        (data.pauseHotkeyMods == data.hotkeyMods && data.pauseHotkeyVk == data.hotkeyVk) ||
        (data.pauseHotkeyMods == data.videoHotkeyMods && data.pauseHotkeyVk == data.videoHotkeyVk) ||
        (data.pauseHotkeyMods == data.boardHotkeyMods && data.pauseHotkeyVk == data.boardHotkeyVk) ||
        (data.pauseHotkeyMods == data.shotHotkeyMods && data.pauseHotkeyVk == data.shotHotkeyVk) ||
        (data.pauseHotkeyMods == data.pinHotkeyMods && data.pauseHotkeyVk == data.pinHotkeyVk)) {
        data.pauseHotkeyMods = MOD_CONTROL | MOD_ALT;
        data.pauseHotkeyVk = kPauseHotkeyVk;
    }
    data.hudPositionValid = hasHudX && hasHudY;
    data.boardPositionValid = hasBoardX && hasBoardY;
    if (!data.outputDir[0]) defaultOutputDirectory(data.outputDir, MAX_PATH);
    *out = data;
    return true;
}

bool save(const Data& data) {
    useDefaultPath();
    // 设置文件所在的目录可能还没建（第一次运行、或者 --settings 指到了新位置）
    wchar_t directory[MAX_PATH + 1] = {};
    wcsncpy(directory, g_path, MAX_PATH);
    wchar_t* separator = wcsrchr(directory, L'\\');
    if (separator && separator != directory) {
        *separator = 0;
        CreateDirectoryW(directory, nullptr);
    }

    char outputDir[MAX_PATH * 3 + 1] = {};
    WideCharToMultiByte(CP_UTF8, 0, data.outputDir, -1, outputDir, sizeof(outputDir), nullptr, nullptr);
    char text[16384] = {};
    int length = _snprintf_s(text, sizeof(text), _TRUNCATE,
                             "version=%d\nfps=%d\npercent=%d\noutput_dir=%s\nauto_copy=%d\n"
                             "ask_save_path=%d\nhotkey_mods=%u\nhotkey_vk=%u\nclose_hint_shown=%d\n"
                             "video_fps=%d\nvideo_percent=%d\nvideo_quality=%d\nvideo_bitrate_kbps=%d\n"
                             "video_max_bitrate_kbps=%d\nvideo_gop_seconds=%d\nvideo_software_encoder=%d\n"
                             "video_hotkey_mods=%u\nvideo_hotkey_vk=%u\n",
                             kVersion, data.fps, data.percent, outputDir, data.autoCopy ? 1 : 0,
                             data.askSavePath ? 1 : 0, data.hotkeyMods, data.hotkeyVk,
                             data.closeHintShown ? 1 : 0,
                             data.videoFps, data.videoPercent, data.videoQuality, data.videoBitrateKbps,
                             data.videoMaxBitrateKbps, data.videoGopSeconds,
                             data.videoSoftwareEncoder ? 1 : 0, data.videoHotkeyMods, data.videoHotkeyVk);
    if (length < 0) return false;
    char micId[600] = {};
    char outputId[600] = {};
    WideCharToMultiByte(CP_UTF8, 0, data.audioMicId, -1, micId, sizeof(micId), nullptr, nullptr);
    WideCharToMultiByte(CP_UTF8, 0, data.audioOutputId, -1, outputId, sizeof(outputId), nullptr, nullptr);
    const int audio = _snprintf_s(text + length, sizeof(text) - length, _TRUNCATE,
                                  "audio_system=%d\naudio_microphone=%d\naudio_mic_id=%s\naudio_output_id=%s\n",
                                  data.audioSystem ? 1 : 0, data.audioMicrophone ? 1 : 0, micId, outputId);
    if (audio < 0) return false;
    length += audio;
    const int board = _snprintf_s(text + length, sizeof(text) - length, _TRUNCATE,
                                  "board_hotkey_mods=%u\nboard_hotkey_vk=%u\nboard_mod=%d\nboard_tool=%d\n"
                                  "board_color=%d\nboard_line_width=%d\nboard_highlighter_width=%d\n"
                                  "board_text_size=%d\nboard_mosaic_width=%d\n",
                                  data.boardHotkeyMods, data.boardHotkeyVk, data.boardModifier, data.boardTool,
                                  data.boardColor, data.boardLineWidth, data.boardHighlighterWidth, data.boardTextSize,
                                  data.boardMosaicWidth);
    if (board < 0) return false;
    length += board;
    if (data.boardPositionValid) {
        const int more = _snprintf_s(text + length, sizeof(text) - length, _TRUNCATE,
                                     "board_x=%d\nboard_y=%d\n", data.boardX, data.boardY);
        if (more < 0) return false;
        length += more;
    }
    const int shot = _snprintf_s(text + length, sizeof(text) - length, _TRUNCATE,
                                 "shot_hotkey_mods=%u\nshot_hotkey_vk=%u\n",
                                 data.shotHotkeyMods, data.shotHotkeyVk);
    if (shot < 0) return false;
    length += shot;
    const int pointer = _snprintf_s(text + length, sizeof(text) - length, _TRUNCATE,
                                    "record_pointer=%d\nclick_highlight=%d\npointer_halo=%d\npointer_scale=%d\n"
                                    "key_display=%d\nshot_lens=%d\n",
                                    data.recordPointer ? 1 : 0, data.clickHighlight ? 1 : 0,
                                    data.pointerHalo ? 1 : 0, data.pointerScale, data.keyDisplay ? 1 : 0,
                                    data.shotLens ? 1 : 0);
    if (pointer < 0) return false;
    length += pointer;
    if (data.language[0]) {
        const int langBytes = _snprintf_s(text + length, sizeof(text) - length, _TRUNCATE,
                                          "language=%s\n", data.language);
        if (langBytes < 0) return false;
        length += langBytes;
    }
    const int pin = _snprintf_s(text + length, sizeof(text) - length, _TRUNCATE,
                                "pin_hotkey_mods=%u\npin_hotkey_vk=%u\n",
                                data.pinHotkeyMods, data.pinHotkeyVk);
    if (pin < 0) return false;
    length += pin;
    const int pauseKey = _snprintf_s(text + length, sizeof(text) - length, _TRUNCATE,
                                     "pause_hotkey_mods=%u\npause_hotkey_vk=%u\n",
                                     data.pauseHotkeyMods, data.pauseHotkeyVk);
    if (pauseKey < 0) return false;
    length += pauseKey;
    if (data.hudPositionValid) {
        const int more = _snprintf_s(text + length, sizeof(text) - length, _TRUNCATE,
                                     "hud_x=%d\nhud_y=%d\n", data.hudX, data.hudY);
        if (more < 0) return false;
        length += more;
    }

    // 先写 .tmp，再原子替换：写到一半出错也不会留下半份设置
    wchar_t temporary[MAX_PATH + 8] = {};
    _snwprintf_s(temporary, MAX_PATH + 8, _TRUNCATE, L"%ls.tmp", g_path);
    HANDLE file = CreateFileW(temporary, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = WriteFile(file, text, (DWORD)length, &written, nullptr) &&
                    written == (DWORD)length && FlushFileBuffers(file);
    CloseHandle(file);
    if (!ok || !MoveFileExW(temporary, g_path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temporary);
        return false;
    }
    return true;
}

}  // namespace settings
