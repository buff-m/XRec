// 主窗口与状态机。
// 后台线程（录制、编码）从不直接碰窗口：状态变化一律用消息回到主线程处理。
// 托盘菜单、录制条、预览窗的按钮都转发成本窗口的 WM_COMMAND（命令 ID 见 app.h），
// 选区器用 selector::kMsgRegionSelected 回传结果。
#include "app.h"

#include <commdlg.h>
#include <commctrl.h>
#include <objbase.h>
#include <shellapi.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#include "advancedlg.h"
#include "audiodevdlg.h"
#include "avlog.h"
#include "border.h"
#include "capture.h"
#include "clipboard.h"
#include "countdown.h"
#include "dialogs.h"
#include "encodejob.h"
#include "framestore.h"
#include "gifenc.h"
#include "hotkey.h"
#include "hotkeydlg.h"
#include "hud.h"
#include "i18n.h"
#include "pin.h"
#include "pngwrite.h"
#include "preview.h"
#include "recorder.h"
#include "selector.h"
#include "settings.h"
#include "shot.h"
#include "startup.h"
#include "theme.h"
#include "tray.h"
#include "util.h"
#include "videorec.h"
#include "whiteboard.h"

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "ole32.lib")

namespace app {
namespace {

constexpr wchar_t kTitle[] = L"XRec";

// 后台线程结束时发回主窗口的消息
constexpr UINT kMsgRecordStopped = WM_APP + 2;
constexpr UINT kMsgEncodeDone = WM_APP + 3;
constexpr UINT_PTR kTimerStatus = 1;      // 录制中 / 编码中定时刷新状态
constexpr UINT_PTR kTimerStartDelay = 2;  // 选区确认后等遮罩从屏幕上消失再开始录制
constexpr UINT_PTR kTimerCountdown = 3;   // 倒计时：每秒换一个数字，数完才进上面的等待
constexpr UINT_PTR kTimerSettingsSave = 4;  // 标注的粗细连着变：隔半秒存一次盘
constexpr UINT kSettingsSaveDelayMs = 500;
constexpr int kStatusTimerMs = 250;
constexpr int kStartDelayMs = 150;
constexpr int kCountdownSeconds = 3;      // 倒计时数 3、2、1 各一秒，固定，不做设置
constexpr int kTooltipIntervalMs = 1000;  // 托盘提示最多每秒更新一次
constexpr DWORD kPlayerStopWaitMs = 2000;  // 退出前等播放器的解码线程，最多这么久（见 quit）

// 以 96 DPI 为基准的布局尺寸，运行时按窗口实际的 DPI 放大
constexpr int kBaseDpi = 96;
const int kFrameRateChoices[] = {10, 5, 15, 20};  // 第一项是默认值
const int kScaleChoices[] = {100, 75, 50};
// 分段按钮的选项从左到右对应的命令 ID
const int kFpsCommandIds[] = {CmdFps10, CmdFps5, CmdFps15, CmdFps20};
const int kScaleCommandIds[] = {CmdScale100, CmdScale75, CmdScale50};
// 视频那一组自己的帧率和缩放（设计文档第 5 节）。顺序要和分段按钮一致：indexOf 找不到时回 0
const int kVideoFrameRateChoices[] = {15, 20, 25, 30};
const int kVideoScaleChoices[] = {100, 75, 50};
const int kVideoFpsCommandIds[] = {CmdVideoFps15, CmdVideoFps20, CmdVideoFps25, CmdVideoFps30};
const int kVideoScaleCommandIds[] = {CmdVideoScale100, CmdVideoScale75, CmdVideoScale50};
// 画质：设置里的值是 1–4（util::kQuality*），选项从左到右；0 是「自定义」，四段都不选
const int kQualityChoices[] = {util::kQualitySmall, util::kQualityBalanced, util::kQualityHigh,
                               util::kQualityUltra};
const int kQualityCommandIds[] = {CmdQualitySmall, CmdQualityBalanced, CmdQualityHigh, CmdQualityUltra};
const int kBoardModifierCommandIds[] = {CmdBoardModifierCtrl, CmdBoardModifierShift, CmdBoardModifierAlt};

UINT g_taskbarCreated = 0;  // 资源管理器重启后广播的消息：收到了要把托盘图标加回来

// 「另存为」的结果
enum class SaveResult {
    Saved,          // 用户选好了位置
    Cancelled,      // 用户自己取消的
    ClosedByOther,  // 对话框打开后用户什么都没操作它就关了：是被别的程序关掉的
};

// 上一次录的视频里哪一路声音中途断了：开播放器时写在它的信息行上。
// 存枚举不存文字：语言热切换之后 refreshLanguage 才能把这句话按新语言重新翻出来
enum class AudioLostNote { None, Mic, Output };

const wchar_t* audioLostText(AudioLostNote note) {
    switch (note) {
        case AudioLostNote::Mic: return i18n::tr(i18n::Id::AudioLostMic);
        case AudioLostNote::Output: return i18n::tr(i18n::Id::AudioLostOutput);
        default: return L"";
    }
}

struct App;

// 换过外观的按钮画内容时拿到的 context：paintRecordHero / paintStopHero 从这里找到主窗口
// （热键、已录时间）。slot 记着画的是哪一个大按钮：0 GIF、1 视频、2 截图（与 hotkeyLine 下标一致）
struct HeroPaint {
    App* app;
    int slot;
};

struct App {
    HINSTANCE instance = nullptr;
    HWND window = nullptr;
    HWND controls[96] = {};  // 所有子控件，换 DPI 时统一换字体（通用页加到十二行、语言下拉框进来后用 82 个，留出余量）
    int controlCount = 0;
    // 顶部的大按钮。录制中、暂停时只显示通栏的「结束录制」；其余状态「录制视频」「录制 GIF」「截图」三个始终
    // 并排显示，不可用时直接置灰不可点击（updateHero）
    HWND selectButton = nullptr;
    HWND videoButton = nullptr;
    HWND shotButton = nullptr;
    HWND stopButton = nullptr;
    HeroPaint heroPaint[4] = {};  // 四个大按钮画内容时用的 context（GIF、视频、截图、结束录制）
    wchar_t hotkeyLine[3][64] = {};  // 三个大按钮上热键那一行字（Ctrl+Alt+G）；[0] GIF、[1] 视频、[2] 截图；空：没注册上
    HWND previewLastButton = nullptr;
    HWND openFolderButton = nullptr;
    // 设置分三页：标签条上的三个选项，点了换页（setPage）。
    // 每一页的行从同一个 y 起，按页显示哪一组控件；窗口的高跟着页变
    util::Page page = util::Page::Video;  // 现在显示哪一页。启动是视频；开始录哪一种就切到哪一种
    HWND tabs[3] = {};                    // 标签「视频」「GIF」「通用」，顺序同 util::Page
    HWND fpsOptions[4] = {};   // GIF 帧率的分段按钮。选项是单选按钮：同一组里点一个，别的自己弹起来
    HWND scaleOptions[3] = {}; // GIF 缩放的分段按钮
    HWND videoFpsOptions[4] = {};    // 视频帧率的分段按钮
    HWND videoScaleOptions[3] = {};  // 视频缩放的分段按钮
    HWND qualityOptions[4] = {};     // 画质的分段按钮（都不选 = 自定义）
    HWND advancedButton = nullptr;           // 画质那一行的「高级…」
    HWND changeVideoHotkeyButton = nullptr;  // 视频热键那一行的「更改…」
    HWND changeShotHotkeyButton = nullptr;   // 通用页截图热键那一行的「更改…」
    HWND changeBoardHotkeyButton = nullptr;  // 通用页白板热键那一行的「更改…」
    HWND changePinHotkeyButton = nullptr;    // 通用页贴图热键那一行的「更改…」
    HWND changePauseHotkeyButton = nullptr;  // 通用页暂停那一行的「更改…」
    HWND boardModifierOptions[3] = {};       // 「画图按键」的分段按钮：Ctrl、Shift、Alt
    HWND audioSystemCheck = nullptr;     // 「声音」那一行的「系统声音」复选框
    HWND audioMicrophoneCheck = nullptr; // 「麦克风」复选框
    HWND audioDevicesButton = nullptr;   // 同一行右边的「设备…」
    HWND labels[19] = {};  // 0–2 GIF 的帧率、缩放、热键；3–7 视频的帧率、缩放、画质、声音、热键；8「保存到」；
                           // 9「截图热键」；10「白板热键」；11「贴图热键」；12「暂停」；13「画图按键」；14「启动」；
                           // 15「鼠标」；16「按键」；17「截图」（放大镜的开关）；18「语言」
    HWND languageCombo = nullptr;  // 通用页「语言」那一行的下拉框（母语显示各语言自己的名字）
    HWND fpsUnitLabel = nullptr;         // GIF 帧率后面的「帧/秒」
    HWND videoFpsUnitLabel = nullptr;    // 视频帧率后面的「帧/秒」
    HWND hotkeyKeysLabel = nullptr;  // GIF 热键那一行：一个都注册不上时写「未设置」；Direct2D 用不了时改显示组合的文字
    HWND videoHotkeyKeysLabel = nullptr;  // 视频热键那一行，同上
    HWND shotHotkeyKeysLabel = nullptr;   // 截图热键那一行（通用页），同上
    HWND boardHotkeyKeysLabel = nullptr;  // 白板热键那一行（通用页），同上
    HWND pinHotkeyKeysLabel = nullptr;    // 贴图热键那一行（通用页），同上
    HWND pauseHotkeyKeysLabel = nullptr;  // 暂停那一行（通用页），同上
    HWND qualityCustomLabel = nullptr;  // 画质是「自定义」（四段都没选）时显示的小字
    HWND changeHotkeyButton = nullptr;
    bool advancedOpen = false;  // 「高级…」小窗正开着：这期间不开始选区、不叠开第二个
    bool infoDialogOpen = false;
    bool audioDevicesOpen = false;  // 「声音设备」小窗正开着：同上（两个小窗的标志和 changingHotkey 一起由 smallDialogOpen 看）
    bool boardSaveOpen = false;  // 白板的「另存为」正开着：和三个小窗一个待遇（白板设计文档 21.2）
    bool shotSaveOpen = false;   // 截图的「另存为」正开着：和白板另存为同待遇
    bool settingsSavePending = false;  // 标注的粗细有改动还没存盘（kTimerSettingsSave 到点存，退出时补存）
    bool customSettings = false;  // 启动时传了 --settings（测试副本等）：不自动同步真实启动文件夹的快捷方式
    HWND outputDirEdit = nullptr;
    HWND browseButton = nullptr;
    HWND autoCopyCheck = nullptr;
    HWND askSavePathCheck = nullptr;
    HWND autostartCheck = nullptr;      // 通用页第 7 行：「开机自动启动（静默到托盘）」
    HWND recordPointerCheck = nullptr;  // 通用页「鼠标」那一行：「录制鼠标指针」
    HWND clickHighlightCheck = nullptr; // 同一行：「点击高亮」
    HWND pointerHaloCheck = nullptr;    // 同一行：「高亮圈」（跟着「录制鼠标指针」变灰）
    HWND pointerScaleCheck = nullptr;   // 同一行：「指针放大」（同上）
    HWND keyDisplayCheck = nullptr;     // 通用页「按键」那一行：「显示按下的键」
    HWND shotLensCheck = nullptr;       // 通用页「截图」那一行：「选区时显示放大镜」（默认关）
    HWND lastFileLabel = nullptr;  // 上次文件那一行：文件名和大小，自己画（WM_DRAWITEM）
    HWND statusLabel = nullptr;
    int statusLines = 1;  // 状态行现在留几行（至少 1）：那句话折出来几行就是几行。流程中间只增不减，回到几行由 updateIdleStatus 定
    HFONT font = nullptr;  // 界面字体。由 util::messageFont 统一保管，不需要销毁
    util::State state = util::State::Idle;
    bool captureExcluded = false;    // 本机是否支持「窗口不出现在抓屏结果里」（启动探测）
    bool recordingExcluded = false;  // 当前是否已将录制期窗口切换为排除抓屏
    // 主窗口现在是不是被程序设成了排除抓屏。只有它显示着的时候才会设（setMainCaptureExcluded）
    bool mainCaptureExcluded = false;
    settings::Data settings;
    hotkey::Combo hotkey = {};  // 实际注册上的 GIF 热键；vk 为 0 表示一个都没注册上
    util::Kind kind = util::Kind::Gif;            // 这次（或这一次等着的）流程录的是 GIF 还是视频：打开选区器时定下
    util::Kind startDelayKind = util::Kind::Gif;  // 倒计时那一段带着的
    util::Kind lastKind = util::Kind::Gif;        // 上一次生成的文件是哪一种
    hotkey::Combo videoHotkey = {};               // 实际注册上的视频热键；vk 为 0 表示没注册上
    hotkey::Combo boardHotkey = {0, 0};           // 实际注册上的白板热键；vk 为 0 表示没注册上
    hotkey::Combo shotHotkey = {0, 0};            // 实际注册上的截图热键；vk 为 0 表示没注册上
    hotkey::Combo pinHotkey = {0, 0};             // 实际注册上的贴图热键；vk 为 0 表示没注册上
    hotkey::Combo pauseHotkey = {0, 0};           // 实际注册上的暂停热键；vk 为 0 表示没注册上
    wchar_t videoKeyNames[8][64] = {};            // 视频热键拆开的键名（主窗口画键帽用），前 videoKeyCount 个有效
    int videoKeyCount = 0;
    wchar_t boardKeyNames[8][64] = {};            // 白板热键拆开的键名，前 boardKeyCount 个有效
    int boardKeyCount = 0;
    wchar_t shotKeyNames[8][64] = {};             // 截图热键拆开的键名，前 shotKeyCount 个有效
    int shotKeyCount = 0;
    wchar_t pinKeyNames[8][64] = {};              // 贴图热键拆开的键名，前 pinKeyCount 个有效
    int pinKeyCount = 0;
    wchar_t pauseKeyNames[8][64] = {};            // 暂停热键拆开的键名，前 pauseKeyCount 个有效
    int pauseKeyCount = 0;
    int editingHotkeyId = 0;  // 「更改热键」小窗正在改哪一个（Host 回调不认识是哪一个，用它进对应的槽）
    wchar_t saveDirectory[MAX_PATH] = {};  // 本次运行里「另存为」上一次保存的目录（带结尾反斜杠）
    wchar_t lastFile[MAX_PATH] = {};       // 上一次生成的文件（GIF 或 MP4）；空表示还没有
    unsigned char* lastShotBits = nullptr;  // 上一次截图合成后的 BGRX 缓存（供 Alt+F3 贴图重开）
    int lastShotW = 0;
    int lastShotH = 0;
    bool lastWasShot = false;  // 上一次产物是不是截图（真：唤出贴图窗；假：唤出 GIF/视频预览）
    // 只为最近一次截图保留贴图位置和缩放，按编号过滤其他贴图的通知。
    RECT lastShotScreen = {};     // 上一次截图的选区在屏幕上的位置：它的贴图第一回开在那里
    int lastShotId = 0;           // 上一次截图的编号：每缓存一张新的加一；贴图报位置时带回来，对得上才记
    bool lastShotPlaced = false;  // 这一张截图的贴图被用户拖动 / 缩放过
    POINT lastShotTopLeft = {};   // 挪到了哪：图画的左上角在屏幕上的位置
    int lastShotScale = 100;      // 那时的缩放
    tray::Icon* tray = nullptr;            // 空：托盘不可用，关闭主窗口就是退出
    hud::Hud* hud = nullptr;               // 空：系统不支持把窗口排除出抓屏，录制条不显示
    border::Border* border = nullptr;
    countdown::Countdown* countdown = nullptr;  // 倒计时的圆；空：窗口没建出来（直接开始录）
    preview::Preview* preview = nullptr;
    RECT region = {};      // 这一次（或上一次）录制的区域；刚生成 / 存好的文件，预览窗、播放器开在它所在的显示器上
    RECT lastRegion = {};  // 上一次生成的文件录的是哪一块；「重录」预选的选区、「预览上一次」开窗的位置都用它
    AudioLostNote lastAudioLost = AudioLostNote::None;  // 上一次录的视频里哪一路声音中途断了；开播放器时
                                                        // 经 audioLostText 翻成当前语言的文字写在信息行上
    int recordedFps = 10;  // 这一次录制用的帧率：生成 GIF 和预览窗的元信息要用
    int lastFps = 10;      // 上一次生成的 GIF 是用这个帧率录的（「预览上一次」开预览窗时显示；上一次是视频时用不上）
    wchar_t elapsed[16] = L"00:00";  // 这一段已经录了多久（00:12）。大按钮和录制条上都显示它
    wchar_t keyNames[8][64] = {};    // GIF 热键拆成的一个个键名（画键帽用），前 keyCount 个有效
    int keyCount = 0;
    ULONGLONG recordStarted = 0;
    ULONGLONG recordPausedTotal = 0;  // GIF 的：这一段一共暂停了多久（暂停开始时记 recordPausedSince，继续时并进来）
    ULONGLONG recordPausedSince = 0;  // 现在这一回暂停是从什么时候开始的；0 表示没在暂停
    ULONGLONG encodeStarted = 0;   // 生成 GIF 用了多久，写进日志
    ULONGLONG tooltipUpdated = 0;
    RECT startDelayRegion = {};  // 选好了、正在等 150 毫秒再开始录的区域
    int startDelayFps = 10;
    int startDelayPercent = 100;
    int countdownSeconds = 0;  // 倒计时已经数掉了几个数（每个数 1 秒）
    FrameStore* pendingStore = nullptr;   // 编码失败后留下来的录制内容，等用户换个位置重试
    gifenc::Encoder* pendingEncoder = nullptr;
    wchar_t pendingVideoPath[MAX_PATH] = {};  // 视频挪文件失败后留下的临时文件（失败待重试时非空）
    bool discardAfterStop = false;  // 录制条上点了「确认放弃」：线程一停就丢掉
    bool quitAfterStop = false;     // 录制中选了退出：线程一停就退出
    bool mainWasVisible = false;    // 这次录制流程开始前主窗口是开着的：流程结束要把它显示回来
    bool changingHotkey = false;    // 「更改热键」小窗正开着：这期间不开始选区（小窗开着时热键是注销掉的）
    Recorder recorder;
    VideoRecorder videoRecorder;  // 边录边编；编码线程自己开、停，界面线程只调它的接口
    EncodeJob* job = nullptr;
};

// ---- 小工具 ----

App* appOf(HWND window) {
    return (App*)GetWindowLongPtrW(window, GWLP_USERDATA);
}

int scaled(const App* app, int value) {
    return MulDiv(value, (int)GetDpiForWindow(app->window), kBaseDpi);
}

// 「关于」和「软件许可」允许用热键截下来。改设置、另存为和已有截图仍互斥。
bool blocksScreenshot(const App* app) {
    return app->changingHotkey || app->advancedOpen || app->audioDevicesOpen ||
           app->boardSaveOpen || app->shotSaveOpen || shot::isOpen();
}

bool smallDialogOpen(const App* app) {
    return app->infoDialogOpen || blocksScreenshot(app);
}

// 从「关于」进入「软件许可」时，截图和另存为都归当前一层，关闭后回到这一层。
HWND dialogOwner(const App* app) {
    return app->infoDialogOpen ? GetLastActivePopup(app->window) : app->window;
}

// 定义在后面、setStatus 要用的两个（状态行的行数变了要重排、改窗口的高）
void layout(App* app);
void fitWindowHeight(App* app);

// 状态行的话折出来几行：显式的换行各算一行，一句太长、在 512 宽里自己折出来的行也算（句子长的语言会这样）。
// 用状态行控件自己的字体量；窗口和字体还没建好时按一行算
int statusLineCount(const App* app, const wchar_t* text) {
    if (!app->window || !app->font || !text) return 1;
    HDC dc = GetDC(app->window);
    if (!dc) return 1;
    const HFONT old = (HFONT)SelectObject(dc, app->font);
    const int lines = util::wrappedLineCount(dc, text, scaled(app, kClientWidth - kMargin96 * 2));
    SelectObject(dc, old);
    ReleaseDC(app->window, dc);
    return lines;
}

void setStatus(App* app, const wchar_t* text) {
    SetWindowTextW(app->statusLabel, text);
    // 状态行的话折出来几行，窗口就留几行（fitWindowHeight）。流程中间只增不减，不让窗口在流程中间缩回去；
    // 回到几行由 updateIdleStatus 决定——空闲时那句话折出来几行，窗口就多高
    if (app->statusLabel) {
        const int lines = statusLineCount(app, text);
        if (lines > app->statusLines) {
            app->statusLines = lines;
            layout(app);
            fitWindowHeight(app);
        }
    }
}

// 主窗口的排除抓屏只在它显示着的时候切。SetWindowDisplayAffinity 不能对藏着的窗口调——哪怕只是设回「普通」
// 也不行：调过之后，归主窗口所有的窗口（播放器、选区器）一显示，系统就把这个藏着的主窗口画成一个只有标题栏、
// 内容空白的框，点不到，主窗口自己重新显示一次才清掉（开发机的 Windows 11 26300 上用最小的几个窗口复现过）。
// 主窗口已经收进托盘时，录制结束后打开播放器就可能出现这种空白窗口。
// 录制期间主窗口本来就是藏着的，藏着的窗口抓不到，不设也没有损失
void setMainCaptureExcluded(App* app, bool excluded) {
    if (excluded == app->mainCaptureExcluded) return;
    if (excluded && !IsWindowVisible(app->window)) return;  // 藏着的不设
    // 设不成（老系统不支持）就当没设。改回普通没成的话留着标志，下一次还会再试
    if (util::setCaptureExcluded(app->window, excluded)) app->mainCaptureExcluded = excluded;
}

void showMain(App* app) {
    ShowWindow(app->window, SW_SHOW);
    // 录制中从托盘把它叫出来（点托盘图标、第二个实例）：它显示着，照旧排除抓屏
    if (app->recordingExcluded) setMainCaptureExcluded(app, true);
    SetForegroundWindow(app->window);
}

// 释放一次录制的产物，同时删除它的临时文件
void discardResult(FrameStore* store, gifenc::Encoder* encoder) {
    if (store) {
        store->discard();
        util::destroy(store);
    }
    gifenc::destroy(encoder);
}

unsigned long long fileSizeOf(const wchar_t* path) {
    WIN32_FILE_ATTRIBUTE_DATA data = {};
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &data)) return 0;
    return ((unsigned long long)data.nFileSizeHigh << 32) | data.nFileSizeLow;
}

// choices 里和 value 相等的那一项的下标；没有就是 0（第一项是默认值）
int indexOf(const int* choices, int count, int value) {
    for (int i = 0; i < count; ++i) {
        if (choices[i] == value) return i;
    }
    return 0;
}

void saveSettings(App* app) {
    if (!settings::save(app->settings)) util::logPrint("settings: cannot write the settings file");
}

// 设置里记着的四类标注粗细，打开白板 / 截图 / 贴图时交给它们（不在档上的数取最近的一档）
board::Widths widthsFromSettings(const App* app) {
    board::Widths widths;
    widths.value[(int)board::WidthKind::Line] = app->settings.boardLineWidth;
    widths.value[(int)board::WidthKind::Highlighter] = app->settings.boardHighlighterWidth;
    widths.value[(int)board::WidthKind::Text] = app->settings.boardTextSize;
    widths.value[(int)board::WidthKind::Mosaic] = app->settings.boardMosaicWidth;
    return board::snapWidths(widths);
}

// 标注里改了粗细：记进设置
void rememberWidths(App* app, const board::Widths& widths) {
    app->settings.boardLineWidth = widths.value[(int)board::WidthKind::Line];
    app->settings.boardHighlighterWidth = widths.value[(int)board::WidthKind::Highlighter];
    app->settings.boardTextSize = widths.value[(int)board::WidthKind::Text];
    app->settings.boardMosaicWidth = widths.value[(int)board::WidthKind::Mosaic];
}

// 有没存的就现在存（退出之前调，定时器到点时也调）
void flushSettingsSave(App* app) {
    if (!app || !app->settingsSavePending) return;
    if (app->window) KillTimer(app->window, kTimerSettingsSave);
    app->settingsSavePending = false;
    saveSettings(app);
}

// 标注的粗细连着滚时不一格写一次文件：先记着，隔半秒存一次盘（滚轮设计文档 5.3）。排不上定时器就当场存
void scheduleSettingsSave(App* app) {
    if (!app || !app->window) return;
    app->settingsSavePending = true;
    if (!SetTimer(app->window, kTimerSettingsSave, kSettingsSaveDelayMs, nullptr)) flushSettingsSave(app);
}

// 要弹窗了：主窗口藏着的话先把它叫出来，免得弹窗被压在别的窗口后面，或者在任务栏里闪半天没人看见
void revealMainForDialog(App* app) {
    if (IsWindowVisible(app->window)) return;
    ShowWindow(app->window, SW_SHOW);
    app->mainWasVisible = false;
    if (app->recordingExcluded) setMainCaptureExcluded(app, true);  // 录制中把它叫出来：它显示着，照旧排除抓屏
    SetForegroundWindow(app->window);
}

// 弹窗显示错误（任务对话框），同时记进日志
void showError(App* app, const wchar_t* summary, const wchar_t* detail) {
    wchar_t text[700] = {};
    _snwprintf_s(text, 700, _TRUNCATE, L"%ls\n\n%ls", summary, detail);
    if (!app->infoDialogOpen) revealMainForDialog(app);
    const HWND owner = dialogOwner(app);
    SetForegroundWindow(owner);
    dialogs::Message message = dialogs::describe(dialogs::Kind::Error);
    message.instruction = summary;
    message.content = detail;
    dialogs::show(owner, message);
    char log[700 * 3 + 8] = {};  // 每个宽字符最多 3 个字节的 UTF-8
    WideCharToMultiByte(CP_UTF8, 0, text, -1, log, sizeof(log), nullptr, nullptr);
    util::logPrint(log);
}

// 弹一种现成的对话框（第一行和说明都来自 describe，不再拼接），同时把内容记进日志（第一行和说明各一段）
void showDialog(App* app, dialogs::Kind kind) {
    dialogs::Message message = dialogs::describe(kind);
    revealMainForDialog(app);
    SetForegroundWindow(app->window);
    dialogs::show(app->window, message);
    char instruction[256 * 3] = {};
    char content[256 * 3] = {};
    if (message.instruction) WideCharToMultiByte(CP_UTF8, 0, message.instruction, -1, instruction,
                                                 sizeof(instruction), nullptr, nullptr);
    if (message.content) WideCharToMultiByte(CP_UTF8, 0, message.content, -1, content, sizeof(content),
                                             nullptr, nullptr);
    char log[sizeof(instruction) + sizeof(content) + 16] = {};
    snprintf(log, sizeof(log), "dialog: %s | %s", instruction, content);
    util::logPrint(log);
}

// ---- 界面搭建 ----

void applyFont(App* app) {
    for (int i = 0; i < app->controlCount; ++i) {
        SendMessageW(app->controls[i], WM_SETFONT, (WPARAM)app->font, TRUE);
    }
}

// 取系统界面字体，按窗口所在显示器的 DPI 放大（和录制条、预览窗用的是同一份）
void createFont(App* app) {
    app->font = util::messageFont(GetDpiForWindow(app->window));
}

HWND addControl(App* app, const wchar_t* className, const wchar_t* text, DWORD style, int id) {
    HWND control = CreateWindowExW(0, className, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0,
                                   app->window, (HMENU)(INT_PTR)id, app->instance, nullptr);
    if (control && app->controlCount < (int)(sizeof(app->controls) / sizeof(app->controls[0]))) {
        app->controls[app->controlCount++] = control;
    }
    // 复选框统一在创建时套上主题，避免逐个指定控件时漏掉新加的选项。
    // 其余按钮仍由 styleControls 按样式分别处理。
    // 是不是复选框由 isAutoCheckbox 连窗口类一起看：只比样式位的话，通用页「语言」的下拉框会被当成
    // 复选框，因为 CBS_DROPDOWNLIST 和 BS_AUTOCHECKBOX 的值都是 3。
    if (control && theme::isAutoCheckbox(className, style)) {
        theme::styleButton(control, theme::Kind::Checkbox);
    }
    return control;
}

// 一行字（系统界面字体，12 像素常规）有多宽、多高。排版和画之前都按它量
int textWidth(const App* app, const wchar_t* text) {
    return theme::measure(text, -1, theme::Font::Body, GetDpiForWindow(app->window)).width;
}

int lineHeight(const App* app) {
    return theme::measure(L" ", 1, theme::Font::Body, GetDpiForWindow(app->window)).height;
}

// ---- 布局 ----

// 主窗口的布局，都是客户区坐标。尺寸是设计稿里的（96 DPI），运行时按窗口的 DPI 放大。
// 设置分三页：每一页的行都从同一个 y 起，rows 按行号排，
// 显示哪一组控件由 setPage 决定；窗口的高跟着页变（fitWindowHeight）
struct Layout {
    RECT hero;        // 大按钮那一整块（录制中 / 暂停是通栏的「结束录制」；其余状态是三个并排）
    RECT heroVideo;   // 左边「录制视频」大按钮（96 DPI 宽 165）
    RECT heroGif;     // 中间「录制 GIF」大按钮（96 DPI 宽 166）
    RECT heroShot;    // 右边「截图」大按钮（96 DPI 宽 165）
    RECT lastRow;     // 上次文件那一行
    RECT rule1;       // 大按钮下面的分隔线
    RECT tabTrack;    // 标签条的底（圆角轨道）
    RECT tabOptions[3];  // 三个标签，等分、之间留 2
    RECT rows[12];    // 当前页的行（视频五行、GIF 三行、通用十二行），行号就是它在页里的序号
    RECT rule2;       // 设置下面的分隔线
    RECT status;      // 状态行，一行或两行高
    RECT fpsTrack;    // 分段按钮的底（GIF）
    RECT scaleTrack;
    RECT videoFpsTrack;    // 分段按钮的底（视频）
    RECT videoScaleTrack;
    RECT videoQualityTrack;
    RECT boardModifierTrack;  // 「画图按键」分段按钮的底（通用页）
    RECT dirField;    // 「保存到」的输入框，连边框
    int contentLeft;  // 每一行里标签（88 宽）右边的起点
};

// 分段按钮的一个选项的宽度：文字加左右各 10，至少 36
int optionWidth(const App* app, HWND option) {
    wchar_t text[64] = {};
    GetWindowTextW(option, text, 64);
    const int fitted = textWidth(app, text) + scaled(app, 20);
    return fitted > scaled(app, 36) ? fitted : scaled(app, 36);
}

// 一排选项（之间留 2）一共多宽
int optionsWidth(const App* app, const HWND* options, int count) {
    int width = 0;
    for (int i = 0; i < count; ++i) {
        if (i > 0) width += scaled(app, 2);
        width += optionWidth(app, options[i]);
    }
    return width;
}

Layout computeLayout(const App* app) {
    Layout layout = {};
    RECT client = {};
    GetClientRect(app->window, &client);
    const int left = scaled(app, 24);
    const int right = client.right - scaled(app, 24);
    layout.hero = {left, scaled(app, 20), right, scaled(app, 72)};
    // 三个大按钮并排（内容宽 512，间距 8）：左「录制视频」165、中「录制 GIF」166、右「截图」占剩下的一整段
    const int heroGap = scaled(app, 8);
    layout.heroVideo = {left, layout.hero.top, left + scaled(app, kHeroVideoWidth96), layout.hero.bottom};
    layout.heroGif = {layout.heroVideo.right + heroGap, layout.hero.top,
                      layout.heroVideo.right + heroGap + scaled(app, kHeroVideoWidth96 + 1), layout.hero.bottom};
    layout.heroShot = {layout.heroGif.right + heroGap, layout.hero.top, right, layout.hero.bottom};
    layout.lastRow = {left, scaled(app, 78), right, scaled(app, 108)};
    layout.rule1 = {left, scaled(app, 118), right, scaled(app, 119)};
    // 标签条：轨道高 32，选项 28 高、上下各留 2，三个等分，之间留 2。96 DPI 下每项 168
    layout.tabTrack = {left, scaled(app, 130), right, scaled(app, 162)};
    const int tabPad = scaled(app, kTabPad96);
    const int tabGap = scaled(app, kTabGap96);
    const int tabWidth = (right - left - tabPad * 2 - tabGap * 2) / 3;
    for (int i = 0; i < 3; ++i) {
        const int x = left + tabPad + i * (tabWidth + tabGap);
        layout.tabOptions[i] = {x, scaled(app, 132), x + tabWidth, scaled(app, 160)};
    }
    // 当前的页有哪几行：每行 40 高，从 y 170 起（十二行全部算好，避免藏着的控件在切页前落到 0,0）
    const int rowCount = util::pageRowCount(app->page);
    for (int i = 0; i < 12; ++i) {
        const int top = scaled(app, util::pageRowTop96(app->page, i));
        layout.rows[i] = {left, top, right, top + scaled(app, util::kMainRowHeight96)};
    }
    // 页的最后一行下面 10 是分隔线，再 10 起是状态行（每行 18），再 20 到客户区的底边
    const int pageBottom = util::pageRowTop96(app->page, rowCount - 1) + util::kMainRowHeight96;
    layout.rule2 = {left, scaled(app, pageBottom + 10), right, scaled(app, pageBottom + 11)};
    const int statusLines = app->statusLines > 0 ? app->statusLines : 1;
    layout.status = {left, scaled(app, pageBottom + 20), right,
                     scaled(app, pageBottom + 20 + statusLines * util::kMainStatusLine96)};
    layout.contentLeft = left + scaled(app, kLabelWidth96 + 8);
    // 分段按钮的底：高 28（选项 24，四周各留 2），在行里上下居中。
    // 视频：帧率、缩放、画质、声音、热键是第 0–4 行；GIF：帧率、缩放、热键是第 0–2 行；
    // 通用：保存到、复选框、截图热键、白板热键、贴图热键、暂停、画图按键、启动、鼠标、按键、截图、语言是第 0–11 行
    const RECT fpsRow = layout.rows[0];
    const int fpsWidth = optionsWidth(app, app->fpsOptions, 4) + scaled(app, 4);
    layout.fpsTrack = {layout.contentLeft, fpsRow.top + scaled(app, 2), layout.contentLeft + fpsWidth,
                       fpsRow.top + scaled(app, 30)};
    const RECT scaleRow = layout.rows[1];
    const int scaleWidth = optionsWidth(app, app->scaleOptions, 3) + scaled(app, 4);
    layout.scaleTrack = {layout.contentLeft, scaleRow.top + scaled(app, 2), layout.contentLeft + scaleWidth,
                         scaleRow.top + scaled(app, 30)};
    const int videoFpsWidth = optionsWidth(app, app->videoFpsOptions, 4) + scaled(app, 4);
    layout.videoFpsTrack = {layout.contentLeft, fpsRow.top + scaled(app, 2), layout.contentLeft + videoFpsWidth,
                            fpsRow.top + scaled(app, 30)};
    const int videoScaleWidth = optionsWidth(app, app->videoScaleOptions, 3) + scaled(app, 4);
    layout.videoScaleTrack = {layout.contentLeft, scaleRow.top + scaled(app, 2),
                              layout.contentLeft + videoScaleWidth, scaleRow.top + scaled(app, 30)};
    const RECT qualityRow = layout.rows[2];
    const int qualityWidth = optionsWidth(app, app->qualityOptions, 4) + scaled(app, 4);
    layout.videoQualityTrack = {layout.contentLeft, qualityRow.top + scaled(app, 2),
                                layout.contentLeft + qualityWidth, qualityRow.top + scaled(app, 30)};
    // 「画图按键」的分段按钮（通用页的第 6 行）
    const RECT modifierRow = layout.rows[6];
    const int modifierWidth = optionsWidth(app, app->boardModifierOptions, 3) + scaled(app, 4);
    layout.boardModifierTrack = {layout.contentLeft, modifierRow.top + scaled(app, 2),
                                 layout.contentLeft + modifierWidth, modifierRow.top + scaled(app, 30)};
    // 「保存到」的输入框：高 30，右边给「更改…」留位置
    const RECT dirRow = layout.rows[0];
    const int browseWidth = textWidth(app, i18n::tr(i18n::Id::BtnChange)) + scaled(app, 28);
    layout.dirField = {layout.contentLeft, dirRow.top + scaled(app, 1),
                       right - browseWidth - scaled(app, 8), dirRow.top + scaled(app, 31)};
    return layout;
}

// 按当前页（和状态行的行数）把主窗口的高改对：左上角不动；底下超出所在显示器的工作区就往上挪。
// 宽不变。换页（setPage）、换了 DPI（WM_DPICHANGED）、状态行的行数变了（setStatus）都走这里
void fitWindowHeight(App* app) {
    const UINT dpi = GetDpiForWindow(app->window);
    RECT frame = {0, 0, scaled(app, kClientWidth), scaled(app, util::pageClientHeight(app->page, app->statusLines))};
    const DWORD style = (DWORD)GetWindowLongPtrW(app->window, GWL_STYLE);
    const DWORD exStyle = (DWORD)GetWindowLongPtrW(app->window, GWL_EXSTYLE);
    AdjustWindowRectExForDpi(&frame, style, FALSE, exStyle, dpi);
    RECT window = {};
    GetWindowRect(app->window, &window);
    int top = window.top;
    MONITORINFO monitor = {};
    monitor.cbSize = sizeof(monitor);
    if (util::monitorFromRect(window, &monitor)) {
        const int height = frame.bottom - frame.top;
        if (top + height > monitor.rcWork.bottom) top = monitor.rcWork.bottom - height;
        if (top < monitor.rcWork.top) top = monitor.rcWork.top;  // 工作区还没有窗口高：顶着放
    }
    SetWindowPos(app->window, nullptr, window.left, top, frame.right - frame.left, frame.bottom - frame.top,
                 SWP_NOZORDER | SWP_NOACTIVATE);
}

// ---- 键帽 ----

// 设置那一行里键帽的样子：白底加边框，底边再压 1 像素同色的线（键帽的下沿）。
// 大按钮上不画键帽了：热键写成一行字（paintRecordHero）
struct KeycapLook {
    COLORREF fill;
    COLORREF border;
    COLORREF text;
    COLORREF plus;    // 键之间的「+」
};

KeycapLook keycapLook(const theme::Palette& palette) {
    return {palette.card, palette.fieldLine, palette.ink, palette.ink3};
}

// 一个键帽的宽度：文字加左右各 6，至少 22
int keycapWidth(const App* app, const wchar_t* name) {
    const int fitted = textWidth(app, name) + scaled(app, 12);
    return fitted > scaled(app, 22) ? fitted : scaled(app, 22);
}

// 从 left 起画一排键帽，上下以 centerY 居中，键之间是「+」（各项之间留 4）。键名不用现拼：画布只记下文字的
// 指针、等这次 paint 快结束才用 GDI 画，指针指的东西要一直活到那时（keyNames / videoKeyNames 是主窗口的，没问题）
void drawKeycaps(theme::Canvas& canvas, const App* app, const wchar_t (*names)[64], int count, int left,
                 int centerY, const KeycapLook& look) {
    const UINT dpi = canvas.dpi();
    const int unit = theme::scale(dpi, 1);
    const int height = theme::scale(dpi, 20);
    const int top = centerY - height / 2;
    int x = left;
    for (int i = 0; i < count; ++i) {
        if (i > 0) {
            const int plus = theme::measure(L"+", 1, theme::Font::Body, dpi).width;
            canvas.text(L"+", 1, RECT{x, top, x + plus, top + height}, theme::Font::Body, look.plus);
            x += plus + theme::scale(dpi, 4);
        }
        const int width = keycapWidth(app, names[i]);
        const RECT cap = {x, top, x + width, top + height};
        canvas.fillRound(cap, theme::scale(dpi, 5), look.fill);
        canvas.strokeRound(cap, theme::scale(dpi, 5), unit, look.border);
        canvas.fillRect(RECT{x + unit, top + height, x + width - unit, top + height + unit}, look.border);
        canvas.text(names[i], -1, cap, theme::Font::Body, look.text, theme::Align::Center);
        x += width + theme::scale(dpi, 4);
    }
}

// ---- 大按钮 ----

// 「录制视频」/「录制 GIF」/「截图」大按钮（描边的样子）：两行居中——上面是 13 像素粗体的字，下面是热键，写成
// 一行字（11 像素，次要文字的颜色），两行之间隔 4、上下各留 6。热键一个都注册不上时只有上面的字，
// 在整个按钮里上下居中。三个大按钮共用这一个画法，HeroPaint::slot 区分 0 GIF / 1 视频 / 2 截图
void paintRecordHero(theme::Canvas& canvas, const RECT& client, const theme::ButtonState& state, void* context) {
    const HeroPaint* hero = (const HeroPaint*)context;
    App* app = hero->app;
    const UINT dpi = canvas.dpi();
    const theme::Palette& palette = theme::colors();
    const theme::Look look =
        theme::lookFor(palette, theme::Kind::Outline, state.hover, state.pressed, state.enabled, false);
    canvas.face(client, look, theme::buttonRadius(client.bottom - client.top, dpi));
    const wchar_t* title = hero->slot == 1 ? i18n::tr(i18n::Id::HeroRecordVideo)
                                           : hero->slot == 2 ? i18n::tr(i18n::Id::HeroScreenshot)
                                                             : i18n::tr(i18n::Id::HeroRecordGif);
    const wchar_t* hotkey = app->hotkeyLine[hero->slot];
    const int height = client.bottom - client.top;
    // 左右留 8：字和热键比这窄时居中，宽时在留白里截断（不顶着圆角）
    const RECT inner = {client.left + theme::scale(dpi, 8), client.top, client.right - theme::scale(dpi, 8),
                        client.bottom};
    if (!hotkey[0]) {
        canvas.text(title, -1, inner, theme::Font::HeroLabel, look.text, theme::Align::Center);
    } else {
        // 字 17 高、热键 19 高、中间隔 4：一共 40，在按钮里（52 高）上下居中就是上下各留 6
        const int top = client.top + (height - theme::scale(dpi, 40)) / 2;
        canvas.text(title, -1, RECT{inner.left, top, inner.right, top + theme::scale(dpi, 17)},
                    theme::Font::HeroLabel, look.text, theme::Align::Center);
        canvas.text(hotkey, -1, RECT{inner.left, top + theme::scale(dpi, 21), inner.right, top + theme::scale(dpi, 40)},
                    theme::Font::Caption, state.enabled ? palette.ink2 : palette.ink3, theme::Align::Center);
    }
    if (state.focused) theme::drawFocusRing(canvas, client);
}

// 「结束录制」：白色的小方块、文字，右边是已经录了多久
void paintStopHero(theme::Canvas& canvas, const RECT& client, const theme::ButtonState& state, void* context) {
    App* app = ((HeroPaint*)context)->app;
    const UINT dpi = canvas.dpi();
    const theme::Palette& palette = theme::colors();
    const theme::Look look =
        theme::lookFor(palette, theme::Kind::Primary, state.hover, state.pressed, state.enabled, false);
    canvas.face(client, look, theme::buttonRadius(client.bottom - client.top, dpi));
    const int size = theme::scale(dpi, 10);
    const int squareTop = client.top + (client.bottom - client.top - size) / 2;
    int x = client.left + theme::scale(dpi, 18);
    canvas.fillRound(RECT{x, squareTop, x + size, squareTop + size}, theme::scale(dpi, 2), palette.onAccent);
    const int pad = theme::scale(dpi, 8);  // 方块和文字之间、文字和时间之间各留这么多
    x += size + pad;
    const int timeWidth = theme::measure(app->elapsed, -1, theme::Font::LargeBold, dpi).width;
    const int timeLeft = client.right - theme::scale(dpi, 10) - timeWidth;
    canvas.text(i18n::tr(i18n::Id::HeroStopRecording), -1, RECT{x, client.top, timeLeft - pad, client.bottom},
                theme::Font::LargeBold, look.text);
    canvas.text(app->elapsed, -1, RECT{timeLeft, client.top, timeLeft + timeWidth, client.bottom},
                theme::Font::LargeBold, look.text);
    if (state.focused) theme::drawFocusRing(canvas, client);
}

// 给系统的按钮换外观。Direct2D 用不了时 styleButton 返回 false，按钮保持系统自己的样子
void styleControls(App* app) {
    app->heroPaint[0] = HeroPaint{app, 0};
    app->heroPaint[1] = HeroPaint{app, 1};
    app->heroPaint[2] = HeroPaint{app, 2};
    app->heroPaint[3] = HeroPaint{app, 0};
    // 三个描边的大按钮自己画内容（字 + 一行热键）；「结束录制」是实心的
    theme::styleButton(app->selectButton, theme::Kind::Outline, &paintRecordHero, &app->heroPaint[0]);
    theme::styleButton(app->videoButton, theme::Kind::Outline, &paintRecordHero, &app->heroPaint[1]);
    theme::styleButton(app->shotButton, theme::Kind::Outline, &paintRecordHero, &app->heroPaint[2]);
    theme::styleButton(app->stopButton, theme::Kind::Primary, &paintStopHero, &app->heroPaint[3]);
    theme::styleButton(app->previewLastButton, theme::Kind::Ghost);
    theme::styleButton(app->openFolderButton, theme::Kind::Ghost);
    // 标签条和设置里的分段按钮是同一套样子：底是主窗口画的轨道，选中的那一个是白卡片
    for (HWND tab : app->tabs) theme::styleButton(tab, theme::Kind::Segment);
    for (HWND option : app->fpsOptions) theme::styleButton(option, theme::Kind::Segment);
    for (HWND option : app->scaleOptions) theme::styleButton(option, theme::Kind::Segment);
    for (HWND option : app->videoFpsOptions) theme::styleButton(option, theme::Kind::Segment);
    for (HWND option : app->videoScaleOptions) theme::styleButton(option, theme::Kind::Segment);
    for (HWND option : app->qualityOptions) theme::styleButton(option, theme::Kind::Segment);
    for (HWND option : app->boardModifierOptions) theme::styleButton(option, theme::Kind::Segment);
    theme::styleButton(app->changeHotkeyButton, theme::Kind::Secondary);
    theme::styleButton(app->advancedButton, theme::Kind::Secondary);
    theme::styleButton(app->changeVideoHotkeyButton, theme::Kind::Secondary);
    theme::styleButton(app->changeShotHotkeyButton, theme::Kind::Secondary);
    theme::styleButton(app->changeBoardHotkeyButton, theme::Kind::Secondary);
    theme::styleButton(app->changePinHotkeyButton, theme::Kind::Secondary);
    // 复选框不在这里点名：addControl 见到 BS_AUTOCHECKBOX 就套上 Checkbox 了（漏过一次，见那边）
    theme::styleButton(app->audioDevicesButton, theme::Kind::Secondary);
    theme::styleButton(app->browseButton, theme::Kind::Secondary);
}

// 分段按钮的一组选项：单选按钮，点一个别的自己弹起来。第一项带着 WS_GROUP，Tab 进来停在这一组上
void addSegment(App* app, HWND* options, const int* ids, const wchar_t* const* texts, int count, int selected) {
    for (int i = 0; i < count; ++i) {
        options[i] = addControl(app, L"BUTTON", texts[i],
                                (i == 0 ? WS_GROUP | WS_TABSTOP : 0) | BS_AUTORADIOBUTTON, ids[i]);
        SendMessageW(options[i], BM_SETCHECK, i == selected ? BST_CHECKED : BST_UNCHECKED, 0);
    }
}

void updateHotkeyRow(App* app, int hotkeyId);
void updateQualityRow(App* app);
void updateLastFile(App* app);
void setPage(App* app, util::Page page, bool resize);

// 主窗口所有控件的文字，一处维护：createControls 建完控件先调一次，热切换语言时 refreshLanguage 再调一次。
// 数字类的分段按钮（10、100% 这类）与画图按键的 Ctrl / Shift / Alt 和语言无关，建的时候给过了，这里不管
void applyControlTexts(App* app) {
    // 顶部大按钮与上次文件那一行的两个按钮
    SetWindowTextW(app->selectButton, i18n::tr(i18n::Id::HeroRecordGif));
    SetWindowTextW(app->videoButton, i18n::tr(i18n::Id::HeroRecordVideo));
    SetWindowTextW(app->shotButton, i18n::tr(i18n::Id::HeroScreenshot));
    SetWindowTextW(app->stopButton, i18n::tr(i18n::Id::HeroStopRecording));
    SetWindowTextW(app->previewLastButton, i18n::tr(i18n::Id::BtnPreviewLast));
    SetWindowTextW(app->openFolderButton, i18n::tr(i18n::Id::BtnOpenFolder));
    // 标签条：顺序同 util::Page（视频、GIF、通用）
    SetWindowTextW(app->tabs[0], i18n::tr(i18n::Id::TabVideo));
    SetWindowTextW(app->tabs[1], i18n::tr(i18n::Id::TabGif));
    SetWindowTextW(app->tabs[2], i18n::tr(i18n::Id::TabCommon));
    // 画质的四段
    static const i18n::Id kQualityTextIds[] = {i18n::Id::QualitySmall, i18n::Id::QualityBalanced,
                                               i18n::Id::QualityHigh, i18n::Id::QualityUltra};
    for (int i = 0; i < 4; ++i) SetWindowTextW(app->qualityOptions[i], i18n::tr(kQualityTextIds[i]));
    // 视频页的「高级…」、声音一行
    SetWindowTextW(app->advancedButton, i18n::tr(i18n::Id::BtnAdvanced));
    SetWindowTextW(app->audioSystemCheck, i18n::tr(i18n::Id::CheckAudioSystem));
    SetWindowTextW(app->audioMicrophoneCheck, i18n::tr(i18n::Id::CheckAudioMic));
    SetWindowTextW(app->audioDevicesButton, i18n::tr(i18n::Id::BtnDevices));
    SetWindowTextW(app->changeVideoHotkeyButton, i18n::tr(i18n::Id::BtnChange));
    // GIF 页的「更改…」、通用页的保存到一行
    SetWindowTextW(app->changeHotkeyButton, i18n::tr(i18n::Id::BtnChange));
    SetWindowTextW(app->browseButton, i18n::tr(i18n::Id::BtnChange));
    SetWindowTextW(app->autoCopyCheck, i18n::tr(i18n::Id::CheckAutoCopy));
    SetWindowTextW(app->askSavePathCheck, i18n::tr(i18n::Id::CheckAskSavePath));
    // 通用页的四个热键「更改…」
    SetWindowTextW(app->changeShotHotkeyButton, i18n::tr(i18n::Id::BtnChange));
    SetWindowTextW(app->changeBoardHotkeyButton, i18n::tr(i18n::Id::BtnChange));
    SetWindowTextW(app->changePinHotkeyButton, i18n::tr(i18n::Id::BtnChange));
    SetWindowTextW(app->changePauseHotkeyButton, i18n::tr(i18n::Id::BtnChange));
    // 通用页的复选框（启动、鼠标四个、按键、截图）
    SetWindowTextW(app->autostartCheck, i18n::tr(i18n::Id::CheckAutostart));
    SetWindowTextW(app->recordPointerCheck, i18n::tr(i18n::Id::CheckRecordPointer));
    SetWindowTextW(app->clickHighlightCheck, i18n::tr(i18n::Id::CheckClickHighlight));
    SetWindowTextW(app->pointerHaloCheck, i18n::tr(i18n::Id::CheckPointerHalo));
    SetWindowTextW(app->pointerScaleCheck, i18n::tr(i18n::Id::CheckPointerScale));
    SetWindowTextW(app->keyDisplayCheck, i18n::tr(i18n::Id::CheckKeyDisplay));
    SetWindowTextW(app->shotLensCheck, i18n::tr(i18n::Id::CheckShotLens));
    // 19 个行的标签，顺序同 labels 的注释
    static const i18n::Id kLabelTextIds[19] = {
        i18n::Id::LabelFps,   i18n::Id::LabelScale,  i18n::Id::LabelHotkey,  // 0–2 GIF
        i18n::Id::LabelFps,   i18n::Id::LabelScale,  i18n::Id::LabelQuality, i18n::Id::LabelAudio,
        i18n::Id::LabelHotkey,                                                       // 3–7 视频
        i18n::Id::LabelSaveTo,                                                       // 8 保存到
        i18n::Id::LabelShotHotkey, i18n::Id::LabelBoardHotkey, i18n::Id::LabelPinHotkey,
        i18n::Id::LabelPauseHotkey,                                                  // 9–12
        i18n::Id::LabelDrawKey, i18n::Id::LabelStartup, i18n::Id::LabelMouse,
        i18n::Id::LabelKeyDisplay, i18n::Id::LabelShotRow,                          // 13–17
        i18n::Id::LabelLanguage,                                                     // 18 语言
    };
    for (int i = 0; i < 19; ++i) SetWindowTextW(app->labels[i], i18n::tr(kLabelTextIds[i]));
    // 两处「帧/秒」
    SetWindowTextW(app->fpsUnitLabel, i18n::tr(i18n::Id::UnitFps));
    SetWindowTextW(app->videoFpsUnitLabel, i18n::tr(i18n::Id::UnitFps));
    // 语言下拉框的选项不用换：每一项都是那个语言自己的名字（母语显示），和当前语言无关
}

void createControls(App* app) {
    // 创建的先后就是 Tab 的顺序，从上到下：大按钮、上次文件那一行的两个按钮、标签条，然后是三页各自的行
    // （视频、GIF、通用；显示哪一组由 setPage 决定）。文字统一由 applyControlTexts 填（一处维护）
    app->selectButton =
        addControl(app, L"BUTTON", nullptr, WS_TABSTOP | WS_GROUP | BS_PUSHBUTTON, CmdSelectAndRecord);
    app->videoButton = addControl(app, L"BUTTON", nullptr, WS_TABSTOP | BS_PUSHBUTTON, CmdRecordVideo);
    app->shotButton = addControl(app, L"BUTTON", nullptr, WS_TABSTOP | BS_PUSHBUTTON, CmdShot);
    app->stopButton = addControl(app, L"BUTTON", nullptr, WS_TABSTOP | BS_PUSHBUTTON, CmdStop);
    app->previewLastButton = addControl(app, L"BUTTON", nullptr, WS_TABSTOP | BS_PUSHBUTTON, CmdPreviewLast);
    app->openFolderButton = addControl(app, L"BUTTON", nullptr, WS_TABSTOP | BS_PUSHBUTTON, CmdOpenFolder);
    // 标签条：和分段按钮一样是一组单选按钮，选中哪一个就是当前页
    static const int kTabIds[] = {CmdTabVideo, CmdTabGif, CmdTabCommon};
    static const wchar_t* const kTabTexts[] = {nullptr, nullptr, nullptr};
    addSegment(app, app->tabs, kTabIds, kTabTexts, 3, (int)app->page);
    // 视频页：帧率、缩放、画质（后面「高级…」）、声音、热键
    static const wchar_t* const kVideoFpsTexts[] = {L"15", L"20", L"25", L"30"};
    static const wchar_t* const kVideoScaleTexts[] = {L"100%", L"75%", L"50%"};
    static const wchar_t* const kQualityTexts[] = {nullptr, nullptr, nullptr, nullptr};
    addSegment(app, app->videoFpsOptions, kVideoFpsCommandIds, kVideoFpsTexts, 4,
               indexOf(kVideoFrameRateChoices, 4, app->settings.videoFps));
    addSegment(app, app->videoScaleOptions, kVideoScaleCommandIds, kVideoScaleTexts, 3,
               indexOf(kVideoScaleChoices, 3, app->settings.videoPercent));
    // 画质的值是 1–4，选项的下标就是值减一；「自定义」（0）四段都不选（selected 对不上任何下标）
    addSegment(app, app->qualityOptions, kQualityCommandIds, kQualityTexts, 4, app->settings.videoQuality - 1);
    app->advancedButton = addControl(app, L"BUTTON", nullptr, WS_TABSTOP | BS_PUSHBUTTON, CmdVideoAdvanced);
    // 声音（视频页的第 3 行）：两个复选框，右边的「设备…」选麦克风和录哪台输出设备（「录视频的声音」设计文档 5.1）
    app->audioSystemCheck =
        addControl(app, L"BUTTON", nullptr, WS_TABSTOP | BS_AUTOCHECKBOX, CmdAudioSystem);
    app->audioMicrophoneCheck =
        addControl(app, L"BUTTON", nullptr, WS_TABSTOP | BS_AUTOCHECKBOX, CmdAudioMicrophone);
    app->audioDevicesButton = addControl(app, L"BUTTON", nullptr, WS_TABSTOP | BS_PUSHBUTTON, CmdAudioDevices);
    SendMessageW(app->audioSystemCheck, BM_SETCHECK, app->settings.audioSystem ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(app->audioMicrophoneCheck, BM_SETCHECK,
                 app->settings.audioMicrophone ? BST_CHECKED : BST_UNCHECKED, 0);
    app->changeVideoHotkeyButton =
        addControl(app, L"BUTTON", nullptr, WS_TABSTOP | BS_PUSHBUTTON, CmdChangeVideoHotkey);
    // GIF 页：帧率、缩放、热键
    static const wchar_t* const kFpsTexts[] = {L"10", L"5", L"15", L"20"};
    static const wchar_t* const kScaleTexts[] = {L"100%", L"75%", L"50%"};
    addSegment(app, app->fpsOptions, kFpsCommandIds, kFpsTexts, 4,
               indexOf(kFrameRateChoices, 4, app->settings.fps));
    addSegment(app, app->scaleOptions, kScaleCommandIds, kScaleTexts, 3,
               indexOf(kScaleChoices, 3, app->settings.percent));
    app->changeHotkeyButton = addControl(app, L"BUTTON", nullptr, WS_TABSTOP | BS_PUSHBUTTON, CmdChangeHotkey);
    // 通用页：保存到、两个复选框
    app->outputDirEdit = addControl(app, L"EDIT", app->settings.outputDir,
                                    WS_TABSTOP | ES_READONLY | ES_AUTOHSCROLL, CmdOutputDir);
    app->browseButton = addControl(app, L"BUTTON", nullptr, WS_TABSTOP | BS_PUSHBUTTON, CmdBrowseDir);
    app->autoCopyCheck = addControl(app, L"BUTTON", nullptr, WS_TABSTOP | BS_AUTOCHECKBOX, CmdAutoCopy);
    app->askSavePathCheck = addControl(app, L"BUTTON", nullptr, WS_TABSTOP | BS_AUTOCHECKBOX, CmdAskSavePath);
    SendMessageW(app->autoCopyCheck, BM_SETCHECK, app->settings.autoCopy ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(app->askSavePathCheck, BM_SETCHECK, app->settings.askSavePath ? BST_CHECKED : BST_UNCHECKED, 0);
    // 通用页（第 2、3、4、6 行）：截图热键、白板热键、贴图热键、「画图按键」的分段按钮
    app->changeShotHotkeyButton =
        addControl(app, L"BUTTON", nullptr, WS_TABSTOP | BS_PUSHBUTTON, CmdShotHotkey);
    app->changeBoardHotkeyButton =
        addControl(app, L"BUTTON", nullptr, WS_TABSTOP | BS_PUSHBUTTON, CmdBoardHotkey);
    app->changePinHotkeyButton =
        addControl(app, L"BUTTON", nullptr, WS_TABSTOP | BS_PUSHBUTTON, CmdPinHotkey);
    app->changePauseHotkeyButton =
        addControl(app, L"BUTTON", nullptr, WS_TABSTOP | BS_PUSHBUTTON, CmdPauseHotkey);
    static const wchar_t* const kBoardModifierTexts[] = {L"Ctrl", L"Shift", L"Alt"};
    addSegment(app, app->boardModifierOptions, kBoardModifierCommandIds, kBoardModifierTexts, 3,
               app->settings.boardModifier);
    // 通用页（第 7 行）：开机自动启动（静默到托盘），初始勾选态从用户启动文件夹快捷方式读取
    app->autostartCheck = addControl(app, L"BUTTON", nullptr, WS_TABSTOP | BS_AUTOCHECKBOX, CmdAutostart);
    SendMessageW(app->autostartCheck, BM_SETCHECK, startup::isEnabled() ? BST_CHECKED : BST_UNCHECKED, 0);
    // 通用页（第 8 行）：录制鼠标指针、点击高亮、高亮圈、指针放大
    app->recordPointerCheck =
        addControl(app, L"BUTTON", nullptr, WS_TABSTOP | BS_AUTOCHECKBOX, CmdRecordPointer);
    app->clickHighlightCheck =
        addControl(app, L"BUTTON", nullptr, WS_TABSTOP | BS_AUTOCHECKBOX, CmdClickHighlight);
    SendMessageW(app->recordPointerCheck, BM_SETCHECK,
                 app->settings.recordPointer ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(app->clickHighlightCheck, BM_SETCHECK,
                 app->settings.clickHighlight ? BST_CHECKED : BST_UNCHECKED, 0);
    // 「鼠标」行的后两个、「按键」行的一个（录制辅助设计文档 5.5）
    app->pointerHaloCheck = addControl(app, L"BUTTON", nullptr, WS_TABSTOP | BS_AUTOCHECKBOX, CmdPointerHalo);
    app->pointerScaleCheck = addControl(app, L"BUTTON", nullptr, WS_TABSTOP | BS_AUTOCHECKBOX, CmdPointerScale);
    app->keyDisplayCheck = addControl(app, L"BUTTON", nullptr, WS_TABSTOP | BS_AUTOCHECKBOX, CmdKeyDisplay);
    SendMessageW(app->pointerHaloCheck, BM_SETCHECK, app->settings.pointerHalo ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(app->pointerScaleCheck, BM_SETCHECK,
                 app->settings.pointerScale == 200 ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(app->keyDisplayCheck, BM_SETCHECK, app->settings.keyDisplay ? BST_CHECKED : BST_UNCHECKED, 0);
    // 通用页（第 10 行）：「选区时显示放大镜」默认关闭。
    app->shotLensCheck = addControl(app, L"BUTTON", nullptr, WS_TABSTOP | BS_AUTOCHECKBOX, CmdShotLens);
    SendMessageW(app->shotLensCheck, BM_SETCHECK, app->settings.shotLens ? BST_CHECKED : BST_UNCHECKED, 0);
    // 通用页（第 11 行）：「语言」下拉框（多语言设计文档 4.3）。选项是各语言的母语名（简体中文 / English），
    // 每一项都是它自己的名字，和当前语言无关；选中项跟着设置里的语言走
    app->languageCombo = addControl(app, L"COMBOBOX", nullptr,
                                    WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, CmdLanguage);
    for (int i = 0; i < i18n::languageCount(); ++i) {
        SendMessageW(app->languageCombo, CB_ADDSTRING, 0, (LPARAM)i18n::meta((i18n::Lang)i).nativeName);
    }
    SendMessageW(app->languageCombo, CB_SETCURSEL, (WPARAM)i18n::language(), 0);
    // 标签和自己画的文字：不进 Tab。labels 的顺序：GIF 的帧率、缩放、热键（0–2），视频的帧率、缩放、画质、声音、
    // 热键（3–7），通用的「保存到」（8）、「截图热键」（9）、「白板热键」（10）、「贴图热键」（11）、「暂停」（12）、
    //「画图按键」（13）、「启动」（14）、「鼠标」（15）、「按键」（16）、「截图」（17）、「语言」（18）
    for (int i = 0; i < 19; ++i) app->labels[i] = addControl(app, L"STATIC", nullptr, SS_LEFT | SS_NOPREFIX, 0);
    app->fpsUnitLabel = addControl(app, L"STATIC", nullptr, SS_LEFT | SS_NOPREFIX, 0);
    app->videoFpsUnitLabel = addControl(app, L"STATIC", nullptr, SS_LEFT | SS_NOPREFIX, 0);
    app->hotkeyKeysLabel = addControl(app, L"STATIC", nullptr, SS_LEFT | SS_NOPREFIX, 0);
    app->videoHotkeyKeysLabel = addControl(app, L"STATIC", nullptr, SS_LEFT | SS_NOPREFIX, 0);
    app->shotHotkeyKeysLabel = addControl(app, L"STATIC", nullptr, SS_LEFT | SS_NOPREFIX, 0);
    app->boardHotkeyKeysLabel = addControl(app, L"STATIC", nullptr, SS_LEFT | SS_NOPREFIX, 0);
    app->pinHotkeyKeysLabel = addControl(app, L"STATIC", nullptr, SS_LEFT | SS_NOPREFIX, 0);
    app->pauseHotkeyKeysLabel = addControl(app, L"STATIC", nullptr, SS_LEFT | SS_NOPREFIX, 0);
    app->qualityCustomLabel = addControl(app, L"STATIC", nullptr, SS_LEFT | SS_NOPREFIX, 0);
    app->lastFileLabel = addControl(app, L"STATIC", nullptr, SS_OWNERDRAW, InfoLastFile);
    app->statusLabel = addControl(app, L"STATIC", nullptr, SS_LEFT | SS_NOPREFIX, 0);
    applyControlTexts(app);
    updateHotkeyRow(app, kHotkeyId);
    updateHotkeyRow(app, kVideoHotkeyId);
    updateHotkeyRow(app, kBoardHotkeyId);
    updateHotkeyRow(app, kShotHotkeyId);
    updateHotkeyRow(app, kPinHotkeyId);
    updateHotkeyRow(app, kPauseHotkeyId);
    updateQualityRow(app);
    updateLastFile(app);
    styleControls(app);
    setPage(app, app->page, false);  // 刚建出来控件都是显示着的：按当前页藏起别页的行，再排版
}

// 某一页里的控件（标签、分段按钮、按钮、「帧/秒」），写进 out，返回个数。「自定义」的小字和两行键帽的文字
// 各有自己的显示条件（updateQualityRow、updateHotkeyRow 会连着页一起看），不在这里
int pageControls(App* app, util::Page page, HWND* out, int capacity) {
    int count = 0;
    const auto add = [&](HWND window) {
        if (count < capacity) out[count++] = window;
    };
    const auto addAll = [&](const HWND* windows, int n) {
        for (int i = 0; i < n; ++i) add(windows[i]);
    };
    switch (page) {
        case util::Page::Video:
            addAll(app->videoFpsOptions, 4);
            addAll(app->videoScaleOptions, 3);
            addAll(app->qualityOptions, 4);
            add(app->advancedButton);
            add(app->changeVideoHotkeyButton);
            add(app->audioSystemCheck);
            add(app->audioMicrophoneCheck);
            add(app->audioDevicesButton);
            add(app->videoFpsUnitLabel);
            for (int i = 3; i < 8; ++i) add(app->labels[i]);
            break;
        case util::Page::Gif:
            addAll(app->fpsOptions, 4);
            addAll(app->scaleOptions, 3);
            add(app->changeHotkeyButton);
            add(app->fpsUnitLabel);
            for (int i = 0; i < 3; ++i) add(app->labels[i]);
            break;
        case util::Page::Common:
            add(app->outputDirEdit);
            add(app->browseButton);
            add(app->autoCopyCheck);
            add(app->askSavePathCheck);
            add(app->changeShotHotkeyButton);
            add(app->changeBoardHotkeyButton);
            add(app->changePinHotkeyButton);
            add(app->changePauseHotkeyButton);
            addAll(app->boardModifierOptions, 3);
            add(app->autostartCheck);
            add(app->recordPointerCheck);
            add(app->clickHighlightCheck);
            add(app->pointerHaloCheck);
            add(app->pointerScaleCheck);
            add(app->keyDisplayCheck);
            add(app->shotLensCheck);
            add(app->languageCombo);
            for (int i = 8; i < 19; ++i) add(app->labels[i]);
            break;
    }
    return count;
}

// 换页：标签条上选中那一个，这一页的行显示、别页的行藏起来，重排；resize 时按这一页的高改窗口
// （左上角不动）。resize 为假只重排（刚建出控件、换了 DPI 之后窗口大小另有人管）
void setPage(App* app, util::Page page, bool resize) {
    const bool changed = app->page != page;
    app->page = page;
    for (int i = 0; i < 3; ++i) {
        SendMessageW(app->tabs[i], BM_SETCHECK, i == (int)page ? BST_CHECKED : BST_UNCHECKED, 0);
        InvalidateRect(app->tabs[i], nullptr, FALSE);
        HWND controls[32] = {};
        const int count = pageControls(app, (util::Page)i, controls, 32);
        for (int j = 0; j < count; ++j) ShowWindow(controls[j], i == (int)page ? SW_SHOWNA : SW_HIDE);
    }
    // 「自定义」的小字、五行键帽的文字显示不显示要连着页一起看
    updateQualityRow(app);
    updateHotkeyRow(app, kHotkeyId);
    updateHotkeyRow(app, kVideoHotkeyId);
    updateHotkeyRow(app, kBoardHotkeyId);
    updateHotkeyRow(app, kShotHotkeyId);
    updateHotkeyRow(app, kPinHotkeyId);
    updateHotkeyRow(app, kPauseHotkeyId);
    layout(app);
    if (resize) fitWindowHeight(app);
    if (changed) InvalidateRect(app->window, nullptr, FALSE);  // 行的位置换了，分隔线和状态行跟着挪
}

void layout(App* app) {
    // 「保存到」的文字离画出来的输入框的边 10 像素
    SendMessageW(app->outputDirEdit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN,
                 MAKELPARAM(scaled(app, 9), scaled(app, 9)));
    const int line = lineHeight(app);
    const Layout layout = computeLayout(app);
    const int right = layout.hero.right;
    const int heroHeight = layout.hero.bottom - layout.hero.top;
    // 三个大按钮并排：视频 125、GIF 126、截图 125，中间各隔 8；通栏的「结束录制」占整块
    MoveWindow(app->videoButton, layout.heroVideo.left, layout.heroVideo.top,
               layout.heroVideo.right - layout.heroVideo.left, heroHeight, TRUE);
    MoveWindow(app->selectButton, layout.heroGif.left, layout.heroGif.top,
               layout.heroGif.right - layout.heroGif.left, heroHeight, TRUE);
    MoveWindow(app->shotButton, layout.heroShot.left, layout.heroShot.top,
               layout.heroShot.right - layout.heroShot.left, heroHeight, TRUE);
    MoveWindow(app->stopButton, layout.hero.left, layout.hero.top, layout.hero.right - layout.hero.left, heroHeight,
               TRUE);
    // 标签条：三个选项 28 高，在轨道里上下各留 2
    for (int i = 0; i < 3; ++i) {
        const RECT option = layout.tabOptions[i];
        MoveWindow(app->tabs[i], option.left, layout.tabTrack.top + scaled(app, 2), option.right - option.left,
                   scaled(app, 28), TRUE);
    }
    // 标签：每行左边 88 宽，上下居中。GIF 的三行是页里的第 0–2 行；视频的五个是第 0–4 行
    for (int i = 0; i < 8; ++i) {
        const RECT row = layout.rows[i < 3 ? i : i - 3];
        MoveWindow(app->labels[i], row.left, row.top + (row.bottom - row.top - line) / 2, scaled(app, kLabelWidth96),
                   line, TRUE);
    }
    // 「保存到」的标签在通用页的第一行（第 0 行）左边
    const RECT dirLabelRow = layout.rows[0];
    MoveWindow(app->labels[8], dirLabelRow.left, dirLabelRow.top + (dirLabelRow.bottom - dirLabelRow.top - line) / 2,
               scaled(app, kLabelWidth96), line, TRUE);
    // 「截图热键」「白板热键」「贴图热键」「暂停」「画图按键」「启动」「鼠标」「按键」「截图」的标签在通用页的第 2、3、4、5、6、7、8、9、10 行左边
    for (int i = 9; i < 18; ++i) {
        const RECT row = layout.rows[i - 7];
        MoveWindow(app->labels[i], row.left, row.top + (row.bottom - row.top - line) / 2, scaled(app, kLabelWidth96),
                   line, TRUE);
    }
    // 「语言」的标签在通用页的第 11 行左边
    const RECT langLabelRow = layout.rows[11];
    MoveWindow(app->labels[18], langLabelRow.left,
               langLabelRow.top + (langLabelRow.bottom - langLabelRow.top - line) / 2, scaled(app, kLabelWidth96),
               line, TRUE);
    // 分段按钮的选项：24 高，在底上上下居中；之间留 2
    int x = layout.fpsTrack.left + scaled(app, 2);
    for (int i = 0; i < 4; ++i) {
        const int width = optionWidth(app, app->fpsOptions[i]);
        MoveWindow(app->fpsOptions[i], x, layout.fpsTrack.top + scaled(app, 2), width, scaled(app, 24), TRUE);
        x += width + scaled(app, 2);
    }
    MoveWindow(app->fpsUnitLabel, layout.fpsTrack.right + scaled(app, 8),
               layout.fpsTrack.top + scaled(app, 5), textWidth(app, i18n::tr(i18n::Id::UnitFps)) + scaled(app, 8),
               line, TRUE);
    x = layout.scaleTrack.left + scaled(app, 2);
    for (int i = 0; i < 3; ++i) {
        const int width = optionWidth(app, app->scaleOptions[i]);
        MoveWindow(app->scaleOptions[i], x, layout.scaleTrack.top + scaled(app, 2), width, scaled(app, 24), TRUE);
        x += width + scaled(app, 2);
    }
    // 热键：键帽是自己画的（或者是一行字）；右边「更改…」，高 26
    const RECT hotkeyRow = layout.rows[2];
    const int changeWidth = textWidth(app, i18n::tr(i18n::Id::BtnChange)) + scaled(app, 24);
    const int changeLeft = right - changeWidth;
    MoveWindow(app->changeHotkeyButton, changeLeft, hotkeyRow.top + scaled(app, 3), changeWidth, scaled(app, 26),
               TRUE);
    MoveWindow(app->hotkeyKeysLabel, layout.contentLeft, hotkeyRow.top + (hotkeyRow.bottom - hotkeyRow.top - line) / 2,
               changeLeft - scaled(app, 8) - layout.contentLeft, line, TRUE);
    // 截图热键行（通用页的第 2 行），同 GIF 的
    const RECT shotHotkeyRow = layout.rows[2];
    MoveWindow(app->changeShotHotkeyButton, changeLeft, shotHotkeyRow.top + scaled(app, 3), changeWidth,
               scaled(app, 26), TRUE);
    MoveWindow(app->shotHotkeyKeysLabel, layout.contentLeft,
               shotHotkeyRow.top + (shotHotkeyRow.bottom - shotHotkeyRow.top - line) / 2,
               changeLeft - scaled(app, 8) - layout.contentLeft, line, TRUE);
    // 白板的热键行（通用页的第 3 行），同 GIF 的
    const RECT boardHotkeyRow = layout.rows[3];
    MoveWindow(app->changeBoardHotkeyButton, changeLeft, boardHotkeyRow.top + scaled(app, 3), changeWidth,
               scaled(app, 26), TRUE);
    MoveWindow(app->boardHotkeyKeysLabel, layout.contentLeft,
               boardHotkeyRow.top + (boardHotkeyRow.bottom - boardHotkeyRow.top - line) / 2,
               changeLeft - scaled(app, 8) - layout.contentLeft, line, TRUE);
    // 贴图的热键行（通用页的第 4 行），同 GIF 的
    const RECT pinHotkeyRow = layout.rows[4];
    MoveWindow(app->changePinHotkeyButton, changeLeft, pinHotkeyRow.top + scaled(app, 3), changeWidth,
               scaled(app, 26), TRUE);
    MoveWindow(app->pinHotkeyKeysLabel, layout.contentLeft,
               pinHotkeyRow.top + (pinHotkeyRow.bottom - pinHotkeyRow.top - line) / 2,
               changeLeft - scaled(app, 8) - layout.contentLeft, line, TRUE);
    // 暂停的热键行（通用页的第 5 行），同 GIF 的
    const RECT pauseHotkeyRow = layout.rows[5];
    MoveWindow(app->changePauseHotkeyButton, changeLeft, pauseHotkeyRow.top + scaled(app, 3), changeWidth,
               scaled(app, 26), TRUE);
    MoveWindow(app->pauseHotkeyKeysLabel, layout.contentLeft,
               pauseHotkeyRow.top + (pauseHotkeyRow.bottom - pauseHotkeyRow.top - line) / 2,
               changeLeft - scaled(app, 8) - layout.contentLeft, line, TRUE);
    // 「画图按键」的分段按钮（通用页的第 6 行）：选项 24 高，在底上上下居中；之间留 2
    x = layout.boardModifierTrack.left + scaled(app, 2);
    for (int i = 0; i < 3; ++i) {
        const int width = optionWidth(app, app->boardModifierOptions[i]);
        MoveWindow(app->boardModifierOptions[i], x, layout.boardModifierTrack.top + scaled(app, 2), width,
                   scaled(app, 24), TRUE);
        x += width + scaled(app, 2);
    }
    // 视频的帧率、缩放两排分段按钮，同 GIF 的
    x = layout.videoFpsTrack.left + scaled(app, 2);
    for (int i = 0; i < 4; ++i) {
        const int width = optionWidth(app, app->videoFpsOptions[i]);
        MoveWindow(app->videoFpsOptions[i], x, layout.videoFpsTrack.top + scaled(app, 2), width, scaled(app, 24),
                   TRUE);
        x += width + scaled(app, 2);
    }
    MoveWindow(app->videoFpsUnitLabel, layout.videoFpsTrack.right + scaled(app, 8),
               layout.videoFpsTrack.top + scaled(app, 5),
               textWidth(app, i18n::tr(i18n::Id::UnitFps)) + scaled(app, 8), line, TRUE);
    x = layout.videoScaleTrack.left + scaled(app, 2);
    for (int i = 0; i < 3; ++i) {
        const int width = optionWidth(app, app->videoScaleOptions[i]);
        MoveWindow(app->videoScaleOptions[i], x, layout.videoScaleTrack.top + scaled(app, 2), width, scaled(app, 24),
                   TRUE);
        x += width + scaled(app, 2);
    }
    x = layout.videoQualityTrack.left + scaled(app, 2);
    for (int i = 0; i < 4; ++i) {
        const int width = optionWidth(app, app->qualityOptions[i]);
        MoveWindow(app->qualityOptions[i], x, layout.videoQualityTrack.top + scaled(app, 2), width, scaled(app, 24),
                   TRUE);
        x += width + scaled(app, 2);
    }
    // 画质行（视频页的第 2 行）：分段按钮的底从左边起；「自定义」的小字紧跟在底后面 8 像素；「高级…」贴右边，高 26
    const RECT qualityRow = layout.rows[2];
    const int advancedWidth = textWidth(app, i18n::tr(i18n::Id::BtnAdvanced)) + scaled(app, 24);
    MoveWindow(app->advancedButton, right - advancedWidth, qualityRow.top + scaled(app, 3), advancedWidth,
               scaled(app, 26), TRUE);
    MoveWindow(app->qualityCustomLabel, layout.videoQualityTrack.right + scaled(app, 8),
               qualityRow.top + (qualityRow.bottom - qualityRow.top - line) / 2,
               textWidth(app, i18n::tr(i18n::Id::QualityCustom)) + scaled(app, 4), line, TRUE);
    // 声音行（视频页的第 3 行）：两个复选框同通用页的排法（方框 16、离字 7，24 高）；「设备…」贴右边，高 26
    const RECT soundRow = layout.rows[3];
    const int devicesWidth = textWidth(app, i18n::tr(i18n::Id::BtnDevices)) + scaled(app, 24);
    const int devicesLeft = right - devicesWidth;
    MoveWindow(app->audioDevicesButton, devicesLeft, soundRow.top + scaled(app, 3), devicesWidth, scaled(app, 26), TRUE);
    x = layout.contentLeft;
    HWND soundChecks[2] = {app->audioSystemCheck, app->audioMicrophoneCheck};
    for (HWND check : soundChecks) {
        wchar_t text[64] = {};
        GetWindowTextW(check, text, 64);
        const int width = scaled(app, 16 + 7) + textWidth(app, text) + scaled(app, 4);
        MoveWindow(check, x, soundRow.top + scaled(app, 4), width, scaled(app, 24), TRUE);
        x += width + scaled(app, 8);
    }
    // 视频的热键行（第 4 行），同 GIF 的
    const RECT videoHotkeyRow = layout.rows[4];
    MoveWindow(app->changeVideoHotkeyButton, changeLeft, videoHotkeyRow.top + scaled(app, 3), changeWidth,
               scaled(app, 26), TRUE);
    MoveWindow(app->videoHotkeyKeysLabel, layout.contentLeft,
               videoHotkeyRow.top + (videoHotkeyRow.bottom - videoHotkeyRow.top - line) / 2,
               changeLeft - scaled(app, 8) - layout.contentLeft, line, TRUE);
    // 保存到（通用页的第 0 行）：「更改…」高 30；只读编辑框铺在画出来的输入框里（边框 1 像素），按一行字的高度上下居中
    const int browseWidth = textWidth(app, i18n::tr(i18n::Id::BtnChange)) + scaled(app, 28);
    MoveWindow(app->browseButton, right - browseWidth, layout.dirField.top, browseWidth, scaled(app, 30), TRUE);
    const int editHeight = line + scaled(app, 2);
    MoveWindow(app->outputDirEdit, layout.dirField.left + scaled(app, 1),
               layout.dirField.top + (scaled(app, 30) - editHeight) / 2,
               layout.dirField.right - layout.dirField.left - scaled(app, 2), editHeight, TRUE);
    // 两个复选框（通用页的第 1 行）：方框 16、离字 7，24 高
    x = layout.contentLeft;
    const RECT checkRow = layout.rows[1];
    HWND checks[2] = {app->autoCopyCheck, app->askSavePathCheck};
    for (HWND check : checks) {
        wchar_t text[64] = {};
        GetWindowTextW(check, text, 64);
        const int width = scaled(app, 16 + 7) + textWidth(app, text) + scaled(app, 4);
        MoveWindow(check, x, checkRow.top + scaled(app, 4), width, scaled(app, 24), TRUE);
        x += width + scaled(app, 8);
    }
    // 启动（通用页的第 7 行）：开机自动启动复选框，与左侧「启动」标签垂直居中对齐
    {
        const RECT startRow = layout.rows[7];
        wchar_t text[64] = {};
        GetWindowTextW(app->autostartCheck, text, 64);
        const int width = scaled(app, 16 + 7) + textWidth(app, text) + scaled(app, 4);
        const int checkHeight = scaled(app, 24);
        MoveWindow(app->autostartCheck, layout.contentLeft,
                   startRow.top + (startRow.bottom - startRow.top - checkHeight) / 2, width, checkHeight, TRUE);
    }
    // 鼠标（通用页的第 8 行）：「录制鼠标指针」「点击高亮」「高亮圈」「指针放大」四个复选框，与左侧「鼠标」
    // 标签垂直居中对齐。四个按 8 的间隔排会超出右边的留白 4 像素（99 + 75 + 63 + 75 + 3×8 = 336，可用的是
    // 332），这一行的间隔收到 6（设计 5.5）
    {
        const RECT mouseRow = layout.rows[8];
        const int checkHeight = scaled(app, 24);
        const int checkTop = mouseRow.top + (mouseRow.bottom - mouseRow.top - checkHeight) / 2;
        int mx = layout.contentLeft;
        HWND mouseChecks[4] = {app->recordPointerCheck, app->clickHighlightCheck, app->pointerHaloCheck,
                               app->pointerScaleCheck};
        for (HWND check : mouseChecks) {
            wchar_t text[64] = {};
            GetWindowTextW(check, text, 64);
            const int width = scaled(app, 16 + 7) + textWidth(app, text) + scaled(app, 4);
            MoveWindow(check, mx, checkTop, width, checkHeight, TRUE);
            mx += width + scaled(app, 6);
        }
    }
    // 按键（通用页的第 9 行）：「显示按下的键」复选框，与左侧「按键」标签垂直居中对齐（同「启动」行的排法）
    {
        const RECT keyRow = layout.rows[9];
        wchar_t text[64] = {};
        GetWindowTextW(app->keyDisplayCheck, text, 64);
        const int width = scaled(app, 16 + 7) + textWidth(app, text) + scaled(app, 4);
        const int checkHeight = scaled(app, 24);
        MoveWindow(app->keyDisplayCheck, layout.contentLeft,
                   keyRow.top + (keyRow.bottom - keyRow.top - checkHeight) / 2, width, checkHeight, TRUE);
    }
    // 截图（通用页的第 10 行）：「选区时显示放大镜」复选框，排法同「按键」行
    {
        const RECT lensRow = layout.rows[10];
        wchar_t text[64] = {};
        GetWindowTextW(app->shotLensCheck, text, 64);
        const int width = scaled(app, 16 + 7) + textWidth(app, text) + scaled(app, 4);
        const int checkHeight = scaled(app, 24);
        MoveWindow(app->shotLensCheck, layout.contentLeft,
                   lensRow.top + (lensRow.bottom - lensRow.top - checkHeight) / 2, width, checkHeight, TRUE);
    }
    // 语言（通用页的第 11 行）：下拉框在行里上下居中。下拉列表的高度按语言的个数算，
    // 算法和「声音设备」小窗的下拉框一样（框高 line+8，列表 line × (语言数 + 2)）
    {
        const RECT langRow = layout.rows[11];
        const int comboHeight = line + scaled(app, 8);
        const int comboWidth = scaled(app, 180);
        const int listHeight = scaled(app, 32) + line * (i18n::languageCount() + 2);
        MoveWindow(app->languageCombo, layout.contentLeft,
                   langRow.top + (langRow.bottom - langRow.top - comboHeight) / 2, comboWidth, listHeight, TRUE);
    }
    // 上次文件那一行：右边两个幽灵按钮（高 26），左边是文件名
    const int openWidth = textWidth(app, i18n::tr(i18n::Id::BtnOpenFolder)) + scaled(app, 24);
    const int previewWidth = textWidth(app, i18n::tr(i18n::Id::BtnPreviewLast)) + scaled(app, 24);
    const int buttonTop = layout.lastRow.top + scaled(app, 2);
    MoveWindow(app->openFolderButton, right - openWidth, buttonTop, openWidth, scaled(app, 26), TRUE);
    const int previewLeft = right - openWidth - scaled(app, 6) - previewWidth;
    MoveWindow(app->previewLastButton, previewLeft, buttonTop, previewWidth, scaled(app, 26), TRUE);
    MoveWindow(app->lastFileLabel, layout.lastRow.left, layout.lastRow.top,
               previewLeft - scaled(app, 8) - layout.lastRow.left, layout.lastRow.bottom - layout.lastRow.top, TRUE);
    MoveWindow(app->statusLabel, layout.status.left, layout.status.top, layout.status.right - layout.status.left,
               layout.status.bottom - layout.status.top, TRUE);
}

// 控件自己是不是显示着的。不看父窗口：父窗口还藏着的时候（WM_CREATE 里）IsWindowVisible 总是假
bool shown(HWND control) { return (GetWindowLongPtrW(control, GWL_STYLE) & WS_VISIBLE) != 0; }

// 顶部的大按钮：录制中、暂停时只显示通栏的「结束录制」；其余状态「录制视频」「录制 GIF」「截图」三个始终
// 并排显示，不可用时直接置灰不可点击。先藏旧的、改启用态、再显新的，显隐有变化时让父窗口把整块区域
// 连子按钮一起刷干净，免得旧按钮的底色留在缝隙和圆角外侧
void updateHero(App* app) {
    const bool wantSelect = util::actionEnabled(app->state, util::Action::SelectAndRecord);
    const bool wantStop = util::actionEnabled(app->state, util::Action::Stop);
    HWND heroButtons[3] = {app->selectButton, app->videoButton, app->shotButton};
    bool changed = false;
    if (wantStop) {
        for (HWND button : heroButtons) {
            if (shown(button)) {
                ShowWindow(button, SW_HIDE);
                changed = true;
            }
        }
    } else if (shown(app->stopButton)) {
        ShowWindow(app->stopButton, SW_HIDE);
        changed = true;
    }
    for (HWND button : heroButtons) EnableWindow(button, !wantStop && wantSelect);
    EnableWindow(app->stopButton, wantStop);
    if (wantStop) {
        if (!shown(app->stopButton)) {
            ShowWindow(app->stopButton, SW_SHOW);
            changed = true;
        }
    } else {
        for (HWND button : heroButtons) {
            if (!shown(button)) {
                ShowWindow(button, SW_SHOW);
                changed = true;
            }
        }
    }
    if (!changed) return;
    const RECT hero = computeLayout(app).hero;
    if (IsWindowVisible(app->window)) {
        RedrawWindow(app->window, &hero, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
    } else {
        InvalidateRect(app->window, &hero, FALSE);
    }
}

// 主窗口自己画的东西：底色、分隔线、标签条的底、各排分段按钮的底、「保存到」的输入框和设置里各行键帽。
// update 是要画的那一块（客户区坐标）
void paintClient(App* app, HDC dc, const RECT& update) {
    const UINT dpi = GetDpiForWindow(app->window);
    const theme::Palette& palette = theme::colors();
    RECT client = {};
    GetClientRect(app->window, &client);
    const Layout layout = computeLayout(app);
    // 三页的行叠着同一块位置（每页的行都从同一个 y 起）：只画当前页的东西
    const bool video = app->page == util::Page::Video;
    const bool gif = app->page == util::Page::Gif;
    const bool common = app->page == util::Page::Common;
    const bool painted = theme::paint(dc, update, dpi, [&](theme::Canvas& canvas) {
        canvas.setOrigin(update.left, update.top);
        canvas.fillRect(client, palette.window);
        canvas.fillRect(layout.rule1, palette.line);
        canvas.fillRect(layout.rule2, palette.line);
        // 标签条的底、分段按钮的底。选项是叠在上面的按钮，自己画自己
        canvas.fillRound(layout.tabTrack, scaled(app, 9), palette.track);
        if (gif) {
            canvas.fillRound(layout.fpsTrack, scaled(app, 9), palette.track);
            canvas.fillRound(layout.scaleTrack, scaled(app, 9), palette.track);
        }
        if (video) {
            canvas.fillRound(layout.videoFpsTrack, scaled(app, 9), palette.track);
            canvas.fillRound(layout.videoScaleTrack, scaled(app, 9), palette.track);
            canvas.fillRound(layout.videoQualityTrack, scaled(app, 9), palette.track);
        }
        // 「保存到」的输入框：只读编辑框铺在它里面
        if (common) {
            canvas.fillRound(layout.dirField, scaled(app, 8), palette.card);
            canvas.strokeRound(layout.dirField, scaled(app, 8), scaled(app, 1), palette.fieldLine);
            canvas.fillRound(layout.boardModifierTrack, scaled(app, 9), palette.track);
        }
        // 六行热键的键帽（Direct2D 用不了时不画，改成显示组合的文字）：GIF 的在 GIF 页第 2 行，视频的在视频页第 4 行，
        // 截图的在通用页第 2 行，白板的在通用页第 3 行，贴图的在通用页第 4 行，暂停的在通用页第 5 行
        if (app->keyCount && gif) {
            const RECT row = layout.rows[2];
            drawKeycaps(canvas, app, app->keyNames, app->keyCount, layout.contentLeft,
                        (row.top + row.bottom) / 2, keycapLook(palette));
        }
        if (app->videoKeyCount && video) {
            const RECT row = layout.rows[4];
            drawKeycaps(canvas, app, app->videoKeyNames, app->videoKeyCount, layout.contentLeft,
                        (row.top + row.bottom) / 2, keycapLook(palette));
        }
        if (app->shotKeyCount && common) {
            const RECT row = layout.rows[2];
            drawKeycaps(canvas, app, app->shotKeyNames, app->shotKeyCount, layout.contentLeft,
                        (row.top + row.bottom) / 2, keycapLook(palette));
        }
        if (app->boardKeyCount && common) {
            const RECT row = layout.rows[3];
            drawKeycaps(canvas, app, app->boardKeyNames, app->boardKeyCount, layout.contentLeft,
                        (row.top + row.bottom) / 2, keycapLook(palette));
        }
        if (app->pinKeyCount && common) {
            const RECT row = layout.rows[4];
            drawKeycaps(canvas, app, app->pinKeyNames, app->pinKeyCount, layout.contentLeft,
                        (row.top + row.bottom) / 2, keycapLook(palette));
        }
        if (app->pauseKeyCount && common) {
            const RECT row = layout.rows[5];
            drawKeycaps(canvas, app, app->pauseKeyNames, app->pauseKeyCount, layout.contentLeft,
                        (row.top + row.bottom) / 2, keycapLook(palette));
        }
    });
    if (!painted) {
        // Direct2D 用不了（或者这个 DC 是图元文件）：平涂的矩形加直角的框，没有圆角
        FillRect(dc, &update, theme::solidBrush(palette.window));
        FillRect(dc, &layout.rule1, theme::solidBrush(palette.line));
        FillRect(dc, &layout.rule2, theme::solidBrush(palette.line));
        FillRect(dc, &layout.tabTrack, theme::solidBrush(palette.track));
        if (gif) {
            FillRect(dc, &layout.fpsTrack, theme::solidBrush(palette.track));
            FillRect(dc, &layout.scaleTrack, theme::solidBrush(palette.track));
        }
        if (video) {
            FillRect(dc, &layout.videoFpsTrack, theme::solidBrush(palette.track));
            FillRect(dc, &layout.videoScaleTrack, theme::solidBrush(palette.track));
            FillRect(dc, &layout.videoQualityTrack, theme::solidBrush(palette.track));
        }
        if (common) {
            FillRect(dc, &layout.dirField, theme::solidBrush(palette.card));
            FrameRect(dc, &layout.dirField, theme::solidBrush(palette.fieldLine));
            FillRect(dc, &layout.boardModifierTrack, theme::solidBrush(palette.track));
        }
    }
}

// 路径最后一段的文件名（没有目录分隔符就是整个路径）
const wchar_t* fileNameOf(const wchar_t* path) {
    const wchar_t* separator = wcsrchr(path, L'\\');
    return separator ? separator + 1 : path;
}

// 上次文件那一行的文字：文件名加大小，或者「还没有录过」。怎么画见 drawLastFile
void updateLastFile(App* app) {
    wchar_t text[MAX_PATH + 48] = {};
    if (app->lastFile[0]) {
        wchar_t sizeText[32] = {};
        util::formatSize(fileSizeOf(app->lastFile), sizeText, 32);
        _snwprintf_s(text, MAX_PATH + 48, _TRUNCATE, L"%ls · %ls", fileNameOf(app->lastFile), sizeText);
    } else {
        wcsncpy_s(text, MAX_PATH + 48, i18n::tr(i18n::Id::LastFileNone), _TRUNCATE);
    }
    SetWindowTextW(app->lastFileLabel, text);  // 改了文字它自己会重画
}

// 把文件名裁到不超过 room 像素宽，末尾换成省略号
void fitName(const App* app, const wchar_t* name, int room, wchar_t* out, size_t outChars) {
    const int length = (int)wcslen(name);
    wchar_t tryName[MAX_PATH + 4] = {};
    for (int keep = length;; --keep) {
        _snwprintf_s(tryName, MAX_PATH + 4, _TRUNCATE, keep < length ? L"%.*ls…" : L"%.*ls", keep, name);
        if (textWidth(app, tryName) <= room || keep == 0) {
            wcsncpy_s(out, outChars, tryName, _TRUNCATE);
            return;
        }
    }
}

// 上次文件那一行（自己画的静态文字）：文件名是 ink，后面「· 大小」是 ink2；放不下时文件名末尾用省略号
void drawLastFile(App* app, const DRAWITEMSTRUCT* item) {
    const UINT dpi = GetDpiForWindow(app->window);
    const theme::Palette& palette = theme::colors();
    const RECT box = item->rcItem;
    const int width = box.right - box.left;
    const int height = box.bottom - box.top;
    // 要画的字。画布只记下指针，所以缓冲区要活到 theme::paint 返回
    wchar_t sizeText[32] = {};
    wchar_t tail[48] = {};
    wchar_t name[MAX_PATH + 4] = {};
    if (app->lastFile[0]) {
        util::formatSize(fileSizeOf(app->lastFile), sizeText, 32);
        _snwprintf_s(tail, 48, _TRUNCATE, L" · %ls", sizeText);
        fitName(app, fileNameOf(app->lastFile), width - textWidth(app, tail), name, MAX_PATH + 4);
    }
    const bool painted = theme::paint(item->hDC, box, dpi, [&](theme::Canvas& canvas) {
        canvas.setOrigin(box.left, box.top);
        canvas.fillRect(RECT{0, 0, width, height}, palette.window);
        if (!app->lastFile[0]) {
            canvas.text(i18n::tr(i18n::Id::LastFileNone), -1, RECT{0, 0, width, height}, theme::Font::Body,
                        palette.ink3);
            return;
        }
        const int nameWidth = textWidth(app, name);
        canvas.text(name, -1, RECT{0, 0, nameWidth, height}, theme::Font::Body, palette.ink);
        canvas.text(tail, -1, RECT{nameWidth, 0, nameWidth + textWidth(app, tail), height}, theme::Font::Body,
                    palette.ink2);
    });
    if (painted) return;
    // Direct2D 用不了：一色的字，交给系统在末尾加省略号
    wchar_t text[MAX_PATH + 48] = {};
    RECT box2 = box;
    GetWindowTextW(app->lastFileLabel, text, MAX_PATH + 48);
    FillRect(item->hDC, &box2, theme::solidBrush(palette.window));
    SetBkMode(item->hDC, TRANSPARENT);
    SetTextColor(item->hDC, app->lastFile[0] ? palette.ink : palette.ink3);
    DrawTextW(item->hDC, text, -1, &box2, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
}

// 某一个热键那一行（键帽，或者 Direct2D 用不了时的一行文字）；一个都注册不上时写「未设置」；不在当前页上时整行
// 只留着、不显示。键名拆好放着，键帽重画用。GIF / 视频 / 截图大按钮上那一行热键（hotkeyLine）也在这里更新
void updateHotkeyRow(App* app, int hotkeyId) {
    const bool video = hotkeyId == kVideoHotkeyId;
    const bool board = hotkeyId == kBoardHotkeyId;
    const bool isShot = hotkeyId == kShotHotkeyId;
    const bool isPin = hotkeyId == kPinHotkeyId;
    const bool isPause = hotkeyId == kPauseHotkeyId;
    const hotkey::Combo combo = isPause ? app->pauseHotkey
                                        : isPin ? app->pinHotkey
                                                : isShot ? app->shotHotkey
                                                         : board ? app->boardHotkey : video ? app->videoHotkey : app->hotkey;
    wchar_t text[64] = {};
    hotkey::formatText(combo, text, 64);
    wchar_t (*names)[64] = isPause ? app->pauseKeyNames
                                   : isPin ? app->pinKeyNames
                                           : isShot ? app->shotKeyNames
                                                    : board ? app->boardKeyNames : video ? app->videoKeyNames : app->keyNames;
    int* count = isPause ? &app->pauseKeyCount
                         : isPin ? &app->pinKeyCount
                                 : isShot ? &app->shotKeyCount
                                          : board ? &app->boardKeyCount : video ? &app->videoKeyCount : &app->keyCount;
    *count = combo.vk ? hotkey::partCount(combo) : 0;
    if (*count > 8) *count = 8;
    for (int i = 0; i < *count; ++i) hotkey::partText(combo, i, names[i], 64);
    // 大按钮上写成一行字（Ctrl+Alt+G）；没注册上就是空的，按钮上只有第一行。白板、贴图、暂停没有大按钮
    if (!board && !isPin && !isPause) {
        const int slot = isShot ? 2 : video ? 1 : 0;
        wchar_t* line = app->hotkeyLine[slot];
        if (combo.vk) {
            wcsncpy_s(line, 64, text, _TRUNCATE);
        } else {
            line[0] = 0;
        }
    }
    const bool keycaps = *count != 0 && theme::available();
    const bool onPage =
        app->page == ((board || isShot || isPin || isPause) ? util::Page::Common
                                                            : util::pageFor(video ? util::Kind::Video : util::Kind::Gif));
    HWND keysLabel = isPause ? app->pauseHotkeyKeysLabel
                             : isPin ? app->pinHotkeyKeysLabel
                                     : isShot ? app->shotHotkeyKeysLabel
                                              : board ? app->boardHotkeyKeysLabel
                                                      : video ? app->videoHotkeyKeysLabel : app->hotkeyKeysLabel;
    SetWindowTextW(keysLabel, keycaps ? nullptr : combo.vk ? text : i18n::tr(i18n::Id::HotkeyUnset));
    ShowWindow(keysLabel, onPage && !keycaps ? SW_SHOW : SW_HIDE);
    // 设置那一行的键帽、大按钮
    const Layout layout = computeLayout(app);
    RECT keys = layout.rows[isPause ? 5 : isPin ? 4 : isShot ? 2 : board ? 3 : video ? 4 : 2];
    keys.right = layout.hero.right - textWidth(app, i18n::tr(i18n::Id::BtnChange)) - scaled(app, 32);
    InvalidateRect(app->window, &keys, FALSE);
    if (!board && !isPin && !isPause) {
        InvalidateRect(isShot ? app->shotButton : video ? app->videoButton : app->selectButton, nullptr, FALSE);
    }
}

// 画质那一行：按设置勾四段里的某一段；「自定义」（0）四段都不勾，旁边的小字只在自定义时、
// 并且视频页显示着的时候才显示
void updateQualityRow(App* app) {
    const int quality = app->settings.videoQuality;
    for (int i = 0; i < 4; ++i) {
        SendMessageW(app->qualityOptions[i], BM_SETCHECK,
                     quality == kQualityChoices[i] ? BST_CHECKED : BST_UNCHECKED, 0);
    }
    const bool custom = quality == util::kQualityCustom;
    SetWindowTextW(app->qualityCustomLabel, custom ? i18n::tr(i18n::Id::QualityCustom) : nullptr);
    ShowWindow(app->qualityCustomLabel, custom && app->page == util::Page::Video ? SW_SHOW : SW_HIDE);
}

// ---- 状态文字 ----

// 在 notice 末尾追加一行（换行分开）。wcscat_s 在缓冲彻底满了会触发 CRT 的无效参数处理、当场把进程
// 打掉；这里改成永远截断的追加（六个热键全都回退、又都是最长的说明时理论上可能写满），写不下就不写
void appendNotice(wchar_t* notice, size_t noticeChars, const wchar_t* line) {
    if (!notice || noticeChars == 0 || !line || !line[0]) return;
    size_t used = wcslen(notice);
    if (used + 1 >= noticeChars) return;  // 满到只剩结尾的 0：一行都放不下
    if (used > 0) notice[used++] = L'\n';
    _snwprintf_s(notice + used, noticeChars - used, _TRUNCATE, L"%ls", line);
}

// 托盘提示：空闲时写两种热键。哪个没注册上就省掉哪一段，一个都没有就只有程序名
void updateIdleTray(App* app) {
    wchar_t keys[128] = {};
    if (app->hotkey.vk) {
        wchar_t key[64] = {};
        hotkey::formatText(app->hotkey, key, 64);
        i18n::format(keys, 128, i18n::Id::TrayTipGif, key);
    }
    if (app->videoHotkey.vk) {
        wchar_t key[64] = {};
        hotkey::formatText(app->videoHotkey, key, 64);
        wchar_t piece[96] = {};
        i18n::format(piece, 96, i18n::Id::TrayTipVideo, key);
        if (keys[0]) wcsncat_s(keys, 128, i18n::tr(i18n::Id::TrayTipJoin), _TRUNCATE);
        wcsncat_s(keys, 128, piece, _TRUNCATE);
    }
    wchar_t text[160] = L"XRec";
    if (keys[0]) i18n::format(text, 160, i18n::Id::TrayTipWithKeys, keys);
    tray::setTooltip(app->tray, text);
    app->tooltipUpdated = GetTickCount64();
}

// 空闲时的状态行：只有「就绪。」（两种热键写在大按钮上了），后面接着几条只在出问题时才出现的提示——
// 哪一种热键没注册上、系统不支持把窗口排除出录制、托盘建不出来，一条一行。上次保存的文件不写在这里，
// 写在上次文件那一行。空闲时这句话有几行，窗口就多留几行（statusLines）
// 追加是截断的（appendNotice）：句子长的语言写满 512 个字符时丢后面的行，不会崩
void updateIdleStatus(App* app) {
    wchar_t text[512] = {};
    wcsncpy_s(text, 512, i18n::tr(i18n::Id::StatusReady), _TRUNCATE);
    const bool gifReady = app->hotkey.vk != 0;
    const bool videoReady = app->videoHotkey.vk != 0;
    // 每一条都是「换行 + 那一句」的截断追加：句子长的语言在极罕见的配置下可能写满，丢后面的行，不能崩
    if (!gifReady && videoReady) {
        appendNotice(text, 512, i18n::tr(i18n::Id::StatusGifHotkeyBusy));
    } else if (gifReady && !videoReady) {
        appendNotice(text, 512, i18n::tr(i18n::Id::StatusVideoHotkeyBusy));
    } else if (!gifReady && !videoReady) {
        appendNotice(text, 512, i18n::tr(i18n::Id::StatusBothHotkeysBusy));
    }
    if (!app->shotHotkey.vk) appendNotice(text, 512, i18n::tr(i18n::Id::StatusShotHotkeyBusy));
    if (!app->boardHotkey.vk) appendNotice(text, 512, i18n::tr(i18n::Id::StatusBoardHotkeyBusy));
    if (!app->pinHotkey.vk) appendNotice(text, 512, i18n::tr(i18n::Id::StatusPinHotkeyBusy));
    if (!app->pauseHotkey.vk) appendNotice(text, 512, i18n::tr(i18n::Id::StatusPauseHotkeyBusy));
    if (!app->captureExcluded) appendNotice(text, 512, i18n::tr(i18n::Id::StatusCaptureExclusionUnsupported));
    if (!app->tray) appendNotice(text, 512, i18n::tr(i18n::Id::StatusTrayFailed));
    // 空闲时那句话折出来几行，窗口就留几行——可以比流程中间矮，所以先定行数再写文字
    const int lines = statusLineCount(app, text);
    if (app->statusLabel && app->statusLines != lines) {
        app->statusLines = lines;
        layout(app);
        fitWindowHeight(app);
    }
    setStatus(app, text);
}

// 预览期间的状态行
void setStatusSaved(App* app) { setStatus(app, i18n::tr(i18n::Id::StatusSaved)); }

// 倒计时期间的状态行：提示可以再按一次热键取消、回到选区。没有可用热键时只有第一句。
// 写的是这一次流程自己的热键（录视频时是视频热键）；两个热键在倒计时里的作用其实一样
void setStatusCountdown(App* app) {
    // 这一次流程自己的热键没注册上时（三个候选组合都被别的程序占了）提示另一个：倒计时里两个热键的作用一样
    const hotkey::Combo& own = app->startDelayKind == util::Kind::Video ? app->videoHotkey : app->hotkey;
    const hotkey::Combo& other = app->startDelayKind == util::Kind::Video ? app->hotkey : app->videoHotkey;
    const hotkey::Combo& cancelKey = own.vk ? own : other;
    wchar_t text[160] = {};
    if (cancelKey.vk) {
        wchar_t key[64] = {};
        hotkey::formatText(cancelKey, key, 64);
        i18n::format(text, 160, i18n::Id::StatusCountdownWithKey, key);
    } else {
        wcsncpy_s(text, 160, i18n::tr(i18n::Id::StatusCountdown), _TRUNCATE);
    }
    setStatus(app, text);
}

// 按当前状态刷新控件：哪些按钮能用，设置类的控件能不能改，大按钮显示成哪一个
void updateControls(App* app) {
    using util::Action;
    using util::State;
    const State state = app->state;
    // 帧率、缩放、画质、目录、热键、复选框只在空闲和预览时可以改；顶部 4 个大按钮由末尾 updateHero 统一处理
    const bool configurable = state == State::Idle || state == State::Preview;
    // 标签条：能开始录制的时候才能换页（和设置一起变灰）
    for (HWND tab : app->tabs) EnableWindow(tab, util::pageSwitchable(state));
    for (HWND option : app->fpsOptions) EnableWindow(option, configurable);
    for (HWND option : app->scaleOptions) EnableWindow(option, configurable);
    for (HWND option : app->videoFpsOptions) EnableWindow(option, configurable);
    for (HWND option : app->videoScaleOptions) EnableWindow(option, configurable);
    for (HWND option : app->qualityOptions) EnableWindow(option, configurable);
    for (HWND option : app->boardModifierOptions) EnableWindow(option, configurable);
    HWND inputs[20] = {app->changeHotkeyButton, app->advancedButton, app->changeVideoHotkeyButton,
                       app->outputDirEdit, app->browseButton, app->autoCopyCheck, app->askSavePathCheck,
                       app->audioSystemCheck, app->audioMicrophoneCheck, app->audioDevicesButton,
                       app->changeShotHotkeyButton, app->changeBoardHotkeyButton, app->changePinHotkeyButton,
                       app->changePauseHotkeyButton, app->autostartCheck, app->recordPointerCheck,
                       app->clickHighlightCheck, app->keyDisplayCheck, app->shotLensCheck};
    for (HWND control : inputs) EnableWindow(control, configurable);
    // 语言下拉框和设置类控件同进退：空闲、预览时才能换（流程里的界面文字不跟着变，换语言只在空闲做）
    EnableWindow(app->languageCombo, configurable);
    // 「高亮圈」「指针放大」跟着「录制鼠标指针」：它不勾，这两个变灰、点了没用（勾过的状态留着，设计 5.4）
    EnableWindow(app->pointerHaloCheck, configurable && app->settings.recordPointer);
    EnableWindow(app->pointerScaleCheck, configurable && app->settings.recordPointer);
    const bool hasLast = app->lastFile[0] != 0;
    EnableWindow(app->openFolderButton, hasLast && configurable);
    // 「预览上一次」：上一次的文件是 GIF 就开预览窗，是视频就开播放器
    EnableWindow(app->previewLastButton, hasLast && util::actionEnabled(state, Action::PreviewLast));
    updateHero(app);
}

// 语言切换（「语言」下拉框选完）之后把整幅界面按新语言刷新：主窗口的控件文字、排版、上次文件、
// 画质行、六行热键、状态行和托盘提示，整窗重画；再把已经开着的预览窗 / 播放器、白板、贴图、
// 录制条一路刷新（各自的 refreshLanguage 只在窗口开着时动）。下拉框只在空闲、预览时可点，
// 所以走到这里的要么是空闲、要么是预览：状态行按这两种各自重写，别的状态永远不会来
void refreshLanguage(App* app) {
    applyControlTexts(app);
    layout(app);
    updateLastFile(app);
    updateQualityRow(app);
    for (int id = kHotkeyId; id <= kPauseHotkeyId; ++id) updateHotkeyRow(app, id);
    if (app->state == util::State::Idle) {
        updateIdleStatus(app);
    } else if (app->state == util::State::Preview) {
        setStatusSaved(app);  // 预览期间状态行是「已保存。」，别把它换回「就绪。」
    }
    updateIdleTray(app);
    RedrawWindow(app->window, nullptr, nullptr,
                 RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
    // 已经开着的窗口逐个换语言（各自判空：没开的不动）
    preview::refreshLanguage(app->preview, audioLostText(app->lastAudioLost));
    whiteboard::refreshLanguage();
    pin::refreshLanguage();
    hud::refreshLanguage(app->hud);
}

// ---- 流程控制 ----

void updateStatus(App* app);
void startEncoding(App* app, FrameStore* store, gifenc::Encoder* encoder, const wchar_t* path);
void askAndEncode(App* app, FrameStore* store, gifenc::Encoder* encoder, bool retrying);
void startRetry(App* app);
void discardFailed(App* app);
// 没有录制条时，失败之后用对话框问「再试还是放弃」。instruction 按是 GIF 还是视频给
void promptRetry(App* app, const wchar_t* instruction, const wchar_t* error);
void quit(App* app);
void requestExit(App* app);
void onVideoStopped(App* app);
bool moveVideo(const wchar_t* temp, const wchar_t* destination);
void finishVideoSave(App* app, const wchar_t* path);
void enterVideoSaveFailed(App* app, const wchar_t* temp);
void askAndMoveVideo(App* app, const wchar_t* temp, bool retrying);

void destroyBorder(App* app) {
    border::destroy(app->border);
    app->border = nullptr;
}

void destroyHud(App* app) {
    hud::destroy(app->hud);
    app->hud = nullptr;
}

// 统一切换主窗口、录制框、录制条、白板工具条的排除抓屏属性（幂等）。
// 仅在真正进入 State::Recording 前置 true，暂停 / 停止 / 异常退出时置 false。
void applyRecordingExclusion(App* app, bool excluded) {
    if (app->recordingExcluded == excluded) return;
    app->recordingExcluded = excluded;
    // 主窗口这时多半是藏着的（流程一开始就收起来了）：藏着就不设，见 setMainCaptureExcluded
    setMainCaptureExcluded(app, excluded);
    border::setCaptureExcluded(app->border, excluded);
    hud::setCaptureExcluded(app->hud, excluded);
    whiteboard::setRecordingExcluded(excluded);
}

// 一次录制流程结束、回到空闲。流程开始前主窗口是开着的，就把它显示回来。
void returnToIdle(App* app) {
    applyRecordingExclusion(app, false);
    app->state = util::State::Idle;
    destroyHud(app);
    tray::setRecording(app->tray, false);
    updateIdleTray(app);
    updateControls(app);
    updateIdleStatus(app);
    if (app->mainWasVisible) {
        app->mainWasVisible = false;
        showMain(app);
    }
}

// 打开选区器（两个热键、主窗口按钮、托盘菜单和预览窗的「重录」都走这里）。选区期间主窗口藏起来，
// 免得挡住要选的地方。initial 非空时选区器带着它打开，直接是确认状态（「重录」：预选上一次录的那一块）。
// kind 定下这次流程录的是 GIF 还是视频：到「开始录制」那一步才分叉
void startSelection(App* app, const RECT* initial, util::Kind kind) {
    // 三个小窗开着的时候不另起流程
    if (smallDialogOpen(app)) return;
    if (app->preview) {  // 预览先关（文件保留）
        preview::destroy(app->preview);
        app->preview = nullptr;
        app->state = util::State::Idle;
    }
    // 流程开始前主窗口是开着的，结束时把它显示回来。原来记着的也算：走到预览那一步时它记着的就是
    // 「这次流程开头是开着的」，而预览期间主窗口藏着——直接赋值会把它冲掉，重录完主窗口就不回来了
    app->mainWasVisible = app->mainWasVisible || IsWindowVisible(app->window) != 0;
    app->kind = kind;
    app->state = util::State::Selecting;
    setMainCaptureExcluded(app, false);  // 藏之前先改回来：排除抓屏不能对着藏着的窗口切（见 setMainCaptureExcluded）
    ShowWindow(app->window, SW_HIDE);
    // 开始录哪一种，主窗口就显示哪一种的页（选区取消、流程结束回来时看到的就是刚才那一种的设置）。
    // 窗口已经藏起来了，改高不会闪
    setPage(app, util::pageFor(kind), true);
    updateControls(app);
    KillTimer(app->window, kTimerStartDelay);
    selector::begin(app->window, initial);  // 结果由 selector::kMsgRegionSelected 同步回来
}

// 开始选区（热键、主窗口按钮、托盘菜单都走这里）
void beginSelection(App* app, util::Kind kind) {
    if (!util::actionEnabled(app->state, util::Action::SelectAndRecord)) return;
    startSelection(app, nullptr, kind);
}

// 程序自己的、注册上的热键（设计 6.2）：按键显示拿它把这些组合藏起来。out 至少放得下 keydisp::kMaxOwnHotkeys 个；
// 返回个数
int collectOwnHotkeys(const App* app, hotkey::Combo* out) {
    const hotkey::Combo* const slots[keydisp::kMaxOwnHotkeys] = {
        &app->hotkey, &app->videoHotkey, &app->boardHotkey, &app->shotHotkey, &app->pinHotkey, &app->pauseHotkey};
    int count = 0;
    for (const hotkey::Combo* slot : slots) {
        if (slot->vk && count < keydisp::kMaxOwnHotkeys) out[count++] = *slot;
    }
    return count;
}

// GIF 的「开始录制」：先抓帧写进临时文件，停止之后再编码
void beginGifRecording(App* app, RECT region, int fps, int percent) {
    if (app->state != util::State::Idle) return;
    Recorder::Config config;
    config.region = region;
    config.fps = fps;
    config.percent = percent;
    config.recordPointer = app->settings.recordPointer;
    config.clickHighlight = app->settings.clickHighlight;
    config.keyDisplay = app->settings.keyDisplay;
    config.pointerHalo = app->settings.pointerHalo;
    config.pointerScale = app->settings.pointerScale;
    app->recordPausedTotal = 0;
    app->recordPausedSince = 0;
    // 按键显示不显示程序自己的热键：把六个注册上的组合交给录制线程（设计 6.2）
    if (config.keyDisplay) config.ownHotkeyCount = collectOwnHotkeys(app, config.ownHotkeys);
    Recorder::Hooks hooks;
    hooks.ctx = app;
    hooks.onStopped = [](void* ctx) {
        PostMessageW(((App*)ctx)->window, kMsgRecordStopped, 0, 0);
    };
    // 倒计时期间框已经在那儿了：复用不重建，避免闪烁；录制条先建好并和主窗口/白板工具条一起切为排除
    const bool hadBorder = app->border != nullptr;
    if (!app->border) app->border = border::show(region);
    app->hud = hud::create(app->window, region, app->settings.hudPositionValid, app->settings.hudX,
                           app->settings.hudY);
    hud::setRecording(app->hud, L"00:00", true);  // GIF 也有「暂停」了（录制辅助设计文档 5.2）
    applyRecordingExclusion(app, true);
    util::waitCaptureAffinityApplied();

    wchar_t error[256] = {};
    if (!app->recorder.start(config, hooks, error, 256)) {
        applyRecordingExclusion(app, false);
        destroyHud(app);
        if (!hadBorder) destroyBorder(app);
        updateControls(app);
        updateIdleStatus(app);
        showError(app, i18n::tr(i18n::Id::ErrCannotStartRecord), error);
        if (app->mainWasVisible) {
            app->mainWasVisible = false;
            showMain(app);
        }
        return;
    }
    app->region = region;
    app->recordedFps = config.fps;
    app->recordStarted = GetTickCount64();
    app->discardAfterStop = false;
    app->state = util::State::Recording;
    tray::setRecording(app->tray, true);
    updateControls(app);
    SetTimer(app->window, kTimerStatus, kStatusTimerMs, nullptr);
    updateStatus(app);
    char log[256] = {};
    snprintf(log, sizeof(log), "record start: region=(%ld,%ld %ldx%ld) fps=%d percent=%d",
             (long)config.region.left, (long)config.region.top,
             (long)(config.region.right - config.region.left),
             (long)(config.region.bottom - config.region.top), config.fps, config.percent);
    util::logPrint(log);
}

// 这一段视频用的码率：画质是「自定义」就用存的那三个数（越界的由 customRate 兜住），不然按那一档预设换算。
// 录制和「高级…」小窗打开时填的数都从这里来，两头看到的是同一组值（设计 5.1：点回某一档，小窗里就是那一档的）
util::VideoRate videoRateFor(const App* app, int width, int height, int fps) {
    const auto& settings = app->settings;
    return settings.videoQuality == util::kQualityCustom
               ? util::customRate(width, height, fps, settings.videoBitrateKbps, settings.videoMaxBitrateKbps,
                                  settings.videoGopSeconds)
               : util::presetRate(settings.videoQuality, width, height, fps);
}

// 视频的「开始录制」：两条线程边录边编（设计 4.1），摆的框、条、托盘和 GIF 一样
void beginVideoRecording(App* app, RECT region, int fps, int percent) {
    if (app->state != util::State::Idle) return;
    VideoRecorder::Config config;
    config.region = region;
    config.fps = fps;
    config.percent = percent;
    config.recordPointer = app->settings.recordPointer;
    config.clickHighlight = app->settings.clickHighlight;
    config.keyDisplay = app->settings.keyDisplay;
    config.pointerHalo = app->settings.pointerHalo;
    config.pointerScale = app->settings.pointerScale;
    app->recordPausedTotal = 0;
    app->recordPausedSince = 0;
    // 按键显示不显示程序自己的热键：把六个注册上的组合交给录制线程（设计 6.2）
    if (config.keyDisplay) config.ownHotkeyCount = collectOwnHotkeys(app, config.ownHotkeys);
    // 码率按画质设置换算；宽高用输出画面的尺寸（按百分比缩了、再向下取偶），不是选区的尺寸
    int width = 0;
    int height = 0;
    util::videoSize(region.right - region.left, region.bottom - region.top, percent, &width, &height);
    const util::VideoRate rate = videoRateFor(app, width, height, fps);
    config.options.bitrate = rate.bitrate;
    config.options.maxBitrate = rate.maxBitrate;
    config.options.gopSeconds = rate.gopSeconds;
    config.options.softwareOnly = app->settings.videoSoftwareEncoder;
    // 声音（「录视频的声音」设计文档 4.5）：两个都没勾就不碰声音，文件和没有这个功能时一模一样。
    // 编号指向的设备不在了、麦克风不让用，由采集那边报出来（audioProblem），这里不先查
    config.audio.system = app->settings.audioSystem;
    config.audio.microphone = app->settings.audioMicrophone;
    config.audio.microphoneId = app->settings.audioMicId[0] ? app->settings.audioMicId : nullptr;
    config.audio.outputId = app->settings.audioOutputId[0] ? app->settings.audioOutputId : nullptr;
    VideoRecorder::Hooks hooks;
    hooks.ctx = app;
    hooks.onStopped = [](void* ctx) {
        PostMessageW(((App*)ctx)->window, kMsgRecordStopped, 0, 0);
    };
    // 倒计时期间框已经在那儿了：复用不重建，避免闪烁；录制条先建好并和主窗口/白板工具条一起切为排除
    const bool hadBorder = app->border != nullptr;
    if (!app->border) app->border = border::show(region);
    app->hud = hud::create(app->window, region, app->settings.hudPositionValid, app->settings.hudX,
                           app->settings.hudY);
    hud::setRecording(app->hud, L"00:00", true);  // 视频的录制条前面多一个「暂停」
    applyRecordingExclusion(app, true);
    util::waitCaptureAffinityApplied();

    wchar_t error[256] = {};
    if (!app->videoRecorder.start(config, hooks, error, 256)) {
        applyRecordingExclusion(app, false);
        destroyHud(app);
        if (!hadBorder) destroyBorder(app);
        updateControls(app);
        updateIdleStatus(app);
        showError(app, i18n::tr(i18n::Id::ErrCannotStartRecord), error);
        if (app->mainWasVisible) {
            app->mainWasVisible = false;
            showMain(app);
        }
        return;
    }
    app->region = region;
    app->recordedFps = config.fps;
    app->recordStarted = GetTickCount64();
    app->discardAfterStop = false;
    app->state = util::State::Recording;
    tray::setRecording(app->tray, true);
    updateControls(app);
    SetTimer(app->window, kTimerStatus, kStatusTimerMs, nullptr);
    updateStatus(app);
    char log[384] = {};
    snprintf(log, sizeof(log),
             "record start: kind=video region=(%ld,%ld %ldx%ld) fps=%d percent=%d bitrate=%d max_bitrate=%d "
             "gop=%d software_only=%d audio_system=%d audio_microphone=%d",
             (long)config.region.left, (long)config.region.top,
             (long)(config.region.right - config.region.left),
             (long)(config.region.bottom - config.region.top), config.fps, config.percent, rate.bitrate,
             rate.maxBitrate, rate.gopSeconds, config.options.softwareOnly ? 1 : 0,
             config.audio.system ? 1 : 0, config.audio.microphone ? 1 : 0);
    util::logPrint(log);
}

// 「开始录制」按这次流程的类型分叉（设计 4.6：选区、倒计时、框、条都共用，到这里才不一样）
void beginRecording(App* app, RECT region, int fps, int percent, util::Kind kind) {
    if (kind == util::Kind::Video) {
        beginVideoRecording(app, region, fps, percent);
    } else {
        beginGifRecording(app, region, fps, percent);
    }
}

// 选区器的结果：region 非空表示点了 ▶；空表示取消
void onRegionSelected(App* app, const RECT* region) {
    app->state = util::State::Idle;
    if (region) {
        // 先倒数 3、2、1（选区正中的圆，四周摆上录制框），数完再等一小会儿让窗口从屏幕上消失，然后开始录。
        // mainWasVisible 留着：这次流程结束回到空闲时，要把主窗口显示回来
        app->startDelayRegion = *region;
        app->startDelayKind = app->kind;
        // 帧率、缩放按类型取各自的设置（GIF 和视频各有一组）
        app->startDelayFps = app->kind == util::Kind::Video ? app->settings.videoFps : app->settings.fps;
        app->startDelayPercent =
            app->kind == util::Kind::Video ? app->settings.videoPercent : app->settings.percent;
        app->state = util::State::Countdown;
        app->border = border::show(*region);
        app->countdown = countdown::show(app->window, *region, kCountdownSeconds);
        if (app->countdown) {
            app->countdownSeconds = 0;
            SetTimer(app->window, kTimerCountdown, 1000, nullptr);
        } else {
            // 倒计时的窗口建不出来：不倒数，直接等 150 毫秒就开始（录制框留着，录的时候正好用）
            SetTimer(app->window, kTimerStartDelay, kStartDelayMs, nullptr);
        }
    }
    updateControls(app);
    if (app->state == util::State::Countdown) {
        setStatusCountdown(app);
    } else {
        updateIdleStatus(app);
    }
    if (!region && app->mainWasVisible) {
        app->mainWasVisible = false;
        showMain(app);  // 取消：打开选区器之前主窗口是开着的，等控件和状态都刷好再重新显示
    }
}

void stopRecording(App* app) {
    // 线程结束后由 kMsgRecordStopped 收尾。录制中或已暂停都可以停（暂停中停，先把队列里剩下的帧编完）
    if (app->state != util::State::Recording && app->state != util::State::Paused) return;
    if (app->kind == util::Kind::Video) {
        // 先同步确保抓帧线程不再调用 capture.grab，再把窗口切回不排除，编码/保存期间即可正常截屏
        app->videoRecorder.requestStop();
        app->state = util::State::Encoding;
        applyRecordingExclusion(app, false);
        hud::setMessage(app->hud, i18n::tr(i18n::Id::StatusSaving));
        setStatus(app, i18n::tr(i18n::Id::StatusSaving));
        tray::setTooltip(app->tray, i18n::tr(i18n::Id::StatusSaving));
        updateControls(app);
        return;
    }
    app->recorder.requestStop();
    applyRecordingExclusion(app, false);
}

// 录制条上的「暂停 / 继续」，暂停热键也走这里。GIF 和视频一样能暂停（录制辅助设计文档 5.2），
// 点错了什么也不做
void pauseOrResume(App* app) {
    if (!util::canPause(app->state, app->kind)) return;
    if (app->state == util::State::Recording) {
        // 先等抓帧线程停稳，再把全部窗口切回不排除：暂停期间可正常截屏，且不会拍进暂停前最后一帧
        if (app->kind == util::Kind::Video) app->videoRecorder.requestPause();
        else app->recorder.requestPause();
        app->recordPausedSince = GetTickCount64();
        app->state = util::State::Paused;
        applyRecordingExclusion(app, false);
    } else {
        // 先恢复排除并等 DWM 合成刷新，再唤醒抓帧线程，避免恢复后的第一帧拍到窗口
        applyRecordingExclusion(app, true);
        util::waitCaptureAffinityApplied();
        if (app->recordPausedSince) {
            app->recordPausedTotal += GetTickCount64() - app->recordPausedSince;
            app->recordPausedSince = 0;
        }
        if (app->kind == util::Kind::Video) app->videoRecorder.requestResume();
        else app->recorder.requestResume();
        app->state = util::State::Recording;
    }
    updateControls(app);
    updateStatus(app);
}

// 倒计时期间再按热键：取消，带着原来的选区回到选区器（和「重录」打开时一样：遮罩、细线、角标、
// 尺寸卡片、正中的 ▶ 都在），可以再点 ▶、也可以调整；再按一次热键才回到空闲。
// 数完了、正等着开始录的那 150 毫秒里按的也算：那时状态还是倒计时（见 WM_TIMER 里 kTimerCountdown 的一段）
void cancelCountdown(App* app) {
    KillTimer(app->window, kTimerStartDelay);
    KillTimer(app->window, kTimerCountdown);
    countdown::destroy(app->countdown);
    app->countdown = nullptr;
    destroyBorder(app);
    app->state = util::State::Idle;  // startSelection 在「更改热键」小窗开着时会直接返回，状态不能停在倒计时
    startSelection(app, &app->startDelayRegion, app->startDelayKind);
    if (app->state == util::State::Idle) {
        // 选区器没打开（小窗开着）：照取消选区的那一支收尾，不然会卡在倒计时——什么都点不了，
        // 热键也只会一次次走到这里
        updateControls(app);
        updateIdleStatus(app);
        if (app->mainWasVisible) {
            app->mainWasVisible = false;
            showMain(app);
        }
    }
}

// 录制条上点了「确认放弃」：线程一停就丢掉这一段。录制中或已暂停都可以放弃
void discardRecording(App* app) {
    if (app->state != util::State::Recording && app->state != util::State::Paused) return;
    app->discardAfterStop = true;
    stopRecording(app);
}

// 录制线程已经完全结束：取出产物，决定怎么保存
void onRecordStopped(App* app) {
    if (app->kind == util::Kind::Video) {
        onVideoStopped(app);
        return;
    }
    KillTimer(app->window, kTimerStatus);
    applyRecordingExclusion(app, false);
    destroyBorder(app);  // 录制框立刻消失
    tray::setRecording(app->tray, false);

    FrameStore* store = nullptr;
    gifenc::Encoder* encoder = nullptr;
    const bool haveResult = app->recorder.takeResult(&store, &encoder);
    if (app->quitAfterStop) {  // 录制中选了退出：不保存
        discardResult(store, encoder);
        quit(app);
        return;
    }
    if (!haveResult) {
        returnToIdle(app);
        showError(app, i18n::tr(i18n::Id::ErrRecordInterrupted), app->recorder.error());
        return;
    }
    if (app->discardAfterStop) {
        app->discardAfterStop = false;
        discardResult(store, encoder);
        returnToIdle(app);
        setStatus(app, i18n::tr(i18n::Id::StatusDiscarded));
        return;
    }

    // 默认不弹「另存为」，直接写进设置里的目录。目录建不出来、或者写不进去，才退回「另存为」
    if (!app->settings.askSavePath) {
        SYSTEMTIME now = {};
        GetLocalTime(&now);
        wchar_t path[MAX_PATH] = {};
        const bool ready = util::ensureDirectory(app->settings.outputDir) &&
                           util::buildOutputPath(app->settings.outputDir, now, L"gif", path, MAX_PATH) &&
                           util::canCreateFile(path);
        if (ready) {
            startEncoding(app, store, encoder, path);
            return;
        }
        util::logPrint("auto save: the output directory is not writable; falling back to the save dialog");
    }
    askAndEncode(app, store, encoder, false);
}

// 「另存为」的筛选器：标签按当前语言翻，模式固定，拼成「标签\0模式\0」再补一个空字符（双 NUL 结尾）。
// 调用方给一个 128 字符的缓冲（四处的标签都远用不满）
void buildFilter(wchar_t out[128], i18n::Id labelId, const wchar_t* pattern) {
    const wchar_t* label = i18n::tr(labelId);
    const size_t n1 = wcslen(label);
    const size_t n2 = wcslen(pattern);
    if (n1 + 1 + n2 + 2 > 128) {  // 缓冲不够（正常到不了）：给一个空的「无筛选器」
        out[0] = 0;
        out[1] = 0;
        return;
    }
    memcpy(out, label, (n1 + 1) * sizeof(wchar_t));
    memcpy(out + n1 + 1, pattern, (n2 + 1) * sizeof(wchar_t));
    out[n1 + 1 + n2 + 1] = 0;
}

// 「另存为」的默认名、筛选器、默认扩展名：录制的 GIF / 视频和白板的 PNG 各一套
struct SaveSpec {
    const wchar_t* name;       // 默认文件名（不带目录）
    const wchar_t* filter;     // 筛选器字符串，以两个空字符结尾（buildFilter 拼的，缓冲活在调用方那一层）
    const wchar_t* extension;  // 默认扩展名
};

// 弹出「另存为」，默认名、筛选器、默认扩展名按 spec 给。返回后 path 是选好的路径
SaveResult askSavePathAs(App* app, wchar_t* path, size_t pathChars, const SaveSpec& spec) {
    wchar_t file[MAX_PATH] = {};
    if (_snwprintf_s(file, MAX_PATH, _TRUNCATE, L"%ls%ls", app->saveDirectory, spec.name) < 0) {
        wcscpy_s(file, spec.name);  // 上次的目录太长，拼上文件名放不下：只给文件名，存到对话框当前所在的目录
    }

    // 过滤器字符串以两个空字符结尾
    OPENFILENAMEW dialog = {};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = dialogOwner(app);
    dialog.lpstrFilter = spec.filter;
    dialog.lpstrFile = file;
    dialog.nMaxFile = MAX_PATH;
    dialog.lpstrDefExt = spec.extension;
    dialog.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    // 记下打开那一刻的「最近一次键鼠输入」时刻，用来分辨对话框是谁关的
    const long long inputAtOpen = util::lastInputTick();
    const BOOL picked = GetSaveFileNameW(&dialog);
    {
        char log[160] = {};
        snprintf(log, sizeof(log), "save dialog: picked=%d, CommDlgExtendedError=0x%lx", (int)picked,
                 (unsigned long)CommDlgExtendedError());
        util::logPrint(log);
    }
    if (!picked) {
        // 期间用户没有碰过键盘和鼠标，对话框却关了：是别的程序关的（例如弹窗拦截软件按程序名关它的对话框）
        return util::closedWithoutUserInput(inputAtOpen, util::lastInputTick()) ? SaveResult::ClosedByOther
                                                                               : SaveResult::Cancelled;
    }

    wcsncpy_s(path, pathChars, file, _TRUNCATE);
    // 记住这次的目录，下次从这里开始。路径里没有目录分隔符，或者目录太长、拼上反斜杠放不下，
    // 就清空：下次从对话框默认的目录开始
    const wchar_t* lastSeparator = wcsrchr(file, L'\\');
    app->saveDirectory[0] = 0;
    if (lastSeparator &&
        _snwprintf_s(app->saveDirectory, MAX_PATH, _TRUNCATE, L"%.*ls\\", (int)(lastSeparator - file),
                     file) < 0) {
        app->saveDirectory[0] = 0;
    }
    return SaveResult::Saved;
}

// 录制的文件：文件名 rec_日期_时间.mp4 / .gif，筛选器和扩展名按 GIF 还是视频给
SaveResult askSavePath(App* app, wchar_t* path, size_t pathChars, util::Kind kind) {
    const bool video = kind == util::Kind::Video;
    SYSTEMTIME now = {};
    GetLocalTime(&now);
    wchar_t name[56] = {};
    _snwprintf_s(name, 56, _TRUNCATE,
                 video ? L"rec_%04u%02u%02u_%02u%02u%02u.mp4" : L"rec_%04u%02u%02u_%02u%02u%02u.gif",
                 (unsigned)now.wYear, (unsigned)now.wMonth, (unsigned)now.wDay, (unsigned)now.wHour,
                 (unsigned)now.wMinute, (unsigned)now.wSecond);
    wchar_t filter[128] = {};
    buildFilter(filter, video ? i18n::Id::FilterMp4 : i18n::Id::FilterGif, video ? L"*.mp4" : L"*.gif");
    const SaveSpec spec = {name, filter, video ? L"mp4" : L"gif"};
    return askSavePathAs(app, path, pathChars, spec);
}

// 把视频的临时文件挪到最终位置（跨盘时系统自己退化成「复制＋删除」）。记日志，成功与否都记
bool moveVideo(const wchar_t* temp, const wchar_t* destination) {
    const ULONGLONG started = GetTickCount64();
    const bool moved =
        MoveFileExW(temp, destination, MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED) != 0;
    // 错误码要马上取：后面的调用（转 UTF-8、算路径）会把它冲掉，记进日志的就不是挪文件失败的原因了
    const DWORD moveError = moved ? ERROR_SUCCESS : GetLastError();
    char pathUtf8[MAX_PATH * 3] = {};
    char log[MAX_PATH * 3 + 96] = {};
    if (moved) {
        DeleteFileW(temp);  // 跨盘的挪是「复制＋删除」：万一那一步删除没成，把残留清掉
        WideCharToMultiByte(CP_UTF8, 0, destination, -1, pathUtf8, sizeof(pathUtf8), nullptr, nullptr);
        snprintf(log, sizeof(log), "saved: %s (%llu bytes, %llu ms)", pathUtf8, fileSizeOf(destination),
                 GetTickCount64() - started);
    } else {
        WideCharToMultiByte(CP_UTF8, 0, temp, -1, pathUtf8, sizeof(pathUtf8), nullptr, nullptr);
        snprintf(log, sizeof(log), "move FAILED: %s (GetLastError=%lu)", pathUtf8,
                 (unsigned long)moveError);
    }
    util::logPrint(log);
    return moved;
}

// 把一行带着出错原因的日志记下来：prefix 是 ASCII 的前缀，detail 是原因（宽字符，可以为空）
void logDetail(const char* prefix, const wchar_t* detail) {
    wchar_t line[200] = {};
    _snwprintf_s(line, 200, _TRUNCATE, L"%hs%ls", prefix, detail ? detail : L"");
    char log[700] = {};
    WideCharToMultiByte(CP_UTF8, 0, line, -1, log, sizeof(log), nullptr, nullptr);
    util::logPrint(log);
}

// 「生成后复制到剪贴板」（设置里勾着才复制）：返回交给预览窗 / 播放器的状态。失败不算完蛋：文件已经存好，
// 预览照样打开，按钮上说明可以重试
preview::CopyState autoCopy(const App* app, const wchar_t* path) {
    if (!app->settings.autoCopy) return preview::CopyState::Normal;
    wchar_t error[128] = {};
    if (clipboard::copyFile(path, error, 128)) return preview::CopyState::Copied;
    logDetail("auto copy FAILED: ", error);
    return preview::CopyState::Failed;
}

// 视频存好了：记下「上一次的文件」，开播放器（停在第一帧），进预览的状态（同 GIF 的 finishEncoding）。
// 播放器开不出来才回到空闲
void finishVideoSave(App* app, const wchar_t* path) {
    wcsncpy_s(app->lastFile, path, _TRUNCATE);
    app->lastKind = util::Kind::Video;
    app->lastWasShot = false;
    app->lastRegion = app->region;  // 「重录」「预览上一次」用的是这一段录的那一块，不是之后哪一次的
    updateLastFile(app);
    // 录制中麦克风 / 输出设备没了：记下来，开播放器时经 audioLostText 翻成当前语言写在它的信息行上
    //（设计文档 6.4）。两个都没了只说麦克风；语言热切换后 refreshLanguage 按这个枚举重新翻
    app->lastAudioLost = AudioLostNote::None;
    if (app->videoRecorder.microphoneAudioLost()) {
        app->lastAudioLost = AudioLostNote::Mic;
    } else if (app->videoRecorder.systemAudioLost()) {
        app->lastAudioLost = AudioLostNote::Output;
    }
    destroyHud(app);
    app->state = util::State::Preview;
    updateControls(app);
    setStatusSaved(app);
    // 帧率那个参数用不上：播放器的元信息是从文件里读的
    app->preview = preview::show(app->window, path, app->region, 0, autoCopy(app, path),
                                 audioLostText(app->lastAudioLost));
    updateIdleTray(app);  // 托盘提示别停在「正在保存…」
    if (!app->preview) returnToIdle(app);
}

// 视频挪文件失败之后的失败状态：临时文件留着，录制条上是「换个位置重试…」「放弃」（设计 7.1）
void enterVideoSaveFailed(App* app, const wchar_t* temp) {
    wcsncpy_s(app->pendingVideoPath, temp, _TRUNCATE);
    app->state = util::State::Failed;
    hud::setFailed(app->hud, i18n::tr(i18n::Id::HudVideoSaveFailed));
    tray::setTooltip(app->tray, i18n::tr(i18n::Id::TrayTipVideoSaveFailed));
    updateControls(app);
    setStatus(app, i18n::tr(i18n::Id::StatusVideoSaveFailed));
    // 没有录制条（录制条窗口创建失败）：失败状态在界面上没有任何按钮可点，热键也不听，
    // 只能再问一次「再试还是放弃」，不能把用户留在死路上
    if (!app->hud) promptRetry(app, i18n::tr(i18n::Id::PromptVideoNotSaved), nullptr);
}

// 视频存档的「另存为」（照 askAndEncode 的结构）。区别只有：存好了是挪文件（挪不动进失败状态）；
// 取消、放弃时要删掉临时文件。retrying 为真表示这是挪文件失败后的重试：
// 取消要回到失败状态，临时文件还在（设计 7.1）
void askAndMoveVideo(App* app, const wchar_t* temp, bool retrying) {
    app->state = util::State::Saving;
    updateControls(app);
    const wchar_t* const asking =
        retrying ? i18n::tr(i18n::Id::HudChooseNewSavePath) : i18n::tr(i18n::Id::HudChooseSavePath);
    hud::setMessage(app->hud, asking);
    tray::setTooltip(app->tray, asking);  // 托盘提示别停在「录制中」
    wchar_t path[MAX_PATH] = {};
    for (;;) {
        const SaveResult result = askSavePath(app, path, MAX_PATH, util::Kind::Video);
        if (result == SaveResult::Saved) {
            if (moveVideo(temp, path)) {
                finishVideoSave(app, path);
            } else {
                enterVideoSaveFailed(app, temp);  // 挪不动：临时文件留着，可以换个位置重试
            }
            return;
        }
        if (result == SaveResult::Cancelled) break;  // 用户自己取消的
        // 不是用户关的。这时悄悄丢掉录下的画面会让人莫名其妙，所以说明情况，并让用户能重试。
        // 左边那个按钮（IDYES）才不再重开：放弃这次录制，重试的时候是「回到录制条」（临时文件还在）。
        // 关掉对话框（X、Esc）和「重新打开」都再来一遍
        util::logPrint("save dialog was closed by another program (no user input while it was open)");
        const dialogs::Kind kind =
            retrying ? dialogs::Kind::SaveDialogClosedRetry : dialogs::Kind::SaveDialogClosed;
        if (dialogs::isDestructive(dialogs::show(app->window, dialogs::describe(kind)))) break;
    }
    if (retrying) {  // 回到失败状态：临时文件还在，还能再试或者放弃
        enterVideoSaveFailed(app, temp);
    } else {
        DeleteFileW(temp);  // 取消 / 放弃：这一段不要了
        returnToIdle(app);
        setStatus(app, i18n::tr(i18n::Id::StatusDiscarded));
    }
}

// 声音采集打不开是哪一种：给 showError 的一句话标题（「录视频的声音」设计文档 7.1）
const wchar_t* audioProblemTitle(audiocap::Problem problem) {
    switch (problem) {
        case audiocap::Problem::NoMicrophone: return i18n::tr(i18n::Id::AudioProbNoMicTitle);
        case audiocap::Problem::MicrophoneBlocked: return i18n::tr(i18n::Id::AudioProbMicBlockedTitle);
        case audiocap::Problem::DeviceMissing: return i18n::tr(i18n::Id::AudioProbDeviceMissingTitle);
        case audiocap::Problem::NoOutputDevice: return i18n::tr(i18n::Id::AudioProbNoOutputTitle);
        default: return i18n::tr(i18n::Id::AudioProbOtherTitle);
    }
}

// 声音采集打不开时给用户看的处置说明（设计文档 7.1 的「说明」一栏）。别的打开失败（Other）这里给不出处置办法，
// 返回空：调用方把采集那边的原因给用户看
const wchar_t* audioProblemInstruction(audiocap::Problem problem) {
    switch (problem) {
        case audiocap::Problem::NoMicrophone:
            return i18n::tr(i18n::Id::AudioProbNoMicBody);
        case audiocap::Problem::MicrophoneBlocked:
            return i18n::tr(i18n::Id::AudioProbMicBlockedBody);
        case audiocap::Problem::DeviceMissing:
            return i18n::tr(i18n::Id::AudioProbDeviceMissingBody);
        case audiocap::Problem::NoOutputDevice:
            return i18n::tr(i18n::Id::AudioProbNoOutputBody);
        default: return nullptr;
    }
}

// 视频的录制线程已经完全结束：取出临时文件，自动存档或者走「另存为」。存好了开播放器（finishVideoSave）
void onVideoStopped(App* app) {
    KillTimer(app->window, kTimerStatus);
    applyRecordingExclusion(app, false);
    destroyBorder(app);  // 录制框立刻消失
    tray::setRecording(app->tray, false);

    wchar_t temp[MAX_PATH] = {};
    const bool haveResult = app->videoRecorder.takeResult(temp, MAX_PATH);
    if (app->quitAfterStop) {  // 录制中选了退出：不保存
        DeleteFileW(temp);
        quit(app);
        return;
    }
    if (!haveResult) {
        returnToIdle(app);
        const audiocap::Problem problem = app->videoRecorder.audioProblem();
        if (problem != audiocap::Problem::None) {
            // 要了声音、采集打不开：标题和处置说明按是哪一种换（设计文档 7.1）。采集那边的原因（「打开麦克风失败」这种）
            // 对用户没有用，只记日志；别的打开失败拿不出处置办法的，才把它给用户看
            const wchar_t* instruction = audioProblemInstruction(problem);
            logDetail("audio capture FAILED: ", app->videoRecorder.error());
            showError(app, audioProblemTitle(problem), instruction ? instruction : app->videoRecorder.error());
        } else if (app->videoRecorder.noEncoder()) {
            // 一个 H.264 编码器都打不开：换那句专门的说明（设计 3.2 第 4 条），不像别的错误那样带日志细节
            showDialog(app, dialogs::Kind::NoEncoder);
        } else {
            showError(app, i18n::tr(i18n::Id::ErrRecordInterrupted), app->videoRecorder.error());
        }
        return;
    }
    if (app->discardAfterStop) {
        app->discardAfterStop = false;
        DeleteFileW(temp);
        returnToIdle(app);
        setStatus(app, i18n::tr(i18n::Id::StatusDiscarded));
        return;
    }

    // 默认不弹「另存为」，直接挪进设置里的目录。目录建不出来、或者取不到一个能写的路径，才退回「另存为」
    if (!app->settings.askSavePath) {
        SYSTEMTIME now = {};
        GetLocalTime(&now);
        wchar_t path[MAX_PATH] = {};
        const bool ready = util::ensureDirectory(app->settings.outputDir) &&
                           util::buildOutputPath(app->settings.outputDir, now, L"mp4", path, MAX_PATH) &&
                           util::canCreateFile(path);
        if (ready) {
            if (moveVideo(temp, path)) {
                finishVideoSave(app, path);
                return;
            }
            enterVideoSaveFailed(app, temp);  // 挪不动：临时文件留着（设计 7.1）
            return;
        }
        util::logPrint("auto save: the output directory is not writable; falling back to the save dialog");
    }
    askAndMoveVideo(app, temp, false);
}

// 弹「另存为」并开始编码。retrying 为真表示这是编码失败后的重试：
// 取消要回到失败状态，录制内容继续保留（设计文档 5.4）。
void askAndEncode(App* app, FrameStore* store, gifenc::Encoder* encoder, bool retrying) {
    app->state = util::State::Saving;
    updateControls(app);
    const wchar_t* const asking =
        retrying ? i18n::tr(i18n::Id::HudChooseNewSavePath) : i18n::tr(i18n::Id::HudChooseSavePath);
    hud::setMessage(app->hud, asking);
    tray::setTooltip(app->tray, asking);  // 托盘提示别停在「录制中」
    wchar_t path[MAX_PATH] = {};
    for (;;) {
        const SaveResult result = askSavePath(app, path, MAX_PATH, util::Kind::Gif);
        if (result == SaveResult::Saved) {
            startEncoding(app, store, encoder, path);
            return;
        }
        if (result == SaveResult::Cancelled) break;  // 用户自己取消的
        // 不是用户关的。这时悄悄丢掉录制内容会让人莫名其妙，所以说明情况，并让用户能重试。
        // 左边那个按钮（IDYES）才不再重开：放弃这次录制，重试的时候是「回到录制条」（录制内容还在）。
        // 关掉对话框（X、Esc）和「重新打开」都再来一遍
        util::logPrint("save dialog was closed by another program (no user input while it was open)");
        const dialogs::Kind kind =
            retrying ? dialogs::Kind::SaveDialogClosedRetry : dialogs::Kind::SaveDialogClosed;
        if (dialogs::isDestructive(dialogs::show(app->window, dialogs::describe(kind)))) break;
    }
    if (retrying) {  // 回到失败状态：录制内容还在，还能再试或者放弃
        app->pendingStore = store;
        app->pendingEncoder = encoder;
        app->state = util::State::Failed;
        hud::setFailed(app->hud);
        tray::setTooltip(app->tray, i18n::tr(i18n::Id::TrayTipGifEncodeFailed));
        updateControls(app);
        setStatus(app, i18n::tr(i18n::Id::StatusGifEncodeFailed));
        // 没有录制条（录制条窗口创建失败）：失败状态在界面上没有任何按钮可点，热键也不听，
        // 只能再问一次「再试还是放弃」，不能把用户留在死路上
        if (!app->hud) promptRetry(app, i18n::tr(i18n::Id::PromptGifNotCreated), nullptr);  // 这时手上没有出错的原因
    } else {
        discardResult(store, encoder);
        returnToIdle(app);
        setStatus(app, i18n::tr(i18n::Id::StatusDiscarded));
    }
}

void startEncoding(App* app, FrameStore* store, gifenc::Encoder* encoder, const wchar_t* path) {
    EncodeJob* job = util::construct<EncodeJob>(store, encoder, app->recordedFps, path);
    char error[512] = {};
    if (!job || !job->start(app->window, kMsgEncodeDone, error, sizeof(error))) {
        wchar_t wide[600] = {};
        util::utf8ToWide(job ? error : i18n::trU8(i18n::U8Id::OutOfMemory), wide, 600);
        util::destroy(job);
        discardResult(store, encoder);
        returnToIdle(app);
        showError(app, i18n::tr(i18n::Id::ErrCannotStartEncode), wide);
        return;
    }
    app->job = job;
    app->encodeStarted = GetTickCount64();
    app->state = util::State::Encoding;
    updateControls(app);
    hud::setEncoding(app->hud, 0);
    SetTimer(app->window, kTimerStatus, kStatusTimerMs, nullptr);
}

void finishEncoding(App* app) {
    EncodeJob* job = app->job;
    app->job = nullptr;
    if (!job) return;
    const bool ok = job->wait();
    KillTimer(app->window, kTimerStatus);

    wchar_t path[MAX_PATH] = {};
    wcsncpy_s(path, job->path(), _TRUNCATE);
    if (!ok) {
        // 不丢录制：留下帧缓存和编码器，等用户换个位置重试
        app->pendingStore = job->store();
        app->pendingEncoder = job->encoder();
        app->state = util::State::Failed;
        updateControls(app);
        setStatus(app, i18n::tr(i18n::Id::StatusGifEncodeFailed));
        wchar_t wide[600] = {};
        util::utf8ToWide(job->error(), wide, 600);
        wchar_t line[700] = {};
        _snwprintf_s(line, 700, _TRUNCATE, L"encode FAILED after %llu ms: %ls",
                     GetTickCount64() - app->encodeStarted, wide);
        char log[2100] = {};
        WideCharToMultiByte(CP_UTF8, 0, line, -1, log, sizeof(log), nullptr, nullptr);
        util::logPrint(log);
        util::destroy(job);
        tray::setTooltip(app->tray, i18n::tr(i18n::Id::TrayTipGifEncodeFailed));
        if (app->hud) {
            hud::setFailed(app->hud);
        } else {  // 没有录制条（录制条窗口创建失败）：只能问一句
            promptRetry(app, i18n::tr(i18n::Id::PromptGifNotCreated), wide);
        }
        return;
    }

    // 成功：临时文件到这里就没用了
    const unsigned long long size = fileSizeOf(path);
    discardResult(job->store(), job->encoder());
    util::destroy(job);
    wcsncpy_s(app->lastFile, path, _TRUNCATE);
    app->lastKind = util::Kind::Gif;
    app->lastWasShot = false;
    app->lastRegion = app->region;  // 「重录」「预览上一次」用的是这一段录的那一块，不是之后哪一次的
    updateLastFile(app);
    destroyHud(app);
    app->state = util::State::Preview;
    updateControls(app);
    setStatusSaved(app);
    {
        char utf8[MAX_PATH * 3] = {};
        char log[MAX_PATH * 3 + 96] = {};
        WideCharToMultiByte(CP_UTF8, 0, path, -1, utf8, sizeof(utf8), nullptr, nullptr);
        snprintf(log, sizeof(log), "saved: %s (%llu bytes, %llu ms)", utf8, size,
                 GetTickCount64() - app->encodeStarted);
        util::logPrint(log);
    }

    app->lastFps = app->recordedFps;  // 「预览上一次」显示的帧率要对应这个文件，而不是之后某次失败的录制
    app->preview = preview::show(app->window, path, app->region, app->recordedFps, autoCopy(app, path), nullptr);
    updateIdleTray(app);  // 托盘提示别停在「正在生成 GIF…」
    if (!app->preview) returnToIdle(app);
}

// 失败后的「换个位置重试…」：GIF 是同一份帧缓存和编码器再走「另存为」；视频是同一个临时文件再挪一次
void startRetry(App* app) {
    if (app->state != util::State::Failed) return;
    if (app->kind == util::Kind::Video) {
        if (!app->pendingVideoPath[0]) return;
        wchar_t temp[MAX_PATH] = {};
        wcsncpy_s(temp, app->pendingVideoPath, _TRUNCATE);
        app->pendingVideoPath[0] = 0;  // 交给 askAndMoveVideo 了：再取消它会自己记回去
        askAndMoveVideo(app, temp, true);
        return;
    }
    if (!app->pendingStore) return;
    FrameStore* store = app->pendingStore;
    gifenc::Encoder* encoder = app->pendingEncoder;
    app->pendingStore = nullptr;
    app->pendingEncoder = nullptr;
    askAndEncode(app, store, encoder, true);
}

// 失败后的「放弃」：到这里才清理（GIF 的帧缓存和编码器，视频的临时文件）
void discardFailed(App* app) {
    if (app->state != util::State::Failed) return;
    if (app->kind == util::Kind::Video) {
        DeleteFileW(app->pendingVideoPath);
        app->pendingVideoPath[0] = 0;
        returnToIdle(app);
        setStatus(app, i18n::tr(i18n::Id::StatusDiscarded));
        return;
    }
    discardResult(app->pendingStore, app->pendingEncoder);
    app->pendingStore = nullptr;
    app->pendingEncoder = nullptr;
    returnToIdle(app);
    setStatus(app, i18n::tr(i18n::Id::StatusDiscarded));
}

// 没有录制条时（录制条窗口创建失败），失败之后只能用对话框问一句：换个位置再试，还是放弃。
// 回答转成录制条那两个按钮的命令，异步发给主窗口：不在对话框的调用栈里接着干活。
// 「放弃这次录制」是破坏性的（IDYES）；关掉对话框也按「换个位置重试」处理。instruction 按是 GIF 还是
// 视频给（「GIF 没有生成」/「视频没有保存」）；error 是编码器给的那句错误，可以为空（对话框里写「详见日志」）
void promptRetry(App* app, const wchar_t* instruction, const wchar_t* error) {
    revealMainForDialog(app);
    SetForegroundWindow(app->window);
    dialogs::Message message = dialogs::describe(dialogs::Kind::RetryAfterFailure);
    message.instruction = instruction;
    wchar_t content[700] = {};
    dialogs::failureContent(error, content, 700);
    message.content = content;
    const int answer = dialogs::show(app->window, message);
    PostMessageW(app->window, WM_COMMAND,
                 MAKEWPARAM(dialogs::isDestructive(answer) ? CmdHudDiscard : CmdHudRetry, 0), 0);
}

// 把上一次生成的文件（GIF 或 MP4）放进剪贴板。fromPreview 为真是在预览窗里点的「复制」
void copyLast(App* app, bool fromPreview) {
    if (!app->lastFile[0]) return;
    wchar_t error[128] = {};
    if (clipboard::copyFile(app->lastFile, error, 128)) {
        // 在预览窗里点的：成功就关窗，省一步操作（自动复制模式不算，窗口照常留着）。
        // 托盘菜单的「复制上一次」不关窗：那个入口本来就是给预览已经关掉时用的，预览开着也不替用户做主
        if (app->preview) preview::setCopied(app->preview, fromPreview);
        return;
    }
    // 失败：文件保留，说明原因，可以重试
    logDetail("copy to clipboard FAILED: ", error);
    if (app->preview) {
        preview::setCopyFailed(app->preview);
    } else {
        wchar_t message[200] = {};
        i18n::format(message, 200, i18n::Id::StatusSavedCopyFailed, error);
        setStatus(app, message);
    }
}

// 预览窗、播放器的「重录」：先进选区器，预选成上一次录的那一块——可以直接点 ▶，也可以先拖着边角调整再点 ▶。
// 帧率和缩放用主窗口上现在的设置。上一次生成的文件不删。
// 小窗开着的时候不开选区（startSelection 里拦住了）：预览窗留着，关了小窗再点
void reRecord(App* app) {
    if (app->state != util::State::Preview || !app->preview) return;
    // 按上一次生成的文件是哪一种重录，预选它录的那一块：GIF 预览窗里是 GIF，播放器里是视频
    startSelection(app, &app->lastRegion, app->lastKind);
}

// 主窗口的「预览上一次」：再打开上一次生成的文件——GIF 从头再放一遍，视频停在第一帧（preview::show 按扩展名分派）。
// 预览已经开着时关掉重开（顺便把它带到前面来）
void showLastPreview(App* app) {
    if (!app->lastFile[0]) return;
    // 三个小窗开着的时候不另起一个流程
    if (smallDialogOpen(app)) return;
    const bool alreadyOpen = app->state == util::State::Preview && app->preview;
    if (!alreadyOpen && app->state != util::State::Idle) return;
    if (alreadyOpen) preview::destroy(app->preview);
    app->preview = nullptr;
    app->state = util::State::Preview;
    updateControls(app);
    setStatusSaved(app);
    app->preview = preview::show(app->window, app->lastFile, app->lastRegion, app->lastFps,
                                 preview::CopyState::Normal,
                                 app->lastKind == util::Kind::Video ? audioLostText(app->lastAudioLost) : nullptr);
    if (!app->preview) returnToIdle(app);
}

// 在资源管理器里打开上一次保存的文件所在的目录（还没有文件时打开设置里的输出目录）
void openFolder(App* app) {
    wchar_t directory[MAX_PATH] = {};
    const wchar_t* separator = app->lastFile[0] ? wcsrchr(app->lastFile, L'\\') : nullptr;
    if (separator) {
        wcsncpy_s(directory, app->lastFile, (size_t)(separator - app->lastFile));
    } else {
        wcsncpy_s(directory, app->settings.outputDir, _TRUNCATE);
    }
    util::ensureDirectory(directory);
    const HINSTANCE opened = ShellExecuteW(app->window, L"open", directory, nullptr, nullptr, SW_SHOWNORMAL);
    if ((INT_PTR)opened <= 32) setStatus(app, i18n::tr(i18n::Id::StatusOpenFolderFailed));
}

// 关闭主窗口 = 留在托盘。托盘不可用时关闭就是退出（最初的行为）
void hideToTray(App* app) {
    if (app->state == util::State::Saving || app->boardSaveOpen || app->shotSaveOpen) return;  // 另存为对话框还开着，由它决定
    if (!app->tray) {
        requestExit(app);
        return;
    }
    app->mainWasVisible = false;  // 用户自己收起的：流程结束时不要再弹回来
    setMainCaptureExcluded(app, false);  // 藏之前先改回来（录制中点托盘图标打开过主窗口的话它现在是排除着的）
    ShowWindow(app->window, SW_HIDE);
    if (!app->settings.closeHintShown) {  // 第一次关闭：说明程序还在
        tray::showBalloon(app->tray, kTitle, i18n::tr(i18n::Id::TrayCloseHint));
        app->settings.closeHintShown = true;
        saveSettings(app);
    }
}

void showTrayMenu(App* app) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    const bool canStart = util::actionEnabled(app->state, util::Action::SelectAndRecord);
    const bool canCopy =
        app->lastFile[0] != 0 && util::actionEnabled(app->state, util::Action::CopyLast);
    AppendMenuW(menu, MF_STRING, CmdTrayOpen, i18n::tr(i18n::Id::TrayMenuOpenMain));
    // 两项「录制」和「截图」后面括号里是实际注册上的热键，没注册上就不写括号；流程进行中都是灰的
    wchar_t item[96] = {};
    if (app->hotkey.vk) {
        wchar_t key[64] = {};
        hotkey::formatText(app->hotkey, key, 64);
        i18n::format(item, 96, i18n::Id::TrayMenuRecordGifKey, key);
    } else {
        wcsncpy_s(item, 96, i18n::tr(i18n::Id::TrayMenuRecordGif), _TRUNCATE);
    }
    AppendMenuW(menu, MF_STRING | (canStart ? 0 : MF_GRAYED), CmdTrayRecord, item);
    if (app->videoHotkey.vk) {
        wchar_t key[64] = {};
        hotkey::formatText(app->videoHotkey, key, 64);
        i18n::format(item, 96, i18n::Id::TrayMenuRecordVideoKey, key);
    } else {
        wcsncpy_s(item, 96, i18n::tr(i18n::Id::TrayMenuRecordVideo), _TRUNCATE);
    }
    AppendMenuW(menu, MF_STRING | (canStart ? 0 : MF_GRAYED), CmdTrayRecordVideo, item);
    if (app->shotHotkey.vk) {
        wchar_t key[64] = {};
        hotkey::formatText(app->shotHotkey, key, 64);
        i18n::format(item, 96, i18n::Id::TrayMenuShotKey, key);
    } else {
        wcsncpy_s(item, 96, i18n::tr(i18n::Id::TrayMenuShot), _TRUNCATE);
    }
    AppendMenuW(menu, MF_STRING | (canStart ? 0 : MF_GRAYED), CmdTrayShot, item);
    if (whiteboard::isOpen()) {
        wcsncpy_s(item, 96, i18n::tr(i18n::Id::TrayMenuBoardClose), _TRUNCATE);
    } else if (app->boardHotkey.vk) {
        wchar_t key[64] = {};
        hotkey::formatText(app->boardHotkey, key, 64);
        i18n::format(item, 96, i18n::Id::TrayMenuBoardKey, key);
    } else {
        wcsncpy_s(item, 96, i18n::tr(i18n::Id::TrayMenuBoard), _TRUNCATE);
    }
    AppendMenuW(menu, MF_STRING, CmdBoardToggle, item);
    if (app->pinHotkey.vk) {
        wchar_t key[64] = {};
        hotkey::formatText(app->pinHotkey, key, 64);
        i18n::format(item, 96, i18n::Id::TrayMenuPinKey, key);
    } else {
        wcsncpy_s(item, 96, i18n::tr(i18n::Id::TrayMenuPin), _TRUNCATE);
    }
    AppendMenuW(menu, MF_STRING, CmdTrayPin, item);
    AppendMenuW(menu, MF_STRING, CmdTrayOpenFolder, i18n::tr(i18n::Id::TrayMenuOpenFolder));
    AppendMenuW(menu, MF_STRING | (canCopy ? 0 : MF_GRAYED), CmdTrayCopy, i18n::tr(i18n::Id::TrayMenuCopyLast));
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    const UINT infoFlags = MF_STRING | (canStart && !smallDialogOpen(app) ? 0 : MF_GRAYED);
    AppendMenuW(menu, infoFlags, CmdTrayAbout, i18n::tr(i18n::Id::TrayMenuAbout));
    AppendMenuW(menu, infoFlags, CmdTrayLicenses, i18n::tr(i18n::Id::TrayMenuLicenses));
    AppendMenuW(menu, MF_STRING, CmdTrayExit, i18n::tr(i18n::Id::TrayMenuExit));
    POINT cursor = {};
    GetCursorPos(&cursor);
    // 菜单收起之后要让别的窗口拿得到前台：惯例是先把自己放到前台，收起后再补一条空消息
    SetForegroundWindow(app->window);
    const UINT choice = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, cursor.x, cursor.y, 0,
                                        app->window, nullptr);
    PostMessageW(app->window, WM_NULL, 0, 0);
    DestroyMenu(menu);
    // 异步发：选中的命令可能让主窗口退出，不能在菜单的调用栈里做
    if (choice) PostMessageW(app->window, WM_COMMAND, MAKEWPARAM(choice, 0), 0);
}

void clearLastShot(App* app) {
    if (app->lastShotBits) {
        util::detail::freeObject(app->lastShotBits);
        app->lastShotBits = nullptr;
    }
    app->lastShotW = 0;
    app->lastShotH = 0;
    app->lastShotScreen = RECT{};
    app->lastShotPlaced = false;
    app->lastShotTopLeft = POINT{};
    app->lastShotScale = 100;
}

// screen 是选区在屏幕上的位置：这张截图的贴图第一回开在那里。每缓存一张新的，编号加一、记下的位置清掉
void cacheLastShot(App* app, const unsigned char* bgrx, int width, int height, const RECT& screen) {
    if (!bgrx || width <= 0 || height <= 0) return;
    if ((size_t)width > ((size_t)-1 / 4) / (size_t)height) return;
    const size_t bytes = (size_t)width * (size_t)height * 4;
    unsigned char* copy = static_cast<unsigned char*>(util::detail::allocObject(bytes));
    if (!copy) return;
    memcpy(copy, bgrx, bytes);
    clearLastShot(app);
    app->lastShotBits = copy;
    app->lastShotW = width;
    app->lastShotH = height;
    app->lastShotScreen = screen;
    ++app->lastShotId;
    app->lastWasShot = true;
}

// 真正退出。预览、录制条、录制框、倒计时的圆都是这次运行开的，一并收掉；临时文件随帧缓存释放
void quit(App* app) {
    flushSettingsSave(app);  // 标注的粗细最后半秒的改动还没存盘的话现在存：下面就要关模块、销毁窗口了
    KillTimer(app->window, kTimerStatus);
    KillTimer(app->window, kTimerStartDelay);
    KillTimer(app->window, kTimerCountdown);
    countdown::destroy(app->countdown);
    app->countdown = nullptr;
    preview::destroy(app->preview);
    app->preview = nullptr;
    // 播放器的解码线程是唯一一条收掉时不等的后台线程（录制、编码的退出前本来就等完了）：退出之前等它。
    // 进程退出时别的线程是被直接终止的，它手里有显卡驱动的东西，不能这么终止（见 player.h 的 waitForDecoder）
    preview::waitForPlayer(kPlayerStopWaitMs);
    destroyHud(app);
    destroyBorder(app);
    discardResult(app->pendingStore, app->pendingEncoder);
    app->pendingStore = nullptr;
    app->pendingEncoder = nullptr;
    DeleteFileW(app->pendingVideoPath);  // 视频挪文件失败留下的临时文件：退出就不再要了
    app->pendingVideoPath[0] = 0;
    pin::close();
    clearLastShot(app);
    shot::close();
    whiteboard::close();
    DestroyWindow(app->window);
}

// 托盘菜单的「退出」，以及没有托盘时的「关闭」。按状态决定：直接退出、确认后丢弃、还是拒绝
void requestExit(App* app) {
    if (app->state == util::State::Saving || app->boardSaveOpen || app->shotSaveOpen) return;  // 另存为对话框还开着，由它决定
    switch (util::exitRule(app->state)) {
        case util::ExitRule::Refused:
            // 都在 Encoding：GIF 是在生成，视频是在冲刷、挪文件。拒绝退出，文字按是哪一种给
            dialogs::show(app->window, dialogs::describe(dialogs::quitPrompt(app->state, app->kind)));
            return;
        case util::ExitRule::ConfirmDiscard: {
            // 录制中（或已暂停）选了「继续录制」、失败待重试时选了「先不退出」（或者直接关掉对话框）就什么都不做。
            // 文字按状态和这一次录的是哪一种来（dialogs::quitPrompt）
            const dialogs::Kind kind = dialogs::quitPrompt(app->state, app->kind);
            if (!dialogs::isDestructive(dialogs::show(app->window, dialogs::describe(kind)))) return;
            if (kind == dialogs::Kind::QuitWhileRecording) {  // 先停线程，停完由 kMsgRecordStopped 退出
                app->quitAfterStop = true;
                stopRecording(app);
                return;
            }
            break;  // 失败待重试：quit() 清理的时候会把录制内容丢掉（视频的是那个临时文件）
        }
        default:
            break;
    }
    if (app->state == util::State::Selecting) selector::cancel();  // 取消的结果消息会把状态改回 Idle
    quit(app);
}

// 视频已经录了多久（毫秒）：按抓到的节拍算。暂停期间节拍不涨，时长自然不含暂停的时间
long long videoElapsedMs(const App* app) {
    return app->videoRecorder.ticks() * 1000 / (app->recordedFps > 0 ? app->recordedFps : 1);
}

// 录制中 / 编码中每 250 毫秒刷新一次：状态栏、大按钮、录制条、托盘提示（提示最多每秒更新一次）
void updateStatus(App* app) {
    wchar_t text[200] = {};
    wchar_t tooltip[128] = {};
    if (app->state == util::State::Recording) {
        // 视频的已录时长按节拍算；GIF 按墙钟减去暂停的（录制辅助设计文档 5.2）
        util::formatDuration(app->kind == util::Kind::Video
                                 ? videoElapsedMs(app)
                                 : (long long)util::elapsedExcludingPauses(app->recordStarted, app->recordPausedTotal,
                                                                           app->recordPausedSince, GetTickCount64()),
                             app->elapsed, 16);
        if (app->kind == util::Kind::Video) {
            i18n::format(text, 200, i18n::Id::StatusRecordingVideo, app->elapsed, app->videoRecorder.ticks());
        } else {
            i18n::format(text, 200, i18n::Id::StatusRecordingGif, app->elapsed, app->recorder.frames());
        }
        i18n::format(tooltip, 128, i18n::Id::TrayTipRecording, app->elapsed);
        hud::setRecording(app->hud, app->elapsed, true);  // 两种都有「暂停」
        InvalidateRect(app->stopButton, nullptr, FALSE);  // 大按钮右边的已录时间
    } else if (app->state == util::State::Paused) {
        // 暂停期间节拍不涨、GIF 的墙钟扣掉暂停的：时长停在原地
        util::formatDuration(app->kind == util::Kind::Video
                                 ? videoElapsedMs(app)
                                 : (long long)util::elapsedExcludingPauses(app->recordStarted, app->recordPausedTotal,
                                                                           app->recordPausedSince, GetTickCount64()),
                             app->elapsed, 16);
        if (app->kind == util::Kind::Video) {
            i18n::format(text, 200, i18n::Id::StatusPausedVideo, app->elapsed, app->videoRecorder.ticks());
        } else {
            i18n::format(text, 200, i18n::Id::StatusPausedGif, app->elapsed, app->recorder.frames());
        }
        i18n::format(tooltip, 128, i18n::Id::TrayTipPaused, app->elapsed);
        hud::setPaused(app->hud, app->elapsed);
        InvalidateRect(app->stopButton, nullptr, FALSE);
    } else if (app->state == util::State::Encoding && app->kind == util::Kind::Video) {
        // 视频：冲刷和挪文件期间（设计 4.4）。录制条上的「正在保存…」在停止那一刻就换了，不用再换
        i18n::format(text, 200, i18n::Id::StatusSavingVideoFrames, app->videoRecorder.frames());
        wcsncpy_s(tooltip, i18n::tr(i18n::Id::StatusSaving), _TRUNCATE);
    } else if (app->state == util::State::Encoding && app->job) {
        const long long total = app->job->total();
        const long long done = app->job->done();
        const int percent = total > 0 ? (int)(done * 100 / total) : 0;
        i18n::format(text, 200, i18n::Id::StatusEncodingGif, percent, done, total);
        i18n::format(tooltip, 128, i18n::Id::TrayTipEncodingGif, percent);
        hud::setEncoding(app->hud, percent);
    } else {
        return;
    }
    setStatus(app, text);
    const ULONGLONG now = GetTickCount64();
    if (now - app->tooltipUpdated >= (ULONGLONG)kTooltipIntervalMs) {
        tray::setTooltip(app->tray, tooltip);
        app->tooltipUpdated = now;
    }
}

// ---- 热键 ----

// 启动时注册一个热键（hotkeyId 是六个编号之一）。设置里保存的组合被别的程序占用时，依次退
//（Ctrl+Alt+Shift+<主键>、Ctrl+Shift+<主键>；主键 GIF 是 G、视频是 V、白板是 B、截图是 F1、贴图是 F3、
// 暂停是 S），避开另外五个已经注册上的，用第一个成功的：写回设置、在 notice 里补一行说明、记日志。
// 没被占用时 notice 一行不加。返回是否注册上。
// 六个按 GIF、视频、白板、截图、贴图、暂停的顺序各调一次：先注册的先占住，后面的回退才不会撞上它
bool registerOneHotkey(App* app, int hotkeyId, wchar_t* notice, size_t noticeChars) {
    const bool video = hotkeyId == kVideoHotkeyId;
    const bool board = hotkeyId == kBoardHotkeyId;
    const bool isShot = hotkeyId == kShotHotkeyId;
    const bool isPin = hotkeyId == kPinHotkeyId;
    const bool isPause = hotkeyId == kPauseHotkeyId;
    // 这个热键现在生效的组合在 App 里的位置（没注册上时 vk 为 0）
    hotkey::Combo* const current =
        isPause ? &app->pauseHotkey
                : isPin ? &app->pinHotkey
                        : isShot ? &app->shotHotkey : board ? &app->boardHotkey : video ? &app->videoHotkey : &app->hotkey;
    const UINT savedMods = isPause ? app->settings.pauseHotkeyMods
                                   : isPin ? app->settings.pinHotkeyMods
                                           : isShot ? app->settings.shotHotkeyMods
                                                    : board ? app->settings.boardHotkeyMods
                                                            : video ? app->settings.videoHotkeyMods
                                                                    : app->settings.hotkeyMods;
    const UINT savedVk = isPause ? app->settings.pauseHotkeyVk
                                 : isPin ? app->settings.pinHotkeyVk
                                         : isShot ? app->settings.shotHotkeyVk
                                                  : board ? app->settings.boardHotkeyVk
                                                          : video ? app->settings.videoHotkeyVk
                                                                  : app->settings.hotkeyVk;
    const hotkey::Combo preferred = {savedMods, savedVk};
    // 避开另外五个已经注册上的（没注册上时 vk 为 0，buildCandidates 自己跳过）
    hotkey::Combo avoid[5] = {};
    int avoidCount = 0;
    if (current != &app->hotkey) avoid[avoidCount++] = app->hotkey;
    if (current != &app->videoHotkey) avoid[avoidCount++] = app->videoHotkey;
    if (current != &app->boardHotkey) avoid[avoidCount++] = app->boardHotkey;
    if (current != &app->shotHotkey) avoid[avoidCount++] = app->shotHotkey;
    if (current != &app->pinHotkey) avoid[avoidCount++] = app->pinHotkey;
    if (current != &app->pauseHotkey) avoid[avoidCount++] = app->pauseHotkey;
    hotkey::Combo candidates[3] = {};
    const UINT fallbackVk = isPause ? settings::kPauseHotkeyVk : isPin ? settings::kPinHotkeyVk
                            : isShot ? settings::kShotHotkeyVk : board ? 'B' : video ? 'V' : 'G';
    const int count = hotkey::buildCandidates(preferred, fallbackVk, avoid, avoidCount, candidates);
    hotkey::Combo chosen = {0, 0};
    if (count == 0 || !hotkey::registerFirst(app->window, hotkeyId, candidates, count, &chosen)) {
        *current = {0, 0};
        return false;
    }
    *current = chosen;
    if (chosen.mods == preferred.mods && chosen.vk == preferred.vk) return true;
    // 用的是回退：写回设置，下次启动直接用它
    if (isPause) {
        app->settings.pauseHotkeyMods = chosen.mods;
        app->settings.pauseHotkeyVk = chosen.vk;
    } else if (isPin) {
        app->settings.pinHotkeyMods = chosen.mods;
        app->settings.pinHotkeyVk = chosen.vk;
    } else if (isShot) {
        app->settings.shotHotkeyMods = chosen.mods;
        app->settings.shotHotkeyVk = chosen.vk;
    } else if (board) {
        app->settings.boardHotkeyMods = chosen.mods;
        app->settings.boardHotkeyVk = chosen.vk;
    } else if (video) {
        app->settings.videoHotkeyMods = chosen.mods;
        app->settings.videoHotkeyVk = chosen.vk;
    } else {
        app->settings.hotkeyMods = chosen.mods;
        app->settings.hotkeyVk = chosen.vk;
    }
    saveSettings(app);
    wchar_t wanted[64] = {};
    wchar_t actual[64] = {};
    hotkey::formatText(preferred, wanted, 64);
    hotkey::formatText(chosen, actual, 64);
    // 几个热键都可能换：说明一行一个，接着上一行往下写（换行分开，状态行才知道是几行）
    wchar_t line[160] = {};
    i18n::format(line, 160, i18n::Id::StatusHotkeyFallback, wanted, actual);
    appendNotice(notice, noticeChars, line);
    char log[420] = {};
    char wantedUtf8[64 * 3] = {};
    char actualUtf8[64 * 3] = {};
    WideCharToMultiByte(CP_UTF8, 0, wanted, -1, wantedUtf8, sizeof(wantedUtf8), nullptr, nullptr);
    WideCharToMultiByte(CP_UTF8, 0, actual, -1, actualUtf8, sizeof(actualUtf8), nullptr, nullptr);
    snprintf(log, sizeof(log), "%s hotkey: %s is taken by another program; registered %s instead",
             isPause ? "pause" : isPin ? "pin" : isShot ? "shot" : board ? "board" : video ? "video" : "gif",
             wantedUtf8, actualUtf8);
    util::logPrint(log);
    return true;
}

// 组合的文字转成 UTF-8，进日志用；vk 为 0（没注册上）写 none。
// 永远按英文记（hotkey::formatTextFor(Lang::En, …)）：log.txt 的启动热键行不看界面语言，
// ui_smoke [1] 按 pause=Ctrl+Alt+S 核对
void hotkeyUtf8(const hotkey::Combo& combo, char* out, size_t outChars) {
    if (!combo.vk) {
        snprintf(out, outChars, "none");
        return;
    }
    wchar_t text[64] = {};
    hotkey::formatTextFor(i18n::Lang::En, combo, text, 64);
    WideCharToMultiByte(CP_UTF8, 0, text, -1, out, (int)outChars, nullptr, nullptr);
}

// 启动时注册六个热键，按 GIF、视频、白板、截图、贴图、暂停的顺序：先注册的先占住，后面的回退才不会撞上它
void registerHotkeys(App* app, wchar_t* notice, size_t noticeChars) {
    // 都还没注册，先记成「没有」：Combo 默认构造出来是 Ctrl+Alt+G，App 刚建出来时几个槽都是它。不先清掉的话，
    // registerOneHotkey 避开的「另外几个」里就有还没注册的 Ctrl+Alt+G，GIF 的首选被当成撞上，每次启动都退到
    // Ctrl+Alt+Shift+G 还写回设置。清成 vk 0 之后 buildCandidates 自己跳过它们
    app->hotkey = {0, 0};
    app->videoHotkey = {0, 0};
    app->boardHotkey = {0, 0};
    app->shotHotkey = {0, 0};
    app->pinHotkey = {0, 0};
    app->pauseHotkey = {0, 0};
    registerOneHotkey(app, kHotkeyId, notice, noticeChars);
    registerOneHotkey(app, kVideoHotkeyId, notice, noticeChars);
    registerOneHotkey(app, kBoardHotkeyId, notice, noticeChars);
    registerOneHotkey(app, kShotHotkeyId, notice, noticeChars);
    registerOneHotkey(app, kPinHotkeyId, notice, noticeChars);
    registerOneHotkey(app, kPauseHotkeyId, notice, noticeChars);
    // 启动时记录六个热键实际注册的组合。暂停热键没有反应时，
    // 先核对这份记录，确认程序是否改用了备用组合。
    char gif[64 * 3] = {}, video[64 * 3] = {}, board[64 * 3] = {}, shot[64 * 3] = {}, pin[64 * 3] = {},
         pause[64 * 3] = {};
    hotkeyUtf8(app->hotkey, gif, sizeof(gif));
    hotkeyUtf8(app->videoHotkey, video, sizeof(video));
    hotkeyUtf8(app->boardHotkey, board, sizeof(board));
    hotkeyUtf8(app->shotHotkey, shot, sizeof(shot));
    hotkeyUtf8(app->pinHotkey, pin, sizeof(pin));
    hotkeyUtf8(app->pauseHotkey, pause, sizeof(pause));
    char log[1280] = {};  // 六个组合各按 64 个字符的 UTF-8 最坏留（64 × 3 − 1 ≈ 191 + 固定文字），实际组合
                          // 通常用不满，按理论上限预留容量可以避免截断。
    snprintf(log, sizeof(log), "hotkeys: gif=%s video=%s board=%s shot=%s pin=%s pause=%s", gif, video, board,
             shot, pin, pause);
    util::logPrint(log);
}

// 小窗关掉之后把一个热键注册回去，走启动注册同一条路（registerOneHotkey：回退候选、写回设置、日志）。
// before 是注册之前槽里的组合（vk 为 0 的热键调用方不调这里，注册不回去也不给没设置的热键编回退候选）。
// 首选要是这会儿被别的程序抢了（比如小窗开着的那几秒里），槽换成实际注册上的组合（回退候选），一个都
// 注册不上清成 {0, 0}——都是 registerOneHotkey 自己做的；跟 before 不一样时在 notice 里补一句、
// 返回 true，调用方要重画那一行、刷新托盘和状态行。首选注册成功就什么都不发生（最常见）
bool restoreOneHotkey(App* app, int hotkeyId, const hotkey::Combo& before, wchar_t* notice, size_t noticeChars) {
    const bool video = hotkeyId == kVideoHotkeyId;
    const bool board = hotkeyId == kBoardHotkeyId;
    const bool isShot = hotkeyId == kShotHotkeyId;
    const bool isPin = hotkeyId == kPinHotkeyId;
    const bool isPause = hotkeyId == kPauseHotkeyId;
    if (!registerOneHotkey(app, hotkeyId, notice, noticeChars)) {
        // 一个都注册不上：registerOneHotkey 已把槽清成 {0, 0}，说明一句、记一条日志（回退成功的那条
        // registerOneHotkey 自己记）
        wchar_t wanted[64] = {};
        hotkey::formatText(before, wanted, 64);
        wchar_t line[160] = {};
        i18n::format(line, 160, i18n::Id::StatusHotkeyRestoreFailed, wanted);
        appendNotice(notice, noticeChars, line);
        char wantedUtf8[64 * 3] = {};
        WideCharToMultiByte(CP_UTF8, 0, wanted, -1, wantedUtf8, sizeof(wantedUtf8), nullptr, nullptr);
        char log[320] = {};
        snprintf(log, sizeof(log), "%s hotkey: %s could not be registered back after the hotkey dialog closed",
                 isPause ? "pause" : isPin ? "pin" : isShot ? "shot" : board ? "board" : video ? "video" : "gif",
                 wantedUtf8);
        util::logPrint(log);
    }
    const hotkey::Combo now = isPause ? app->pauseHotkey
                                      : isPin ? app->pinHotkey
                                              : isShot ? app->shotHotkey
                                                       : board ? app->boardHotkey : video ? app->videoHotkey : app->hotkey;
    return now.mods != before.mods || now.vk != before.vk;
}

void toggleBoard(App* app) {
    if (smallDialogOpen(app) || app->state == util::State::Saving) return;
    if (whiteboard::isOpen()) {
        whiteboard::close();
        util::logPrint("whiteboard: closed");
        return;
    }
    whiteboard::Config cfg = {};
    // 设置里记住的：上次的工具 / 颜色 / 粗细、按住的键、工具条的位置（越界的 begin 自己会钳回去）
    cfg.preference.tool = static_cast<board::Tool>(app->settings.boardTool);
    cfg.preference.colorIndex = app->settings.boardColor;
    cfg.preference.widths = widthsFromSettings(app);
    cfg.modifier = app->settings.boardModifier;
    cfg.hasBarPosition = app->settings.boardPositionValid;
    cfg.barX = app->settings.boardX;
    cfg.barY = app->settings.boardY;
    if (!whiteboard::begin(app->window, &cfg)) {
        util::logPrint("whiteboard: open FAILED");
        dialogs::Message msg = dialogs::describe(dialogs::Kind::Error);
        msg.instruction = i18n::tr(i18n::Id::ErrBoardOpenTitle);
        msg.content = i18n::tr(i18n::Id::ErrBoardOpenContent);
        dialogs::show(app->window, msg);
        return;
    }
    util::logPrint("whiteboard: opened");
}

// 白板「复制」「保存」共用的截图：先确定开着的文字框、把欠着的重画做掉，再抄工具条所在那块显示器的整块画面
//（不画指针，白板设计文档 9.1）。失败返回空，原因写进 error。返回的像素到 capture 析构（end）之前有效
const unsigned char* grabBoardScreen(ScreenCapture& capture, int* width, int* height, wchar_t* error,
                                     size_t errorChars) {
    if (error && errorChars) error[0] = 0;
    whiteboard::commitText();
    whiteboard::flushRepaint();
    struct SnapshotGuard {
        ~SnapshotGuard() { whiteboard::endSnapshotExclusion(); }
    };
    const bool switched = whiteboard::beginSnapshotExclusion();
    SnapshotGuard guard;
    if (switched) util::waitCaptureAffinityApplied();
    RECT monitor = {};
    const unsigned char* pixels = nullptr;
    if (whiteboard::monitorRect(&monitor) && capture.begin(monitor, error, errorChars)) {
        pixels = capture.grabWithoutPointer(100);
        if (pixels) {
            *width = capture.width();
            *height = capture.height();
        }
    }
    if (!pixels && error && errorChars && !error[0]) {
        wcsncpy_s(error, errorChars, i18n::tr(i18n::Id::ErrBoardGrabFallback), _TRUNCATE);
    }
    return pixels;
}

// 白板「复制」「保存」失败的原因进日志（10.1：错误文字转成 UTF-8；action 是 copy 或 save）
void logBoardFailure(const char* action, const wchar_t* error) {
    char reason[480] = {};
    WideCharToMultiByte(CP_UTF8, 0, error, -1, reason, sizeof(reason), nullptr, nullptr);
    char log[512] = {};
    snprintf(log, sizeof(log), "board: %s FAILED: %s", action, reason);
    util::logPrint(log);
}

// 白板工具条的「复制为图片」：抄下来的画面放成 24 位的 DIB。失败不弹窗：按钮上写「复制失败」，原因进日志（10.1）
void copyBoardImage(App* app) {
    if (!whiteboard::isOpen() || smallDialogOpen(app) || app->state == util::State::Saving) return;
    ScreenCapture capture;
    int width = 0;
    int height = 0;
    wchar_t error[160] = {};
    const unsigned char* pixels = grabBoardScreen(capture, &width, &height, error, 160);
    const bool copied = pixels && clipboard::copyImage(pixels, width, height, error, 160);
    if (copied) {
        util::logPrint("board: copied the screen as a 24-bit DIB");
    } else {
        logBoardFailure("copy", error);
    }
    whiteboard::setCopyFeedback(copied ? 1 : 2);
}

// 白板「存成 PNG」失败：弹窗说明原因（截不到屏幕 / 写文件失败），工具条按钮上写「保存失败」
void reportBoardSaveFailure(App* app, const wchar_t* instruction, const wchar_t* error) {
    wchar_t content[200] = {};
    // 句末标点按语言给：中文是「。」，英文是「.」
    _snwprintf_s(content, 200, _TRUNCATE, L"%ls%ls", error, i18n::currentMeta().sentenceEnd);
    dialogs::Message msg = dialogs::describe(dialogs::Kind::Error);
    msg.instruction = instruction;
    msg.content = content;
    dialogs::show(app->window, msg);
    whiteboard::setSaveFeedback(2);
}

// 白板工具条的「存成 PNG」（白板设计文档 9.3）：先抄屏幕（对话框还没开），再弹「另存为」，再在界面线程上编码
// 写文件。先写 .tmp、成了再改名是 pngwrite 里做的，中途失败不留半个 PNG。编码放在界面线程上：1920 × 1080 约
// 25 毫秒，3120 × 2080 约 350 毫秒（3.5 量过），界面最多停这么久
void saveBoardImage(App* app) {
    if (!whiteboard::isOpen() || smallDialogOpen(app) || app->state == util::State::Saving) return;
    ScreenCapture capture;
    int width = 0;
    int height = 0;
    wchar_t error[160] = {};
    const unsigned char* pixels = grabBoardScreen(capture, &width, &height, error, 160);
    if (!pixels) {
        logBoardFailure("save", error);
        reportBoardSaveFailure(app, i18n::tr(i18n::Id::ErrBoardGrabTitle), error);
        return;
    }
    SYSTEMTIME now = {};
    GetLocalTime(&now);
    wchar_t name[56] = {};
    _snwprintf_s(name, 56, _TRUNCATE, L"board_%04u%02u%02u_%02u%02u%02u.png", (unsigned)now.wYear,
                 (unsigned)now.wMonth, (unsigned)now.wDay, (unsigned)now.wHour, (unsigned)now.wMinute,
                 (unsigned)now.wSecond);
    wchar_t pngFilter[128] = {};
    buildFilter(pngFilter, i18n::Id::FilterPng, L"*.png");
    const SaveSpec spec = {name, pngFilter, L"png"};
    wchar_t path[MAX_PATH] = {};
    app->boardSaveOpen = true;
    const SaveResult result = askSavePathAs(app, path, MAX_PATH, spec);
    app->boardSaveOpen = false;
    if (result == SaveResult::Cancelled) return;  // 取消就什么都不做
    if (result == SaveResult::ClosedByOther) {
        // 不是用户关的：说明情况，不存（录制的那个另存为也是这么分辨的）
        util::logPrint("board: save dialog was closed by another program (no user input while it was open)");
        dialogs::show(app->window, dialogs::describe(dialogs::Kind::BoardSaveDialogClosed));
        return;
    }
    if (!pngwrite::writePng(pixels, width, height, path, error, 160)) {
        logBoardFailure("save", error);
        reportBoardSaveFailure(app, i18n::tr(i18n::Id::ErrBoardSaveTitle), error);
        return;
    }
    util::logPrint("board: saved as PNG");
    whiteboard::setSaveFeedback(1);
}

// 开始定格截图（大按钮、托盘菜单、全局热键）：入口要求非录制/保存态且无小窗/另存为打开。
// 主窗口、预览窗和播放器只要还在屏幕上，都会一起截进画面。
// 以前是先把预览窗关掉再定格：关掉之后 DWM 还要把窗口淡出两百毫秒左右，紧接着的定格里它成了一个半透明的影子。
// 定格截图保留白板和它的工具条。白板自身的复制、保存仍由 grabBoardScreen 单独排除工具条。
void startShot(App* app) {
    if (blocksScreenshot(app) || !util::actionEnabled(app->state, util::Action::SelectAndRecord)) {
        return;
    }
    updateControls(app);
    if (whiteboard::isOpen()) {
        whiteboard::commitText();
        whiteboard::flushRepaint();
        util::waitCaptureAffinityApplied();  // 等刚落下的笔迹合成到桌面
    }
    whiteboard::Preference pref = {};
    pref.tool = static_cast<board::Tool>(app->settings.boardTool);
    pref.colorIndex = app->settings.boardColor;
    pref.widths = widthsFromSettings(app);
    // 定格的那一瞬不画贴图的阴影（贴图设计文档 5.2）：按热键截图时焦点还在贴图上，而下面这一步先抓屏、
    // 截图窗口才拿到焦点。有贴图重画过就等它上了屏再抓（两次 DwmFlush）
    if (pin::setShadowsSuspended(true)) util::waitCaptureAffinityApplied();
    const HWND owner = dialogOwner(app);
    const bool started = shot::begin(app->window, &pref, app->settings.shotLens,
                                     owner != app->window ? owner : nullptr);
    pin::setShadowsSuspended(false);

    if (!started) {
        showError(app, i18n::tr(i18n::Id::ErrShotOpenTitle), i18n::tr(i18n::Id::ErrShotOpenContent));
        return;
    }
    util::logPrint("shot: started");
}

// 定义在 triggerPin 的前面（贴图热键和截图里的「贴图」出口共用；onShotFinished 在它之前用到）
bool pinLastShot(App* app);

// 定格截图结束回传（shot::kMsgShotFinished，由 shot 在销毁全屏窗口后同步发送）
void onShotFinished(App* app, const shot::Result* res) {
    const bool restoreMain = app->mainWasVisible;
    app->mainWasVisible = false;
    if (res && (res->action == shot::Action::Copy || res->action == shot::Action::Save
                || res->action == shot::Action::Pin)
        && res->bgrx && res->width > 0 && res->height > 0) {
        cacheLastShot(app, res->bgrx, res->width, res->height, res->screen);
    }
    if (res && res->action == shot::Action::Copy && res->bgrx && res->width > 0 && res->height > 0) {
        wchar_t error[160] = {};
        if (clipboard::copyImage(res->bgrx, res->width, res->height, error, 160)) {
            util::logPrint("shot: copied as a 24-bit DIB");
            setStatus(app, i18n::tr(i18n::Id::StatusShotCopied));
        } else {
            logDetail("shot copy FAILED: ", error);
            showError(app, i18n::tr(i18n::Id::ErrShotCopyTitle),
                      error[0] ? error : i18n::tr(i18n::Id::ErrWriteClipboardFallback));
        }
    } else if (res && res->action == shot::Action::Save && res->bgrx && res->width > 0 && res->height > 0) {
        SYSTEMTIME now = {};
        GetLocalTime(&now);
        wchar_t path[MAX_PATH] = {};
        bool havePath = false;
        if (!app->settings.askSavePath) {
            havePath = util::ensureDirectory(app->settings.outputDir) &&
                       util::buildOutputPath(app->settings.outputDir, now, L"png", path, MAX_PATH, L"shot") &&
                       util::canCreateFile(path);
            if (!havePath) {
                util::logPrint("shot auto save: the output directory is not writable; falling back to the save dialog");
            }
        }
        if (!havePath) {
            wchar_t name[56] = {};
            _snwprintf_s(name, 56, _TRUNCATE, L"shot_%04u%02u%02u_%02u%02u%02u.png", (unsigned)now.wYear,
                         (unsigned)now.wMonth, (unsigned)now.wDay, (unsigned)now.wHour, (unsigned)now.wMinute,
                         (unsigned)now.wSecond);
            wchar_t pngFilter[128] = {};
            buildFilter(pngFilter, i18n::Id::FilterPng, L"*.png");
            const SaveSpec spec = {name, pngFilter, L"png"};
            app->shotSaveOpen = true;
            const SaveResult sr = askSavePathAs(app, path, MAX_PATH, spec);
            app->shotSaveOpen = false;
            if (sr == SaveResult::Saved) {
                havePath = true;
            } else if (sr == SaveResult::ClosedByOther) {
                util::logPrint("shot: save dialog was closed by another program (no user input while it was open)");
                dialogs::show(dialogOwner(app), dialogs::describe(dialogs::Kind::BoardSaveDialogClosed));
            }
        }
        if (havePath) {
            wchar_t error[160] = {};
            if (pngwrite::writePng(res->bgrx, res->width, res->height, path, error, 160)) {
                char utf8[MAX_PATH * 3] = {};
                char log[MAX_PATH * 3 + 64] = {};
                WideCharToMultiByte(CP_UTF8, 0, path, -1, utf8, sizeof(utf8), nullptr, nullptr);
                snprintf(log, sizeof(log), "shot saved: %s (%llu bytes)", utf8, fileSizeOf(path));
                util::logPrint(log);
                if (app->settings.autoCopy) {
                    wchar_t copyErr[160] = {};
                    if (!clipboard::copyImage(res->bgrx, res->width, res->height, copyErr, 160)) {
                        logDetail("shot auto copy FAILED: ", copyErr);
                    }
                }
                setStatus(app, i18n::tr(i18n::Id::StatusShotSaved));
            } else {
                logDetail("shot save FAILED: ", error);
                showError(app, i18n::tr(i18n::Id::ErrShotSaveTitle),
                          error[0] ? error : i18n::tr(i18n::Id::ErrWritePngFallback));
            }
        }
    } else if (res && res->action == shot::Action::Pin && res->bgrx && res->width > 0 && res->height > 0) {
        // 「贴图」的出口：贴图开在截图原来的位置、原大小
        // ——cacheLastShot 每换一张加一次编号，所以连按几次开的是几张新的。不动剪贴板，「生成后复制到剪贴板」
        // 这个设置对它不起作用
        if (pinLastShot(app)) {
            setStatus(app, i18n::tr(i18n::Id::StatusShotPinned));
        }
    }
    updateControls(app);
    if (restoreMain && !IsWindowVisible(app->window)) {
        showMain(app);
    }
}

// 把缓存的最后一张截图贴出来（拼 Placement、调 pin::show；开不出来弹「贴图打不开」）。
// 贴图热键（triggerPin）和截图里的「贴图」操作（onShotFinished）共用此函数。
// 调用方保证 lastShotBits 有效，lastShotId 对应要贴的截图。返回是否贴图成功。
bool pinLastShot(App* app) {
    whiteboard::Preference pref = {};
    pref.tool = static_cast<board::Tool>(app->settings.boardTool);
    pref.colorIndex = app->settings.boardColor;
    pref.widths = widthsFromSettings(app);
    pin::Placement placement = {};
    placement.screen = app->lastShotScreen;
    placement.adjusted = app->lastShotPlaced;
    placement.topLeft = app->lastShotTopLeft;
    placement.scalePercent = app->lastShotScale;
    if (!pin::show(app->window, app->lastShotBits, app->lastShotW, app->lastShotH, placement, app->lastShotId,
                   &pref)) {
        showError(app, i18n::tr(i18n::Id::ErrPinOpenTitle), i18n::tr(i18n::Id::ErrPinOpenContent));
        return false;
    }
    util::logPrint("pin: opened");
    return true;
}

// 贴图与重开上一次（Alt+F3 / 托盘菜单「贴图」）：
// 上一次是截图 → 新开一张无边框永远置顶的贴图窗，开在截图时的位置、原大小（用户拖动 / 缩放过这张截图的话，
// 开在放下的位置、按那时的缩放）；这一张已经贴着就不重复贴。别的贴图不动，可以同时贴很多张；
// 上一次是 GIF / 视频 → 重开对应的预览窗 / 播放器（已开着则忽略）
void triggerPin(App* app) {
    if (smallDialogOpen(app)) return;
    if (app->state != util::State::Idle && app->state != util::State::Preview) return;
    if (app->lastWasShot && app->lastShotBits && app->lastShotW > 0 && app->lastShotH > 0) {
        if (pin::isShowing(app->lastShotId)) return;  // 最后一张截图已经贴着（设计文档 4.1）
        pinLastShot(app);
        return;
    }
    if (app->preview != nullptr) return;
    showLastPreview(app);
}

// 贴图报「用户把我放到了这里」（pin::kMsgPinPlaced）：只认最后那张截图的（按编号），和像素缓存在一起。
// 换了新截图，cacheLastShot 会把它清掉
void onPinPlaced(App* app, int id, const pin::Placed* placed) {
    if (!placed || !app->lastWasShot || id != app->lastShotId) return;
    app->lastShotPlaced = true;
    app->lastShotTopLeft = placed->topLeft;
    app->lastShotScale = placed->scalePercent;
}

// 贴图窗导出回传（pin::kMsgPinExport，贴图窗保持打开）：复制为图片或按主窗口设置保存 PNG
void onPinExport(App* app, const pin::ExportResult* res) {
    if (!res || !res->bgrx || res->width <= 0 || res->height <= 0) return;
    if (res->action == pin::ExportAction::Copy) {
        wchar_t error[160] = {};
        if (clipboard::copyImage(res->bgrx, res->width, res->height, error, 160)) {
            util::logPrint("pin: copied as a 24-bit DIB");
            setStatus(app, i18n::tr(i18n::Id::StatusPinCopied));
        } else {
            logDetail("pin copy FAILED: ", error);
            showError(app, i18n::tr(i18n::Id::ErrPinCopyTitle),
                      error[0] ? error : i18n::tr(i18n::Id::ErrWriteClipboardFallback));
        }
        return;
    }
    if (res->action == pin::ExportAction::Save) {
        if (app->shotSaveOpen) return;
        SYSTEMTIME now = {};
        GetLocalTime(&now);
        wchar_t path[MAX_PATH] = {};
        bool havePath = false;
        if (!app->settings.askSavePath) {
            havePath = util::ensureDirectory(app->settings.outputDir) &&
                       util::buildOutputPath(app->settings.outputDir, now, L"png", path, MAX_PATH, L"shot") &&
                       util::canCreateFile(path);
            if (!havePath) {
                util::logPrint("pin auto save: the output directory is not writable; falling back to the save dialog");
            }
        }
        if (!havePath) {
            wchar_t name[56] = {};
            _snwprintf_s(name, 56, _TRUNCATE, L"shot_%04u%02u%02u_%02u%02u%02u.png", (unsigned)now.wYear,
                         (unsigned)now.wMonth, (unsigned)now.wDay, (unsigned)now.wHour, (unsigned)now.wMinute,
                         (unsigned)now.wSecond);
            wchar_t pngFilter[128] = {};
            buildFilter(pngFilter, i18n::Id::FilterPng, L"*.png");
            const SaveSpec spec = {name, pngFilter, L"png"};
            app->shotSaveOpen = true;
            const SaveResult sr = askSavePathAs(app, path, MAX_PATH, spec);
            app->shotSaveOpen = false;
            if (sr == SaveResult::Saved) {
                havePath = true;
            } else if (sr == SaveResult::ClosedByOther) {
                util::logPrint("pin: save dialog was closed by another program (no user input while it was open)");
                dialogs::show(dialogOwner(app), dialogs::describe(dialogs::Kind::BoardSaveDialogClosed));
            }
        }
        if (havePath) {
            wchar_t error[160] = {};
            if (pngwrite::writePng(res->bgrx, res->width, res->height, path, error, 160)) {
                char utf8[MAX_PATH * 3] = {};
                char log[MAX_PATH * 3 + 64] = {};
                WideCharToMultiByte(CP_UTF8, 0, path, -1, utf8, sizeof(utf8), nullptr, nullptr);
                snprintf(log, sizeof(log), "pin saved: %s (%llu bytes)", utf8, fileSizeOf(path));
                util::logPrint(log);
                if (app->settings.autoCopy) {
                    wchar_t copyErr[160] = {};
                    if (!clipboard::copyImage(res->bgrx, res->width, res->height, copyErr, 160)) {
                        logDetail("pin auto copy FAILED: ", copyErr);
                    }
                }
                setStatus(app, i18n::tr(i18n::Id::StatusPinSaved));
            } else {
                logDetail("pin save FAILED: ", error);
                showError(app, i18n::tr(i18n::Id::ErrPinSaveTitle),
                          error[0] ? error : i18n::tr(i18n::Id::ErrWritePngFallback));
            }
        }
    }
}

// 按下热键时该做什么，取决于现在的状态（设计文档 6.2）。两种热键行为一样：
// 流程进行中都是「结束」，差别只在流程还没开始时带着哪一种类型打开选区器
void onHotkey(App* app, util::Kind kind) {
    switch (util::hotkeyAction(app->state)) {
        case util::HotkeyAction::OpenSelector: beginSelection(app, kind); break;
        case util::HotkeyAction::CancelSelector: selector::cancel(); break;
        case util::HotkeyAction::CancelCountdown: cancelCountdown(app); break;
        case util::HotkeyAction::StopRecording: stopRecording(app); break;
        case util::HotkeyAction::None: break;  // 编码中、等待另存为、失败待重试
    }
}

// 暂停热键：只在录制中（暂停）和暂停中（继续）起作用，其余状态什么都不做、也不提示（设计 5.1）
void onPauseHotkey(App* app) {
    const util::PauseHotkeyAction action = util::pauseHotkeyAction(app->state);
    // 每次触发留档：状态记数值（util::State 枚举的顺序：0 空闲、3 录制中、4 已暂停…），动作记文字。
    // 暂停热键没有反应时，可对照启动时记录的注册组合，
    // 判断程序是否收到按键，以及当前状态是否允许暂停。
    char log[96] = {};
    snprintf(log, sizeof(log), "pause hotkey: fired in state %d, action %s", (int)app->state,
             action == util::PauseHotkeyAction::Pause ? "pause"
                                                      : action == util::PauseHotkeyAction::Resume ? "resume" : "none");
    util::logPrint(log);
    switch (action) {
        case util::PauseHotkeyAction::Pause:
        case util::PauseHotkeyAction::Resume:
            pauseOrResume(app);
            break;
        case util::PauseHotkeyAction::None:
            break;
    }
}

// 热键那一行的「更改…」要动主窗口注册的热键：小窗不认识主窗口（也不知道改的是哪一个），
// 通过这三个回调来做。注销时六个都注销（小窗开着的时候六个热键都不响应，用户才能在小窗里按下现在的组合）；
// 注册按 editingHotkeyId 进对应的槽；恢复时把六个现在的组合都注册回去
void releaseHotkey(void* context) {
    App* app = (App*)context;
    hotkey::unregister(app->window, kHotkeyId);
    hotkey::unregister(app->window, kVideoHotkeyId);
    hotkey::unregister(app->window, kBoardHotkeyId);
    hotkey::unregister(app->window, kShotHotkeyId);
    hotkey::unregister(app->window, kPinHotkeyId);
    hotkey::unregister(app->window, kPauseHotkeyId);
}

bool registerHotkeyCombo(void* context, const hotkey::Combo& wanted) {
    App* app = (App*)context;
    if (app->editingHotkeyId != kHotkeyId && app->hotkey.vk &&
        wanted.mods == app->hotkey.mods && wanted.vk == app->hotkey.vk) {
        return false;
    }
    if (app->editingHotkeyId != kVideoHotkeyId && app->videoHotkey.vk &&
        wanted.mods == app->videoHotkey.mods && wanted.vk == app->videoHotkey.vk) {
        return false;
    }
    if (app->editingHotkeyId != kBoardHotkeyId && app->boardHotkey.vk &&
        wanted.mods == app->boardHotkey.mods && wanted.vk == app->boardHotkey.vk) {
        return false;
    }
    if (app->editingHotkeyId != kShotHotkeyId && app->shotHotkey.vk &&
        wanted.mods == app->shotHotkey.mods && wanted.vk == app->shotHotkey.vk) {
        return false;
    }
    if (app->editingHotkeyId != kPinHotkeyId && app->pinHotkey.vk &&
        wanted.mods == app->pinHotkey.mods && wanted.vk == app->pinHotkey.vk) {
        return false;
    }
    if (app->editingHotkeyId != kPauseHotkeyId && app->pauseHotkey.vk &&
        wanted.mods == app->pauseHotkey.mods && wanted.vk == app->pauseHotkey.vk) {
        return false;
    }
    return hotkey::registerFirst(app->window, app->editingHotkeyId, &wanted, 1, nullptr);
}

void restoreHotkey(void* context) {
    App* app = (App*)context;
    // 六个热键注册回去，走启动注册那条路（restoreOneHotkey → registerOneHotkey）：不看结果的话，
    // 哪个首选这会儿被别的程序抢了（小窗开着的那几秒里），界面照旧显示着、热键实际没注册上，
    // 按了没反应也没有提示。有变动的行重画；空闲时托盘提示和状态行跟着说，别的状态里状态行
    // 由流程自己管（录制中每 250 毫秒由定时器重写，写了也会被盖掉）
    const hotkey::Combo before[6] = {app->hotkey, app->videoHotkey, app->boardHotkey,
                                     app->shotHotkey, app->pinHotkey, app->pauseHotkey};
    wchar_t notice[512] = {};
    bool changed = false;
    if (before[0].vk) changed |= restoreOneHotkey(app, kHotkeyId, before[0], notice, 512);
    if (before[1].vk) changed |= restoreOneHotkey(app, kVideoHotkeyId, before[1], notice, 512);
    if (before[2].vk) changed |= restoreOneHotkey(app, kBoardHotkeyId, before[2], notice, 512);
    if (before[3].vk) changed |= restoreOneHotkey(app, kShotHotkeyId, before[3], notice, 512);
    if (before[4].vk) changed |= restoreOneHotkey(app, kPinHotkeyId, before[4], notice, 512);
    if (before[5].vk) changed |= restoreOneHotkey(app, kPauseHotkeyId, before[5], notice, 512);
    if (!changed) return;
    updateHotkeyRow(app, kHotkeyId);
    updateHotkeyRow(app, kVideoHotkeyId);
    updateHotkeyRow(app, kBoardHotkeyId);
    updateHotkeyRow(app, kShotHotkeyId);
    updateHotkeyRow(app, kPinHotkeyId);
    updateHotkeyRow(app, kPauseHotkeyId);
    if (app->state != util::State::Idle) return;
    updateIdleTray(app);
    updateIdleStatus(app);
    if (notice[0]) setStatus(app, notice);  // 和启动时一样：说明盖过空闲那句
}

// 热键那一行的「更改…」（六个热键行都走这里）：在「更改热键」小窗里按了「保存」才换热键，取消、关窗什么都不改。
// hotkeyId 是 kHotkeyId / kVideoHotkeyId / kBoardHotkeyId / kShotHotkeyId / kPinHotkeyId / kPauseHotkeyId
void changeHotkey(App* app, int hotkeyId) {
    if (smallDialogOpen(app)) return;  // 小窗已经开着了（它不挡住主窗口）：不叠开第二个
    const bool video = hotkeyId == kVideoHotkeyId;
    const bool board = hotkeyId == kBoardHotkeyId;
    const bool isShot = hotkeyId == kShotHotkeyId;
    const bool isPin = hotkeyId == kPinHotkeyId;
    const bool isPause = hotkeyId == kPauseHotkeyId;
    app->editingHotkeyId = hotkeyId;
    const hotkey::Combo current = isPause ? app->pauseHotkey
                                          : isPin ? app->pinHotkey
                                                  : isShot ? app->shotHotkey
                                                           : board ? app->boardHotkey : video ? app->videoHotkey : app->hotkey;
    // 另外五个热键和它们的名字：新组合和其中任何一个相同都不能保存（没注册上的 vk 为 0，小窗不拦）
    hotkeydlg::Other others[5] = {};
    int otherCount = 0;
    if (hotkeyId != kHotkeyId) others[otherCount++] = {app->hotkey, i18n::tr(i18n::Id::HotkeyNameGif)};
    if (hotkeyId != kVideoHotkeyId) others[otherCount++] = {app->videoHotkey, i18n::tr(i18n::Id::HotkeyNameVideo)};
    if (hotkeyId != kBoardHotkeyId) others[otherCount++] = {app->boardHotkey, i18n::tr(i18n::Id::HotkeyNameBoard)};
    if (hotkeyId != kShotHotkeyId) others[otherCount++] = {app->shotHotkey, i18n::tr(i18n::Id::HotkeyNameShot)};
    if (hotkeyId != kPinHotkeyId) others[otherCount++] = {app->pinHotkey, i18n::tr(i18n::Id::HotkeyNamePin)};
    if (hotkeyId != kPauseHotkeyId) others[otherCount++] = {app->pauseHotkey, i18n::tr(i18n::Id::HotkeyNamePause)};
    const hotkeydlg::Host host = {app, &releaseHotkey, &registerHotkeyCombo, &restoreHotkey};
    hotkeydlg::Outcome outcome;
    // 六个编号是 1 到 6（app.h），标题按它取
    static const i18n::Id kTitleIds[6] = {i18n::Id::HotkeyTitleGif, i18n::Id::HotkeyTitleVideo,
                                          i18n::Id::HotkeyTitleBoard, i18n::Id::HotkeyTitleShot,
                                          i18n::Id::HotkeyTitlePin, i18n::Id::HotkeyTitlePause};
    app->changingHotkey = true;  // 小窗开着的时候不开始选区
    const bool opened =
        hotkeydlg::run(app->window, current, host, &outcome, i18n::tr(kTitleIds[hotkeyId - 1]), others, otherCount);
    app->changingHotkey = false;
    if (!opened || !outcome.applied) return;  // 没开成：原来的热键已经注册回去
    if (isPause) {
        app->pauseHotkey = outcome.hotkey;
        app->settings.pauseHotkeyMods = outcome.hotkey.mods;
        app->settings.pauseHotkeyVk = outcome.hotkey.vk;
    } else if (isPin) {
        app->pinHotkey = outcome.hotkey;
        app->settings.pinHotkeyMods = outcome.hotkey.mods;
        app->settings.pinHotkeyVk = outcome.hotkey.vk;
    } else if (isShot) {
        app->shotHotkey = outcome.hotkey;
        app->settings.shotHotkeyMods = outcome.hotkey.mods;
        app->settings.shotHotkeyVk = outcome.hotkey.vk;
    } else if (board) {
        app->boardHotkey = outcome.hotkey;
        app->settings.boardHotkeyMods = outcome.hotkey.mods;
        app->settings.boardHotkeyVk = outcome.hotkey.vk;
    } else if (video) {
        app->videoHotkey = outcome.hotkey;
        app->settings.videoHotkeyMods = outcome.hotkey.mods;
        app->settings.videoHotkeyVk = outcome.hotkey.vk;
    } else {
        app->hotkey = outcome.hotkey;
        app->settings.hotkeyMods = outcome.hotkey.mods;
        app->settings.hotkeyVk = outcome.hotkey.vk;
    }
    // 另外五个重新注册回去（小窗保存时不调 restore）。也走启动注册那条路（restoreOneHotkey：回退候选、
    // 写回设置、日志）：首选被抢了槽换成实际注册上的组合，一个都注册不上清成「没有」。编辑的那个已经
    // 注册上新的了（registerHotkeyCombo），别的热键的回退候选避开它
    const hotkey::Combo before[6] = {app->hotkey, app->videoHotkey, app->boardHotkey,
                                     app->shotHotkey, app->pinHotkey, app->pauseHotkey};
    wchar_t notice[512] = {};
    bool changed = false;
    if (hotkeyId != kHotkeyId && before[0].vk) changed |= restoreOneHotkey(app, kHotkeyId, before[0], notice, 512);
    if (hotkeyId != kVideoHotkeyId && before[1].vk) {
        changed |= restoreOneHotkey(app, kVideoHotkeyId, before[1], notice, 512);
    }
    if (hotkeyId != kBoardHotkeyId && before[2].vk) {
        changed |= restoreOneHotkey(app, kBoardHotkeyId, before[2], notice, 512);
    }
    if (hotkeyId != kShotHotkeyId && before[3].vk) {
        changed |= restoreOneHotkey(app, kShotHotkeyId, before[3], notice, 512);
    }
    if (hotkeyId != kPinHotkeyId && before[4].vk) {
        changed |= restoreOneHotkey(app, kPinHotkeyId, before[4], notice, 512);
    }
    if (hotkeyId != kPauseHotkeyId && before[5].vk) {
        changed |= restoreOneHotkey(app, kPauseHotkeyId, before[5], notice, 512);
    }
    saveSettings(app);
    updateHotkeyRow(app, hotkeyId);  // 键帽、大按钮上的热键文字
    if (changed) {
        updateHotkeyRow(app, kHotkeyId);
        updateHotkeyRow(app, kVideoHotkeyId);
        updateHotkeyRow(app, kBoardHotkeyId);
        updateHotkeyRow(app, kShotHotkeyId);
        updateHotkeyRow(app, kPinHotkeyId);
        updateHotkeyRow(app, kPauseHotkeyId);
    }
    // 说明只在空闲状态刷（restoreHotkey 同款）：录制中开着小窗改完热键、恰好有恢复说明时，
    // 不把「● 录制中…」盖掉（盖了也会被流程的定时器马上写回来，闪一下）
    if (app->state != util::State::Idle) return;
    updateIdleTray(app);
    updateIdleStatus(app);
    if (changed && notice[0]) setStatus(app, notice);  // 和启动时一样：说明盖过空闲那句
}

// 画质那一行的「高级…」：打开「视频高级设置」小窗（样式同「更改热键」小窗），按「保存」才改四个值。
// 小窗里先填的是现在生效的码率（videoRateFor：某一档预设换算出来的，或者「自定义」存的三个数）。
// 保存的时候三个数里改过任何一个，画质就变成「自定义」（手动改过就不再跟着预设走），分段按钮全部弹起、显示小字；
// 只换「编码器」不动画质（编码器和预设无关，设计 5.1）
void changeAdvanced(App* app) {
    if (smallDialogOpen(app)) return;  // 小窗已经开着了：不叠开第二个
    // 换算要一个画面尺寸——设置时选区还不知道，用上一次录制的选区按视频的缩放折算；还没录过就用主显示器
    RECT area = app->region;
    if (area.right <= area.left || area.bottom <= area.top) {
        area = RECT{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    }
    int width = 0;
    int height = 0;
    util::videoSize(area.right - area.left, area.bottom - area.top, app->settings.videoPercent, &width, &height);
    advancedlg::Values current = advancedlg::prefill(videoRateFor(app, width, height, app->settings.videoFps));
    current.softwareEncoder = app->settings.videoSoftwareEncoder;
    advancedlg::Outcome outcome;
    app->advancedOpen = true;  // 小窗开着的时候不开始选区（它不挡住主窗口，热键也照常拦）
    const bool opened = advancedlg::run(app->window, current, &outcome);
    app->advancedOpen = false;
    if (!opened || !outcome.applied) return;  // 取消、关窗什么都不改
    const advancedlg::Values& values = outcome.values;
    const bool numbersChanged = values.bitrateKbps != current.bitrateKbps ||
                                values.maxBitrateKbps != current.maxBitrateKbps ||
                                values.gopSeconds != current.gopSeconds;
    if (numbersChanged) {
        app->settings.videoBitrateKbps = values.bitrateKbps;
        app->settings.videoMaxBitrateKbps = values.maxBitrateKbps;
        app->settings.videoGopSeconds = values.gopSeconds;
        app->settings.videoQuality = util::kQualityCustom;
    }
    app->settings.videoSoftwareEncoder = values.softwareEncoder;
    saveSettings(app);
    updateQualityRow(app);
}

// 「声音」那一行的「设备…」：打开「声音设备」小窗，按「保存」才改两个设备编号（「录视频的声音」设计文档 5.2）
void changeAudioDevices(App* app) {
    if (smallDialogOpen(app)) return;  // 小窗已经开着了：不叠开第二个
    audiodevdlg::Outcome outcome;
    app->audioDevicesOpen = true;  // 小窗开着的时候不开始选区（它不挡住主窗口，热键也照常拦）
    const bool opened =
        audiodevdlg::run(app->window, app->settings.audioMicId, app->settings.audioOutputId, &outcome);
    app->audioDevicesOpen = false;
    if (!opened || !outcome.applied) return;  // 取消、关窗什么都不改
    wcsncpy_s(app->settings.audioMicId, outcome.microphoneId, _TRUNCATE);
    wcsncpy_s(app->settings.audioOutputId, outcome.outputId, _TRUNCATE);
    saveSettings(app);
}

// 「保存到」的「更改…」：选保存目录。选了就立刻保存
void browseOutputDirectory(App* app) {
    wchar_t directory[MAX_PATH] = {};
    if (!dialogs::pickFolder(app->window, app->settings.outputDir, directory, MAX_PATH)) return;
    wcsncpy_s(app->settings.outputDir, directory, _TRUNCATE);
    app->saveDirectory[0] = 0;
    if (_snwprintf_s(app->saveDirectory, MAX_PATH, _TRUNCATE, L"%ls\\", directory) < 0) {
        app->saveDirectory[0] = 0;
    }
    SetWindowTextW(app->outputDirEdit, directory);
    saveSettings(app);
}

// ---- 命令与窗口过程 ----

// 分段按钮的命令 ID 对应的帧率 / 缩放。不是这些 ID 时返回 false
bool frameRateFor(int id, int* fps) {
    for (int i = 0; i < 4; ++i) {
        if (kFpsCommandIds[i] == id) {
            *fps = kFrameRateChoices[i];
            return true;
        }
    }
    return false;
}

bool scaleFor(int id, int* percent) {
    for (int i = 0; i < 3; ++i) {
        if (kScaleCommandIds[i] == id) {
            *percent = kScaleChoices[i];
            return true;
        }
    }
    return false;
}

bool videoFrameRateFor(int id, int* fps) {
    for (int i = 0; i < 4; ++i) {
        if (kVideoFpsCommandIds[i] == id) {
            *fps = kVideoFrameRateChoices[i];
            return true;
        }
    }
    return false;
}

bool videoScaleFor(int id, int* percent) {
    for (int i = 0; i < 3; ++i) {
        if (kVideoScaleCommandIds[i] == id) {
            *percent = kVideoScaleChoices[i];
            return true;
        }
    }
    return false;
}

bool qualityFor(int id, int* quality) {
    for (int i = 0; i < 4; ++i) {
        if (kQualityCommandIds[i] == id) {
            *quality = kQualityChoices[i];
            return true;
        }
    }
    return false;
}

bool boardModifierFor(int id, int* value) {
    for (int i = 0; i < 3; ++i) {
        if (kBoardModifierCommandIds[i] == id) {
            *value = i;
            return true;
        }
    }
    return false;
}

// 主窗口的 WM_COMMAND：自己的控件，以及托盘、录制条、预览转发来的命令
void onCommand(App* app, int id, int notification, HWND control) {
    if (app->infoDialogOpen) return;
    int value = 0;
    if (notification == BN_CLICKED && frameRateFor(id, &value)) {
        // 点了分段按钮的选项：选项自己已经换过去了，这里记下值并保存
        app->settings.fps = value;
        saveSettings(app);
        return;
    }
    if (notification == BN_CLICKED && scaleFor(id, &value)) {
        app->settings.percent = value;
        saveSettings(app);
        return;
    }
    if (notification == BN_CLICKED && videoFrameRateFor(id, &value)) {
        app->settings.videoFps = value;
        saveSettings(app);
        return;
    }
    if (notification == BN_CLICKED && videoScaleFor(id, &value)) {
        app->settings.videoPercent = value;
        saveSettings(app);
        return;
    }
    if (notification == BN_CLICKED && qualityFor(id, &value)) {
        // 点了某一档画质：记下值并保存（设置里的取值就是 1–4）；勾选状态由分段按钮自己换
        app->settings.videoQuality = value;
        saveSettings(app);
        updateQualityRow(app);
        return;
    }
    if (notification == BN_CLICKED && boardModifierFor(id, &value)) {
        // 画图时按住哪一个键：记下值并保存；白板开着的话立刻换
        app->settings.boardModifier = value;
        saveSettings(app);
        whiteboard::setModifier(value);
        return;
    }
    switch (id) {
        case CmdChangeHotkey:
            if (notification == BN_CLICKED) changeHotkey(app, kHotkeyId);
            return;
        case CmdVideoAdvanced:
            if (notification == BN_CLICKED) changeAdvanced(app);
            return;
        case CmdAudioSystem:
            if (notification == BN_CLICKED) {
                app->settings.audioSystem = SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED;
                saveSettings(app);
            }
            return;
        case CmdAudioMicrophone:
            if (notification == BN_CLICKED) {
                app->settings.audioMicrophone = SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED;
                saveSettings(app);
            }
            return;
        case CmdAudioDevices:
            if (notification == BN_CLICKED) changeAudioDevices(app);
            return;
        case CmdChangeVideoHotkey:
            if (notification == BN_CLICKED) changeHotkey(app, kVideoHotkeyId);
            return;
        case CmdShotHotkey: if (notification == BN_CLICKED) changeHotkey(app, kShotHotkeyId); return;
        case CmdBoardHotkey: if (notification == BN_CLICKED) changeHotkey(app, kBoardHotkeyId); return;
        case CmdPinHotkey: if (notification == BN_CLICKED) changeHotkey(app, kPinHotkeyId); return;
        case CmdRecordVideo: beginSelection(app, util::Kind::Video); return;
        case CmdShot:
        case CmdTrayShot: startShot(app); return;
        case CmdTrayPin: triggerPin(app); return;
        // 标签条：只换页，不动别的
        case CmdTabVideo: setPage(app, util::Page::Video, true); return;
        case CmdTabGif: setPage(app, util::Page::Gif, true); return;
        case CmdTabCommon: setPage(app, util::Page::Common, true); return;
        case CmdBrowseDir:
            if (notification == BN_CLICKED) browseOutputDirectory(app);
            return;
        case CmdAutoCopy:
            if (notification == BN_CLICKED) {
                app->settings.autoCopy = SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED;
                saveSettings(app);
            }
            return;
        case CmdAskSavePath:
            if (notification == BN_CLICKED) {
                app->settings.askSavePath = SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED;
                saveSettings(app);
            }
            return;
        case CmdAutostart:
            if (notification == BN_CLICKED) {
                const bool want = SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED;
                wchar_t error[160] = {};
                if (!startup::setEnabled(want, error, 160)) {
                    SendMessageW(control, BM_SETCHECK, want ? BST_UNCHECKED : BST_CHECKED, 0);
                    InvalidateRect(control, nullptr, FALSE);
                    showError(app, want ? i18n::tr(i18n::Id::ErrAutostartEnableTitle)
                                        : i18n::tr(i18n::Id::ErrAutostartDisableTitle),
                              error[0] ? error : i18n::tr(i18n::Id::ErrAutostartFallback));
                }
            }
            return;
        case CmdRecordPointer:
            if (notification == BN_CLICKED) {
                app->settings.recordPointer = SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED;
                saveSettings(app);
                updateControls(app);  // 「高亮圈」「指针放大」跟着变灰或恢复（设计 5.5）
            }
            return;
        case CmdClickHighlight:
            if (notification == BN_CLICKED) {
                app->settings.clickHighlight = SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED;
                saveSettings(app);
            }
            return;
        case CmdPointerHalo:
            if (notification == BN_CLICKED) {
                app->settings.pointerHalo = SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED;
                saveSettings(app);
            }
            return;
        case CmdPointerScale:
            if (notification == BN_CLICKED) {
                app->settings.pointerScale = SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED ? 200 : 100;
                saveSettings(app);
            }
            return;
        case CmdKeyDisplay:
            if (notification == BN_CLICKED) {
                app->settings.keyDisplay = SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED;
                saveSettings(app);
            }
            return;
        case CmdShotLens:
            if (notification == BN_CLICKED) {
                app->settings.shotLens = SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED;
                saveSettings(app);
            }
            return;
        case CmdLanguage:
            // 「语言」下拉框选完（CBN_SELCHANGE，notification 是 WM_COMMAND 带来的通知码）：只在能开始
            // 录制的状态（空闲、预览）换——设置类的控件流程里是灰的，正常点不到；换了立刻全界面生效并写进设置
            if (notification == CBN_SELCHANGE &&
                util::actionEnabled(app->state, util::Action::SelectAndRecord)) {
                const int sel = (int)SendMessageW(app->languageCombo, CB_GETCURSEL, 0, 0);
                if (sel >= 0 && sel < i18n::languageCount() && (i18n::Lang)sel != i18n::language()) {
                    const i18n::Lang next = (i18n::Lang)sel;
                    i18n::setLanguage(next);
                    strcpy_s(app->settings.language, sizeof(app->settings.language), i18n::meta(next).code);
                    saveSettings(app);
                    refreshLanguage(app);
                }
            }
            return;
        case CmdPauseHotkey: if (notification == BN_CLICKED) changeHotkey(app, kPauseHotkeyId); return;
        case CmdSelectAndRecord:
        case CmdTrayRecord: beginSelection(app, util::Kind::Gif); return;
        case CmdTrayRecordVideo: beginSelection(app, util::Kind::Video); return;
        case CmdStop:
        case CmdHudStop: stopRecording(app); return;
        case CmdHudPause: pauseOrResume(app); return;
        case CmdHudDiscard:  // 录制条把「连点两次」处理完了才发过来
            if (app->state == util::State::Failed) {
                discardFailed(app);
            } else {
                discardRecording(app);
            }
            return;
        case CmdHudRetry: startRetry(app); return;
        case CmdTrayOpen: showMain(app); return;
        case CmdTrayAbout:
        case CmdTrayLicenses:
            if (!smallDialogOpen(app) && util::actionEnabled(app->state, util::Action::SelectAndRecord)) {
                app->infoDialogOpen = true;
                if (id == CmdTrayAbout)
                    dialogs::showAbout(app->window);
                else
                    dialogs::showLicenses(app->window);
                app->infoDialogOpen = false;
            }
            return;
        case CmdTrayExit: requestExit(app); return;
        case CmdOpenFolder:
        case CmdTrayOpenFolder:
        case CmdPreviewOpenFolder: openFolder(app); return;
        case CmdPreviewLast: showLastPreview(app); return;
        case CmdTrayCopy: copyLast(app, false); return;
        case CmdPreviewCopy: copyLast(app, true); return;
        case CmdPreviewReRecord: reRecord(app); return;
        case CmdBoardToggle: toggleBoard(app); return;
        case CmdBoardCopy: copyBoardImage(app); return;
        case CmdBoardSave: saveBoardImage(app); return;
        default: return;
    }
}

LRESULT CALLBACK windowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    App* app = appOf(hwnd);
    // 资源管理器重启过（消息的编号是系统动态分配的，不能当 case 用）：托盘图标要重新加上
    if (app && g_taskbarCreated && msg == g_taskbarCreated) {
        tray::readd(app->tray);
        return 0;
    }
    switch (msg) {
        case WM_NCCREATE: {
            app = (App*)((CREATESTRUCTW*)lParam)->lpCreateParams;
            app->window = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)app);
            return DefWindowProcW(hwnd, msg, wParam, lParam);
        }
        case WM_CREATE: {
            wchar_t notice[1024] = {};  // 保存的热键被占用时说明实际用上的组合，六种热键一行一个
            registerHotkeys(app, notice, 1024);
            // 保存目录太长（拼上结尾的反斜杠放不下）时留空：另存为从对话框默认的目录开始
            app->saveDirectory[0] = 0;
            if (_snwprintf_s(app->saveDirectory, MAX_PATH, _TRUNCATE, L"%ls\\", app->settings.outputDir) < 0) {
                app->saveDirectory[0] = 0;
            }
            // 常规启动时（未传 --settings）若已开启开机自启，自动同步快捷方式指向当前 exe 路径
            if (!app->customSettings) startup::syncPathIfEnabled();
            createFont(app);
            createControls(app);
            applyFont(app);
            // 探测拿一个一次性的小窗口做，不动主窗口：它这时还没显示，而 SetWindowDisplayAffinity 不能对藏着的窗口调
            // （见 setMainCaptureExcluded）
            app->captureExcluded = util::captureExclusionSupported();
            app->tray = tray::create(hwnd, kMsgTray);
            updateIdleTray(app);
            // 先定状态行的行数再排版：空闲时那句话是两行的话（热键被占用、托盘建不出来），窗口要在这里就拉高
            updateIdleStatus(app);
            if (notice[0]) setStatus(app, notice);
            layout(app);
            updateControls(app);
            return 0;
        }
        case WM_COMMAND:
            if (app) onCommand(app, LOWORD(wParam), HIWORD(wParam), (HWND)lParam);
            return 0;
        case selector::kMsgRegionSelected:
            if (app) onRegionSelected(app, wParam ? (const RECT*)lParam : nullptr);
            return 0;
        case shot::kMsgShotFinished:
            if (app) onShotFinished(app, (const shot::Result*)lParam);
            return 0;
        case pin::kMsgPinExport:
            if (app) onPinExport(app, (const pin::ExportResult*)lParam);
            return 0;
        case pin::kMsgPinPlaced:
            if (app) onPinPlaced(app, (int)wParam, (const pin::Placed*)lParam);
            return 0;
        case WM_HOTKEY:
            if (app) {
                if (wParam == kHotkeyId) onHotkey(app, util::Kind::Gif);
                if (wParam == kVideoHotkeyId) onHotkey(app, util::Kind::Video);
                if (wParam == kBoardHotkeyId) toggleBoard(app);
                if (wParam == kShotHotkeyId) startShot(app);
                if (wParam == kPinHotkeyId) triggerPin(app);
                if (wParam == kPauseHotkeyId) onPauseHotkey(app);
            }
            return 0;
        case kMsgTray:
            if (lParam != WM_LBUTTONUP && lParam != WM_RBUTTONUP && lParam != WM_CONTEXTMENU) return 0;
            [[fallthrough]];
        case kMsgActivate:  // 第二个实例或点击托盘，只在明确请求时激活窗口
            if (app) {
                if (app->infoDialogOpen) {
                    SetForegroundWindow(dialogOwner(app));
                } else if (msg == kMsgActivate || lParam == WM_LBUTTONUP) {
                    showMain(app);
                } else {
                    showTrayMenu(app);
                }
            }
            return 0;
        case kMsgPreviewClosed:  // 预览窗自己关掉了（关闭按钮、Esc、复制后自动关）
            if (app) {
                app->preview = nullptr;
                if (app->state == util::State::Preview) returnToIdle(app);
            }
            return 0;
        case kMsgHudMoved:  // 录制条被拖过：记住新位置
            if (app && app->hud) {
                const POINT position = hud::position(app->hud);
                app->settings.hudPositionValid = true;
                app->settings.hudX = position.x;
                app->settings.hudY = position.y;
                saveSettings(app);
            }
            return 0;
        case kMsgBoardPreference: {
            // 白板上换了工具 / 颜色 / 粗细：记住，下次打开还是它们。粗细的四个值打包在 lParam 里带着来；
            // 工具和颜色照旧回头问白板（消息是排着队来的，白板已经收了就不记了）
            if (app) {
                if (lParam != 0) rememberWidths(app, board::unpackWidths(lParam));
                if (whiteboard::isOpen()) {
                    const whiteboard::Preference preference = whiteboard::preference();
                    app->settings.boardTool = (int)preference.tool;
                    app->settings.boardColor = preference.colorIndex;
                }
                scheduleSettingsSave(app);
            }
            return 0;
        }
        case shot::kMsgShotWidths:
        case pin::kMsgPinWidths:
            // 截图 / 贴图里改了粗细：四个值带着来，不用回头问（截图发完这条就关了）；
            // 和白板那条对齐：万一来了 0，不把四个 0 记进设置
            if (app && lParam != 0) {
                rememberWidths(app, board::unpackWidths(lParam));
                scheduleSettingsSave(app);
            }
            return 0;
        case kMsgBoardMoved: {
            // 工具条被拖过：记住新位置
            POINT position = {};
            if (app && whiteboard::barPosition(&position)) {
                app->settings.boardPositionValid = true;
                app->settings.boardX = position.x;
                app->settings.boardY = position.y;
                saveSettings(app);
            }
            return 0;
        }
        case kMsgRecordStopped:
            if (app) onRecordStopped(app);
            return 0;
        case kMsgEncodeDone:
            if (app) finishEncoding(app);
            return 0;
        case WM_TIMER:
            if (!app) break;
            if (wParam == kTimerStatus) {
                updateStatus(app);
                return 0;
            }
            if (wParam == kTimerStartDelay) {  // 倒计时数完了，圆也从屏幕上消失了：现在开始录
                KillTimer(hwnd, kTimerStartDelay);
                app->state = util::State::Idle;
                // 等的这 150 毫秒里「更改热键」小窗要是开着，这次不录：小窗开着的时候热键是注销的，录了也停不下来。
                // 这条路还在：选区期间托盘左键能把主窗口叫出来，在它上面点「更改…」
                if (!app->changingHotkey)
                    beginRecording(app, app->startDelayRegion, app->startDelayFps, app->startDelayPercent,
                                   app->startDelayKind);
                // 没录成（小窗开着，或者开始录制失败）：倒计时一开始就摆上的录制框要收掉，不然它一直留在
                // 屏幕上；主窗口也要从倒计时的样子回到空闲的样子
                if (app->state != util::State::Recording) {
                    destroyBorder(app);
                    updateControls(app);
                    updateIdleStatus(app);
                }
                return 0;
            }
            if (wParam == kTimerSettingsSave) {
                flushSettingsSave(app);
                return 0;
            }
            if (wParam == kTimerCountdown) {  // 倒计时又数掉了一个数
                ++app->countdownSeconds;
                if (app->countdownSeconds < kCountdownSeconds) {
                    countdown::setDigit(app->countdown, kCountdownSeconds - app->countdownSeconds);
                    return 0;
                }
                // 数完了：圆消失，等 150 毫秒（让窗口从屏幕上消失）再开始录。录制框已经在那儿，不动。
                // 这 150 毫秒里状态还是倒计时（到 kTimerStartDelay 那一段才改回空闲）：这时按热键仍然是取消，
                // 别的流程也插不进来。改回空闲的话，等的那一会儿里按热键会另开一个选区器，这里的框没人收，
                // 下一次点 ▶ 时指针一被盖掉，它就一直留到退出
                KillTimer(hwnd, kTimerCountdown);
                countdown::destroy(app->countdown);
                app->countdown = nullptr;
                SetTimer(hwnd, kTimerStartDelay, kStartDelayMs, nullptr);
                return 0;
            }
            break;
        case WM_ERASEBKGND:
            return 1;  // 底色在 WM_PAINT 里和内容一起画（paintClient），免得先闪一下
        case WM_PRINTCLIENT:  // 别人（或者测试）要主窗口把自己画到它给的 DC 上
            if (app) {
                RECT client = {};
                GetClientRect(hwnd, &client);
                paintClient(app, (HDC)wParam, client);
                return 0;
            }
            break;
        case WM_PAINT: {
            PAINTSTRUCT ps = {};
            HDC dc = BeginPaint(hwnd, &ps);
            if (app) paintClient(app, dc, ps.rcPaint);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_DRAWITEM:
            // 上次文件那一行是自己画的静态文字
            if (app && ((const DRAWITEMSTRUCT*)lParam)->CtlID == InfoLastFile) {
                drawLastFile(app, (const DRAWITEMSTRUCT*)lParam);
                return TRUE;
            }
            break;
        case WM_CTLCOLORSTATIC: {
            // 系统控件里的字：标签、说明、状态行是次要文字的颜色（录制中的状态行是红色），
            // 「保存到」的编辑框里是主要文字压在白底上
            if (!app) break;
            const HWND control = (HWND)lParam;
            if (control == app->languageCombo) break;  // 下拉框本体交还系统自己画，别铺底色；下拉列表子窗
                                                       // 发的是 WM_CTLCOLORLISTBOX，不经这里，DefWindowProc 已按系统样子画
            const HDC dc = (HDC)wParam;
            const theme::Palette& palette = theme::colors();
            SetBkMode(dc, TRANSPARENT);
            if (control == app->outputDirEdit) {
                SetTextColor(dc, IsWindowEnabled(control) ? palette.ink : palette.ink3);
                return (LRESULT)theme::solidBrush(palette.card);
            }
            COLORREF text = palette.ink2;
            // 录制中和已暂停的状态行都用警示的红：暂停也说明流程还没完
            if (control == app->statusLabel &&
                (app->state == util::State::Recording || app->state == util::State::Paused)) {
                text = palette.recText;
            }
            if (control == app->fpsUnitLabel || control == app->videoFpsUnitLabel) text = palette.ink3;
            SetTextColor(dc, text);
            return (LRESULT)theme::solidBrush(palette.window);
        }
        case WM_DPICHANGED: {  // 窗口挪到了缩放比例不同的显示器上
            createFont(app);
            applyFont(app);
            const RECT* suggested = (const RECT*)lParam;
            SetWindowPos(hwnd, nullptr, suggested->left, suggested->top, suggested->right - suggested->left,
                         suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
            layout(app);
            // 高按新 DPI 重新算一遍（位置不动）：系统建议的尺寸是把整个窗口按比例放大，和「当前这一页该多高」有零头的差
            fitWindowHeight(app);
            // 最后整块重画，连全部子窗口。系统改窗口尺寸时旧画面原样留着，只把新露出来的地方标成要重画；各控件
            // MoveWindow 也只重画自己新旧位置盖着的那两块。旧位置上主窗口自己画的分隔线、标签条的底、分段按钮的底、
            // 键帽没有人重画，就留在原地；上次文件那一行是控件还在旧的小格子里时就配着新的大字画的，字顶被削掉。
            // 跨屏后与 refreshLanguage 一样重画整个窗口，避免残留旧布局的文字和控件。
            RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
            return 0;
        }
        case WM_CLOSE:  // 关闭 = 留在托盘
            if (app) hideToTray(app);
            return 0;
        case WM_DESTROY:
            hotkey::unregister(hwnd, kHotkeyId);
            hotkey::unregister(hwnd, kVideoHotkeyId);
            hotkey::unregister(hwnd, kBoardHotkeyId);
            hotkey::unregister(hwnd, kShotHotkeyId);
            hotkey::unregister(hwnd, kPinHotkeyId);
            pin::close();
            clearLastShot(app);
            shot::close();
            whiteboard::close();
            tray::destroy(app->tray);
            app->tray = nullptr;
            // 失败待重试时退出：丢掉录制内容（正常路径下 quit() 已经清过了）
            discardResult(app->pendingStore, app->pendingEncoder);
            app->pendingStore = nullptr;
            app->pendingEncoder = nullptr;
            DeleteFileW(app->pendingVideoPath);  // 视频挪文件失败留下的临时文件同理
            app->pendingVideoPath[0] = 0;
            hud::destroy(app->hud);        // 录制条和预览窗是本窗口拥有的，已经随它销毁了，这里只释放对象
            app->hud = nullptr;
            countdown::destroy(app->countdown);  // 倒计时的圆同理
            app->countdown = nullptr;
            preview::destroy(app->preview);
            app->preview = nullptr;
            border::destroy(app->border);  // 录制框没有 owner，不会被连带销毁
            app->border = nullptr;
            PostQuitMessage(0);
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

}  // namespace

int run(HINSTANCE instance, bool startMinimized, bool customSettings) {
    App* app = util::construct<App>();
    if (!app) return 1;
    app->instance = instance;
    app->customSettings = customSettings;
    settings::load(&app->settings);
    // 语言在窗口和控件都还没建的时候定下（多语言设计文档 4.2）：设置里存了就按它（用户手动切过的），
    // 没存（空串）按系统 UI 语言的主语言自动匹配，都不认识回退英文。必须在创建任何控件、注册热键、
    // 建托盘之前——控件文字、托盘菜单、热键小窗标题全都是建的时候按当前语言取的
    i18n::setLanguage(i18n::resolveInitialLanguage(app->settings.language, GetUserDefaultUILanguage()));
    // ffmpeg 的日志回调是全局的，接线一次就好（设计文档第 14 节第 2 条）：
    // 各模块入口的「没装就装」只是兜底，同时装不是线程安全的
    avlog::hook();

    // 选文件夹的文件对话框需要 COM
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    INITCOMMONCONTROLSEX commonControls = {};
    commonControls.dwSize = sizeof(commonControls);
    commonControls.dwICC = ICC_STANDARD_CLASSES | ICC_HOTKEY_CLASS;  // 「更改热键」小窗里的热键输入框
    InitCommonControlsEx(&commonControls);
    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    // 圆角、投影、按钮的外观用 Direct2D 画。建不起来只记一条日志，界面退回 GDI 的画法
    theme::startup();

    WNDCLASSW cls = {};
    cls.lpfnWndProc = &windowProc;
    cls.hInstance = instance;
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    // 图标来自 res/app.rc，资源 ID 为 1。
    cls.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
    cls.hbrBackground = nullptr;  // 底色由主窗口在 WM_PAINT 里和内容一起画，不让系统先擦一遍
    cls.lpszClassName = kWindowClass;
    if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        util::destroy(app);
        return 1;
    }

    // 固定宽度的窗口，放在主显示器工作区正中。高按启动时显示的那一页算（视频页）；之后换页、状态行的行数变了
    // 由 fitWindowHeight 改高，左上角不动
    const UINT dpi = GetDpiForSystem();
    RECT frame = {0, 0, MulDiv(kClientWidth, (int)dpi, kBaseDpi),
                  MulDiv(util::pageClientHeight(util::Page::Video, false), (int)dpi, kBaseDpi)};
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    AdjustWindowRectExForDpi(&frame, style, FALSE, 0, dpi);
    RECT workArea = {};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
    const int width = frame.right - frame.left;
    const int height = frame.bottom - frame.top;
    const int x = workArea.left + (workArea.right - workArea.left - width) / 2;
    const int y = workArea.top + (workArea.bottom - workArea.top - height) / 2;

    HWND window = CreateWindowExW(0, kWindowClass, kTitle, style, x, y, width, height, nullptr, nullptr,
                                  instance, app);
    if (!window) {
        util::destroy(app);
        return 1;
    }
    if (!startMinimized || !app->tray) {
        ShowWindow(window, SW_SHOW);
        UpdateWindow(window);
    }

    MSG message = {};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    theme::shutdown();
    util::destroy(app);
    return (int)message.wParam;
}

}  // namespace app
