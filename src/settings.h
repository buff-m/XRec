// 设置：UTF-8 的 key=value 文本文件，默认在 %LOCALAPPDATA%\XRec\settings.ini。
// 不写注册表，不保存选区。
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <stddef.h>

namespace settings {

constexpr int kVersion = 1;

// 默认主键也用于启动时避让已占用的组合。
constexpr UINT kShotHotkeyVk = VK_F1;
constexpr UINT kPinHotkeyVk = VK_F3;
constexpr UINT kPauseHotkeyVk = 'S';

struct Data {
    int fps = 10;             // 5 / 10 / 15 / 20
    int percent = 100;        // 100 / 75 / 50
    wchar_t outputDir[MAX_PATH] = {};  // 空：用默认的「图片\XRec」
    bool autoCopy = false;    // 生成后复制到剪贴板
    bool askSavePath = false; // 每次询问保存位置
    UINT hotkeyMods = MOD_CONTROL | MOD_ALT;  // RegisterHotKey 的 MOD_* 标志
    UINT hotkeyVk = 'G';
    int videoFps = 25;            // 15 / 20 / 25 / 30
    int videoPercent = 100;       // 100 / 75 / 50
    int videoQuality = 2;         // 0 自定义、1 体积小、2 平衡、3 画质高、4 极高
    int videoBitrateKbps = 0;     // 自定义的目标码率（kbit/s）；0：按预设换算
    int videoMaxBitrateKbps = 0;  // 自定义的码率上限（kbit/s）；0：按预设（目标的 1.5 倍）
    int videoGopSeconds = 2;      // 关键帧间隔（秒）
    bool videoSoftwareEncoder = false;  // 「强制软件编码」
    UINT videoHotkeyMods = MOD_CONTROL | MOD_ALT;  // 视频的热键，默认 Ctrl+Alt+V
    UINT videoHotkeyVk = 'V';
    bool hudPositionValid = false;  // 录制条没被拖动过时不保存位置
    int hudX = 0;
    int hudY = 0;
    bool closeHintShown = false;    // 「关闭到托盘」的气泡只提示一次
    bool audioSystem = false;          // 视频录系统声音（「录视频的声音」设计文档 5.3）
    bool audioMicrophone = false;    // 视频录麦克风
    wchar_t audioMicId[200] = {};     // 麦克风的设备编号；空 = 默认设备
    wchar_t audioOutputId[200] = {};  // 声音输出设备的编号（录它放出来的声音）；空 = 默认设备
    UINT boardHotkeyMods = MOD_CONTROL | MOD_ALT;  // 白板的热键，默认 Ctrl+Alt+B（白板设计文档 11.4）
    UINT boardHotkeyVk = 'B';
    int boardModifier = 0;         // 画图时按住的键：0 Ctrl、1 Shift、2 Alt
    int boardTool = 0;             // 上次的工具（board::Tool 的值，0–8）
    int boardColor = 0;            // 上次的颜色（0–4）
    int boardLineWidth = 6;          // 标注里线的粗细（96 DPI 的像素，档位表上的数；白板、截图、贴图共用）
    int boardHighlighterWidth = 24;  // 荧光笔的粗细
    int boardTextSize = 24;          // 文字的字号
    int boardMosaicWidth = 24;       // 马赛克的笔刷直径
    bool boardPositionValid = false;  // 白板的工具条没被拖动过时不保存位置
    int boardX = 0;
    int boardY = 0;
    UINT shotHotkeyMods = MOD_ALT;  // 截图的热键，默认 Alt+F1
    UINT shotHotkeyVk = kShotHotkeyVk;
    bool recordPointer = true;     // 录制鼠标指针
    bool clickHighlight = false;   // 点击高亮（左右键扩散涟漪）
    UINT pinHotkeyMods = MOD_ALT;  // 贴图的热键，默认 Alt+F3
    UINT pinHotkeyVk = kPinHotkeyVk;
    UINT pauseHotkeyMods = MOD_CONTROL | MOD_ALT;  // 暂停热键，默认 Ctrl+Alt+S（只在录制中 / 暂停中起作用）
    UINT pauseHotkeyVk = kPauseHotkeyVk;
    bool pointerHalo = false;   // 指针底下画高亮圈（要勾着「录制鼠标指针」才生效）
    int pointerScale = 100;     // 指针放大：100 或 200
    bool keyDisplay = false;    // 把按下的键画进画面
    bool shotLens = false;      // 选区时显示放大镜（默认关，通用页的复选框）
    char language[16] = {};     // 规范语言代码（"zh-CN" / "en" 等）；空串表示未锁定，启动按系统语言自动匹配
};

// 改用另一份设置文件（--settings）。必须在 load / save 之前调用；path 为空恢复默认路径。
void setPath(const wchar_t* path);
const wchar_t* path();

// 默认的输出目录：图片\XRec（取不到「图片」时用 %USERPROFILE%\XRec）。
bool defaultOutputDirectory(wchar_t* out, size_t outChars);

// 读取并校验。文件不存在、读不了、内容有错时，出错的部分保持默认值。
// 返回 false 只表示文件没能读成；无论成败 *out 都是可以直接用的值。
bool load(Data* out);

// 写入：先写 .tmp，再原子替换。返回是否成功。
bool save(const Data& data);

}  // namespace settings
