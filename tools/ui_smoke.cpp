// 开发用端到端冒烟测试（不属于交付物）。
// 用 --settings 指定一份临时设置来启动真实的 XRec.exe（不碰用户的真实设置），用窗口消息驱动它走完：
//   热键 → 选区器（点窗口 / 拖框 / 右键无效 / Esc 和热键取消 / 确认后拖着边角调整）→ ▶
//   → 录制条 + 录制框 → 结束 → 自动存档 → 预览 → 重录（先进选区器）→ 放弃
//   → 录视频 → 播放器（播放 / 暂停、跳转、倍速、进度条）→ 「预览上一次」→ 重录视频
//   → 托盘、关闭到托盘、单实例 → 「每次询问保存位置」下的旧另存为流程、生成失败后的重试 / 放弃
//   → 播放器开着的时候退出 → 录制中退出（另起一个实例）
//   → 主窗口收在托盘时录视频：播放器 / 选区器出来时主窗口原来的位置上没有被画上空框（[12d]，抓屏核对）
//   → 混合 DPI 多屏：主窗口和开着的小窗挪到另一块缩放比例不同的显示器再挪回来，屏幕上不留旧画面（[8]、[10b]、[10d]、[10e]，抓屏核对）
//   → 白板（Ctrl+Alt+B 开合、按住 Ctrl 画线并录进 GIF、带着白板录屏与叠放、
//     记住颜色和工具条位置、存成 PNG 与另存为拦流程、托盘入口、开着白板退出）
// 每一步都检查界面状态。抓屏、真实按键和点击依赖已解锁且测试窗口无遮挡的桌面。
// 主窗口的设置分为视频、GIF 和通用三页。更改设置前先用 clickTab 切到对应页面。
// 开始录制时，程序会自动切到所选录制类型的页面。
// 用法：ui_smoke <XRec.exe> <out.gif>
// out.gif 所在的目录当作临时目录：设置文件是 ui_smoke_settings.ini，程序自动存档到 ui_smoke_out\ 子目录。
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <string>
#include <vector>
#include <wincodec.h>

#include "app.h"
#include "XRec-version.h"
#include "advancedlg.h"
#include "audiodevdlg.h"
#include "hotkeydlg.h"
#include "preview.h"
#include "util.h"  // 只用里面的纯数字（每页的客户区高）；ui_smoke 不链接 xrec_core

namespace {

int g_failures = 0;

#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            ++g_failures;                                               \
            std::printf("    FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
        }                                                               \
    } while (0)

#define CHECK_EQ(actual, expected)                                      \
    do {                                                                \
        if ((actual) != (expected)) {                                   \
            ++g_failures;                                               \
            std::printf("    FAIL %s:%d  %s == %s\n", __FILE__, __LINE__, #actual, #expected); \
        }                                                               \
    } while (0)

// 给目标进程的窗口发一条消息，等它处理完再返回。对方卡住了，或者处理这条消息时又弹出了一个对话框
// （例如「另存为」点保存之后弹出的「确认另存为」），等 5 秒就放弃并返回 0：测试自己不能被它拖死。
// 需要在那种对话框还开着的时候接着做别的，改用 PostMessageW
LRESULT send(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    DWORD_PTR result = 0;
    if (!SendMessageTimeoutW(window, message, wParam, lParam, SMTO_ABORTIFHUNG, 5000, &result)) return 0;
    return (LRESULT)result;
}

// 跨进程取控件文字必须用 WM_GETTEXT
std::wstring textOf(HWND window) {
    const size_t length = (size_t)send(window, WM_GETTEXTLENGTH, 0, 0);
    std::wstring text(length + 1, L'\0');
    send(window, WM_GETTEXT, (WPARAM)(length + 1), (LPARAM)&text[0]);
    text.resize(length);
    return text;
}

bool startsWith(const std::wstring& text, const wchar_t* prefix) {
    return text.compare(0, wcslen(prefix), prefix) == 0;
}

bool contains(const std::wstring& text, const wchar_t* part) {
    return text.find(part) != std::wstring::npos;
}

// 把运行期拿到的宽文字（窗口标题、控件文字）转成控制台能直接打印的窄字符串。printf 的窄字面量不经过
// 转换、照字节输出；%ls 会走 CRT 的转换——「C」locale 下遇到不能转换的宽字符（「●」、汉字都算）就从
// 那里截断整条输出，连换行也会丢失。
std::string consoleText(const std::wstring& text) {
    const int bytes = WideCharToMultiByte(CP_OEMCP, 0, text.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (bytes <= 1) return std::string();
    std::string out(bytes, '\0');  // cchWideChar 为 -1 时，bytes 包含末尾的空字符。
                                   // 分配的空间必须与传给转换函数的字节数一致，避免越界写入。
    if (WideCharToMultiByte(CP_OEMCP, 0, text.c_str(), -1, &out[0], bytes, nullptr, nullptr) == 0) {
        return std::string();  // 转换失败不带出没初始化的长度（按函数「拿不到就给空串」的约定）
    }
    out.resize(bytes - 1);  // 去掉结尾的 \0
    return out;
}

std::wstring joined(const std::vector<std::wstring>& parts) {
    std::wstring all;
    for (const std::wstring& part : parts) all += part + L"|";
    return all;
}

// 录制过程中程序写在临时目录里的文件（xre*.tmp）的完整路径。
// 用来核对放弃、保存之后它们都被删掉了；也用来找到「这一段录制」的临时文件
std::vector<std::wstring> tempRecordings() {
    std::vector<std::wstring> paths;
    wchar_t directory[MAX_PATH + 1] = {};
    if (!GetTempPathW(MAX_PATH + 1, directory)) return paths;
    const std::wstring pattern = std::wstring(directory) + L"xre*.tmp";
    WIN32_FIND_DATAW found = {};
    HANDLE search = FindFirstFileW(pattern.c_str(), &found);
    if (search != INVALID_HANDLE_VALUE) {
        do {
            if (!(found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
                paths.push_back(std::wstring(directory) + found.cFileName);
            }
        } while (FindNextFileW(search, &found));
        FindClose(search);
    }
    return paths;
}

int tempRecordingCount() {
    return (int)tempRecordings().size();
}

// 定义在下面（真键鼠守卫那一组）：SendInput 的外壳，等系统把这次输入记进「最后一次输入」
bool inject(INPUT* inputs, UINT count);

// 模拟「用户动过鼠标或键盘」：注入一次原地不动的鼠标移动（屏幕上什么都不会发生），inject 会等系统
// 把这次输入记下来。这一次不会被当成「用户碰的」记进守卫的账（inject 注入之前先记一次，用户那一次
// 在此之前已经记下了，洗不掉）。
// 本测试用消息直接驱动程序，用户并没有真的操作；而程序靠「另存为打开期间有没有键鼠输入」
// 来分辨对话框是谁关的，所以凡是要模拟用户取消的地方都得先调用它。
bool userTouched() {
    INPUT input = {};
    input.type = INPUT_MOUSE;
    input.mi.dwFlags = MOUSEEVENTF_MOVE;
    return inject(&input, 1);
}

// 把一段文字放进剪贴板 / 读回（CF_UNICODETEXT）。「贴图」出口「不动剪贴板」的核对用。
// 写入后，监听剪贴板的常驻工具可能会短暂占用它。
// 与 clipboard::put() 一样，OpenClipboard 失败后稍等再试。
bool setClipboardText(const wchar_t* text) {
    bool opened = false;
    for (int attempt = 0; attempt < 50 && !opened; ++attempt) {
        if (attempt) Sleep(20);
        opened = OpenClipboard(nullptr) != FALSE;
    }
    if (!opened) return false;
    bool ok = false;
    const size_t bytes = (wcslen(text) + 1) * sizeof(wchar_t);
    if (HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
        if (void* data = GlobalLock(memory)) {
            memcpy(data, text, bytes);
            GlobalUnlock(memory);
            ok = EmptyClipboard() != FALSE && SetClipboardData(CF_UNICODETEXT, memory) != nullptr;
        }
        if (!ok) GlobalFree(memory);
    }
    CloseClipboard();
    return ok;
}

bool clipboardText(wchar_t* out, size_t chars) {
    if (!out || chars == 0) return false;
    out[0] = 0;
    for (int attempt = 0; attempt < 50; ++attempt) {
        if (attempt) Sleep(20);
        if (!OpenClipboard(nullptr)) continue;  // 同上：被别的进程占着就稍等再试
        bool ok = false;
        if (HANDLE handle = GetClipboardData(CF_UNICODETEXT)) {
            if (const wchar_t* text = (const wchar_t*)GlobalLock(handle)) {
                wcsncpy(out, text, chars - 1);
                out[chars - 1] = 0;
                GlobalUnlock(handle);
                ok = true;
            }
        }
        CloseClipboard();
        if (ok) return true;  // 读到文字就成了；里面不是文字、或者一直被占着，就稍等再试（最多 50 次）
    }
    return false;
}

struct TopSearch {
    DWORD processId = 0;
    const wchar_t* className = nullptr;
    HWND owner = nullptr;  // 为空表示不限 owner
    HWND found = nullptr;
};

BOOL CALLBACK findTopLevel(HWND window, LPARAM parameter) {
    TopSearch* search = (TopSearch*)parameter;
    DWORD processId = 0;
    GetWindowThreadProcessId(window, &processId);
    if (processId != search->processId) return TRUE;
    wchar_t className[64] = {};
    GetClassNameW(window, className, 64);
    if (wcscmp(className, search->className) != 0) return TRUE;
    if (search->owner && (HWND)GetWindowLongPtrW(window, GWLP_HWNDPARENT) != search->owner) return TRUE;
    search->found = window;
    return FALSE;
}

// 在目标进程里找类名匹配的顶层窗口（owner 非空时还要求 owner 匹配）；找不到返回 nullptr
HWND findTopWindow(DWORD processId, const wchar_t* className, HWND owner = nullptr) {
    TopSearch search = {};
    search.processId = processId;
    search.className = className;
    search.owner = owner;
    EnumWindows(&findTopLevel, (LPARAM)&search);
    return search.found;
}

// 目标进程里某个类名的全部顶层窗口，按 z 顺序从上到下
std::vector<HWND> topWindows(DWORD processId, const wchar_t* className) {
    std::vector<HWND> found;
    HWND window = GetTopWindow(nullptr);
    for (; window; window = GetWindow(window, GW_HWNDNEXT)) {
        DWORD ownerProcess = 0;
        GetWindowThreadProcessId(window, &ownerProcess);
        if (ownerProcess != processId) continue;
        wchar_t name[64] = {};
        GetClassNameW(window, name, 64);
        if (wcscmp(name, className) == 0) found.push_back(window);
    }
    return found;
}

// 有没有可见的、归 owner 所有的菜单窗口（类名 #32768：Alt+Space 一类把系统菜单叫出来时系统建的那个）。
// 录热键的时候它不该出现；一个都没有返回假
struct MenuSearch {
    HWND owner = nullptr;
    HWND found = nullptr;
};

BOOL CALLBACK menuWindowSearch(HWND window, LPARAM parameter) {
    MenuSearch* search = (MenuSearch*)parameter;
    wchar_t className[64] = {};
    if (!GetClassNameW(window, className, 64) || wcscmp(className, L"#32768") != 0) return TRUE;
    if (!IsWindowVisible(window)) return TRUE;
    if (GetWindow(window, GW_OWNER) != search->owner) return TRUE;
    search->found = window;
    return FALSE;
}

bool visibleMenuWindowOwnedBy(HWND owner) {
    MenuSearch search;
    search.owner = owner;
    EnumWindows(&menuWindowSearch, (LPARAM)&search);
    return search.found != nullptr;
}

// 目标进程里看得见的提示标签的文字
std::vector<std::wstring> tipTexts(DWORD processId) {
    std::vector<std::wstring> texts;
    for (HWND tip : topWindows(processId, L"xrec_Tip")) {
        if (IsWindowVisible(tip)) texts.push_back(textOf(tip));
    }
    return texts;
}

DWORD displayAffinityOf(HWND window) {
    DWORD affinity = 0xffffffffu;
    if (!window || !GetWindowDisplayAffinity(window, &affinity)) return 0xffffffffu;
    return affinity;
}

// 探测当前系统是否支持 WDA_EXCLUDEFROMCAPTURE（0x11）。
// 主窗口在空闲态为 WDA_NONE，改用本地临时窗口探测一次主机能力。
bool probeCaptureExclusionSupported() {
    HWND probe = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr,
                                 GetModuleHandleW(nullptr), nullptr);
    if (!probe) return false;
    DWORD affinity = 0;
    const bool ok = SetWindowDisplayAffinity(probe, 0x11u) && GetWindowDisplayAffinity(probe, &affinity) &&
                    affinity == 0x11u;
    DestroyWindow(probe);
    return ok;
}

template <typename Predicate>
bool waitUntil(DWORD timeoutMs, Predicate ready) {
    const ULONGLONG deadline = GetTickCount64() + timeoutMs;
    while (GetTickCount64() < deadline) {
        if (ready()) return true;
        Sleep(50);
    }
    return ready();
}

// 等待小窗的子控件创建并返回句柄，超时返回空。窗口与子控件的创建存在时间差。
// 找到小窗后立即调用 GetDlgItem 可能得到空句柄，后续的 BM_CLICK 和 WM_GETTEXT 都会失效。
HWND waitForControl(HWND dialog, int id, DWORD timeoutMs = 5000) {
    HWND control = nullptr;
    waitUntil(timeoutMs, [&] { return (control = GetDlgItem(dialog, id)) != nullptr; });
    return control;
}

// 等小窗创建完目标单选按钮，点击后立即核对选中状态。
// 若在 WM_CREATE 处理完前点击，按钮可能还不存在，保存时将沿用原值。
void clickRadio(HWND dialog, int id) {
    HWND radio = waitForControl(dialog, id);
    CHECK(radio != nullptr);
    if (!radio) return;
    send(radio, BM_CLICK, 0, 0);
    CHECK(send(radio, BM_GETCHECK, 0, 0) == BST_CHECKED);
}

BOOL CALLBACK collectText(HWND window, LPARAM parameter) {
    std::wstring* all = (std::wstring*)parameter;
    *all += textOf(window);
    *all += L'|';
    return TRUE;
}

std::wstring allChildText(HWND dialog) {
    std::wstring all;
    EnumChildWindows(dialog, &collectText, (LPARAM)&all);
    return all;
}

// 任务对话框里的按钮是真的按钮窗口，带着自己的文字；编号都是 0，想点它只能发 BM_CLICK
// （发 WM_COMMAND 加按钮的编号没有用）。对话框的说明文字不是任何窗口的文字，枚举子窗口读不到，
// 所以认出是哪个对话框也得靠按钮上的文字。ui_smoke 不链接 xrec_core，
// 下面的文字照着 src/dialogs.cpp 抄：那边改了，这里要跟着改
struct ButtonSearch {
    const wchar_t* text = nullptr;
    HWND found = nullptr;
};

BOOL CALLBACK findButtonByText(HWND window, LPARAM parameter) {
    ButtonSearch* search = (ButtonSearch*)parameter;
    wchar_t className[64] = {};
    GetClassNameW(window, className, 64);
    if (!_wcsicmp(className, L"Button") && textOf(window) == search->text) {
        search->found = window;
        return FALSE;
    }
    return TRUE;
}

// 对话框里文字是 text 的那个按钮；没有返回空
HWND dialogButton(HWND dialog, const wchar_t* text) {
    ButtonSearch search = {};
    search.text = text;
    EnumChildWindows(dialog, &findButtonByText, (LPARAM)&search);
    return search.found;
}

// 点对话框里文字是 text 的按钮。返回找没找到
bool clickDialogButton(HWND dialog, const wchar_t* text) {
    const HWND button = dialog ? dialogButton(dialog, text) : nullptr;
    if (button) send(button, BM_CLICK, 0, 0);
    return button != nullptr;
}

struct StaticSearch {
    const wchar_t* prefix = nullptr;
    HWND found = nullptr;
};

BOOL CALLBACK findStatic(HWND window, LPARAM parameter) {
    StaticSearch* search = (StaticSearch*)parameter;
    wchar_t className[64] = {};
    GetClassNameW(window, className, 64);
    if (wcscmp(className, L"Static") == 0 && startsWith(textOf(window), search->prefix)) {
        search->found = window;
        return FALSE;
    }
    return TRUE;
}

// 主窗口里文字以 prefix 开头的静态文本控件（状态栏没有控件 ID，只能这样找）
HWND findStaticText(HWND parent, const wchar_t* prefix) {
    StaticSearch search = {};
    search.prefix = prefix;
    EnumChildWindows(parent, &findStatic, (LPARAM)&search);
    return search.found;
}

struct StaticExactSearch {
    const wchar_t* text = nullptr;
    HWND found = nullptr;
};

BOOL CALLBACK findStaticExact(HWND window, LPARAM parameter) {
    StaticExactSearch* search = (StaticExactSearch*)parameter;
    wchar_t className[64] = {};
    GetClassNameW(window, className, 64);
    if (wcscmp(className, L"Static") == 0 && wcscmp(textOf(window).c_str(), search->text) == 0) {
        search->found = window;
        return FALSE;
    }
    return TRUE;
}

// 主窗口里文字和 text 完全一样的静态文本控件；没有返回空。前缀搜不出「截图」这个标签——
// 「截图热键」也是以它开头的，而且建得更早
HWND findStaticTextExact(HWND parent, const wchar_t* text) {
    StaticExactSearch search = {};
    search.text = text;
    EnumChildWindows(parent, &findStaticExact, (LPARAM)&search);
    return search.found;
}

// 窗口类的图标是不是新 logo：画到内存位图上，中心像素该是红点。
// 取窗口类的图标用 GetClassLongPtrW，对别的进程的窗口也管用。
// 程序本来用的是系统的通用图标，那上面没有红色。
bool classIconIsLogo(HWND window) {
    const HICON icon = (HICON)GetClassLongPtrW(window, GCLP_HICON);
    if (!icon) return false;
    ICONINFO info = {};
    BITMAP bitmap = {};
    int side = 0;
    if (GetIconInfo(icon, &info) && info.hbmColor) {
        GetObject(info.hbmColor, sizeof(bitmap), &bitmap);
        side = bitmap.bmWidth;
    }
    if (info.hbmColor) DeleteObject(info.hbmColor);
    if (info.hbmMask) DeleteObject(info.hbmMask);
    if (side <= 0) return false;

    // 32 位、自上而下的 DIB：画完直接读它的位
    BITMAPINFO dib = {};
    dib.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    dib.bmiHeader.biWidth = side;
    dib.bmiHeader.biHeight = -side;
    dib.bmiHeader.biPlanes = 1;
    dib.bmiHeader.biBitCount = 32;
    unsigned char* px = nullptr;
    HDC screen = GetDC(nullptr);
    HBITMAP canvas = CreateDIBSection(screen, &dib, DIB_RGB_COLORS, (void**)&px, nullptr, 0);
    HDC dc = CreateCompatibleDC(screen);
    ReleaseDC(nullptr, screen);
    bool red = false;
    if (canvas && dc && px) {
        HGDIOBJ old = SelectObject(dc, canvas);
        // 铺白底：透明的像素画出来是白色，不会碰巧变红
        for (int i = 0; i < side * side; ++i)
            px[i * 4] = px[i * 4 + 1] = px[i * 4 + 2] = px[i * 4 + 3] = 255;
        DrawIconEx(dc, 0, 0, icon, side, side, 0, nullptr, DI_NORMAL);
        GdiFlush();
        const unsigned char* center = px + ((size_t)(side / 2) * side + side / 2) * 4;  // BGRA
        red = center[2] > 200 && center[1] < 80 && center[0] < 80;
        SelectObject(dc, old);
    }
    if (dc) DeleteDC(dc);
    if (canvas) DeleteObject(canvas);
    return red;
}

// 在遮罩上模拟一次拖拽。坐标相对遮罩左上角，也就是相对虚拟桌面的原点。
// 几条消息必须连续发出：遮罩重绘后系统会补发一条带真实指针位置的移动消息，
// 中间留了空隙，它就会插进来把选区改掉（真人拖拽时这个位置就是鼠标所在处，没有影响）。
void dragOverlay(HWND overlay, int x0, int y0, int x1, int y1) {
    PostMessageW(overlay, WM_MOUSEMOVE, 0, MAKELPARAM(x0 - 1, y0 - 1));
    PostMessageW(overlay, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x0, y0));
    PostMessageW(overlay, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM((x0 + x1) / 2, (y0 + y1) / 2));
    PostMessageW(overlay, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(x1, y1));
    PostMessageW(overlay, WM_LBUTTONUP, 0, MAKELPARAM(x1, y1));
}

// 模拟把鼠标移到一个点上再单击（坐标相对窗口左上角）
void postClick(HWND window, int x, int y) {
    PostMessageW(window, WM_MOUSEMOVE, 0, MAKELPARAM(x, y));
    PostMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
    PostMessageW(window, WM_LBUTTONUP, 0, MAKELPARAM(x, y));
}

// 文件名输入框是「下拉框里的编辑框」。程序预先填好的默认文件名以 .gif 结尾，视频的是 .mp4，
// 用这一点把它和地址栏等处同类的编辑框区分开。文件对话框的控件是陆续创建的，
// 窗口刚出现时它还不存在，所以调用方要先等。
HWND fileNameEdit(HWND parent) {
    for (HWND child = FindWindowExW(parent, nullptr, nullptr, nullptr); child;
         child = FindWindowExW(parent, child, nullptr, nullptr)) {
        wchar_t className[64] = {};
        GetClassNameW(child, className, 64);
        if (wcscmp(className, L"Edit") == 0) {
            wchar_t parentClass[64] = {};
            GetClassNameW(parent, parentClass, 64);
            const std::wstring text = textOf(child);
            if (wcscmp(parentClass, L"ComboBox") == 0 && text.size() > 4) {
                const wchar_t* extension = text.c_str() + text.size() - 4;
                if (_wcsicmp(extension, L".gif") == 0 || _wcsicmp(extension, L".mp4") == 0 || _wcsicmp(extension, L".png") == 0) {
                    return child;
                }
            }
        }
        const HWND deeper = fileNameEdit(child);
        if (deeper) return deeper;
    }
    return nullptr;
}

// 打印某个窗口拥有的所有子对话框（#32770）里的文字
struct OwnedDialogs {
    HWND owner = nullptr;
    BOOL printed = FALSE;
};

BOOL CALLBACK reportOwnedDialog(HWND window, LPARAM parameter) {
    OwnedDialogs* state = (OwnedDialogs*)parameter;
    wchar_t className[64] = {};
    GetClassNameW(window, className, 64);
    if (wcscmp(className, L"#32770") == 0 &&
        (HWND)GetWindowLongPtrW(window, GWLP_HWNDPARENT) == state->owner) {
        std::printf("    子对话框: %ls\n", allChildText(window).c_str());
        state->printed = TRUE;
    }
    return TRUE;
}

void reportChildDialogs(HWND window) {
    OwnedDialogs state = {};
    state.owner = window;
    EnumWindows(&reportOwnedDialog, (LPARAM)&state);
    if (!state.printed) std::printf("    （对话框没有弹出子对话框）\n");
}

// ---- 截图（只在命令行里给了 --shots 目录时才做）----
// 看外观用：把某个窗口、或者屏幕上的一块存成 24 位的 BMP。程序的窗口平时排除出抓屏，屏幕上那几块
// 要配「不排除出抓屏」的临时构建才截得到东西

std::wstring g_shotDirectory;

// 把一张自上而下的 32 位位图写成 <目录>\<名字>.bmp
void writeShot(const wchar_t* name, int width, int height, const unsigned char* bits) {
    if (g_shotDirectory.empty() || width <= 0 || height <= 0) return;
    const int rowBytes = (width * 3 + 3) & ~3;  // BMP 每行补齐到 4 字节
    std::vector<unsigned char> pixels((size_t)rowBytes * height, 0);
    for (int y = 0; y < height; ++y) {
        const unsigned char* source = bits + (size_t)y * width * 4;
        unsigned char* row = pixels.data() + (size_t)(height - 1 - y) * rowBytes;  // BMP 是自下而上存的
        for (int x = 0; x < width; ++x) {
            row[x * 3] = source[x * 4];
            row[x * 3 + 1] = source[x * 4 + 1];
            row[x * 3 + 2] = source[x * 4 + 2];
        }
    }
    BITMAPFILEHEADER file = {};
    file.bfType = 0x4D42;
    file.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    file.bfSize = file.bfOffBits + (DWORD)pixels.size();
    BITMAPINFOHEADER info = {};
    info.biSize = sizeof(info);
    info.biWidth = width;
    info.biHeight = height;
    info.biPlanes = 1;
    info.biBitCount = 24;
    const std::wstring path = g_shotDirectory + L"\\" + name + L".bmp";
    HANDLE output = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (output == INVALID_HANDLE_VALUE) {
        std::printf("    （截不了 %ls）\n", path.c_str());
        return;
    }
    DWORD written = 0;
    WriteFile(output, &file, sizeof(file), &written, nullptr);
    WriteFile(output, &info, sizeof(info), &written, nullptr);
    WriteFile(output, pixels.data(), (DWORD)pixels.size(), &written, nullptr);
    CloseHandle(output);
}

// 建一张 width × height 的 32 位位图和选着它的 DC
bool createShotBitmap(int width, int height, HDC& memory, HBITMAP& bitmap, HGDIOBJ& old, void*& bits) {
    BITMAPINFO info = {};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    HDC screen = GetDC(nullptr);
    memory = CreateCompatibleDC(screen);
    bitmap = memory ? CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
    ReleaseDC(nullptr, screen);
    if (!bitmap || !bits) return false;
    old = SelectObject(memory, bitmap);
    return true;
}

void freeShotBitmap(HDC memory, HBITMAP bitmap, HGDIOBJ old) {
    if (memory && old) SelectObject(memory, old);
    if (bitmap) DeleteObject(bitmap);
    if (memory) DeleteDC(memory);
}

// 屏幕上 rect 这一块（屏幕坐标）：窗口自己、叠在它上面的别的窗口都截进去
void shootRect(const wchar_t* name, RECT rect) {
    if (g_shotDirectory.empty()) return;
    const int width = rect.right - rect.left;
    const int height = rect.bottom - rect.top;
    HDC memory = nullptr;
    HBITMAP bitmap = nullptr;
    HGDIOBJ old = nullptr;
    void* bits = nullptr;
    if (!createShotBitmap(width, height, memory, bitmap, old, bits)) {
        freeShotBitmap(memory, bitmap, old);
        return;
    }
    HDC screen = GetDC(nullptr);
    // 从屏幕 DC 抓和系统合成是同步的；CAPTUREBLT：连分层窗口一起抓
    BitBlt(memory, 0, 0, width, height, screen, rect.left, rect.top, SRCCOPY | CAPTUREBLT);
    ReleaseDC(nullptr, screen);
    GdiFlush();
    writeShot(name, width, height, (const unsigned char*)bits);
    freeShotBitmap(memory, bitmap, old);
}

// 某个窗口连同它周围 margin 像素之内的屏幕
void shootAround(const wchar_t* name, HWND window, int margin) {
    if (g_shotDirectory.empty() || !window) return;
    RECT rect = {};
    GetWindowRect(window, &rect);
    InflateRect(&rect, margin, margin);
    shootRect(name, rect);
}

// 某个窗口自己（PrintWindow：不要求它露在最前面）
void shootWindow(const wchar_t* name, HWND window) {
    if (g_shotDirectory.empty() || !window) return;
    RECT rect = {};
    GetWindowRect(window, &rect);
    const int width = rect.right - rect.left;
    const int height = rect.bottom - rect.top;
    HDC memory = nullptr;
    HBITMAP bitmap = nullptr;
    HGDIOBJ old = nullptr;
    void* bits = nullptr;
    if (!createShotBitmap(width, height, memory, bitmap, old, bits)) {
        freeShotBitmap(memory, bitmap, old);
        return;
    }
    // 先铺一层洋红：没画到的地方一眼看得出
    for (int i = 0; i < width * height; ++i) {
        ((unsigned char*)bits)[i * 4] = 255;
        ((unsigned char*)bits)[i * 4 + 1] = 0;
        ((unsigned char*)bits)[i * 4 + 2] = 255;
    }
    PrintWindow(window, memory, 0x00000002 /* PW_RENDERFULLCONTENT */);
    GdiFlush();
    writeShot(name, width, height, (const unsigned char*)bits);
    freeShotBitmap(memory, bitmap, old);
}

// 只在截图模式下做：把主窗口叫出来截一张，之后由它开着（不替用户收起：一收起，这次流程结束时它就不会
// 自己回来了，后面的断言靠这个）。录制中、生成中、生成失败这几种样子，主窗口平时是藏着的
void shootMainState(const wchar_t* name, HWND main) {
    if (g_shotDirectory.empty() || !main) return;
    if (!IsWindowVisible(main)) {
        PostMessageW(main, app::kMsgActivate, 0, 0);
        if (!waitUntil(3000, [&] { return !!IsWindowVisible(main); })) return;
        Sleep(300);  // 窗口先显示出来，上面的东西随后才画好
    }
    shootWindow(name, main);
}

// ---- 「点窗口」用的靶子：置顶的纯色窗口，标题是 ui_smoke target ----

const wchar_t* const kTargetClass = L"ui_smoke_target";

LRESULT CALLBACK targetProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_ERASEBKGND || msg == WM_PAINT) {
        PAINTSTRUCT ps = {};
        HDC dc = msg == WM_PAINT ? BeginPaint(hwnd, &ps) : (HDC)wParam;
        RECT rc = {};
        GetClientRect(hwnd, &rc);
        HBRUSH brush = CreateSolidBrush(RGB(70, 110, 170));
        FillRect(dc, &rc, brush);
        DeleteObject(brush);
        if (msg == WM_PAINT) EndPaint(hwnd, &ps);
        return msg == WM_ERASEBKGND ? 1 : 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

HWND createTargetWindow(int x, int y, int width, int height) {
    WNDCLASSW cls = {};
    cls.lpfnWndProc = &targetProc;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpszClassName = kTargetClass;
    RegisterClassW(&cls);
    return CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kTargetClass, L"ui_smoke target", WS_POPUP,
                           x, y, width, height, nullptr, nullptr, cls.hInstance, nullptr);
}

// ---- 文件 ----

std::wstring directoryOf(const std::wstring& path) {
    const size_t separator = path.find_last_of(L"\\");
    return separator == std::wstring::npos ? L"." : path.substr(0, separator);
}

// GIF 文件头里的宽和高
bool gifSize(const std::wstring& path, unsigned* width, unsigned* height) {
    HANDLE gif = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0,
                             nullptr);
    if (gif == INVALID_HANDLE_VALUE) return false;
    unsigned char header[10] = {};
    DWORD read = 0;
    const BOOL ok = ReadFile(gif, header, sizeof(header), &read, nullptr);
    CloseHandle(gif);
    if (!ok || read != sizeof(header) || memcmp(header, "GIF8", 4) != 0) return false;
    *width = header[6] | (header[7] << 8);
    *height = header[8] | (header[9] << 8);
    return true;
}

// 目录里 rec_*.gif 的文件名
std::vector<std::wstring> listGifs(const std::wstring& directory) {
    std::vector<std::wstring> names;
    WIN32_FIND_DATAW found = {};
    HANDLE search = FindFirstFileW((directory + L"\\rec_*.gif").c_str(), &found);
    if (search != INVALID_HANDLE_VALUE) {
        do {
            if (!(found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) names.push_back(found.cFileName);
        } while (FindNextFileW(search, &found));
        FindClose(search);
    }
    return names;
}

// 目录里 rec_*.mp4 的文件名（照 listGifs 的写法）
std::vector<std::wstring> listMp4s(const std::wstring& directory) {
    std::vector<std::wstring> names;
    WIN32_FIND_DATAW found = {};
    HANDLE search = FindFirstFileW((directory + L"\\rec_*.mp4").c_str(), &found);
    if (search != INVALID_HANDLE_VALUE) {
        do {
            if (!(found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) names.push_back(found.cFileName);
        } while (FindNextFileW(search, &found));
        FindClose(search);
    }
    return names;
}

// 目录里 shot_*.png 的文件名（截图自动保存的 PNG）
std::vector<std::wstring> listShotPngs(const std::wstring& directory) {
    std::vector<std::wstring> names;
    WIN32_FIND_DATAW found = {};
    HANDLE search = FindFirstFileW((directory + L"\\shot_*.png").c_str(), &found);
    if (search != INVALID_HANDLE_VALUE) {
        do {
            if (!(found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) names.push_back(found.cFileName);
        } while (FindNextFileW(search, &found));
        FindClose(search);
    }
    return names;
}

// MP4 文件的开头是 4 字节的盒长度，接着是「ftyp」：认得出是 MP4 才算录成了
bool mp4StartsWithFtyp(const std::wstring& path) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0,
                              nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    unsigned char header[8] = {};
    DWORD read = 0;
    const BOOL ok = ReadFile(file, header, sizeof(header), &read, nullptr);
    CloseHandle(file);
    return ok && read == sizeof(header) && memcmp(header + 4, "ftyp", 4) == 0;
}

// 临时设置：自动存档到 outputDir，其余是默认值；「关闭到托盘」的气泡标记为已提示（测试里不弹）。
// 视频热键指到 Ctrl+Alt+Shift+F9（mods 7 = Ctrl+Alt+Shift，VK_F9 = 120），贴图热键指到 Ctrl+Alt+Shift+F10（VK_F10 = 121）：
// 避开宿主机可能被别的软件占用的默认组合，也好和默认值区分
void writeSettings(const std::wstring& path, const std::wstring& outputDir) {
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, outputDir.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string utf8(bytes, '\0');
    WideCharToMultiByte(CP_UTF8, 0, outputDir.c_str(), -1, &utf8[0], bytes, nullptr, nullptr);
    const std::string text =
        std::string("version=1\nfps=10\npercent=100\noutput_dir=") + utf8.c_str() +
        "\nauto_copy=0\nask_save_path=0\nhotkey_mods=3\nhotkey_vk=71\n"
        "video_hotkey_mods=7\nvideo_hotkey_vk=120\npin_hotkey_mods=7\npin_hotkey_vk=121\nclose_hint_shown=1\n"
        // 按键显示开着（[14e] 核对牌子）：录的时候不按键就没有牌子，别的步骤不受影响
        "key_display=1\n"
        // 测试固定使用简体中文，以便在不同系统语言下核对同一组文案。
        // [16] 用独立实例验证 language 设置的热切换与持久化。
        "language=zh-CN\n";
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(file, text.data(), (DWORD)text.size(), &written, nullptr);
    CloseHandle(file);
}

// 读回设置文件。里面只有 ASCII 的键和一条路径，要比较的键名都是 ASCII，所以按字节转成宽字符就够
std::wstring readTextFile(const std::wstring& path) {
    std::string content;
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                              OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return L"";
    char buffer[4096] = {};
    DWORD got = 0;
    while (ReadFile(file, buffer, sizeof(buffer), &got, nullptr) && got > 0) content.append(buffer, got);
    CloseHandle(file);
    return std::wstring(content.begin(), content.end());
}

// 程序的日志文件：%LOCALAPPDATA%\XRec\log.txt（util::logOpen 的路径；测试实例带着 --settings 也写这里）。
// 日志是 UTF-8、只追加（超过 1 MB 启动时清一次），「记下大小再读新增」的口径成立
std::wstring logFilePath() {
    wchar_t localAppData[MAX_PATH + 1] = {};
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, MAX_PATH + 1);
    if (length == 0 || length > MAX_PATH + 1) return L"";
    return std::wstring(localAppData) + L"\\XRec\\log.txt";
}

size_t logFileSize() {
    const std::wstring path = logFilePath();
    if (path.empty()) return 0;
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                              OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return 0;
    LARGE_INTEGER size = {};
    const bool ok = GetFileSizeEx(file, &size) != FALSE;
    CloseHandle(file);
    return ok ? (size_t)size.QuadPart : 0;
}

// 读取从字节偏移 from 开始的新增日志。readTextFile 将每个字节映射成一个 wchar。
// 启动时 util::logOpen 可能重建超过 1 MiB 的日志。
// 文件长度不超过 from 时，旧偏移可能失效，改为返回整个文件。
// 调用方只核对最后一次出现的匹配行，避免取到此前启动留下的记录。
std::wstring logTail(size_t from) {
    const std::wstring content = readTextFile(logFilePath());
    if (content.size() <= from) return content;
    return content.substr(from);
}

// 日志新增部分里有没有带 needle 的行（needle 必须是 ASCII；组合名里的汉字要另走宽字符的 find）
bool logHasNewLine(size_t from, const char* needle) {
    const std::wstring wide(needle, needle + strlen(needle));
    return logTail(from).find(wide) != std::wstring::npos;
}

// 启动 XRec.exe，带 --settings（可选附加命令行参数，如 --minimized）。失败时 process.hProcess 为空
PROCESS_INFORMATION launch(const std::wstring& exePath, const std::wstring& settingsPath,
                           const wchar_t* extraArgs = nullptr) {
    PROCESS_INFORMATION process = {};
    std::wstring command = L"\"" + exePath + L"\" --settings \"" + settingsPath + L"\"";
    if (extraArgs && extraArgs[0]) {
        command += L" ";
        command += extraArgs;
    }
    STARTUPINFOW startup = {};
    startup.cb = sizeof(startup);
    CreateProcessW(nullptr, &command[0], nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process);
    return process;
}

// 占住「这一段录制」的帧缓存临时文件：测试自己握着它的句柄，并且不共享。
// before 是录制开始之前临时目录里已有的 xre*.tmp；之后新出现的那个就是这一段的。
// 录制结束时程序已经把它关了（要到生成 GIF 时才重新打开、读回），所以这时占得住；
// 占住之后程序读不回录制的画面，生成 GIF 一定失败——用来测「生成失败之后怎么办」。
// 占不住时返回无效句柄（调用方跳过），*error 是最后一次的错误码（一个新文件都没找到时是 0）。
// 之后要 CloseHandle，否则程序删不掉这个临时文件
HANDLE lockRecording(const std::vector<std::wstring>& before, DWORD* error) {
    *error = 0;
    // 独占打开失败时最多重试 1 秒。其他程序可能正在读取刚写完的文件，
    // 等其释放句柄后再尝试锁定，避免因短时占用跳过重试流程的验证。
    for (int attempt = 0; attempt < 20; ++attempt) {
        for (const std::wstring& path : tempRecordings()) {
            if (std::find(before.begin(), before.end(), path) != before.end()) continue;
            const HANDLE lock = CreateFileW(path.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
            if (lock != INVALID_HANDLE_VALUE) return lock;
            *error = GetLastError();
        }
        Sleep(50);
    }
    return INVALID_HANDLE_VALUE;
}

// ---- 白板端到端测试共用的辅助函数 ----

// 进 wmain 开头初始化一次 COM，退出时按配平规矩收掉（WIC 解 GIF / PNG 用）
struct ComScope {
    HRESULT hr = E_FAIL;
    ComScope() { hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED); }
    ~ComScope() {
        if (hr == S_OK || hr == S_FALSE) CoUninitialize();
    }
};

struct WicImage {
    UINT width = 0;
    UINT height = 0;
    std::vector<unsigned char> bgra;  // 自上而下，每像素 4 字节（B、G、R、A）
};

// 用 WIC 把本地的 GIF（第 0 帧）或 PNG 解成 32 位 BGRA。失败返回宽高为 0 的空图。
// COM 接口一律直接 ->Release()，不用 C 风格宏（避免参数求值两次）
WicImage wicDecode(const std::wstring& path) {
    WicImage out;
    IWICImagingFactory* factory = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&factory)))) {
        return out;
    }
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* converter = nullptr;
    if (SUCCEEDED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                                     WICDecodeMetadataCacheOnLoad, &decoder)) &&
        SUCCEEDED(decoder->GetFrame(0, &frame)) &&
        SUCCEEDED(factory->CreateFormatConverter(&converter)) &&
        SUCCEEDED(converter->Initialize(frame, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr,
                                        0.0, WICBitmapPaletteTypeCustom))) {
        UINT w = 0, h = 0;
        if (SUCCEEDED(converter->GetSize(&w, &h)) && w > 0 && h > 0) {
            const UINT stride = w * 4;
            out.bgra.resize((size_t)stride * h);
            if (SUCCEEDED(converter->CopyPixels(nullptr, stride, (UINT)out.bgra.size(), out.bgra.data()))) {
                out.width = w;
                out.height = h;
            } else {
                out.bgra.clear();
            }
        }
    }
    if (converter) converter->Release();
    if (frame) frame->Release();
    if (decoder) decoder->Release();
    factory->Release();
    return out;
}

// 用 WIC 把本地 GIF 的最后一帧解成 32 位 BGRA（[14e] 用：牌子留在最后一帧上）。WIC 解出的是这一帧
// 自己的数据（变化矩形里的像素）；牌子那一块只要在最后一帧里画过，就在这份里。失败返回宽高为 0 的空图
WicImage wicDecodeLastFrame(const std::wstring& path) {
    WicImage out;
    IWICImagingFactory* factory = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&factory)))) {
        return out;
    }
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* converter = nullptr;
    UINT frames = 0;
    if (SUCCEEDED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                                     WICDecodeMetadataCacheOnLoad, &decoder)) &&
        SUCCEEDED(decoder->GetFrameCount(&frames)) && frames > 0 &&
        SUCCEEDED(decoder->GetFrame(frames - 1, &frame)) &&
        SUCCEEDED(factory->CreateFormatConverter(&converter)) &&
        SUCCEEDED(converter->Initialize(frame, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr,
                                        0.0, WICBitmapPaletteTypeCustom))) {
        UINT w = 0, h = 0;
        if (SUCCEEDED(converter->GetSize(&w, &h)) && w > 0 && h > 0) {
            const UINT stride = w * 4;
            out.bgra.resize((size_t)stride * h);
            if (SUCCEEDED(converter->CopyPixels(nullptr, stride, (UINT)out.bgra.size(), out.bgra.data()))) {
                out.width = w;
                out.height = h;
            } else {
                out.bgra.clear();
            }
        }
    }
    if (converter) converter->Release();
    if (frame) frame->Release();
    if (decoder) decoder->Release();
    factory->Release();
    return out;
}

bool channelNear(unsigned char a, int b, int tolerance) { return abs((int)a - b) <= tolerance; }

// 图里有几个像素的颜色落在 (r, g, b) ± tolerance 之内
int countColour(const WicImage& image, int r, int g, int b, int tolerance) {
    if (image.width == 0 || image.height == 0) return 0;
    int hits = 0;
    const size_t total = (size_t)image.width * image.height;
    for (size_t i = 0; i < total; ++i) {
        const unsigned char* px = &image.bgra[i * 4];
        if (channelNear(px[0], b, tolerance) && channelNear(px[1], g, tolerance) &&
            channelNear(px[2], r, tolerance)) {
            ++hits;
        }
    }
    return hits;
}

bool wicPixelIs(const WicImage& image, int x, int y, int r, int g, int b, int tolerance) {
    if (x < 0 || y < 0 || (UINT)x >= image.width || (UINT)y >= image.height) return false;
    const unsigned char* px = &image.bgra[((size_t)y * image.width + (size_t)x) * 4];
    return channelNear(px[0], b, tolerance) && channelNear(px[1], g, tolerance) &&
           channelNear(px[2], r, tolerance);
}

// 距最近一次键鼠输入过了多少毫秒（无符号 32 位差，自然处理 GetTickCount 回绕）
DWORD idleMilliseconds() {
    LASTINPUTINFO info = {};
    info.cbSize = sizeof(info);
    if (!GetLastInputInfo(&info)) return 0;
    return GetTickCount() - info.dwTime;
}

// 系统记的「最后一次键鼠输入」的时刻（取不到返回 0）
DWORD lastInputTick() {
    LASTINPUTINFO info = {};
    info.cbSize = sizeof(info);
    return GetLastInputInfo(&info) ? info.dwTime : 0;
}

// 把「用户的最后一次键鼠输入」和「测试自己注入的」分开记（都是 GetTickCount 的值，差值按带符号的算，回绕也对）：
// g_oursTick 是测试自己最近一次注入被系统登记下来的时刻（0 = 还没注入过）；
// g_userTick 是用户最后一次输入的时刻（0 = 还不知道）。系统只记「最后一次输入」不分是谁，所以每读一次都把
// 不是测试自己那一次的当成用户的记下来；inject() 注入之前也先记一次——之后系统记的就是这次注入了
DWORD g_oursTick = 0;
DWORD g_userTick = 0;

// 读系统的「最后一次输入」：不是测试自己注入的那一次，就是用户碰的，记进 g_userTick
void noteSystemLastInput() {
    const DWORD last = lastInputTick();
    if (last == 0) return;
    if (g_oursTick != 0 && last == g_oursTick) return;  // 就是测试自己那一次
    g_userTick = last;
}

// 统计注入后系统记录的最后输入时间又变化了几次。
// 一次 SendInput 可能产生多个事件，系统可能分批登记这些事件。
// 若只记第一次变化，noteSystemLastInput() 可能把后续事件误判为用户输入，
// 使下一次 realKeysAllowed() 检查跳过本应执行的步骤。
int g_injectGapCount = 0;
bool g_injectGapPrinted = false;

// SendInput 的外壳：全部注入成功才返回 true，并记下系统登记这次注入的时刻。SendInput 是异步的——返回时系统
// 多半还没把这次输入记进「最后一次输入」，所以要等它变了再记（最多等 1 秒）；没等到就兜底记「现在」。
// 首次变化后每 5 毫秒再读一次，连续 100 毫秒不变才记录。
// 时间戳再次变化就重新计时，避免把同批注入的后续事件误判为用户输入。
// 在这段时间内，真实的用户输入也可能被计入测试事件。
// 端到端测试中所有真实键鼠事件都通过这个函数注入，统一记录时间。
bool inject(INPUT* inputs, UINT count) {
    noteSystemLastInput();  // 注入之前那一次输入是谁的先记下
    const DWORD before = lastInputTick();
    const UINT sent = SendInput(count, inputs, sizeof(INPUT));
    if (sent == 0) return false;
    DWORD ours = GetTickCount();  // 兜底：最多等 1 秒还没等到登记就记「现在」
    for (int i = 0; i < 40; ++i) {
        const DWORD now = lastInputTick();
        if (now != before) {
            ours = now;
            break;
        }
        Sleep(25);
    }
    // 等它稳下来：100 毫秒里不再变才算记准。又变了就把它也当成这次注入的、重新盯（最多 20 轮兜底）
    for (int round = 0; round < 20; ++round) {
        const DWORD deadline = GetTickCount() + 100;
        bool changed = false;
        while ((int)(GetTickCount() - deadline) < 0) {
            Sleep(5);
            const DWORD now = lastInputTick();
            if (now != ours) {
                const long gap = (long)(int)(now - ours);
                ours = now;
                changed = true;
                ++g_injectGapCount;
                if (!g_injectGapPrinted) {
                    g_injectGapPrinted = true;
                    std::printf("    注入之后系统登记的时刻又变了（稳定期里）: 前后差 %ld 毫秒\n", gap);
                }
            }
        }
        if (!changed) break;
    }
    g_oursTick = ours;
    return sent == count;
}

// 注入真实按键或点击前必须确认用户已空闲至少 30 秒。测试与用户共用输入会话，Ctrl 按着的
// 那一小段里用户敲字母就成了 Ctrl + 字母，Shift 按着时敲的字变大写；2 秒护不住（用户停下来看个页面就超了）。
// 测试自己注入的不算「用户碰的」：连着做的几步（按 Shift、再 Ctrl+Z、再 Ctrl+Y、驱动菜单的一串方向键）不用
// 每步重等 30 秒。用户一碰键鼠，之后 30 秒内都不放行。还不知道用户最后一次是什么时候（取不到）时不放行
bool realKeysAllowed() {
    noteSystemLastInput();
    if (g_userTick == 0) return false;
    return (LONG)(GetTickCount() - g_userTick) >= 30000;
}

// 把指针真的挪到 (x, y)（SendInput，按整个虚拟桌面换算成绝对坐标；SetCursorPos 不算输入）。
// 真点击前后的挪动一律走它：[1e] 的真点击和 [12d] 的 clickAt 共用这一份
bool movePointerTo(int x, int y) {
    INPUT move = {};
    move.type = INPUT_MOUSE;
    move.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    move.mi.dx = (LONG)((x - GetSystemMetrics(SM_XVIRTUALSCREEN)) * 65535.0 /
                        (GetSystemMetrics(SM_CXVIRTUALSCREEN) - 1));
    move.mi.dy = (LONG)((y - GetSystemMetrics(SM_YVIRTUALSCREEN)) * 65535.0 /
                        (GetSystemMetrics(SM_CYVIRTUALSCREEN) - 1));
    return inject(&move, 1);
}

// 松开测试按下的 Ctrl（万一前面的流程提前退出，也要确保不把 Ctrl 留在按着的状态）
void releaseModifier() {
    INPUT up = {};
    up.type = INPUT_KEYBOARD;
    up.ki.wVk = VK_CONTROL;
    up.ki.dwFlags = KEYEVENTF_KEYUP;
    inject(&up, 1);
}

// realKeysAllowed() 放行才真按住 Ctrl（用户 30 秒内没碰键鼠；连着的几步不重等），并等到白板画布去掉
// WS_EX_TRANSPARENT（最多等 1 秒）。没放行（用户在用电脑）、或者没等到时返回 false（失败前保证把 Ctrl 松开）
bool holdModifier(HWND canvas) {
    if (!canvas) return false;
    if (!realKeysAllowed()) return false;
    INPUT down = {};
    down.type = INPUT_KEYBOARD;
    down.ki.wVk = VK_CONTROL;
    if (!inject(&down, 1)) return false;
    const bool ready =
        waitUntil(1000, [&] { return (GetWindowLongPtrW(canvas, GWL_EXSTYLE) & WS_EX_TRANSPARENT) == 0; });
    if (!ready) {
        releaseModifier();
        return false;
    }
    return true;
}

// 按住 Shift 约束形状。调用方负责确认空闲，可经 holdModifier 检查。
// 单独按 Shift 前要先检查 realKeysAllowed()。
bool pressShift() {
    INPUT down = {};
    down.type = INPUT_KEYBOARD;
    down.ki.wVk = VK_SHIFT;
    return inject(&down, 1);
}

// 松开测试按下的 Shift（与 pressShift 配对；提前退出的路径也要调）
void releaseShift() {
    INPUT up = {};
    up.type = INPUT_KEYBOARD;
    up.ki.wVk = VK_SHIFT;
    up.ki.dwFlags = KEYEVENTF_KEYUP;
    inject(&up, 1);
}

// pressPauseHotkey 以 Pressed 表示按下与松开事件均已成功注入。
// 若两次操作之间有用户输入，守卫返回 GuardBlocked，调用方打印 SKIP 并跳过检查。
// SendInput 未能注入全部事件时返回 SendFailed，按测试失败处理。
enum class RealPress { Pressed, GuardBlocked, SendFailed };

// 录制时按默认暂停热键 Ctrl+Alt+S，热键设置小窗另用 Ctrl+Alt+Space 验证空格输入。
// 投 WM_HOTKEY 只测得到程序自己的处理链路；真键还要过「系统热键分发」这一层——低级键盘钩子、输入法
// 在它之前。realKeysAllowed() 放行才按（用户 30 秒内碰过键鼠时调用方打印 SKIP）；按下的顺序
// Ctrl↓ Alt↓ 主键↓ 主键↑ Alt↑ Ctrl↑，中间留一会儿让程序线程看到键态、系统把 WM_HOTKEY 发出去。
// 两次 inject() 之间、以及第二次之后各看一眼系统的「最后一次输入」：变了说明这几下之间有不是测试自己
// 注入的输入登记进来（守卫在两步之间变成不放行就是这么来的）——只打印，守卫不动
RealPress pressPauseHotkey(WORD key) {
    if (!realKeysAllowed()) return RealPress::GuardBlocked;
    const DWORD userBefore = g_userTick;
    const auto noteNewInput = [&](const char* when) {
        noteSystemLastInput();
        if (g_userTick == userBefore) return;
        if (g_oursTick == 0) {
            // 首次注入前还没有可供比较的测试输入时间。
            std::printf("    这几下之间系统登记了新的输入（%s）: 测试还没有注入过，没有「离最近一次注入」的参照\n",
                        when);
        } else {
            std::printf("    这几下之间系统登记了新的输入（%s）: 那一笔离测试自己最近一次注入 %ld 毫秒\n", when,
                        (long)(int)(g_userTick - g_oursTick));
        }
    };
    INPUT downs[3] = {};
    downs[0].type = INPUT_KEYBOARD; downs[0].ki.wVk = VK_CONTROL;
    downs[1].type = INPUT_KEYBOARD; downs[1].ki.wVk = VK_MENU;
    downs[2].type = INPUT_KEYBOARD; downs[2].ki.wVk = key;
    if (!inject(downs, 3)) return RealPress::SendFailed;
    noteNewInput("按下之后");
    Sleep(250);
    INPUT ups[3] = {};
    ups[0].type = INPUT_KEYBOARD; ups[0].ki.wVk = key; ups[0].ki.dwFlags = KEYEVENTF_KEYUP;
    ups[1].type = INPUT_KEYBOARD; ups[1].ki.wVk = VK_MENU; ups[1].ki.dwFlags = KEYEVENTF_KEYUP;
    ups[2].type = INPUT_KEYBOARD; ups[2].ki.wVk = VK_CONTROL; ups[2].ki.dwFlags = KEYEVENTF_KEYUP;
    if (!inject(ups, 3)) return RealPress::SendFailed;
    noteNewInput("松开之后");
    return RealPress::Pressed;
}

// 真按住 Ctrl 的同时给 window 投一个 WM_KEYDOWN（截图、贴图的窗口过程读的是真键状态），再松开 Ctrl。
// 先睡一小会儿，让对方线程把注入的 Ctrl 记进键状态，它处理投过去的 WM_KEYDOWN 时 GetKeyState 才读得到。
// realKeysAllowed() 不放行（用户 30 秒内碰过键鼠）时不投，返回 false。真按键一律走 inject()，它记下注入的时刻
bool tapWithCtrl(HWND window, WPARAM vk) {
    if (!window || !realKeysAllowed()) return false;
    INPUT down = {};
    down.type = INPUT_KEYBOARD;
    down.ki.wVk = VK_CONTROL;
    if (!inject(&down, 1)) return false;
    Sleep(80);
    PostMessageW(window, WM_KEYDOWN, vk, 0);
    Sleep(50);
    releaseModifier();
    return true;
}

// 从屏幕 (x, y) 抓 1×1（含分层窗口），核对颜色是不是 (r, g, b) ± tolerance
bool screenPixelIs(int x, int y, int r, int g, int b, int tolerance) {
    HDC memory = nullptr;
    HBITMAP bitmap = nullptr;
    HGDIOBJ old = nullptr;
    void* bits = nullptr;
    if (!createShotBitmap(1, 1, memory, bitmap, old, bits)) {
        freeShotBitmap(memory, bitmap, old);
        return false;
    }
    HDC screen = GetDC(nullptr);
    BitBlt(memory, 0, 0, 1, 1, screen, x, y, SRCCOPY | CAPTUREBLT);
    ReleaseDC(nullptr, screen);
    GdiFlush();
    const unsigned char* px = (const unsigned char*)bits;
    const bool ok = channelNear(px[0], b, tolerance) && channelNear(px[1], g, tolerance) &&
                    channelNear(px[2], r, tolerance);
    freeShotBitmap(memory, bitmap, old);
    return ok;
}

std::vector<unsigned char> grabRect(RECT rect);

// 屏幕 (x, y0) 往下 height 个像素里差不多是 (r, g, b) 的有几个（量一条横线有多粗）。
// 整条一次 BitBlt 抓完再扫内存，避免逐像素抓屏在 DWM 下拖慢上千倍
int screenColumnCount(int x, int y0, int height, int r, int g, int b, int tolerance) {
    if (height <= 0) return 0;
    const std::vector<unsigned char> px = grabRect(RECT{x, y0, x + 1, y0 + height});
    if (px.size() != (size_t)height * 4) return 0;
    int hits = 0;
    for (int dy = 0; dy < height; ++dy) {
        const unsigned char* p = &px[(size_t)dy * 4];
        if (channelNear(p[0], b, tolerance) && channelNear(p[1], g, tolerance) && channelNear(p[2], r, tolerance)) {
            ++hits;
        }
    }
    return hits;
}

// 屏幕 (x, y) 起 w × h 的那块里差不多是 (r, g, b) 的像素的外接矩形；一个都没有返回空矩形。
// 整块一次 BitBlt 抓完再按顶行在前顺序扫内存，避免逐像素抓屏把端到端拖超时
RECT screenColourBounds(int x, int y, int w, int h, int r, int g, int b, int tolerance) {
    RECT bounds = {0, 0, 0, 0};
    if (w <= 0 || h <= 0) return bounds;
    const std::vector<unsigned char> px = grabRect(RECT{x, y, x + w, y + h});
    if (px.size() != (size_t)w * h * 4) return bounds;
    for (int dy = 0; dy < h; ++dy) {
        for (int dx = 0; dx < w; ++dx) {
            const unsigned char* p = &px[((size_t)dy * w + dx) * 4];
            if (!channelNear(p[0], b, tolerance) || !channelNear(p[1], g, tolerance) ||
                !channelNear(p[2], r, tolerance)) {
                continue;
            }
            const int xx = x + dx;
            const int yy = y + dy;
            if (bounds.right <= bounds.left) {
                bounds = RECT{xx, yy, xx + 1, yy + 1};
            } else {
                if (xx < bounds.left) bounds.left = xx;
                if (yy < bounds.top) bounds.top = yy;
                if (xx + 1 > bounds.right) bounds.right = xx + 1;
                if (yy + 1 > bounds.bottom) bounds.bottom = yy + 1;
            }
        }
    }
    return bounds;
}

// ---- 验证复选框的勾选标记使用主题色 ----

// 把主窗口整张打印到一块 32 位缓冲里（顶行在前，BGRX；PrintWindow + PW_RENDERFULLCONTENT：
// 不要求主窗口露在最前面，子控件的主题画法跟着出来）。返回窗口的宽高
bool printMain(HWND main, std::vector<unsigned char>& out, int& width, int& height) {
    RECT rect = {};
    if (!GetWindowRect(main, &rect)) return false;
    width = rect.right - rect.left;
    height = rect.bottom - rect.top;
    if (width <= 0 || height <= 0) return false;
    out.assign((size_t)width * height * 4, 0);
    HDC memory = nullptr;
    HBITMAP bitmap = nullptr;
    HGDIOBJ old = nullptr;
    void* bits = nullptr;
    if (!createShotBitmap(width, height, memory, bitmap, old, bits)) {
        freeShotBitmap(memory, bitmap, old);
        return false;
    }
    // 先铺一层洋红：没画到的地方一眼看得出
    for (int i = 0; i < width * height; ++i) {
        ((unsigned char*)bits)[i * 4] = 255;
        ((unsigned char*)bits)[i * 4 + 1] = 0;
        ((unsigned char*)bits)[i * 4 + 2] = 255;
    }
    const bool ok = PrintWindow(main, memory, 0x00000002 /* PW_RENDERFULLCONTENT */) != 0;
    GdiFlush();
    if (ok) memcpy(out.data(), bits, out.size());
    freeShotBitmap(memory, bitmap, old);
    return ok;
}

// 复选框里主题方框内部的像素（主窗口的打印结果 + 那个控件，RGB 写进 out）。
// 方框在客户区左边、上下居中，16 × 16（按控件自己的 DPI 放大）；取样点取上部正中（宽的一半、高的四分
// 之一）——勾的那条线从左下画到右上，正中间落在它的抗锯齿边上，上部正中才是干净的方框底色；
// 取到洋红说明打印没画到它
bool checkboxPixelInPrint(HWND main, HWND checkbox, const unsigned char* print, int width, int height,
                          unsigned char* out) {
    RECT client = {};
    if (!GetClientRect(checkbox, &client) || client.right <= 0 || client.bottom <= 0) return false;
    const int box = MulDiv(16, (int)GetDpiForWindow(checkbox), 96);
    const int top = ((int)client.bottom - box) / 2;
    POINT at = {box / 2, top + box / 4};
    ClientToScreen(checkbox, &at);
    RECT windowRect = {};
    if (!GetWindowRect(main, &windowRect)) return false;
    const int x = at.x - windowRect.left;
    const int y = at.y - windowRect.top;
    if (x < 0 || y < 0 || x >= width || y >= height) return false;  // 读取像素前检查横纵坐标。
    const unsigned char* px = print + ((size_t)y * width + (size_t)x) * 4;
    if (px[0] == 255 && px[1] == 0 && px[2] == 255) return false;  // 洋红：没画到
    out[0] = px[2];
    out[1] = px[1];
    out[2] = px[0];  // BGRX → RGB
    return true;
}

// 主窗口当前页上显示着的每个 BS_AUTOCHECKBOX：用 BM_SETCHECK 勾上（不用 BM_CLICK——那会触发命令、
// 改设置），框心的像素都得和基准一致。基准取「录制鼠标指针」（通用页）或「系统声音」（视频页）——
// 它们一直套着主题画法，勾起后框里是主题的深强调色；没套主题的系统复选框勾起后是视觉样式的深蓝，
// 和基准对不上。读完把每个框恢复成原来的勾。主窗口的 DPI 不是 96 时取样不准：打印 SKIP 放弃。
// 读取失败时打印对应控件信息并计为失败。
// 返回实际核到的框数（跳过返回 -1）
int checkCheckboxTicks(HWND main) {
    const int dpi = (int)GetDpiForWindow(main);
    if (dpi != 96) {
        std::printf("    SKIP: 主窗口的 DPI 是 %d 不是 96，复选框勾色的核对取样不准，跳过\n", dpi);
        return -1;
    }
    std::vector<HWND> boxes;
    EnumChildWindows(main, [](HWND child, LPARAM lp) -> BOOL {
        wchar_t cls[16] = {};
        if (GetClassNameW(child, cls, 16) == 0 || wcscmp(cls, L"Button") != 0) return TRUE;
        const LONG_PTR style = GetWindowLongPtrW(child, GWL_STYLE);
        if ((style & BS_TYPEMASK) != BS_AUTOCHECKBOX || !(style & WS_VISIBLE)) return TRUE;
        ((std::vector<HWND>*)lp)->push_back(child);
        return TRUE;
    }, (LPARAM)&boxes);
    // 基准：当前页上一直套着主题画法的那个复选框（通用页是「录制鼠标指针」，视频页是「系统声音」）
    HWND reference = nullptr;
    for (int id : {app::CmdRecordPointer, app::CmdAudioSystem}) {
        const HWND candidate = GetDlgItem(main, id);
        if (candidate && std::find(boxes.begin(), boxes.end(), candidate) != boxes.end()) {
            reference = candidate;
            break;
        }
    }
    CHECK(reference != nullptr);
    if (!reference) return -1;
    std::vector<int> original;
    for (HWND box : boxes) original.push_back((int)send(box, BM_GETCHECK, 0, 0));
    for (HWND box : boxes) {  // 全部勾上，读的是同一张打印
        send(box, BM_SETCHECK, BST_CHECKED, 0);
        UpdateWindow(box);
    }
    std::vector<unsigned char> print;
    int width = 0;
    int height = 0;
    unsigned char want[4] = {};
    const bool printed = printMain(main, print, width, height);
    const bool gotReference =
        printed && checkboxPixelInPrint(main, reference, print.data(), width, height, want);
    for (size_t i = 0; i < boxes.size(); ++i) {  // 恢复原来的勾
        send(boxes[i], BM_SETCHECK, original[i], 0);
        UpdateWindow(boxes[i]);
    }
    CHECK(printed && gotReference);
    if (!printed || !gotReference) return -1;
    int compared = 0;
    for (size_t i = 0; i < boxes.size(); ++i) {
        unsigned char px[4] = {};
        if (!checkboxPixelInPrint(main, boxes[i], print.data(), width, height, px)) {
            // 取不到像素的框不静默跳过：打印是哪个、照失败算（不然「核对了 N 个」会多报）
            wchar_t text[64] = {};
            GetWindowTextW(boxes[i], text, 64);
            char utf8[192] = {};
            WideCharToMultiByte(CP_UTF8, 0, text, -1, utf8, (int)sizeof(utf8), nullptr, nullptr);
            std::printf("    「%s」的像素取不到（打印里没画到），这一个没核对\n", utf8);
            CHECK(false);
            continue;
        }
        ++compared;
        const bool closeTo = abs((int)px[0] - (int)want[0]) <= 24 && abs((int)px[1] - (int)want[1]) <= 24 &&
                             abs((int)px[2] - (int)want[2]) <= 24;
        if (!closeTo) {  // 哪一个没套主题，一眼看得出来
            wchar_t text[64] = {};
            GetWindowTextW(boxes[i], text, 64);
            char utf8[192] = {};
            WideCharToMultiByte(CP_UTF8, 0, text, -1, utf8, (int)sizeof(utf8), nullptr, nullptr);
            std::printf("    「%s」勾起后框心是 (%d, %d, %d)，基准（主题）是 (%d, %d, %d)\n", utf8, px[0],
                        px[1], px[2], want[0], want[1], want[2]);
        }
        CHECK(closeTo);
    }
    CHECK(compared > 0);  // 一个都核不到不算核对过
    std::printf("    复选框勾色：核对了 %d 个\n", compared);
    return compared;
}

// 语言下拉框收起时仍应显示右侧箭头。误用复选框样式会让箭头消失。
// 从主窗口的打印结果中取下拉框右端的按钮区域，统计其中偏离窗口底色的像素。
// 按钮宽度取 SM_CXVSCROLL 再加按 DPI 缩放的 6 像素。有箭头时，通道差至少为 24 的像素应有几个到几十个
//（Windows 11 的箭头是一条细折线，96 DPI 下不多），被画成复选框时那一块是纯底色、差值恰好是 0。
// 窗口底色取同一行里下拉框右边的地方（那一行右边没有别的控件）。按钮宽度直接取控件 DPI 下的系统值。
// maxDiff（可以给空）收下量到的最大的通道差。返回这样的像素数；取不到（打印里没画到、量不出几何）返回 -1
int dropdownArrowPixels(HWND main, HWND combo, const unsigned char* print, int width, int height, int* maxDiff) {
    const int dpi = (int)GetDpiForWindow(combo);
    if (!dpi) return -1;
    // CBS_DROPDOWNLIST：第 0 项的高就是收起时那一格的高（窗口自己的矩形连拉开之后的列表一起算，不能用它）
    const int closed = (int)send(combo, CB_GETITEMHEIGHT, 0, 0);
    const int button = GetSystemMetricsForDpi(SM_CXVSCROLL, dpi) + MulDiv(6, dpi, 96);
    RECT comboRect = {};
    RECT mainRect = {};
    if (closed <= 0 || !GetWindowRect(combo, &comboRect) || !GetWindowRect(main, &mainRect)) return -1;
    const int right = comboRect.right - mainRect.left;
    const int top = comboRect.top - mainRect.top;
    const int bx = right + MulDiv(16, dpi, 96);
    const int by = top + closed / 2;
    if (right - button < 0 || bx >= width || top < 0 || top + closed > height) return -1;
    const unsigned char* bg = print + ((size_t)by * width + bx) * 4;
    if (bg[0] == 255 && bg[1] == 0 && bg[2] == 255) return -1;  // 洋红：没画到
    int marks = 0;
    int largest = 0;
    for (int y = top; y < top + closed; ++y) {
        for (int x = right - button; x < right; ++x) {
            const unsigned char* px = print + ((size_t)y * width + x) * 4;
            if (px[0] == 255 && px[1] == 0 && px[2] == 255) return -1;  // 洋红：没画到
            const int diff = std::max({abs((int)px[0] - (int)bg[0]), abs((int)px[1] - (int)bg[1]),
                                       abs((int)px[2] - (int)bg[2])});
            if (diff > largest) largest = diff;
            if (diff >= 24) ++marks;
        }
    }
    if (maxDiff) *maxDiff = largest;
    return marks;
}

// 解出来的图里竖着的一列 x 上差不多是 (r, g, b) 的像素有几个
int columnCountInImage(const WicImage& image, int x, int r, int g, int b, int tolerance) {
    int hits = 0;
    for (UINT y = 0; y < image.height; ++y) {
        if (wicPixelIs(image, x, (int)y, r, g, b, tolerance)) ++hits;
    }
    return hits;
}

// 贴图的投影留白随窗口 DPI 缩放。96 DPI 下左、右、上各 10 像素，下方 13 像素。
void pinMargins(HWND pin, int* side, int* below) {
    const UINT dpi = GetDpiForWindow(pin) ? GetDpiForWindow(pin) : 96;
    if (side) *side = MulDiv(10, (int)dpi, 96);
    if (below) *below = MulDiv(13, (int)dpi, 96);
}

// 贴图里图画的矩形（屏幕坐标）：窗口矩形去掉四周留给投影的边
RECT pinPictureRect(HWND pin) {
    RECT wr = {};
    GetWindowRect(pin, &wr);
    int side = 0;
    int below = 0;
    pinMargins(pin, &side, &below);
    return RECT{wr.left + side, wr.top + side, wr.right - side, wr.bottom - below};
}

// 窗口在系统 Z 序里的位置（最靠前的是 0，越往后越大；不在顶层窗口链里返回 -1）
int zIndex(HWND target) {
    if (!target) return -1;
    int index = 0;
    for (HWND w = GetTopWindow(nullptr); w; w = GetWindow(w, GW_HWNDNEXT), ++index) {
        if (w == target) return index;
    }
    return -1;
}

// 工具条第 index 个按钮在工具条客户区里的中心点。白板和截图的工具条同一套几何：
// 第一行 [9 个工具] │ [撤销] [重做] [清空] │ [动作按钮]，第二行 5 色 + 粗细菜单 + 提示。
// 动作按钮白板是「复制为图片 存成 PNG 关闭白板」（第一行 15 个，96 DPI 卡片 518）、
// 截图是「贴图 存成 PNG 复制 取消」（16 个，550，多「贴图」）。
// 优先取 GetDpiForWindow(bar)，取不到时按客户区宽度反推（96 DPI 下白板分层宽 538、非分层 518；
// 截图 570、550）
POINT barButtonCentre(HWND bar, int index) {
    wchar_t cls[64] = {};
    GetClassNameW(bar, cls, 64);
    const bool isShot = wcsstr(cls, L"Shot") != nullptr;  // xrec_ShotBar
    const int row1 = isShot ? 16 : 15;
    const int card96 = isShot ? 550 : 518;
    RECT client = {};
    GetClientRect(bar, &client);
    const bool layered = (GetWindowLongPtrW(bar, GWL_EXSTYLE) & WS_EX_LAYERED) != 0;
    UINT dpi = GetDpiForWindow(bar);
    if (!dpi) dpi = (UINT)MulDiv(client.right, 96, layered ? card96 + 20 : card96);
    if (!dpi) dpi = 96;
    auto sc = [&](int v) { return MulDiv(v, (int)dpi, 96); };
    const int shadowSide = layered ? sc(10) : 0;
    const int pad = sc(8);
    const int btnW = sc(28);
    const int btnH = sc(28);
    const int gap = sc(4);
    const int rowGap = sc(8);
    const int divPad = sc(8);
    const int divW = sc(1) > 1 ? sc(1) : 1;
    const int colorW = sc(24);
    const int groupGap = sc(12);

    RECT box = {};
    const int y1 = shadowSide + pad;
    if (index >= 0 && index < row1) {
        int x = shadowSide + pad;
        for (int i = 0; i < 9; ++i) {
            if (i == index) box = RECT{x, y1, x + btnW, y1 + btnH};
            x += btnW + (i < 8 ? gap : 0);
        }
        x += divPad + divW + divPad;
        for (int i = 9; i < 12; ++i) {  // 撤销 重做 清空
            if (i == index) box = RECT{x, y1, x + btnW, y1 + btnH};
            x += btnW + (i < 11 ? gap : 0);
        }
        x += divPad + divW + divPad;
        for (int i = 12; i < row1; ++i) {  // 截图：贴图 存成 PNG 复制 取消；白板：复制为图片 存成 PNG 关闭
            if (i == index) box = RECT{x, y1, x + btnW, y1 + btnH};
            x += btnW + (i < row1 - 1 ? gap : 0);
        }
    } else if (index >= row1 && index < row1 + 6) {
        const int y2 = y1 + btnH + rowGap;
        int x = shadowSide + pad;
        for (int i = row1; i < row1 + 5; ++i) {
            if (i == index) box = RECT{x, y2, x + colorW, y2 + btnH};
            x += colorW + (i < row1 + 4 ? gap : 0);
        }
        x += groupGap;
        if (index == row1 + 5) box = RECT{x, y2, x + sc(92), y2 + btnH};
    }
    return POINT{(box.left + box.right) / 2, (box.top + box.bottom) / 2};
}

// 白板端到端用的白底靶子：不置顶（白板画布在置顶最底层，它才能落在画布下面），纯白背景
const wchar_t* const kBackdropClass = L"ui_smoke_backdrop";

LRESULT CALLBACK backdropProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_ERASEBKGND || msg == WM_PAINT) {
        PAINTSTRUCT ps = {};
        HDC dc = msg == WM_PAINT ? BeginPaint(hwnd, &ps) : (HDC)wParam;
        RECT rc = {};
        GetClientRect(hwnd, &rc);
        FillRect(dc, &rc, (HBRUSH)GetStockObject(WHITE_BRUSH));
        if (msg == WM_PAINT) EndPaint(hwnd, &ps);
        return msg == WM_ERASEBKGND ? 1 : 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

HWND createBackdropWindow(int x, int y, int width, int height) {
    WNDCLASSW cls = {};
    cls.lpfnWndProc = &backdropProc;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpszClassName = kBackdropClass;
    RegisterClassW(&cls);
    return CreateWindowExW(WS_EX_TOOLWINDOW, kBackdropClass, L"ui_smoke backdrop", WS_POPUP, x, y, width, height,
                           nullptr, nullptr, cls.hInstance, nullptr);
}

// [12d] 用的纯色靶子：也是不置顶，但是蓝色——系统给藏着的主窗口画出来的「空框」内容是白的、标题栏是浅灰的，
// 蓝色底上一眼看得出
const wchar_t* const kPadClass = L"ui_smoke_pad";
constexpr COLORREF kPadColour = RGB(52, 120, 200);

LRESULT CALLBACK padProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_ERASEBKGND || msg == WM_PAINT) {
        PAINTSTRUCT ps = {};
        HDC dc = msg == WM_PAINT ? BeginPaint(hwnd, &ps) : (HDC)wParam;
        RECT rc = {};
        GetClientRect(hwnd, &rc);
        HBRUSH brush = CreateSolidBrush(kPadColour);
        FillRect(dc, &rc, brush);
        DeleteObject(brush);
        if (msg == WM_PAINT) EndPaint(hwnd, &ps);
        return msg == WM_ERASEBKGND ? 1 : 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

struct PadStart {
    int x = 0, y = 0, width = 0, height = 0;
    bool topmost = false;   // 置顶（[14e] 的牌子核对用；[12d] 的靶子不能置顶，播放器要开在它上面）
    HWND window = nullptr;  // 线程里建好了窗口写回来
};

// 靶子开在自己的线程上（有自己的消息循环）。主线程在 [12d] 这一段大多是 Sleep 等着、不取消息：窗口所在的
// 线程 5 秒不取消息，系统就判定它「没响应」，给它换上一个类名是 Ghost 的替身窗口顶在原处——画面没变，
// 此时 WindowFromPoint 返回替身的句柄，会让遮挡检查误判靶子被挡住。
DWORD WINAPI padThread(void* parameter) {
    PadStart* start = (PadStart*)parameter;
    WNDCLASSW cls = {};
    cls.lpfnWndProc = &padProc;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpszClassName = kPadClass;
    RegisterClassW(&cls);
    start->window = CreateWindowExW((start->topmost ? WS_EX_TOPMOST : 0) | WS_EX_TOOLWINDOW, kPadClass,
                                    L"ui_smoke pad", WS_POPUP, start->x, start->y, start->width, start->height,
                                    nullptr, nullptr, cls.hInstance, nullptr);
    if (!start->window) return 0;
    ShowWindow(start->window, SW_SHOWNOACTIVATE);
    // 创建时指定 WS_EX_TOPMOST 后再用 SetWindowPos 明确设置置顶状态，
    // 以便后续通过 WindowFromPoint 判断靶子是否被其他窗口遮挡。
    if (start->topmost) SetWindowPos(start->window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    UpdateWindow(start->window);
    MSG message = {};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return 0;
}

// 显示一块纯色靶子（显示着，不激活；topmost 为真时置顶）。线程起不来时返回空。用完调 closePad
HWND openPad(int x, int y, int width, int height, HANDLE& thread, bool topmost = false) {
    thread = nullptr;
    PadStart start = {x, y, width, height, topmost, nullptr};
    thread = CreateThread(nullptr, 0, &padThread, &start, 0, nullptr);
    if (!thread) return nullptr;
    waitUntil(3000, [&] { return start.window != nullptr; });
    Sleep(100);  // 等它画出来
    return start.window;
}

// 收掉靶子：窗口是它自己线程上的，只能请那条线程销毁
void closePad(HWND pad, HANDLE thread) {
    if (pad) PostMessageW(pad, WM_CLOSE, 0, 0);
    if (thread) {
        WaitForSingleObject(thread, 3000);
        CloseHandle(thread);
    }
}

// 屏幕上 rect 这一块的像素（自上而下，每像素 4 个字节 B、G、R、A）。直接从屏幕上抓（和系统合成同步，
// 连分层窗口一起），所以遮罩、分层窗口盖在上面也算。抓不到返回空的
std::vector<unsigned char> grabRect(RECT rect) {
    const int width = rect.right - rect.left;
    const int height = rect.bottom - rect.top;
    std::vector<unsigned char> pixels;
    if (width <= 0 || height <= 0) return pixels;
    HDC memory = nullptr;
    HBITMAP bitmap = nullptr;
    HGDIOBJ old = nullptr;
    void* bits = nullptr;
    if (!createShotBitmap(width, height, memory, bitmap, old, bits)) {
        freeShotBitmap(memory, bitmap, old);
        return pixels;
    }
    HDC screen = GetDC(nullptr);
    BitBlt(memory, 0, 0, width, height, screen, rect.left, rect.top, SRCCOPY | CAPTUREBLT);
    ReleaseDC(nullptr, screen);
    GdiFlush();
    pixels.assign((unsigned char*)bits, (unsigned char*)bits + (size_t)width * height * 4);
    freeShotBitmap(memory, bitmap, old);
    return pixels;
}

// 等桌面合成刷两次，让刚切完的窗口或按钮真正上屏（ui_smoke 不链 dwmapi.lib，按需取函数指针）
void flushDwmTwice() {
    using DwmFlushFn = HRESULT(WINAPI*)();
    static DwmFlushFn fn = []() -> DwmFlushFn {
        HMODULE mod = LoadLibraryW(L"dwmapi.dll");
        return mod ? (DwmFlushFn)GetProcAddress(mod, "DwmFlush") : nullptr;
    }();
    if (fn) {
        fn();
        fn();
    } else {
        Sleep(35);
    }
}

bool isHighContrast() {
    HIGHCONTRASTW hc = {};
    hc.cbSize = sizeof(hc);
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0) && (hc.dwFlags & HCF_HIGHCONTRASTON) != 0;
}

// 屏幕上 rect 这一块里，颜色和屏幕上 reference 那一点差得多的像素占多少（0..1）。抓不到时返回 -1。
// 那一块要是纯色的底（靶子）：选区器的遮罩压上来时它和 reference 一起变暗，比出来还是一样
double offColourFraction(RECT rect, POINT reference) {
    const int width = rect.right - rect.left;
    const int height = rect.bottom - rect.top;
    const std::vector<unsigned char> pixels = grabRect(rect);
    const std::vector<unsigned char> ref = grabRect(RECT{reference.x, reference.y, reference.x + 1, reference.y + 1});
    if (pixels.empty() || ref.empty()) return -1.0;
    size_t off = 0;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const unsigned char* p = &pixels[((size_t)y * width + x) * 4];
            const int delta = abs((int)p[0] - (int)ref[0]) + abs((int)p[1] - (int)ref[1]) +
                              abs((int)p[2] - (int)ref[2]);
            if (delta > 24) ++off;
        }
    }
    return (double)off / (double)((size_t)width * height);
}

// 挪过一个窗口（[8]：主窗口换了一块缩放比例不同的显示器，或者挪回来；三个小窗同）之后，屏幕上它客户区的像素要和
// 「整块重画之后」一模一样：旧位置上的画面不许留在原地。抓的是屏幕上的真实像素——PrintWindow（连 PW_RENDERFULLCONTENT
// 也是）会让窗口重新画一遍，残留抓不到。所以窗口得露在最前面：锁屏、被别的窗口挡着时抓不到它的真实像素，
// 打印 SKIP、不核对
void checkNoStaleClientPixels(HWND main, const char* when) {
    if (isHighContrast()) {
        std::printf("    SKIP (%s): 高对比度下色板跟着系统走，跳过挪窗口之后的像素核对\n", when);
        return;
    }
    flushDwmTwice();
    RECT client = {};
    if (!GetClientRect(main, &client)) {
        CHECK(false);
        return;
    }
    POINT origin = {client.left, client.top};
    ClientToScreen(main, &origin);
    OffsetRect(&client, origin.x, origin.y);
    const int width = client.right - client.left;
    const int height = client.bottom - client.top;
    if (width <= 0 || height <= 0) {
        CHECK(false);
        return;
    }
    const auto isBasePixel = [](const unsigned char* px) {
        return abs((int)px[0] - 250) <= 2 && abs((int)px[1] - 248) <= 2 && abs((int)px[2] - 247) <= 2;
    };
    const std::vector<unsigned char> corner =
        grabRect(RECT{client.left + 6, client.top + 4, client.left + 7, client.top + 5});
    if (corner.size() < 4 || !isBasePixel(corner.data())) {
        std::printf("    SKIP (%s): 窗口顶部空白处非底色（锁屏或被挡），跳过挪窗口之后的像素核对\n", when);
        return;
    }
    // 四角和正中最上面都得是这个窗口：被别的窗口挡住的那一块抓到的是别人的像素，比了也白比
    const POINT probes[5] = {
        {client.left + 4, client.top + 4},         {client.right - 5, client.top + 4},
        {client.left + 4, client.bottom - 5},      {client.right - 5, client.bottom - 5},
        {(client.left + client.right) / 2, (client.top + client.bottom) / 2},
    };
    for (const POINT& pt : probes) {
        const HWND under = WindowFromPoint(pt);
        if (!under || GetAncestor(under, GA_ROOT) != main) {
            std::printf("    SKIP (%s): 窗口在 (%ld,%ld) 处被其他窗口遮挡，跳过挪窗口之后的像素核对\n", when,
                        (long)pt.x, (long)pt.y);
            return;
        }
    }
    const std::vector<unsigned char> before = grabRect(client);
    RedrawWindow(main, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
    flushDwmTwice();
    const std::vector<unsigned char> after = grabRect(client);
    if (before.size() != (size_t)width * height * 4 || after.size() != (size_t)width * height * 4) {
        std::printf("    SKIP (%s): 抓不到窗口的屏幕像素，跳过挪窗口之后的像素核对\n", when);
        return;
    }
    size_t stale = 0;
    POINT first = {-1, -1};
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const unsigned char* p = &before[((size_t)y * width + x) * 4];
            const unsigned char* q = &after[((size_t)y * width + x) * 4];
            if (abs((int)p[0] - (int)q[0]) > 2 || abs((int)p[1] - (int)q[1]) > 2 ||
                abs((int)p[2] - (int)q[2]) > 2) {
                if (first.x < 0) first = POINT{x, y};
                ++stale;
            }
        }
    }
    if (stale) {
        std::printf("    %s：客户区里有 %zu 个像素（%.2f%%）和整块重画之后不一样，旧画面留在了原地，第一处在客户区 (%ld,%ld)\n",
                    when, stale, 100.0 * (double)stale / (double)((size_t)width * height), (long)first.x,
                    (long)first.y);
    }
    CHECK(stale == 0);
}

// 把窗口的中心依次挪到当前这块显示器之外的每一块的工作区正中，停在第一块让它的 DPI 变了的上面。
// 返回 2：换成了另一种 DPI（窗口现在停在那块显示器上）；1：有别的显示器、DPI 都一样（窗口停在最后试的那块上）；
// 仅有一块显示器时返回 0，窗口不动。副屏在主屏右侧且上缘更高时，
// 虚拟桌面的左上角落在屏幕间的空隙，按该点定位可能仍在主屏上，无法覆盖跨屏 DPI 切换。
int moveToOtherDpi(HWND window, UINT dpiBefore) {
    struct Target {
        HMONITOR monitor;
        POINT centre;
    };
    struct Collector {
        std::vector<Target>* targets;
        static BOOL CALLBACK collect(HMONITOR monitor, HDC, LPRECT, LPARAM parameter) {
            auto& list = *reinterpret_cast<Collector*>(parameter)->targets;
            MONITORINFO info = {};
            info.cbSize = sizeof(info);
            if (GetMonitorInfoW(monitor, &info)) {
                list.push_back(Target{monitor, POINT{(info.rcWork.left + info.rcWork.right) / 2,
                                                     (info.rcWork.top + info.rcWork.bottom) / 2}});
            }
            return TRUE;
        }
    };
    std::vector<Target> targets;
    Collector collector = {&targets};
    EnumDisplayMonitors(nullptr, nullptr, &Collector::collect, reinterpret_cast<LPARAM>(&collector));
    const HMONITOR current = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
    bool other = false;
    for (const Target& target : targets) {
        if (target.monitor == current) continue;
        other = true;
        RECT rect = {};
        GetWindowRect(window, &rect);
        SetWindowPos(window, nullptr, target.centre.x - (rect.right - rect.left) / 2,
                     target.centre.y - (rect.bottom - rect.top) / 2, 0, 0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        Sleep(600);
        if (GetDpiForWindow(window) != dpiBefore) return 2;
    }
    return other ? 1 : 0;
}

// 小窗挪到另一块缩放比例不同的显示器、再挪回原处：两个方向上屏幕里的像素都要和整块重画之后一模一样（同 [8] 对
// 主窗口的核对；三个小窗的 WM_DPICHANGED 和主窗口是一种写法）。像素核对要小窗露在最前面，所以里面把它临时提到
// 最上层、核完改回去；只有一块显示器或者 DPI 都相同时什么都不核对，窗口挪回原处
void checkDialogSurvivesDpiChange(HWND dialog, const char* what) {
    const UINT dpiBefore = GetDpiForWindow(dialog);
    RECT before = {};
    GetWindowRect(dialog, &before);
    SetWindowPos(dialog, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    const int other = moveToOtherDpi(dialog, dpiBefore);
    if (other == 2) checkNoStaleClientPixels(dialog, what);
    if (other != 0) {
        SetWindowPos(dialog, nullptr, before.left, before.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        Sleep(600);
        CHECK(GetDpiForWindow(dialog) == dpiBefore);
        if (other == 2) checkNoStaleClientPixels(dialog, "小窗挪回主显示器之后");
    }
    SetWindowPos(dialog, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

// 退出前自己把标准输出刷出去（和单元测试同一个守卫）：动态链的 C 运行库要等到系统通知 DLL 退出时才刷，
// 那个阶段在别的线程卡着主线程时会被整个跳过——ui_smoke 开的窗口更多，更容易被 UI 自动化盯上
struct FlushOnExit {
    ~FlushOnExit() { std::fflush(stdout); }
};

}  // namespace

// 「语言」下拉框里的九项，顺序同 i18n::Lang（各用母语名）。ui_smoke 不链接 xrec_core，只能写宽字符字面量
static const wchar_t* const kLanguageNames[] = {
    L"简体中文", L"繁體中文", L"English", L"日本語", L"Deutsch",
    L"Español", L"Français", L"Português (Brasil)", L"Русский"};
constexpr int kLanguageCount = (int)(sizeof(kLanguageNames) / sizeof(kLanguageNames[0]));

int wmain(int argc, wchar_t** argv) {
    const FlushOnExit flushOnExit;
    setvbuf(stdout, nullptr, _IONBF, 0);  // 一行一行地写：万一卡住了，也能看到跑到哪一步
    ComScope com;
    const wchar_t* exePath = argc > 1 ? argv[1] : nullptr;
    std::wstring gifPath = argc > 2 ? argv[2] : L"";
    // 可选的 --shots <目录>：给了的话，走到各步时把界面截成 BMP 存进这个目录（看外观用）
    if (!exePath || gifPath.empty() || (argc > 3 && (wcscmp(argv[3], L"--shots") != 0 || argc < 5))) {
        std::printf("usage: ui_smoke <XRec.exe> <out.gif> [--shots <directory>]\n");
        return 2;
    }
    if (argc > 4) g_shotDirectory = argv[4];

    // 文件对话框只认反斜杠的绝对路径：相对路径会被它解析到自己的当前目录，存到别处去。
    // 命令行里为了方便可以写正斜杠、可以写相对路径，这里统一转好。
    for (auto& c : gifPath) {
        if (c == L'/') c = L'\\';
    }
    wchar_t absolute[MAX_PATH * 2] = {};
    if (!gifPath.empty() &&
        GetFullPathNameW(gifPath.c_str(), (DWORD)(sizeof(absolute) / sizeof(absolute[0])), absolute,
                         nullptr)) {
        gifPath = absolute;
    }
    DeleteFileW(gifPath.c_str());

    // 临时设置和输出目录都放在 out.gif 旁边，先清掉上一次留下的
    const std::wstring directory = directoryOf(gifPath);
    const std::wstring outputDir = directory + L"\\ui_smoke_out";
    const std::wstring settingsPath = directory + L"\\ui_smoke_settings.ini";
    const std::wstring retryPath = directory + L"\\ui_smoke_retry.gif";  // 测「生成失败后换个位置重试」时存到这里
    const std::wstring failPath = directory + L"\\ui_smoke_fail.gif";    // 测「生成失败」时试着存到这里（存不成）
    const std::wstring askedVideo = directory + L"\\ui_smoke_asked.mp4";  // 测「勾着每次询问保存位置录视频」时存到这里
    // [12b] 另起的那个实例用第二份设置：保存目录放在 %TEMP% 里，和视频的临时文件（%TEMP%\xre*.tmp）同在一个盘上
    wchar_t tempDirectory[MAX_PATH + 1] = {};
    GetTempPathW(MAX_PATH + 1, tempDirectory);
    const std::wstring outputDir2 = std::wstring(tempDirectory) + L"xrec_ui_smoke_out";
    const std::wstring settingsPath2 = directory + L"\\ui_smoke_settings2.ini";
    const std::wstring retryVideoPath = directory + L"\\ui_smoke_retry.mp4";  // 测「挪文件失败后换个位置重试」时存到这里
    const std::wstring boardPngPath = outputDir2 + L"\\board.png";  // [13c] 白板存成 PNG 的输出文件
    const std::wstring settingsPathLang = directory + L"\\ui_smoke_settings_lang.ini";  // [16] 语言热切换的设置
    const std::wstring outputDirLang = std::wstring(tempDirectory) + L"xrec_ui_smoke_lang_out";  // [16] 的存档目录
    DeleteFileW(retryPath.c_str());  // 上一次没跑完时留下的
    DeleteFileW(failPath.c_str());
    DeleteFileW(askedVideo.c_str());
    DeleteFileW(retryVideoPath.c_str());
    DeleteFileW(settingsPath2.c_str());
    DeleteFileW(boardPngPath.c_str());
    DeleteFileW(settingsPathLang.c_str());
    for (const std::wstring& name : listGifs(outputDir2)) DeleteFileW((outputDir2 + L"\\" + name).c_str());
    for (const std::wstring& name : listMp4s(outputDir2)) DeleteFileW((outputDir2 + L"\\" + name).c_str());
    for (const std::wstring& name : listShotPngs(outputDir2)) DeleteFileW((outputDir2 + L"\\" + name).c_str());
    RemoveDirectoryW(outputDir2.c_str());
    for (const std::wstring& name : listGifs(outputDirLang)) DeleteFileW((outputDirLang + L"\\" + name).c_str());
    for (const std::wstring& name : listMp4s(outputDirLang)) DeleteFileW((outputDirLang + L"\\" + name).c_str());
    RemoveDirectoryW(outputDirLang.c_str());
    for (const std::wstring& name : listGifs(outputDir)) DeleteFileW((outputDir + L"\\" + name).c_str());
    for (const std::wstring& name : listMp4s(outputDir)) DeleteFileW((outputDir + L"\\" + name).c_str());
    for (const std::wstring& name : listShotPngs(outputDir)) DeleteFileW((outputDir + L"\\" + name).c_str());
    RemoveDirectoryW(outputDir.c_str());
    DeleteFileW(settingsPath.c_str());
    writeSettings(settingsPath, outputDir);

    // 程序的日志（%LOCALAPPDATA%\XRec\log.txt）：启动之前记下大小，[1] 里读新增的那一段核对启动时
    // 六个热键的注册留档（[10c] 里再核对暂停热键每次触发的留档）
    const size_t logSizeBefore = logFileSize();
    PROCESS_INFORMATION process = launch(exePath, settingsPath);
    if (!process.hProcess) {
        std::printf("cannot start the recorder\n");
        return 2;
    }
    DWORD processId = process.dwProcessId;  // 不是 const：最后为了另起一个实例会换掉（见 [12b]）
    HWND backdrop = nullptr;
    const auto finish = [&](int code) {
        // [12b] 另起一个实例失败时句柄是空的（[12] 已经把上一个实例的关掉了）：没有什么可等、可结束的
        if (process.hProcess && WaitForSingleObject(process.hProcess, 0) != WAIT_OBJECT_0) {
            TerminateProcess(process.hProcess, 1);
            WaitForSingleObject(process.hProcess, 3000);
            std::printf("    （程序没有自行退出，已强制结束）\n");
        }
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        if (backdrop) {
            DestroyWindow(backdrop);
            backdrop = nullptr;
        }
        for (const std::wstring& name : listGifs(outputDir)) {
            DeleteFileW((outputDir + L"\\" + name).c_str());
        }
        for (const std::wstring& name : listShotPngs(outputDir)) {
            DeleteFileW((outputDir + L"\\" + name).c_str());
        }
        RemoveDirectoryW(outputDir.c_str());
        DeleteFileW(settingsPath.c_str());
        DeleteFileW(retryPath.c_str());
        DeleteFileW(failPath.c_str());
        DeleteFileW(askedVideo.c_str());
        DeleteFileW(retryVideoPath.c_str());
        DeleteFileW(settingsPath2.c_str());
        DeleteFileW(boardPngPath.c_str());
        DeleteFileW(settingsPathLang.c_str());
        for (const std::wstring& name : listGifs(outputDir2)) DeleteFileW((outputDir2 + L"\\" + name).c_str());
        for (const std::wstring& name : listMp4s(outputDir2)) DeleteFileW((outputDir2 + L"\\" + name).c_str());
        for (const std::wstring& name : listShotPngs(outputDir2)) DeleteFileW((outputDir2 + L"\\" + name).c_str());
        RemoveDirectoryW(outputDir2.c_str());
        for (const std::wstring& name : listGifs(outputDirLang)) DeleteFileW((outputDirLang + L"\\" + name).c_str());
        for (const std::wstring& name : listMp4s(outputDirLang)) DeleteFileW((outputDirLang + L"\\" + name).c_str());
        RemoveDirectoryW(outputDirLang.c_str());
        DeleteFileW(gifPath.c_str());
        std::printf("inject() 之后系统登记的时刻又变了 %d 次\n", g_injectGapCount);
        std::printf("ui_smoke: %d failed assertion(s)\n", g_failures);
        return g_failures ? 1 : code;
    };

    std::printf("[1] 启动与初始状态\n");
    HWND main = nullptr;
    CHECK(waitUntil(15000, [&] {
        main = findTopWindow(processId, app::kWindowClass);
        return main != nullptr;
    }));
    if (!main) return finish(1);
    Sleep(300);
    CHECK(textOf(main) == L"XRec");
    CHECK(classIconIsLogo(main));  // 窗口类的图标是 res/app.ico 里的新 logo，不是系统的通用图标
    {
        // 只发消息给测试实例；退出定格后仍能阅读原窗口，主窗口保持模态禁用。
        const auto checkInfoShot = [&](HWND info) {
            PostMessageW(main, WM_HOTKEY, app::kShotHotkeyId, 0);
            HWND canvas = nullptr;
            CHECK(waitUntil(3000, [&] {
                canvas = findTopWindow(processId, L"xrec_Shot");
                return canvas && IsWindowVisible(canvas);
            }));
            if (!canvas) return;
            CHECK(IsWindowVisible(info));
            CHECK(GetWindow(canvas, GW_OWNER) == info);
            PostMessageW(canvas, WM_KEYDOWN, VK_ESCAPE, 0);
            CHECK(waitUntil(3000, [&] {
                return !IsWindow(canvas) && IsWindowVisible(info) && IsWindowEnabled(info) && !IsWindowEnabled(main);
            }));
        };
        PostMessageW(main, WM_COMMAND, app::CmdTrayAbout, 0);
        HWND about = nullptr;
        CHECK(waitUntil(3000, [&] {
            about = findTopWindow(processId, L"#32770", main);
            return about && IsWindowVisible(about);
        }));
        if (about) {
            CHECK(textOf(about) == L"关于 XRec");
            const std::wstring content = allChildText(about);
            CHECK(contains(content, L"XRec " XREC_VERSION_TEXT));
            CHECK(contains(content, L"Commons Clause"));
            CHECK(contains(content, L"FFmpeg"));
            CHECK(!IsWindowEnabled(main));
            checkInfoShot(about);
            const HWND licenses = dialogButton(about, L"软件许可");
            CHECK(licenses);
            if (licenses) {
                PostMessageW(licenses, BM_CLICK, 0, 0);
                HWND nested = nullptr;
                CHECK(waitUntil(3000, [&] {
                    nested = findTopWindow(processId, L"#32770", about);
                    return nested && IsWindowVisible(nested);
                }));
                if (nested) {
                    checkInfoShot(nested);
                    CHECK(!IsWindowEnabled(about));
                    PostMessageW(nested, WM_CLOSE, 0, 0);
                    CHECK(waitUntil(3000, [&] { return !IsWindow(nested) && IsWindowEnabled(about); }));
                }
            }
            PostMessageW(about, WM_CLOSE, 0, 0);
            CHECK(waitUntil(3000, [&] { return !IsWindow(about) && IsWindowEnabled(main); }));
        }
        PostMessageW(main, WM_COMMAND, app::CmdTrayLicenses, 0);
        HWND license = nullptr;
        CHECK(waitUntil(3000, [&] {
            license = findTopWindow(processId, L"#32770", main);
            return license && IsWindowVisible(license);
        }));
        if (license) {
            CHECK(textOf(license) == L"软件许可");
            checkInfoShot(license);
            CHECK(contains(textOf(FindWindowExW(license, nullptr, L"Edit", nullptr)), L"GNU LGPL"));
            PostMessageW(license, WM_CLOSE, 0, 0);
            CHECK(waitUntil(3000, [&] { return !IsWindow(license) && IsWindowEnabled(main); }));
        }
    }
    // 启动时六个热键的注册留档（registerHotkeys 末尾）：暂停热键这一条和设置文件一致（设置里没写、
    // 用默认的 Ctrl+Alt+S）。行抄进输出留档
    {
        // 日志启动时被清掉重建的话 logTail 给的是整份文件（见 logTail 的注释），里面可能带着上一轮
        // 启动留下的同款行——「hotkeys: 」行取最后一次出现的（正常路径下此刻只有这一行，两种取法等价）
        const std::wstring logNew = logTail(logSizeBefore);
        const size_t at = logNew.rfind(L"hotkeys: ");
        CHECK(at != std::wstring::npos);
        if (at != std::wstring::npos) {
            const std::wstring line = logNew.substr(at, logNew.find_first_of(L"\r\n", at) - at) + L' ';
            CHECK(contains(line, L"pause=Ctrl+Alt+S "));
            CHECK(contains(line, L"shot=Alt+F1 "));
            std::printf("    %s\n", consoleText(line).c_str());
        }
    }
    // 状态栏没有控件 ID，只能按文字找。它现在的内容以「就绪」开头。
    // 不是 const：最后为了另起一个实例会换掉（见 [12b]），下面的辅助函数都按引用捕获它
    HWND status = findStaticText(main, L"就绪");
    CHECK(status != nullptr);
    if (!status) return finish(1);
    // 上次的文件单独一行（也是一个静态文本控件）：还没有文件时写着「还没有录过」
    const auto lastFile = [&] { return textOf(GetDlgItem(main, app::InfoLastFile)); };
    const auto fileNameOf = [](const std::wstring& path) {
        const size_t separator = path.find_last_of(L"\\/");
        return separator == std::wstring::npos ? path : path.substr(separator + 1);
    };
    CHECK(lastFile() == L"还没有录过");
    // 三个大按钮并排（视频、GIF、截图）；启动显示的是「视频」页：视频那一页的控件都在；客户区的宽是 kClientWidth、
    // 高是这一页的高（util::pageClientHeight），都按 DPI 放大
    CHECK(GetDlgItem(main, app::CmdRecordVideo) != nullptr);
    CHECK(GetDlgItem(main, app::CmdShot) != nullptr);
    CHECK(textOf(GetDlgItem(main, app::CmdSelectAndRecord)) == L"录制 GIF");
    CHECK(textOf(GetDlgItem(main, app::CmdRecordVideo)) == L"录制视频");
    CHECK(textOf(GetDlgItem(main, app::CmdShot)) == L"截图");
    const int videoControls[] = {app::CmdVideoFps15, app::CmdVideoFps20, app::CmdVideoFps25,
                                 app::CmdVideoFps30, app::CmdVideoScale100, app::CmdVideoScale75,
                                 app::CmdVideoScale50, app::CmdQualitySmall, app::CmdQualityBalanced,
                                 app::CmdQualityHigh, app::CmdQualityUltra, app::CmdVideoAdvanced,
                                 app::CmdChangeVideoHotkey};
    for (int id : videoControls) CHECK(GetDlgItem(main, id) != nullptr);
    // 光建出来不够，还要排了版：试做时画质的四段建了、却漏了排版（0×0，BM_CLICK 点不中，设置存不进去）
    for (int id : videoControls) {
        RECT box = {};
        GetWindowRect(GetDlgItem(main, id), &box);
        CHECK(box.right - box.left > 0 && box.bottom - box.top > 0);
    }
    // 默认勾的是 25 帧、100%、平衡（设置文件里没写，用的是默认值）
    CHECK(send(GetDlgItem(main, app::CmdVideoFps25), BM_GETCHECK, 0, 0) == BST_CHECKED);
    CHECK(send(GetDlgItem(main, app::CmdVideoFps30), BM_GETCHECK, 0, 0) == BST_UNCHECKED);
    CHECK(send(GetDlgItem(main, app::CmdVideoScale100), BM_GETCHECK, 0, 0) == BST_CHECKED);
    CHECK(send(GetDlgItem(main, app::CmdQualityBalanced), BM_GETCHECK, 0, 0) == BST_CHECKED);
    CHECK(send(GetDlgItem(main, app::CmdQualitySmall), BM_GETCHECK, 0, 0) == BST_UNCHECKED);
    const int dpi = (int)GetDpiForWindow(main);
    const auto clientHeight = [&] {
        RECT client = {};
        GetClientRect(main, &client);
        return (int)client.bottom;
    };
    const auto pageHeight = [&](util::Page page) { return MulDiv(util::pageClientHeight(page, false), dpi, 96); };
    {
        RECT client = {};
        GetClientRect(main, &client);
        CHECK(abs(client.right - MulDiv(app::kClientWidth, dpi, 96)) <= 4);
        CHECK(abs(client.bottom - pageHeight(util::Page::Video)) <= 4);
    }
    CHECK_EQ(displayAffinityOf(main), (DWORD)WDA_NONE);
    shootWindow(L"main-idle", main);
    // 视频页上的复选框（「系统声音」「麦克风」）勾是主题的样子；通用页那几个在 [1e] 里核
    checkCheckboxTicks(main);

    // 遮罩盖住整个虚拟桌面，它的左上角在屏幕坐标里是 (SM_XVIRTUALSCREEN, SM_YVIRTUALSCREEN)：
    // 所以主显示器上的点 (x, y) 换成遮罩的客户区坐标要加上这个偏移。
    // 注意只有「发给遮罩的消息」才需要换算；建窗口用的是屏幕坐标，主显示器的原点就是 (0, 0)
    const int originX = -GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int originY = -GetSystemMetrics(SM_YVIRTUALSCREEN);
    // 「点窗口」用的靶子：主显示器上 320×240 的置顶窗口
    const int targetX = 240;
    const int targetY = 240;
    const int targetWidth = 320;
    const int targetHeight = 240;
    const HWND target = createTargetWindow(targetX, targetY, targetWidth, targetHeight);
    CHECK(target != nullptr);
    ShowWindow(target, SW_SHOWNOACTIVATE);
    UpdateWindow(target);
    Sleep(150);

    // 探测当前系统是否支持排除抓屏。不支持时，录制条和录制框会在录制期间临时隐藏，
    // 依赖录制中操作录制条的步骤跳过，停止录制改用热键
    const bool hostSupportsExclude = probeCaptureExclusionSupported();
    // 截图模式（--shots）配的是「不排除出抓屏」的临时构建：那种构建里窗口没有真的排除出去，但程序
    // 是按「能排除」编的（有录制条），所以那种时候按能用算
    const bool canExclude = !g_shotDirectory.empty() || hostSupportsExclude;
    const bool expectExcludedInRecording = hostSupportsExclude && g_shotDirectory.empty();
    if (!canExclude) std::printf("    （这台系统不支持把窗口排除出抓屏：录制期间录制条和录制框会临时隐藏）\n");
    const auto checkBorderAffinity = [&](DWORD want) {
        const std::vector<HWND> frames = topWindows(processId, L"xrec_Border");
        const std::vector<HWND> corners = topWindows(processId, L"xrec_BorderCorner");
        for (HWND w : frames) CHECK_EQ(displayAffinityOf(w), want);
        for (HWND w : corners) CHECK_EQ(displayAffinityOf(w), want);
    };

    const auto overlay = [&] { return findTopWindow(processId, L"xrec_Overlay"); };
    const auto hud = [&] { return findTopWindow(processId, L"xrec_Hud"); };
    const auto preview = [&] { return findTopWindow(processId, L"xrec_Preview"); };
    // 预览窗也是先建窗口、后建里面的控件
    const auto previewMeta = [&] {
        const HWND window = preview();
        return window ? textOf(GetDlgItem(window, preview::InfoMeta)) : std::wstring();
    };
    const auto control = [&] { return findTopWindow(processId, L"xrec_StartControl"); };
    // 控制块先建出来，它上面的文字、归它所有的 ▶（自己一个顶层小窗口，在选区正中）要晚几条指令才有：查它们之前先等到
    const auto startButton = [&] { return findTopWindow(processId, L"xrec_StartButton"); };
    // 倒计时的圆（点 ▶ 之后、录制开始之前，选区正中一个写着数字的窗口）
    const auto countdown = [&] { return findTopWindow(processId, L"xrec_Countdown"); };
    const auto controlText = [&] { return control() ? textOf(control()) : std::wstring(); };
    const auto dialogOpen = [&] { return findTopWindow(processId, L"#32770", main) != nullptr; };
    // 另存为本身开着（而不是「要放弃吗」之类的提示框）：按窗口标题区分——提示框的标题是程序名
    const auto saveDialogOpen = [&] {
        const HWND open = findTopWindow(processId, L"#32770", main);
        return open && textOf(open) == L"另存为";
    };
    const auto discarded = [&] { return textOf(status) == L"已放弃本次录制。"; };
    // 用真实热键暂停并验证已录时长停止增长，再继续录制并核对状态显示。
    // 若两步之间检测到用户输入，pressPauseHotkey 会阻止后续注入，调用方打印 SKIP。
    // 若被拦下的是继续录制操作，用窗口消息恢复录制，避免影响后续检查。
    // SendInput 未能注入全部按键事件时仍按失败处理。
    const auto pressAndExpect = [&](const wchar_t* want) {
        const size_t logBefore = logFileSize();
        const RealPress pressed = pressPauseHotkey('S');
        if (pressed == RealPress::GuardBlocked) {
            if (g_oursTick == 0) {
                std::printf("    SKIP: 真按（%s）的守卫没放行——两步之间系统登记了不是测试的输入；测试还没有"
                            "注入过，没有「离最近一次注入」的参照，核对不跑\n",
                            consoleText(want).c_str());
            } else {
                std::printf("    SKIP: 真按（%s）的守卫没放行——两步之间系统登记了不是测试的输入；那一笔离测试"
                            "自己最近一次注入 %ld 毫秒，核对不跑\n",
                            consoleText(want).c_str(), (long)(int)(g_userTick - g_oursTick));
            }
            return false;
        }
        CHECK(pressed == RealPress::Pressed);
        const bool ok = waitUntil(3000, [&] { return startsWith(textOf(hud()), want); });
        if (!ok) {
            // 按了没反应时先取证再红：日志里有新的 fired 行=按键到了程序、是程序这边没处理（产品的问题）；
            // 没有=按键根本没到（被别的东西吃了，或者注入没生效）
            std::printf("    取证: 这一遍的日志里%s新的「pause hotkey: fired」行（有=按键到了程序、程序没处理；"
                        "没有=按键根本没到）\n",
                        logHasNewLine(logBefore, "pause hotkey: fired") ? "有" : "没有");
        }
        CHECK(ok);
        return true;
    };
    const auto realPauseAndResume = [&]() {
        // 注入前确认热键设置小窗未打开，录制条仍显示「● 录制中」。
        // 系统记录的最后一次输入包含测试注入的事件，因此分别打印系统和用户最后输入距今的毫秒数。
        // 用户输入时间按 g_userTick 计算，尚未记录时显示「还不知道」。
        CHECK(findTopWindow(processId, hotkeydlg::kWindowClass, main) == nullptr);
        CHECK(startsWith(textOf(hud()), L"● 录制中"));
        if (g_userTick == 0) {
            std::printf("    真按前：hud=「%s」，用户最后一次输入还不知道；系统最后一次输入（含测试自己的）"
                        "距今 %lu 毫秒\n",
                        consoleText(textOf(hud())).c_str(), (unsigned long)idleMilliseconds());
        } else {
            std::printf("    真按前：hud=「%s」，用户最后一次输入距今 %lu 毫秒；系统最后一次输入（含测试"
                        "自己的）距今 %lu 毫秒\n",
                        consoleText(textOf(hud())).c_str(),
                        (unsigned long)(GetTickCount() - g_userTick), (unsigned long)idleMilliseconds());
        }
        if (!pressAndExpect(L"已暂停")) return;
        const std::wstring realPaused = textOf(hud());
        Sleep(1200);
        CHECK(textOf(hud()) == realPaused);  // 暂停期间时长不走
        if (!pressAndExpect(L"● 录制中")) {
            send(hud(), WM_COMMAND, app::CmdHudPause, 0);  // 用消息把录制恢复回来
            CHECK(waitUntil(3000, [&] { return startsWith(textOf(hud()), L"● 录制中"); }));
        }
    };
    const auto expectEnabled = [&](bool select, bool stop, bool previewLast) {
        CHECK(!!IsWindowEnabled(GetDlgItem(main, app::CmdSelectAndRecord)) == select);
        CHECK(!!IsWindowEnabled(GetDlgItem(main, app::CmdStop)) == stop);
        CHECK(!!IsWindowEnabled(GetDlgItem(main, app::CmdPreviewLast)) == previewLast);
    };
    // 主窗口的控件显示着没有（只看它自己的 WS_VISIBLE：父窗口藏着的时候 IsWindowVisible 总是假）。
    // 不在当前页上的行是藏着的
    const auto shownControl = [&](int id) {
        const HWND control = GetDlgItem(main, id);
        return control && (GetWindowLongPtrW(control, GWL_STYLE) & WS_VISIBLE) != 0;
    };
    // 顶部四个大按钮的显隐与启用状态：录制中 / 暂停时只显启用的「结束录制」，其余状态始终显三个大按钮
    // （不可用时直接置灰不可点击，不再隐藏去画淡绿横幅）
    const auto expectHeroState = [&](bool threeShown, bool threeEnabled, bool stopShown, bool stopEnabled) {
        for (int id : {app::CmdRecordVideo, app::CmdSelectAndRecord, app::CmdShot}) {
            CHECK(shownControl(id) == threeShown);
            CHECK(!!IsWindowEnabled(GetDlgItem(main, id)) == threeEnabled);
        }
        CHECK(shownControl(app::CmdStop) == stopShown);
        CHECK(!!IsWindowEnabled(GetDlgItem(main, app::CmdStop)) == stopEnabled);
    };
    // 屏幕核对主窗口顶部三个大按钮之间的两条缝隙全为主窗口底色 RGB(247, 248, 250)，无淡绿或旧按钮绿底残留
    const auto checkHeroGapsClean = [&](const char* label) {
        if (isHighContrast()) {
            std::printf("    SKIP (%s): 高对比度下色板跟着系统走，跳过缝隙像素核对\n", label);
            return;
        }
        flushDwmTwice();
        RECT client = {};
        if (!GetClientRect(main, &client)) {
            CHECK(false);
            return;
        }
        POINT origin = {client.left, client.top};
        ClientToScreen(main, &origin);
        OffsetRect(&client, origin.x, origin.y);
        const auto isBasePixel = [](const unsigned char* px) {
            return abs((int)px[0] - 250) <= 2 && abs((int)px[1] - 248) <= 2 && abs((int)px[2] - 247) <= 2;
        };
        const std::vector<unsigned char> marginLeft =
            grabRect(RECT{client.left + 6, client.top + 4, client.left + 7, client.top + 5});
        const std::vector<unsigned char> marginRight =
            grabRect(RECT{client.right - 7, client.top + 4, client.right - 6, client.top + 5});
        if (marginLeft.size() < 4 || marginRight.size() < 4 || !isBasePixel(marginLeft.data()) ||
            !isBasePixel(marginRight.data())) {
            std::printf("    SKIP (%s): 主窗口顶部空白处非底色（锁屏或被挡），跳过缝隙像素核对\n", label);
            return;
        }
        RECT rv = {}, rg = {}, rs = {};
        if (!GetWindowRect(GetDlgItem(main, app::CmdRecordVideo), &rv) ||
            !GetWindowRect(GetDlgItem(main, app::CmdSelectAndRecord), &rg) ||
            !GetWindowRect(GetDlgItem(main, app::CmdShot), &rs)) {
            CHECK(false);
            return;
        }
        // 两条缝隙：避开按钮边缘 1px 防止 DPI 舍入误差，纵向覆盖按钮几乎整高
        const RECT gaps[2] = {
            RECT{rv.right + 1, rv.top + 1, rg.left - 1, rv.bottom - 1},
            RECT{rg.right + 1, rg.top + 1, rs.left - 1, rg.bottom - 1},
        };
        // 先核对两条缝隙尺寸合法且上、中、下三点未被其他窗口遮挡（缝隙属 main 客户区；旧代码淡绿横幅也画在 main 上）
        for (int gi = 0; gi < 2; ++gi) {
            const RECT& g = gaps[gi];
            const int gw = g.right - g.left;
            const int gh = g.bottom - g.top;
            CHECK(gw > 0 && gh > 0);
            if (gw <= 0 || gh <= 0) return;
            const int midX = g.left + gw / 2;
            const int topY = g.top + (gh > 2 ? 1 : 0);
            const int midY = g.top + gh / 2;
            const int botY = g.bottom > g.top + 1 ? g.bottom - 2 : g.top;
            const POINT probes[3] = {{midX, topY}, {midX, midY}, {midX, botY}};
            for (const POINT& pt : probes) {
                if (WindowFromPoint(pt) != main) {
                    std::printf("    SKIP (%s): 缝隙 %d 在 (%ld,%ld) 处被其他窗口遮挡，跳过缝隙像素核对\n", label, gi,
                                (long)pt.x, (long)pt.y);
                    return;
                }
            }
        }
        int bad = 0;
        int maxDelta = 0;
        int firstGap = -1, firstX = 0, firstY = 0;
        unsigned char firstRgb[3] = {};
        for (int gi = 0; gi < 2; ++gi) {
            const RECT& g = gaps[gi];
            const int gw = g.right - g.left;
            const int gh = g.bottom - g.top;
            const std::vector<unsigned char> px = grabRect(g);
            if (px.empty()) {
                std::printf("    SKIP (%s): 抓不到缝隙 %d 的屏幕像素，跳过缝隙像素核对\n", label, gi);
                return;
            }
            CHECK(px.size() == (size_t)gw * gh * 4);
            if (px.size() != (size_t)gw * gh * 4) continue;
            for (int y = 0; y < gh; ++y) {
                for (int x = 0; x < gw; ++x) {
                    const unsigned char* p = &px[((size_t)y * gw + x) * 4];
                    const int db = abs((int)p[0] - 250);
                    const int dg = abs((int)p[1] - 248);
                    const int dr = abs((int)p[2] - 247);
                    const int d = (std::max)(db, (std::max)(dg, dr));
                    if (d > 2) {
                        if (bad == 0) {
                            firstGap = gi;
                            firstX = x;
                            firstY = y;
                            firstRgb[0] = p[2];
                            firstRgb[1] = p[1];
                            firstRgb[2] = p[0];
                        }
                        if (d > maxDelta) maxDelta = d;
                        ++bad;
                    }
                }
            }
        }
        if (bad != 0) {
            std::printf("    缝隙像素残留（%s）：%d 个像素非窗口底色，最大通道差 %d，首处在缝隙 %d (%d,%d) "
                        "RGB(%u,%u,%u)\n",
                        label, bad, maxDelta, firstGap, firstX, firstY, (unsigned)firstRgb[0], (unsigned)firstRgb[1],
                        (unsigned)firstRgb[2]);
        } else {
            std::printf("    缝隙像素核对通过（%s：%ld×%ld + %ld×%ld 全为窗口底色）\n", label,
                        (long)(gaps[0].right - gaps[0].left), (long)(gaps[0].bottom - gaps[0].top),
                        (long)(gaps[1].right - gaps[1].left), (long)(gaps[1].bottom - gaps[1].top));
        }
        CHECK_EQ(bad, 0);
    };
    // 点主窗口的标签，等那一页的某个控件显示出来再返回。控件建出来、排了版不等于显示着：
    // 发给藏着 / 0×0 的控件的 BM_CLICK 什么都不做，所以动哪一页的设置之前先走这里
    const auto clickTab = [&](int tabId, int controlIdOnThatPage) {
        const HWND tab = waitForControl(main, tabId);
        CHECK(tab != nullptr);
        if (!tab) return;
        send(tab, BM_CLICK, 0, 0);
        CHECK(waitUntil(3000, [&] { return shownControl(controlIdOnThatPage); }));
    };
    // 三个标签都能不能点（换页只在能开始录制的时候可以）
    const auto tabsAreEnabled = [&] {
        for (int id : {app::CmdTabVideo, app::CmdTabGif, app::CmdTabCommon}) {
            if (!IsWindowEnabled(GetDlgItem(main, id))) return false;
        }
        return true;
    };
    const auto tabsEnabled = [&](bool enabled) { CHECK(tabsAreEnabled() == enabled); };
    // 模拟按下热键：直接投递 WM_HOTKEY，不碰真实的键盘（万一热键没注册上，
    // 真按下去的 Ctrl+Alt+G 会打进用户正在用的程序里）
    const auto pressHotkey = [&] { PostMessageW(main, WM_HOTKEY, app::kHotkeyId, 0); };
    const auto openSelector = [&] {
        pressHotkey();
        CHECK(waitUntil(5000, [&] { return overlay() != nullptr; }));
    };
    const auto cancelSelector = [&] {  // 选区中再按一次热键 = 取消
        pressHotkey();
        CHECK(waitUntil(5000, [&] { return overlay() == nullptr; }));
    };
    const auto pressEscape = [&] {
        PostMessageW(overlay(), WM_KEYDOWN, VK_ESCAPE, 0);
        CHECK(waitUntil(5000, [&] { return overlay() == nullptr; }));
    };
    const auto clickOverlay = [&](int x, int y) {  // 主显示器上的一个点
        postClick(overlay(), originX + x, originY + y);
    };
    const auto dragRegion = [&](int x, int y, int width, int height) {  // 在主显示器上拖出一个矩形
        // 选区矩形是右边界不含的：拖到 (x + 宽, y + 高) 才得到「宽 × 高」
        dragOverlay(overlay(), originX + x, originY + y, originX + x + width, originY + y + height);
        CHECK(waitUntil(5000, [&] { return control() != nullptr; }));
    };
    const auto clickStart = [&] {  // 点选区正中的 ▶
        CHECK(waitUntil(5000, [&] { return startButton() != nullptr; }));
        const HWND button = startButton();
        if (!button) return;
        RECT client = {};
        GetClientRect(button, &client);
        postClick(button, client.right / 2, client.bottom / 2);
        CHECK(waitUntil(5000, [&] { return overlay() == nullptr; }));
    };
    const auto recordingStarted = [&] {
        // 倒计时（固定 3 秒）数完才开始录，所以比以前多等 3 秒
        if (canExclude) CHECK(waitUntil(8000, [&] { return hud() != nullptr; }));
        // 录制条窗口先建出来（中间还要改托盘图标），主窗口的按钮要到随后才按「录制中」刷新：等到
        // 「结束录制」可用再往下查。不能等「开始选区」变灰——倒计时里它就已经灰了，等不到刷新的那一下
        CHECK(waitUntil(8000, [&] { return !!IsWindowEnabled(GetDlgItem(main, app::CmdStop)); }));
    };
    // 录制条上的「结束」。按钮的命令发给录制条自己；没有录制条就用热键
    const auto requestStop = [&] {
        if (canExclude && hud()) send(hud(), WM_COMMAND, app::CmdHudStop, 0);
        else pressHotkey();
    };

    expectEnabled(true, false, false);  // 还没有上一次的文件：「预览上一次」禁用
    CHECK(textOf(GetDlgItem(main, app::CmdOutputDir)) == outputDir);  // 保存目录来自设置文件
    CHECK(textOf(status) == L"就绪。");  // 空闲时状态行只有这一句：两种热键写在大按钮上了

    std::printf("[1b] 三个标签：点了显示那一页的行、别页的行收起；窗口的高跟着页变、左上角不动\n");
    {
        const int tabIds[] = {app::CmdTabVideo, app::CmdTabGif, app::CmdTabCommon};
        const auto topOf = [](HWND control) {
            RECT box = {};
            GetWindowRect(control, &box);
            return box.top;
        };
        // 启动是视频页：视频那一页的控件都在、都显示着；GIF 的和通用的不在
        CHECK(shownControl(app::CmdVideoAdvanced) && shownControl(app::CmdChangeVideoHotkey));
        CHECK(shownControl(app::CmdVideoFps15) && shownControl(app::CmdQualitySmall));
        CHECK(!shownControl(app::CmdChangeHotkey));
        CHECK(!shownControl(app::CmdFps10));
        CHECK(!shownControl(app::CmdBrowseDir));
        CHECK(!shownControl(app::CmdAutoCopy));
        CHECK(!shownControl(app::CmdShotHotkey));
        CHECK(!shownControl(app::CmdBoardHotkey));  // 通用页的截图、白板、贴图热键、启动与鼠标行也藏着
        CHECK(!shownControl(app::CmdPinHotkey));
        CHECK(!shownControl(app::CmdAutostart));
        CHECK(!shownControl(app::CmdRecordPointer) && !shownControl(app::CmdClickHighlight));
        CHECK(!shownControl(app::CmdLanguage));  // 通用页的语言下拉框也藏着
        tabsEnabled(true);
        CHECK(send(waitForControl(main, app::CmdTabVideo), BM_GETCHECK, 0, 0) == BST_CHECKED);
        CHECK(send(waitForControl(main, app::CmdTabGif), BM_GETCHECK, 0, 0) == BST_UNCHECKED);
        CHECK(textOf(waitForControl(main, app::CmdTabVideo)) == L"视频");
        CHECK(textOf(waitForControl(main, app::CmdTabGif)) == L"GIF");
        CHECK(textOf(waitForControl(main, app::CmdTabCommon)) == L"通用");
        // 「保存到」的标签还在（通用页的第一行，现在藏着）
        CHECK(findStaticText(main, L"保存到") != nullptr);
        shootWindow(L"main-tab-video", main);
        RECT videoPage = {};
        GetWindowRect(main, &videoPage);
        // 视频页第 0 行（帧率）和第 2 行（画质）的 y：别的页的行要落在同样的位置上
        const LONG videoRow0 = topOf(GetDlgItem(main, app::CmdVideoFps15));
        const LONG videoRow2 = topOf(GetDlgItem(main, app::CmdVideoAdvanced));

        // GIF 页：三行（帧率、缩放、热键），比视频页少两行，窗口矮 80；左上角不动
        clickTab(app::CmdTabGif, app::CmdChangeHotkey);
        CHECK(shownControl(app::CmdChangeHotkey) && shownControl(app::CmdFps10) && shownControl(app::CmdScale50));
        CHECK(!shownControl(app::CmdVideoAdvanced) && !shownControl(app::CmdVideoFps15));
        CHECK(!shownControl(app::CmdBoardModifierAlt));  // 通用页的「画图按键」也藏着
        CHECK(send(GetDlgItem(main, app::CmdTabGif), BM_GETCHECK, 0, 0) == BST_CHECKED);
        CHECK(send(GetDlgItem(main, app::CmdTabVideo), BM_GETCHECK, 0, 0) == BST_UNCHECKED);
        RECT gifPage = {};
        GetWindowRect(main, &gifPage);
        CHECK_EQ((videoPage.bottom - videoPage.top) - (gifPage.bottom - gifPage.top), (LONG)MulDiv(80, dpi, 96));
        CHECK(gifPage.left == videoPage.left && gifPage.top == videoPage.top);
        CHECK(abs(clientHeight() - pageHeight(util::Page::Gif)) <= 4);
        // GIF 页第 0 行（帧率）在视频页第 0 行的位置上，第 2 行（热键）在视频页第 2 行的位置上：每页的行都从同一个地方起
        CHECK_EQ(topOf(GetDlgItem(main, app::CmdFps10)), videoRow0);
        CHECK_EQ(topOf(GetDlgItem(main, app::CmdChangeHotkey)), videoRow2);
        shootWindow(L"main-tab-gif", main);

        // 通用页：十二行（保存到、两个复选框、截图热键、白板热键、贴图热键、暂停、画图按键、启动、鼠标、按键、
        // 截图、语言），比视频页多七行，96 DPI 下高出 280 像素。
        clickTab(app::CmdTabCommon, app::CmdBrowseDir);
        CHECK(shownControl(app::CmdBrowseDir) && shownControl(app::CmdAutoCopy));
        CHECK(shownControl(app::CmdAskSavePath) && shownControl(app::CmdOutputDir));
        CHECK(shownControl(app::CmdShotHotkey) && shownControl(app::CmdBoardHotkey) &&
              shownControl(app::CmdPinHotkey) && shownControl(app::CmdBoardModifierShift) &&
              shownControl(app::CmdAutostart));
        CHECK(shownControl(app::CmdRecordPointer) && shownControl(app::CmdClickHighlight));
        CHECK(shownControl(app::CmdPauseHotkey) && shownControl(app::CmdPointerHalo) &&
              shownControl(app::CmdPointerScale) && shownControl(app::CmdKeyDisplay) &&
              shownControl(app::CmdShotLens));
        CHECK(shownControl(app::CmdLanguage));  // 第 11 行（最后一行）的「语言」下拉框
        CHECK(!shownControl(app::CmdChangeHotkey) && !shownControl(app::CmdVideoAdvanced));
        CHECK(findStaticText(main, L"贴图热键") != nullptr);
        CHECK(findStaticText(main, L"暂停") != nullptr);
        CHECK(findStaticText(main, L"启动") != nullptr);
        CHECK(findStaticText(main, L"鼠标") != nullptr);
        CHECK(findStaticText(main, L"按键") != nullptr);
        CHECK(findStaticTextExact(main, L"截图") != nullptr);  // 第 10 行的标签（「截图热键」也以「截图」开头，前缀搜找不到它）
        CHECK(findStaticTextExact(main, L"语言") != nullptr);  // 第 11 行的标签
        CHECK(send(GetDlgItem(main, app::CmdRecordPointer), BM_GETCHECK, 0, 0) == BST_CHECKED);
        CHECK(send(GetDlgItem(main, app::CmdClickHighlight), BM_GETCHECK, 0, 0) == BST_UNCHECKED);
        CHECK(send(GetDlgItem(main, app::CmdPointerHalo), BM_GETCHECK, 0, 0) == BST_UNCHECKED);
        CHECK(send(GetDlgItem(main, app::CmdPointerScale), BM_GETCHECK, 0, 0) == BST_UNCHECKED);
        CHECK(send(GetDlgItem(main, app::CmdShotLens), BM_GETCHECK, 0, 0) == BST_UNCHECKED);  // 默认关
        {
            // 「语言」下拉框：九项，顺序同 i18n::Lang（各用母语名），选中跟着设置（writeSettings 写了 zh-CN）是第 0 项
            const HWND language = GetDlgItem(main, app::CmdLanguage);
            CHECK(language != nullptr);
            if (language) {
                CHECK_EQ(send(language, CB_GETCOUNT, 0, 0), (LRESULT)kLanguageCount);
                for (int i = 0; i < kLanguageCount; ++i) {
                    wchar_t item[32] = {};
                    send(language, CB_GETLBTEXT, (WPARAM)i, (LPARAM)item);
                    CHECK(wcscmp(item, kLanguageNames[i]) == 0);
                }
                CHECK_EQ(send(language, CB_GETCURSEL, 0, 0), (LRESULT)0);
                // 收起时画的是下拉框的样子：右端那块按钮上有箭头，不是「方框 + 字」的复选框
                std::vector<unsigned char> print;
                int printWidth = 0;
                int printHeight = 0;
                const bool printed = printMain(main, print, printWidth, printHeight);
                CHECK(printed);
                int maxDiff = 0;
                const int arrow = printed
                                      ? dropdownArrowPixels(main, language, print.data(), printWidth, printHeight,
                                                           &maxDiff)
                                      : -1;
                if (printed) {
                    std::printf("    「语言」下拉框右端按钮区里和底色差 24 以上的像素：%d 个（最大的通道差 %d）\n",
                                arrow, maxDiff);
                }
                CHECK(arrow >= 4);
            }
        }
        // 「显示按下的键」不在这里核对勾选态：测试的设置开着它（writeSettings 写了 key_display=1，给 [14e] 用），
        // 复选框跟着设置是勾上的；它真的开着由 [14e] 的牌子核对
        for (int id : {app::CmdBrowseDir, app::CmdAutoCopy, app::CmdAskSavePath, app::CmdOutputDir,
                       app::CmdShotHotkey, app::CmdBoardHotkey, app::CmdPinHotkey, app::CmdPauseHotkey,
                       app::CmdBoardModifierCtrl, app::CmdBoardModifierShift, app::CmdBoardModifierAlt,
                       app::CmdAutostart, app::CmdRecordPointer, app::CmdClickHighlight, app::CmdPointerHalo,
                       app::CmdPointerScale, app::CmdKeyDisplay, app::CmdShotLens, app::CmdLanguage}) {
            RECT box = {};
            GetWindowRect(GetDlgItem(main, id), &box);
            CHECK(box.right - box.left > 0 && box.bottom - box.top > 0);  // 排在行里的都有大小，不是 0×0
        }
        RECT commonPage = {};
        GetWindowRect(main, &commonPage);
        CHECK_EQ((commonPage.bottom - commonPage.top) - (videoPage.bottom - videoPage.top), (LONG)MulDiv(280, dpi, 96));
        CHECK(commonPage.left == videoPage.left && commonPage.top == videoPage.top);
        CHECK(abs(clientHeight() - pageHeight(util::Page::Common)) <= 4);
        // 通用页第 0 行（保存到）的标签和「帧率」的标签（GIF、视频页的第 0 行）在同一个 y 上；复选框在它下面一行
        CHECK_EQ(topOf(findStaticText(main, L"保存到")), topOf(findStaticText(main, L"帧率")));
        CHECK(topOf(GetDlgItem(main, app::CmdAutoCopy)) > topOf(GetDlgItem(main, app::CmdBrowseDir)));
        CHECK(topOf(GetDlgItem(main, app::CmdAutostart)) > topOf(GetDlgItem(main, app::CmdBoardModifierCtrl)));
        {
            RECT ptrBox = {};
            RECT clickBox = {};
            GetWindowRect(GetDlgItem(main, app::CmdRecordPointer), &ptrBox);
            GetWindowRect(GetDlgItem(main, app::CmdClickHighlight), &clickBox);
            CHECK(ptrBox.top > topOf(GetDlgItem(main, app::CmdAutostart)));
            CHECK_EQ(ptrBox.top, clickBox.top);
            CHECK(clickBox.left >= ptrBox.right);
        }
        // 「截图」（放大镜开关，第 10 行）排在「按键」那一行的下面，排法一样：标签同一列、复选框同一个左边，
        // 两行的间距等于行高，96 DPI 下为 40 像素。
        {
            RECT keyLabel = {};
            RECT lensLabel = {};
            RECT keyBox = {};
            RECT lensBox = {};
            GetWindowRect(findStaticText(main, L"按键"), &keyLabel);
            GetWindowRect(findStaticTextExact(main, L"截图"), &lensLabel);
            GetWindowRect(GetDlgItem(main, app::CmdKeyDisplay), &keyBox);
            GetWindowRect(GetDlgItem(main, app::CmdShotLens), &lensBox);
            CHECK_EQ(lensBox.top - keyBox.top, (LONG)MulDiv(40, dpi, 96));
            CHECK_EQ(lensLabel.top - keyLabel.top, (LONG)MulDiv(40, dpi, 96));
            CHECK_EQ(lensBox.left, keyBox.left);
            CHECK_EQ(lensLabel.left, keyLabel.left);
        }
        shootWindow(L"main-tab-common", main);

        // 回到视频页：位置、大小都和一开始一样；状态行没被动过
        clickTab(app::CmdTabVideo, app::CmdVideoAdvanced);
        CHECK(shownControl(app::CmdVideoAdvanced));
        CHECK(!shownControl(app::CmdBrowseDir) && !shownControl(app::CmdChangeHotkey));
        CHECK(!shownControl(app::CmdShotHotkey) && !shownControl(app::CmdBoardHotkey) &&
              !shownControl(app::CmdPinHotkey) && !shownControl(app::CmdBoardModifierCtrl) &&
              !shownControl(app::CmdAutostart));
        CHECK(!shownControl(app::CmdRecordPointer) && !shownControl(app::CmdClickHighlight));
        CHECK(!shownControl(app::CmdPauseHotkey) && !shownControl(app::CmdPointerHalo) &&
              !shownControl(app::CmdPointerScale) && !shownControl(app::CmdKeyDisplay) &&
              !shownControl(app::CmdShotLens));
        CHECK(!shownControl(app::CmdLanguage));
        RECT back = {};
        GetWindowRect(main, &back);
        CHECK(back.left == videoPage.left && back.top == videoPage.top && back.right == videoPage.right &&
              back.bottom == videoPage.bottom);
        CHECK(textOf(status) == L"就绪。");
    }

    std::printf("[1c] 大按钮：视频(165)、GIF(166)、截图(165)三并排，各隔 8、高 52；下面是上次文件那一行、分隔线、标签条\n");
    {
        const int tabIds[] = {app::CmdTabVideo, app::CmdTabGif, app::CmdTabCommon};
        RECT video = {}, gif = {}, shot = {};
        GetWindowRect(waitForControl(main, app::CmdRecordVideo), &video);
        GetWindowRect(waitForControl(main, app::CmdSelectAndRecord), &gif);
        GetWindowRect(waitForControl(main, app::CmdShot), &shot);
        CHECK(video.left < gif.left && gif.left < shot.left);
        CHECK_EQ(video.top, gif.top);
        CHECK_EQ(gif.top, shot.top);
        CHECK_EQ(video.bottom, gif.bottom);
        CHECK_EQ(gif.bottom, shot.bottom);
        CHECK(abs((video.bottom - video.top) - MulDiv(52, dpi, 96)) <= 1);
        // 主窗口宽 560，内容宽 512，三个按钮的宽度依次为 165、166、165。
        CHECK(abs((video.right - video.left) - MulDiv(165, dpi, 96)) <= 1);
        CHECK(abs((gif.right - gif.left) - MulDiv(166, dpi, 96)) <= 1);
        CHECK(abs((shot.right - shot.left) - MulDiv(165, dpi, 96)) <= 1);
        CHECK_EQ(gif.left - video.right, (LONG)MulDiv(8, dpi, 96));
        CHECK_EQ(shot.left - gif.right, (LONG)MulDiv(8, dpi, 96));
        // 上次文件那一行紧跟着在按钮下面（按钮底 72、那一行的顶 78）
        RECT last = {};
        GetWindowRect(GetDlgItem(main, app::InfoLastFile), &last);
        CHECK(last.top >= video.bottom && (last.top - video.bottom) <= (LONG)MulDiv(8, dpi, 96));
        // 三个标签一样宽、在一条线上，隔开排（底里四周各留 2、之间留 2），顶在按钮底下面 60（132 − 72）
        RECT tabs[3] = {};
        for (int i = 0; i < 3; ++i) GetWindowRect(waitForControl(main, tabIds[i]), &tabs[i]);
        CHECK_EQ(tabs[0].top, tabs[1].top);
        CHECK_EQ(tabs[1].top, tabs[2].top);
        CHECK(abs((tabs[0].right - tabs[0].left) - (tabs[2].right - tabs[2].left)) <= 1);
        CHECK(tabs[0].right < tabs[1].left && tabs[1].right < tabs[2].left);
        // 顶在按钮底下面 60（132 − 72）。标签是在轨道里上下居中的：轨道的顶 130 和留的 2 是分别换算再相加的，
        // 和把 60 整体换算比会差 1 像素（120 DPI 下 76 对 75），所以让 1 像素
        CHECK(abs((tabs[0].top - video.bottom) - (LONG)MulDiv(60, dpi, 96)) <= 1);
        CHECK(abs((tabs[0].bottom - tabs[0].top) - MulDiv(28, dpi, 96)) <= 1);
        CHECK_EQ(tabs[0].left - video.left, (LONG)MulDiv(2, dpi, 96));  // 和大按钮左对齐（再往里 2）
        CHECK(abs((shot.right - tabs[2].right) - MulDiv(2, dpi, 96)) <= 2);  // 右边也对齐（等分有余数）
    }

    std::printf("[1d] 视频页的「声音」一行：「系统声音」「麦克风」两个复选框（默认都不勾）、右边的「设备…」；换到 GIF 页、通用页它们收起来\n");
    {
        clickTab(app::CmdTabVideo, app::CmdAudioDevices);
        const HWND system = GetDlgItem(main, app::CmdAudioSystem);
        const HWND microphone = GetDlgItem(main, app::CmdAudioMicrophone);
        const HWND devices = GetDlgItem(main, app::CmdAudioDevices);
        CHECK(system != nullptr && microphone != nullptr && devices != nullptr);
        const HWND label = findStaticText(main, L"声音");
        CHECK(label != nullptr);
        if (system && microphone && devices && label) {
            CHECK(textOf(system) == L"系统声音");
            CHECK(textOf(microphone) == L"麦克风");
            CHECK(textOf(devices) == L"设备…");
            CHECK(send(system, BM_GETCHECK, 0, 0) == BST_UNCHECKED);
            CHECK(send(microphone, BM_GETCHECK, 0, 0) == BST_UNCHECKED);
            const auto shown = [&](HWND control) { return (GetWindowLongPtrW(control, GWL_STYLE) & WS_VISIBLE) != 0; };
            const auto rectOf = [&](HWND control) {
                RECT rect = {};
                GetWindowRect(control, &rect);
                MapWindowPoints(nullptr, main, (LPPOINT)&rect, 2);
                return rect;
            };
            const UINT dpi = GetDpiForWindow(main);
            const auto at = [&](int value96) { return MulDiv(value96, (int)dpi, 96); };
            RECT client = {};
            GetClientRect(main, &client);
            CHECK(shown(system) && shown(microphone) && shown(devices) && shown(label));
            // 三个在画面热键那一行的上面一行（视频页的第 3 行，96 DPI 下 y = 290）、同一行：「系统声音」「麦克风」从左往右，
            // 「设备…」贴内容区的右缘（和「更改…」同一个右缘，离客户区右边 24）、26 高
            const RECT sr = rectOf(system);
            const RECT mr = rectOf(microphone);
            const RECT dr = rectOf(devices);
            const RECT hotkey = rectOf(GetDlgItem(main, app::CmdChangeVideoHotkey));
            CHECK(sr.left >= at(60) && sr.right > sr.left && sr.bottom - sr.top == at(24));
            CHECK(mr.left >= sr.right && mr.top == sr.top);
            CHECK(dr.right == client.right - at(24) && dr.bottom - dr.top == at(26));
            // 同一行：比正中那一点。两个控件的高不一样（24 和 26）、上下留白各自换算，120 DPI 下正中可能差 1 像素，
            // 断言让 1 像素（同 [1c] 的那条）
            const int soundMid = (sr.top + sr.bottom) / 2;
            const int devicesMid = (dr.top + dr.bottom) / 2;
            CHECK(devicesMid - at(1) <= soundMid && soundMid <= devicesMid + at(1));
            CHECK((sr.top + sr.bottom) / 2 >= at(290) && (sr.top + sr.bottom) / 2 < at(330));
            CHECK(hotkey.top >= sr.bottom);  // 热键那一行在它下面
            CHECK(shownControl(app::CmdChangeVideoHotkey));
            // 别的页：收起来
            clickTab(app::CmdTabGif, app::CmdChangeHotkey);
            CHECK(!shown(system) && !shown(microphone) && !shown(devices) && !shown(label));
            clickTab(app::CmdTabCommon, app::CmdAskSavePath);
            CHECK(!shown(system) && !shown(microphone) && !shown(devices) && !shown(label));
            clickTab(app::CmdTabVideo, app::CmdAudioDevices);
            CHECK(shown(system) && shown(microphone) && shown(devices) && shown(label));
        }
    }

    std::printf("[1e] 通用页的截图、白板、贴图、暂停热键与画图按键：五行都排了版；点「画图按键」的分段按钮写 board_mod；点掉「录制鼠标指针」，「高亮圈」「指针放大」立刻变灰、点回来恢复；「更改…」开的是对应热键小窗且六热键互防\n");
    {
        const auto settingsHas = [&](const wchar_t* pair) {
            return readTextFile(settingsPath).find(pair) != std::wstring::npos;
        };
        const auto hotkeyDialog = [&] { return findTopWindow(processId, hotkeydlg::kWindowClass, main); };
        const auto rowOf = [&](int id) {
            RECT rect = {};
            GetWindowRect(GetDlgItem(main, id), &rect);
            MapWindowPoints(nullptr, main, (LPPOINT)&rect, 2);
            return rect;
        };
        const auto at = [&](int value96) { return MulDiv(value96, dpi, 96); };
        clickTab(app::CmdTabCommon, app::CmdBoardHotkey);
        CHECK(findStaticText(main, L"截图热键") != nullptr);
        CHECK(findStaticText(main, L"白板热键") != nullptr);
        CHECK(findStaticText(main, L"贴图热键") != nullptr);
        CHECK(findStaticText(main, L"暂停") != nullptr);
        CHECK(findStaticText(main, L"画图按键") != nullptr);
        // 截图热键在第 2 行（y 250–290）、白板热键在第 3 行（y 290–330）、贴图热键在第 4 行（y 330–370）、
        // 暂停热键在第 5 行（y 370–410）、画图按键在第 6 行（y 410–450）
        RECT client = {};
        GetClientRect(main, &client);
        const RECT shotChange = rowOf(app::CmdShotHotkey);
        const RECT change = rowOf(app::CmdBoardHotkey);
        const RECT pinChange = rowOf(app::CmdPinHotkey);
        const RECT pauseChange = rowOf(app::CmdPauseHotkey);
        const RECT ctrlBox = rowOf(app::CmdBoardModifierCtrl);
        const RECT shiftBox = rowOf(app::CmdBoardModifierShift);
        const RECT altBox = rowOf(app::CmdBoardModifierAlt);
        CHECK(shotChange.right == client.right - at(24) && shotChange.bottom - shotChange.top == at(26));
        CHECK(shotChange.top >= at(250) && shotChange.top < at(290));
        CHECK(change.right == client.right - at(24) && change.bottom - change.top == at(26));
        CHECK(change.top >= at(290) && change.top < at(330));
        CHECK(pinChange.right == client.right - at(24) && pinChange.bottom - pinChange.top == at(26));
        CHECK(pinChange.top >= at(330) && pinChange.top < at(370));
        CHECK(pauseChange.right == client.right - at(24) && pauseChange.bottom - pauseChange.top == at(26));
        CHECK(pauseChange.top >= at(370) && pauseChange.top < at(410));
        CHECK(ctrlBox.top >= at(410) && ctrlBox.top < at(450));
        // 通用页上的复选框（含「录制辅助」新加的「高亮圈」「指针放大」「显示按下的键」）勾都是主题的样子
        checkCheckboxTicks(main);
        // 「高亮圈」「指针放大」跟随「录制鼠标指针」的勾选状态。默认勾选时两者可用，
        // 点掉「录制鼠标指针」立刻变灰、点回来立刻恢复
        const HWND pointerCheck = waitForControl(main, app::CmdRecordPointer);
        const HWND haloCheck = waitForControl(main, app::CmdPointerHalo);
        const HWND scaleCheck = waitForControl(main, app::CmdPointerScale);
        CHECK(pointerCheck && haloCheck && scaleCheck);
        CHECK(IsWindowEnabled(haloCheck) && IsWindowEnabled(scaleCheck));
        send(pointerCheck, BM_CLICK, 0, 0);
        CHECK(!IsWindowEnabled(haloCheck) && !IsWindowEnabled(scaleCheck));
        send(pointerCheck, BM_CLICK, 0, 0);
        CHECK(IsWindowEnabled(haloCheck) && IsWindowEnabled(scaleCheck));
        // 变灰之后的样子也要对（这两个套上主题了）：点掉「录制鼠标指针」，变灰的「高亮圈」「指针放大」
        // 勾起来，框里的颜色和旁边勾着的主题复选框一致（禁用只让字变灰，框还是主题的深强调色）；
        // 读完恢复原来的勾、点回来。BM_SETCHECK 不触发命令，设置文件不动
        {
            std::vector<unsigned char> printBuf;
            int printW = 0;
            int printH = 0;
            unsigned char want[4] = {};
            const bool gotReference =
                printMain(main, printBuf, printW, printH) &&
                checkboxPixelInPrint(main, pointerCheck, printBuf.data(), printW, printH, want);
            send(pointerCheck, BM_CLICK, 0, 0);
            CHECK(!IsWindowEnabled(haloCheck) && !IsWindowEnabled(scaleCheck));
            bool compared = false;
            if (gotReference && printMain(main, printBuf, printW, printH)) {
                const int haloWas = (int)send(haloCheck, BM_GETCHECK, 0, 0);
                const int scaleWas = (int)send(scaleCheck, BM_GETCHECK, 0, 0);
                send(haloCheck, BM_SETCHECK, BST_CHECKED, 0);
                send(scaleCheck, BM_SETCHECK, BST_CHECKED, 0);
                UpdateWindow(haloCheck);
                UpdateWindow(scaleCheck);
                if (printMain(main, printBuf, printW, printH)) {
                    unsigned char halo[4] = {};
                    unsigned char scale[4] = {};
                    const bool gotHalo =
                        checkboxPixelInPrint(main, haloCheck, printBuf.data(), printW, printH, halo);
                    const bool gotScale =
                        checkboxPixelInPrint(main, scaleCheck, printBuf.data(), printW, printH, scale);
                    compared = gotHalo && gotScale;
                    if (gotHalo) {
                        for (int c = 0; c < 3; ++c) CHECK(abs((int)halo[c] - (int)want[c]) <= 24);
                    }
                    if (gotScale) {
                        for (int c = 0; c < 3; ++c) CHECK(abs((int)scale[c] - (int)want[c]) <= 24);
                    }
                }
                send(haloCheck, BM_SETCHECK, haloWas, 0);
                send(scaleCheck, BM_SETCHECK, scaleWas, 0);
                UpdateWindow(haloCheck);
                UpdateWindow(scaleCheck);
            }
            if (!compared) std::printf("    SKIP: 主窗口打印不出来，变灰后的勾色核对跳过\n");
            send(pointerCheck, BM_CLICK, 0, 0);
            CHECK(IsWindowEnabled(haloCheck) && IsWindowEnabled(scaleCheck));
        }
        // 从屏幕上抓这两个控件核对「禁用 → 恢复」的样子。上面的核对全走 WM_PRINTCLIENT（主题路径），
        // 测不到屏幕上的实际残留。禁用控件时，系统可能在 EnableWindow
        // 里同步画上去的灰样子（不经过主题的 WM_PAINT，之后也没有重画），恢复之后主题的重画又从现有像素
        // 画起，几遍字叠在一块——文字重影。ui_smoke 不链接 xrec_core，等桌面合成用 Sleep（grabRect 从
        // 屏幕 DC 抓，和系统合成同步）
        if (dpi != 96) {
            std::printf("    SKIP: 主窗口的 DPI 是 %d 不是 96，屏幕取样的核对取样不准，跳过\n", dpi);
        } else {
            const auto grabCtrl = [&](HWND control) {
                RECT rect = {};
                GetWindowRect(control, &rect);
                return grabRect(rect);
            };
            const int boxSide = MulDiv(16, dpi, 96);
            // 方框上部正中（checkboxPixelInPrint 的取法）：勾着的框里是主题的深强调色，勾不压着它
            const auto sampleIn = [&](HWND control) {
                RECT client = {};
                GetClientRect(control, &client);
                POINT at = {boxSide / 2, ((int)client.bottom - boxSide) / 2 + boxSide / 4};
                ClientToScreen(control, &at);
                return at;
            };
            // 一块抓来的像素里 B+G+R 最小的那个（最暗）；from 是这一块的横向起点（字从方框右边 7 像素起）
            const auto darkestIn = [&](const std::vector<unsigned char>& px, int width, int height, int from) {
                int darkest = 3 * 255;
                for (int y = 0; y < height; ++y) {
                    for (int x = from; x < width; ++x) {
                        const unsigned char* p = &px[((size_t)y * width + x) * 4];
                        const int sum = p[0] + p[1] + p[2];
                        if (sum < darkest) darkest = sum;
                    }
                }
                return darkest;
            };
            const auto rectOf = [&](HWND control) {
                RECT rect = {};
                GetWindowRect(control, &rect);
                return rect;
            };

            // 进这一段之前记下两个框的勾；没勾着的用 BM_CLICK 勾上（会触发命令、写设置文件，不用 BM_SETCHECK）
            const int haloWas = (int)send(haloCheck, BM_GETCHECK, 0, 0);
            const int scaleWas = (int)send(scaleCheck, BM_GETCHECK, 0, 0);
            const auto restoreTicks = [&] {
                if ((int)send(haloCheck, BM_GETCHECK, 0, 0) != haloWas) send(haloCheck, BM_CLICK, 0, 0);
                if ((int)send(scaleCheck, BM_GETCHECK, 0, 0) != scaleWas) send(scaleCheck, BM_CLICK, 0, 0);
            };
            if (haloWas != BST_CHECKED) send(haloCheck, BM_CLICK, 0, 0);
            if (scaleWas != BST_CHECKED) send(scaleCheck, BM_CLICK, 0, 0);
            CHECK(send(haloCheck, BM_GETCHECK, 0, 0) == BST_CHECKED);
            CHECK(send(scaleCheck, BM_GETCHECK, 0, 0) == BST_CHECKED);
            CHECK(IsWindowEnabled(haloCheck) && IsWindowEnabled(scaleCheck));
            // 焦点收拢到「录制鼠标指针」上（BM_CLICK 会把焦点挪到被点的框）：基线和恢复之后 halo/scale
            // 都不能带着焦点环，逐像素的核对才比得出。点两下（点掉再勾回），设置文件里 record_pointer 不变
            send(pointerCheck, BM_CLICK, 0, 0);
            send(pointerCheck, BM_CLICK, 0, 0);
            CHECK(send(pointerCheck, BM_GETCHECK, 0, 0) == BST_CHECKED);
            Sleep(150);  // 等桌面把重画合成完
            const RECT haloRect = rectOf(haloCheck);
            const RECT scaleRect = rectOf(scaleCheck);
            const int haloW = haloRect.right - haloRect.left;
            const int haloH = haloRect.bottom - haloRect.top;
            const int scaleW = scaleRect.right - scaleRect.left;
            const int scaleH = scaleRect.bottom - scaleRect.top;
            std::vector<unsigned char> haloBase = grabCtrl(haloCheck);
            std::vector<unsigned char> scaleBase = grabCtrl(scaleCheck);
            shootRect(L"g1-halo-base", haloRect);
            shootRect(L"g1-scale-base", scaleRect);
            // 遮挡检查：既查四角（各让 2 像素）加中心点 5 处 WindowFromPoint 必须落在控件或主窗口上
            // （防 #F8F8F8 这类浅色外部窗口恰好落进底色容差内漏检），也查四角像素均为窗口底色 F7F8FA
            const auto occluded = [&](HWND ctrl, const RECT& rect, const std::vector<unsigned char>& px) {
                const int width = rect.right - rect.left;
                const int height = rect.bottom - rect.top;
                if (width < 6 || height < 6 || (int)px.size() < width * height * 4) return true;
                const POINT probes[5] = {
                    {rect.left + 2, rect.top + 2},
                    {rect.right - 3, rect.top + 2},
                    {rect.left + 2, rect.bottom - 3},
                    {rect.right - 3, rect.bottom - 3},
                    {(rect.left + rect.right) / 2, (rect.top + rect.bottom) / 2},
                };
                for (const POINT& pt : probes) {
                    const HWND hit = WindowFromPoint(pt);
                    if (hit != ctrl && hit != main) return true;
                }
                const int xs[4] = {2, width - 3, 2, width - 3};
                const int ys[4] = {2, 2, height - 3, height - 3};
                for (int i = 0; i < 4; ++i) {
                    const unsigned char* p = &px[((size_t)ys[i] * width + xs[i]) * 4];
                    if (abs((int)p[0] - 250) > 3 || abs((int)p[1] - 248) > 3 || abs((int)p[2] - 247) > 3) return true;
                }
                return false;
            };
            if (haloBase.empty() || scaleBase.empty() || occluded(haloCheck, haloRect, haloBase) ||
                occluded(scaleCheck, scaleRect, scaleBase)) {
                if (!haloBase.empty() && haloW >= 6 && haloH >= 6 && (int)haloBase.size() >= haloW * haloH * 4) {
                    const unsigned char* c0 = &haloBase[((size_t)2 * haloW + 2) * 4];
                    const unsigned char* c1 = &haloBase[((size_t)2 * haloW + (haloW - 3)) * 4];
                    std::printf("    SKIP: 「高亮圈」「指针放大」在屏幕上被别的窗口挡住了（窗口层级或角上底色核对未过），"
                                "屏幕取样的核对跳过（角上读到 B=%d G=%d R=%d / B=%d G=%d R=%d，应为 250 248 247）\n",
                                c0[0], c0[1], c0[2], c1[0], c1[1], c1[2]);
                } else {
                    std::printf("    SKIP: 「高亮圈」「指针放大」在屏幕上被别的窗口挡住了，屏幕取样的核对跳过\n");
                }
                restoreTicks();
            } else {
                const int textFrom = boxSide + MulDiv(7, dpi, 96);
                const int baseHaloDarkest = darkestIn(haloBase, haloW, haloH, textFrom);
                const int baseScaleDarkest = darkestIn(scaleBase, scaleW, scaleH, textFrom);
                // 点掉「录制鼠标指针」，两个框立刻变灰；屏幕上（不只是 WM_PRINTCLIENT 里）禁用要看得出来
                send(pointerCheck, BM_CLICK, 0, 0);
                CHECK(!IsWindowEnabled(haloCheck) && !IsWindowEnabled(scaleCheck));
                UpdateWindow(haloCheck);
                UpdateWindow(scaleCheck);
                Sleep(150);  // 等桌面合成（ui_smoke 链不了 xrec_core，用 Sleep 顶 waitCaptureAffinityApplied）
                std::vector<unsigned char> haloOff = grabCtrl(haloCheck);
                std::vector<unsigned char> scaleOff = grabCtrl(scaleCheck);
                shootRect(L"g1-halo-off", haloRect);
                shootRect(L"g1-scale-off", scaleRect);
                // (a) 框里取样点的颜色和基线相同：都是主题的深强调色（禁用只让字变灰，框不变）
                // (b) 字那一块里最暗的像素比基线浅 200 以上。量到的数：可用时是墨色 147（B+G+R），
                //     系统画的禁用字是 GRAYTEXT 327，主题禁用的干净 ink3 是 492——系统的灰过不了这条线
                const POINT haloSample = sampleIn(haloCheck);
                const POINT scaleSample = sampleIn(scaleCheck);
                const auto sampleLocal = [](RECT rect, POINT at) {
                    return (int)((size_t)(at.y - rect.top) * (rect.right - rect.left) + (at.x - rect.left));
                };
                // 抓不到屏幕（grabRect 返回空）是环境的事，和「有差异」分开：SKIP，(a)(b) 都不做。
                // 抓屏结果为空时不能解引用向量中的元素，失败分支的 printf 也需要有效像素。
                if (haloOff.empty() || scaleOff.empty()) {
                    std::printf("    SKIP: 禁用后抓不到屏幕，「禁用的样子」的核对跳过\n");
                } else {
                    const unsigned char* haloPx = &haloOff[(size_t)sampleLocal(haloRect, haloSample) * 4];
                    const unsigned char* scalePx = &scaleOff[(size_t)sampleLocal(scaleRect, scaleSample) * 4];
                    const unsigned char* haloWant = &haloBase[(size_t)sampleLocal(haloRect, haloSample) * 4];
                    const unsigned char* scaleWant = &scaleBase[(size_t)sampleLocal(scaleRect, scaleSample) * 4];
                    const int offDarkestHalo = darkestIn(haloOff, haloW, haloH, textFrom);
                    const int offDarkestScale = darkestIn(scaleOff, scaleW, scaleH, textFrom);
                    bool boxOk = true;
                    for (int c = 0; c < 3; ++c) {
                        if (abs((int)haloPx[c] - (int)haloWant[c]) > 24 ||
                            abs((int)scalePx[c] - (int)scaleWant[c]) > 24)
                            boxOk = false;
                    }
                    const bool textOk = offDarkestHalo >= baseHaloDarkest + 200 &&
                                        offDarkestScale >= baseScaleDarkest + 200;
                    if (!boxOk || !textOk) {
                        std::printf("    禁用之后屏幕上不是主题的样子：高亮圈框里 B=%d G=%d R=%d（基线 %d %d %d）最暗 %d"
                                    "（基线 %d），指针放大框里 B=%d G=%d R=%d（基线 %d %d %d）最暗 %d（基线 %d）\n",
                                    haloPx[0], haloPx[1], haloPx[2], haloWant[0], haloWant[1], haloWant[2],
                                    offDarkestHalo, baseHaloDarkest, scalePx[0], scalePx[1], scalePx[2], scaleWant[0],
                                    scaleWant[1], scaleWant[2], offDarkestScale, baseScaleDarkest);
                        CHECK(false);
                    }
                }
                // 勾回「录制鼠标指针」：恢复之后两个控件矩形要和基线逐像素相同（重影清零）
                send(pointerCheck, BM_CLICK, 0, 0);
                CHECK(IsWindowEnabled(haloCheck) && IsWindowEnabled(scaleCheck));
                UpdateWindow(haloCheck);
                UpdateWindow(scaleCheck);
                Sleep(150);
                std::vector<unsigned char> haloOn = grabCtrl(haloCheck);
                std::vector<unsigned char> scaleOn = grabCtrl(scaleCheck);
                shootRect(L"g1-halo-on", haloRect);
                shootRect(L"g1-scale-on", scaleRect);
                // 两块等大的抓屏逐像素比，返回不一样的像素数；大小对不上没法比，返回 −1
                const auto diffPixels = [](const std::vector<unsigned char>& a,
                                           const std::vector<unsigned char>& b) {
                    if (a.size() != b.size()) return -1;
                    int diff = 0;
                    for (size_t i = 0; i + 3 < a.size(); i += 4) {
                        if (memcmp(&a[i], &b[i], 4) != 0) ++diff;
                    }
                    return diff;
                };
                const int haloDiff = diffPixels(haloOn, haloBase);
                const int scaleDiff = diffPixels(scaleOn, scaleBase);
                // 抓不到屏幕（空）或者大小和基线对不上是环境的事，和「有差异」分开：SKIP，不进逐像素的核对
                if (haloDiff < 0 || scaleDiff < 0) {
                    std::printf("    SKIP: 恢复之后抓不到屏幕（高亮圈抓到 %d 字节、基线 %d；指针放大抓到 %d 字节、"
                                "基线 %d），逐像素的核对跳过\n",
                                (int)haloOn.size(), (int)haloBase.size(), (int)scaleOn.size(),
                                (int)scaleBase.size());
                } else {
                    std::printf("    恢复之后和基线比：高亮圈差 %d 个像素、指针放大差 %d 个像素（重影清零应为 0）\n",
                                haloDiff, scaleDiff);
                    CHECK(haloDiff == 0 && scaleDiff == 0);
                    // 强制主窗口整块重画（父窗口先铺底，控件逐个重画），再抓一次和刚才「恢复之后」的那两张比：
                    // 屏幕上的终态要和整块重画出来的一模一样——基线取在一轮禁用 / 恢复之后，只在第一轮出现、
                    // 之后不再累积的残影也会被计入基线，需用完整重画结果复核。跨进程调 RedrawWindow，
                    // 带不带 RDW_UPDATENOW 重画都是在对方线程里做的，等一下再抓
                    RedrawWindow(main, nullptr, nullptr,
                                 RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
                    Sleep(150);
                    std::vector<unsigned char> haloRepaint = grabCtrl(haloCheck);
                    std::vector<unsigned char> scaleRepaint = grabCtrl(scaleCheck);
                    const int haloRepaintDiff = diffPixels(haloRepaint, haloOn);
                    const int scaleRepaintDiff = diffPixels(scaleRepaint, scaleOn);
                    if (haloRepaintDiff < 0 || scaleRepaintDiff < 0) {
                        std::printf("    SKIP: 整块重画之后抓不到屏幕，和「恢复之后」的核对跳过\n");
                    } else {
                        std::printf(
                            "    整块重画之后和恢复之后比：高亮圈差 %d 个像素、指针放大差 %d 个像素（应为 0）\n",
                            haloRepaintDiff, scaleRepaintDiff);
                        CHECK(haloRepaintDiff == 0 && scaleRepaintDiff == 0);
                    }
                }

                // 恢复之后点得动。消息级点击「高亮圈」的方框中心：勾翻掉、设置文件写 pointer_halo=0、
                // 屏幕上方框里的取样点变成没勾的颜色（palette.card 白）
                const POINT haloCentre = sampleIn(haloCheck);
                const short haloX = (short)(haloCentre.x - haloRect.left);
                const short haloY = (short)(haloCentre.y - haloRect.top);
                send(haloCheck, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(haloX, haloY));
                send(haloCheck, WM_LBUTTONUP, 0, MAKELPARAM(haloX, haloY));
                CHECK(send(haloCheck, BM_GETCHECK, 0, 0) == BST_UNCHECKED);
                CHECK(waitUntil(3000, [&] { return settingsHas(L"pointer_halo=0\n"); }));
                UpdateWindow(haloCheck);
                Sleep(150);
                std::vector<unsigned char> haloUnc = grabCtrl(haloCheck);
                if (haloUnc.empty()) {
                    // 抓不到屏幕是环境的事：像素的核对跳过；勾和设置文件的断言在上面已经断过，它们不靠屏幕
                    std::printf("    SKIP: 点掉之后抓不到屏幕，「框里变成没勾的白」的像素核对跳过\n");
                } else {
                    const unsigned char* px = &haloUnc[(size_t)sampleLocal(haloRect, haloSample) * 4];
                    const bool uncOk =
                        abs((int)px[0] - 255) <= 12 && abs((int)px[1] - 255) <= 12 && abs((int)px[2] - 255) <= 12;
                    if (!uncOk) {
                        std::printf("    点掉之后屏幕上方框里的取样点不是没勾的白\n");
                        CHECK(false);
                    }
                }
                // 再来一次真鼠标点击「指针放大」：realKeysAllowed() 放行（用户 30 秒内没碰键鼠）才做，
                // 点之前确认那一点上最上面的是主窗口。不放行就 SKIP，不放宽守卫
                if (realKeysAllowed()) {
                    const POINT scaleCentre = sampleIn(scaleCheck);
                    POINT saved = {};
                    GetCursorPos(&saved);
                    movePointerTo(scaleCentre.x, scaleCentre.y);
                    Sleep(80);
                    const HWND onTop = WindowFromPoint(scaleCentre);
                    if (onTop != main && !IsChild(main, onTop)) {
                        std::printf("    SKIP: 那一点上最上面不是主窗口，真点击跳过\n");
                        movePointerTo(saved.x, saved.y);
                        Sleep(120);
                    } else {
                        INPUT down = {};
                        down.type = INPUT_MOUSE;
                        down.mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
                        INPUT up = {};
                        up.type = INPUT_MOUSE;
                        up.mi.dwFlags = MOUSEEVENTF_LEFTUP;
                        inject(&down, 1);
                        Sleep(60);
                        inject(&up, 1);
                        Sleep(200);
                        movePointerTo(saved.x, saved.y);
                        Sleep(120);
                        CHECK(send(scaleCheck, BM_GETCHECK, 0, 0) == BST_UNCHECKED);
                        // 「指针放大」的勾只在 100 / 200 之间换（settings::load 也只认这两个数）：
                        // 取消勾写进文件的是 pointer_scale=100
                        CHECK(waitUntil(3000, [&] { return settingsHas(L"pointer_scale=100\n"); }));
                    }
                } else {
                    std::printf("    SKIP: 用户 30 秒内碰过键鼠（在用电脑），真点击跳过\n");
                }
                restoreTicks();
                CHECK(send(pointerCheck, BM_GETCHECK, 0, 0) == BST_CHECKED);
                CHECK(IsWindowEnabled(haloCheck) && IsWindowEnabled(scaleCheck));
            }
        }
        CHECK(ctrlBox.bottom - ctrlBox.top == at(24));
        CHECK(shiftBox.top == ctrlBox.top && altBox.top == ctrlBox.top);
        CHECK(ctrlBox.right <= shiftBox.left && shiftBox.right <= altBox.left);
        CHECK(at(60) <= ctrlBox.left && altBox.right < client.right);
        shootWindow(L"main-tab-common-board", main);
        // 默认按住的是 Ctrl。点 Shift：选上它，设置文件里 board_mod=1；再点回 Ctrl，board_mod=0
        const HWND shift = waitForControl(main, app::CmdBoardModifierShift);
        CHECK(shift != nullptr);
        if (shift) {
            send(shift, BM_CLICK, 0, 0);
            CHECK(send(shift, BM_GETCHECK, 0, 0) == BST_CHECKED);
            CHECK(waitUntil(3000, [&] { return settingsHas(L"board_mod=1\n"); }));
            CHECK(send(GetDlgItem(main, app::CmdBoardModifierCtrl), BM_GETCHECK, 0, 0) == BST_UNCHECKED);
            const HWND ctrl = waitForControl(main, app::CmdBoardModifierCtrl);
            if (ctrl) {
                send(ctrl, BM_CLICK, 0, 0);
                CHECK(waitUntil(3000, [&] { return settingsHas(L"board_mod=0\n"); }));
            }
        }
        // 「更改…」：小窗标题是「更改白板热键」。填 GIF 的热键（Ctrl+Alt+G）保存：小窗不关，红字写撞上的是 GIF
        PostMessageW(main, WM_COMMAND, MAKEWPARAM(app::CmdBoardHotkey, BN_CLICKED), 0);
        HWND dialog = nullptr;
        CHECK(waitUntil(5000, [&] { return (dialog = hotkeyDialog()) != nullptr; }));
        if (dialog) {
            CHECK(textOf(dialog) == L"更改白板热键");
            HWND hotkey = nullptr;
            CHECK(waitUntil(3000, [&] { return (hotkey = GetDlgItem(dialog, hotkeydlg::IdHotkey)) != nullptr; }));
            // 输入框填 Ctrl+Alt+G：HKM_SETHOTKEY 是 WM_USER + 1，wParam 的低字节是按键、第二个字节是修饰键标志
            //（Shift 1、Ctrl 2、Alt 4）。MAKEWPARAM 的两个参数是 wParam 的低 16 位和高 16 位，直接 MAKEWPARAM('G', 0x06)
            // 会把标志位放进高 16 位，控件读到的 G 不带修饰键，保存时会报「不能用这个组合」。
            if (hotkey) send(hotkey, WM_USER + 1, MAKEWPARAM(MAKEWORD('G', 0x06), 0), 0);
            Sleep(300);
            shootWindow(L"hotkey-dialog-board", dialog);
            PostMessageW(dialog, WM_COMMAND, MAKEWPARAM(hotkeydlg::IdSave, BN_CLICKED), 0);
            CHECK(waitUntil(3000, [&] {
                const HWND error = GetDlgItem(dialog, hotkeydlg::IdError);
                return error && textOf(error) == L"这个组合已经是 GIF 的热键，换一个组合。";
            }));
            CHECK(IsWindow(dialog));
            CHECK(!settingsHas(L"board_hotkey_vk=71"));  // 什么都没改（71 是 G）
            // 取消：什么都不改
            PostMessageW(dialog, WM_COMMAND, MAKEWPARAM(hotkeydlg::IdCancel, BN_CLICKED), 0);
            CHECK(waitUntil(5000, [&] { return hotkeyDialog() == nullptr; }));
        }
        // 截图热键的「更改…」：小窗标题是「更改截图热键」，填白板热键（Ctrl+Alt+B）时被拒绝
        PostMessageW(main, WM_COMMAND, MAKEWPARAM(app::CmdShotHotkey, BN_CLICKED), 0);
        dialog = nullptr;
        CHECK(waitUntil(5000, [&] { return (dialog = hotkeyDialog()) != nullptr; }));
        if (dialog) {
            CHECK(textOf(dialog) == L"更改截图热键");
            HWND hotkey = nullptr;
            CHECK(waitUntil(3000, [&] { return (hotkey = GetDlgItem(dialog, hotkeydlg::IdHotkey)) != nullptr; }));
            if (hotkey) send(hotkey, WM_USER + 1, MAKEWPARAM(MAKEWORD('B', 0x06), 0), 0);
            PostMessageW(dialog, WM_COMMAND, MAKEWPARAM(hotkeydlg::IdSave, BN_CLICKED), 0);
            CHECK(waitUntil(3000, [&] {
                const HWND error = GetDlgItem(dialog, hotkeydlg::IdError);
                return error && textOf(error) == L"这个组合已经是白板的热键，换一个组合。";
            }));
            CHECK(IsWindow(dialog));
            PostMessageW(dialog, WM_COMMAND, MAKEWPARAM(hotkeydlg::IdCancel, BN_CLICKED), 0);
            CHECK(waitUntil(5000, [&] { return hotkeyDialog() == nullptr; }));
        }
        // 贴图热键的「更改…」：小窗标题是「更改贴图热键」，填截图热键（Alt+F1）时被拒绝
        PostMessageW(main, WM_COMMAND, MAKEWPARAM(app::CmdPinHotkey, BN_CLICKED), 0);
        dialog = nullptr;
        CHECK(waitUntil(5000, [&] { return (dialog = hotkeyDialog()) != nullptr; }));
        if (dialog) {
            CHECK(textOf(dialog) == L"更改贴图热键");
            HWND hotkey = nullptr;
            CHECK(waitUntil(3000, [&] { return (hotkey = GetDlgItem(dialog, hotkeydlg::IdHotkey)) != nullptr; }));
            if (hotkey) send(hotkey, WM_USER + 1, MAKEWPARAM(MAKEWORD(VK_F1, 0x04), 0), 0);
            PostMessageW(dialog, WM_COMMAND, MAKEWPARAM(hotkeydlg::IdSave, BN_CLICKED), 0);
            CHECK(waitUntil(3000, [&] {
                const HWND error = GetDlgItem(dialog, hotkeydlg::IdError);
                return error && textOf(error) == L"这个组合已经是截图的热键，换一个组合。";
            }));
            CHECK(IsWindow(dialog));
            PostMessageW(dialog, WM_COMMAND, MAKEWPARAM(hotkeydlg::IdCancel, BN_CLICKED), 0);
            CHECK(waitUntil(5000, [&] { return hotkeyDialog() == nullptr; }));
        }
        CHECK(textOf(status) == L"就绪。");
        // 回到视频页，后面的步骤从这里起
        clickTab(app::CmdTabVideo, app::CmdVideoAdvanced);
    }

    std::printf("[2] 热键 → 选区器：顶部提示在，还没有 ▶\n");
    openSelector();
    Sleep(300);
    if (!g_shotDirectory.empty() && !topWindows(processId, L"xrec_Tip").empty()) {
        shootAround(L"selector-hint", topWindows(processId, L"xrec_Tip")[0], 28);
    }
    CHECK(!IsWindowVisible(main));  // 选区期间主窗口隐藏
    CHECK_EQ(displayAffinityOf(main), (DWORD)WDA_NONE);
    CHECK_EQ(displayAffinityOf(overlay()), (DWORD)WDA_NONE);
    // 开始录 GIF：主窗口切到了 GIF 页（窗口藏着，但控件显示着没有照样看得出）；流程里标签和设置一起变灰
    CHECK(shownControl(app::CmdChangeHotkey) && shownControl(app::CmdFps10));
    CHECK(!shownControl(app::CmdVideoAdvanced));
    tabsEnabled(false);
    CHECK(!IsWindowEnabled(GetDlgItem(main, app::CmdChangeHotkey)));
    // 选区期间：三个大按钮保持显示且置灰不可点击，「结束录制」隐藏禁用
    expectHeroState(true, false, false, false);
    // 遮罩先建出来，提示标签紧随其后。这里不去数标签的个数：真人正在操作电脑时，鼠标一动就会出现预选标签
    CHECK(waitUntil(3000, [&] { return contains(joined(tipTexts(processId)), L"单击窗口选择"); }));
    CHECK(control() == nullptr);
    // 鼠标移到靶子上：预选标签出现，写着靶子的标题和尺寸。
    // 遮罩重绘之后系统会补发一条带真实指针位置的移动消息（真人操作时它和真实位置是同一个点，没有影响），
    // 所以这里的结果只在真实指针也落在靶子上时留得住；指针在别处时会被它下面的窗口覆盖
    PostMessageW(overlay(), WM_MOUSEMOVE, 0,
                 MAKELPARAM(originX + targetX + 60, originY + targetY + 60));
    CHECK(waitUntil(3000, [&] { return tipTexts(processId).size() == 2; }));
    POINT realCursor = {};
    GetCursorPos(&realCursor);
    if (realCursor.x >= targetX && realCursor.x < targetX + targetWidth && realCursor.y >= targetY &&
        realCursor.y < targetY + targetHeight) {
        CHECK(contains(joined(tipTexts(processId)), L"ui_smoke target"));
        CHECK(contains(joined(tipTexts(processId)), L"320 × 240"));
    } else {
        std::printf("    （真实指针不在靶子上，预选的是指针下的窗口：跳过标签文字的核对）\n");
    }
    CHECK(control() == nullptr);

    std::printf("[3] 单击靶子 → 实线框 + 取景框 + 选区正中的 ▶ + 右下角写着尺寸；确认后可以拖着边角调整\n");
    // ▶ 的窗口中心在 (x, y)-(+宽, +高) 这块选区的正中。它刚建出来的时候还在别处，要等它挪过去
    const auto centredIn = [&](int x, int y, int width, int height) {
        RECT rect = {};
        return startButton() && IsWindowVisible(startButton()) && GetWindowRect(startButton(), &rect) &&
               rect.left + (rect.right - rect.left) / 2 == x + width / 2 &&
               rect.top + (rect.bottom - rect.top) / 2 == y + height / 2;
    };
    clickOverlay(targetX + 60, targetY + 60);
    CHECK(waitUntil(5000, [&] { return startButton() != nullptr && !controlText().empty(); }));
    CHECK(controlText() == L"320 × 240");
    {
        // 控制块自己没有子窗口；▶ 是归它所有的一个顶层小窗口（分层窗口上的子窗口画不出来）
        CHECK(control() && FindWindowExW(control(), nullptr, nullptr, nullptr) == nullptr);
        const HWND button = startButton();
        CHECK(button != nullptr);
        if (button) CHECK((HWND)GetWindow(button, GW_OWNER) == control());
        CHECK(waitUntil(5000, [&] { return centredIn(targetX, targetY, targetWidth, targetHeight); }));
        Sleep(200);
        shootRect(L"selector-confirmed", RECT{targetX - 30, targetY - 30, targetX + targetWidth + 30,
                                              targetY + targetHeight + 30});
        shootAround(L"control-block", control(), 60);
    }
    CHECK(hud() == nullptr);  // 确认不等于开始
    CHECK(contains(joined(tipTexts(processId)), L"点选区中间的 ▶ 开始录制"));  // 顶部提示换了文字
    // 在遮罩上点别处、再拖一个框：选区和控制块都不变，也没有开始录制
    clickOverlay(60, 60);
    dragOverlay(overlay(), originX + 600, originY + 600, originX + 800, originY + 800);
    Sleep(250);
    CHECK(textOf(control()) == L"320 × 240");
    CHECK(hud() == nullptr);
    // 拖着边角调整：按在右边线上向右拖 40 → 360 × 240，▶ 跟着到了新的正中；
    // 再拖右下角：向右 20、向下 30 → 380 × 270
    dragOverlay(overlay(), originX + targetX + targetWidth - 2, originY + targetY + 120,
                originX + targetX + targetWidth + 38, originY + targetY + 120);
    CHECK(waitUntil(5000, [&] { return controlText() == L"360 × 240"; }));
    CHECK(waitUntil(5000, [&] { return centredIn(targetX, targetY, targetWidth + 40, targetHeight); }));
    dragOverlay(overlay(), originX + targetX + targetWidth + 40 - 2, originY + targetY + targetHeight - 2,
                originX + targetX + targetWidth + 40 + 18, originY + targetY + targetHeight + 28);
    CHECK(waitUntil(5000, [&] { return controlText() == L"380 × 270"; }));
    CHECK(waitUntil(5000, [&] { return centredIn(targetX, targetY, targetWidth + 60, targetHeight + 30); }));

    std::printf("[4] 取消：Esc、再按热键；右键什么都不做\n");
    pressEscape();
    CHECK(control() == nullptr);
    CHECK(hud() == nullptr);
    // 选区器是从开着的主窗口打开的：取消后主窗口回来。
    // 遮罩先销毁、主窗口刷新完控件后再显示：等到主窗口可见、标签又能点了再断言
    CHECK(waitUntil(3000, [&] { return !!IsWindowVisible(main) && tabsAreEnabled(); }));
    CHECK_EQ(listGifs(outputDir).size(), (size_t)0);  // 取消不产生文件
    // 回到空闲：标签又能点了；页还是刚才那一种（GIF），窗口的高是 GIF 页的
    tabsEnabled(true);
    CHECK(shownControl(app::CmdChangeHotkey) && !shownControl(app::CmdVideoAdvanced));
    CHECK(abs(clientHeight() - pageHeight(util::Page::Gif)) <= 4);
    CHECK(textOf(status) == L"就绪。");

    openSelector();
    PostMessageW(overlay(), WM_RBUTTONDOWN, MK_RBUTTON, MAKELPARAM(40, 40));
    PostMessageW(overlay(), WM_RBUTTONUP, 0, MAKELPARAM(40, 40));
    Sleep(250);
    CHECK(overlay() != nullptr);  // 右键之后选区器还在：既不取消也不确认
    cancelSelector();
    CHECK(overlay() == nullptr);
    CHECK(hud() == nullptr);

    // 从主窗口点击「录制视频」「录制 GIF」进入选区，选区期间三大按钮保持显示且置灰禁用；
    // Esc 取消后主窗口回来，三大按钮恢复可用，按钮间两条缝隙为纯窗口底色、无淡绿或残字残留
    for (int btnId : {app::CmdRecordVideo, app::CmdSelectAndRecord}) {
        PostMessageW(main, WM_COMMAND, MAKEWPARAM(btnId, BN_CLICKED), (LPARAM)GetDlgItem(main, btnId));
        CHECK(waitUntil(5000, [&] { return overlay() != nullptr; }));
        CHECK(!IsWindowVisible(main));
        expectHeroState(true, false, false, false);
        pressEscape();
        CHECK(waitUntil(3000, [&] {
            return !!IsWindowVisible(main) && !!IsWindowEnabled(GetDlgItem(main, app::CmdRecordVideo)) &&
                   !!IsWindowEnabled(GetDlgItem(main, app::CmdSelectAndRecord)) &&
                   !!IsWindowEnabled(GetDlgItem(main, app::CmdShot));
        }));
        expectHeroState(true, true, false, false);
        checkHeroGapsClean(btnId == app::CmdRecordVideo ? "录制视频->Esc" : "录制GIF->Esc");
        CHECK_EQ(listGifs(outputDir).size(), (size_t)0);
    }

    std::printf("[4b] 选区贴着主显示器右下角：控制块和 ▶ 整个留在显示器里\n");
    openSelector();
    {
        // 终点故意拖出屏幕：选区被夹回虚拟桌面的包围盒之内。包围盒里可能有不属于任何显示器的地方
        // （几块屏的大小、位置不齐时），所以核对的是「控制块和 ▶ 完整地落在某一块显示器里」
        const int screenWidth = GetSystemMetrics(SM_CXSCREEN);
        const int screenHeight = GetSystemMetrics(SM_CYSCREEN);
        const int right =
            (std::min)(screenWidth + 240, GetSystemMetrics(SM_XVIRTUALSCREEN) + GetSystemMetrics(SM_CXVIRTUALSCREEN));
        const int bottom =
            (std::min)(screenHeight + 240, GetSystemMetrics(SM_YVIRTUALSCREEN) + GetSystemMetrics(SM_CYVIRTUALSCREEN));
        dragRegion(screenWidth - 160, screenHeight - 160, 400, 400);
        // 控制块先在选区右下角建一个空窗口，随后才排版、挪到最终位置、显示出来：等它显示出来再量
        const auto hasSize = [](HWND window) {
            RECT rect = {};
            return window && IsWindowVisible(window) && GetWindowRect(window, &rect) && rect.right > rect.left &&
                   rect.bottom > rect.top;
        };
        CHECK(waitUntil(5000, [&] { return hasSize(control()) && startButton() != nullptr; }));
        Sleep(100);  // ▶ 是独立的小窗口，和控制块一起排版、随后才显示出来，稍等一下
        RECT block = {};
        RECT button = {};
        GetWindowRect(control(), &block);
        GetWindowRect(startButton(), &button);
        std::printf("    控制块 [%ld,%ld %ld×%ld]，▶ [%ld,%ld %ld×%ld]\n", (long)block.left, (long)block.top,
                    (long)(block.right - block.left), (long)(block.bottom - block.top), (long)button.left,
                    (long)button.top, (long)(button.right - button.left), (long)(button.bottom - button.top));
        const auto onAMonitor = [&](HWND window) {
            RECT rect = {};
            MONITORINFO monitor = {};
            monitor.cbSize = sizeof(monitor);
            if (!window || !GetWindowRect(window, &rect)) return false;
            return GetMonitorInfoW(MonitorFromRect(&rect, MONITOR_DEFAULTTONEAREST), &monitor) &&
                   rect.left >= monitor.rcMonitor.left && rect.top >= monitor.rcMonitor.top &&
                   rect.right <= monitor.rcMonitor.right && rect.bottom <= monitor.rcMonitor.bottom;
        };
        CHECK(waitUntil(3000, [&] { return onAMonitor(control()) && onAMonitor(startButton()); }));
        wchar_t expected[32] = {};
        swprintf(expected, 32, L"%d × %d", right - (screenWidth - 160), bottom - (screenHeight - 160));
        CHECK(controlText() == expected);
    }
    pressEscape();
    CHECK(waitUntil(3000, [&] { return !!IsWindowVisible(main); }));
    CHECK_EQ(listGifs(outputDir).size(), (size_t)0);

    std::printf("[4c] 点 ▶ → 倒计时（圆在选区正中、录制框先摆上）；再按热键取消，选区器带着原选区回来；再按热键回空闲\n");
    openSelector();
    dragRegion(120, 150, 300, 200);
    CHECK(waitUntil(3000, [&] { return controlText() == L"300 × 200"; }));
    clickStart();
    // 倒计时的圆出现了，上面写着 3、2、1 之一；录制框已经摆上；这时还没有录制条（没有开始录制）
    CHECK(waitUntil(3000, [&] { return countdown() != nullptr; }));
    if (countdown()) {
        const std::wstring digit = textOf(countdown());
        CHECK(digit == L"3" || digit == L"2" || digit == L"1");
    }
    CHECK(hud() == nullptr);
    // 倒计时期间：三个大按钮保持显示且置灰禁用，「结束录制」隐藏禁用
    expectHeroState(true, false, false, false);
    {
        const std::vector<HWND> frames = topWindows(processId, L"xrec_Border");
        std::printf("    倒计时期间的录制框：%u 条细线\n", (unsigned)frames.size());
        CHECK_EQ(frames.size(), (size_t)4);
        CHECK_EQ(displayAffinityOf(main), (DWORD)WDA_NONE);
        if (countdown()) CHECK_EQ(displayAffinityOf(countdown()), (DWORD)WDA_NONE);
        checkBorderAffinity(WDA_NONE);
    }
    pressHotkey();  // 取消：倒计时和录制框消失，选区器带着原来的选区回来
    CHECK(waitUntil(3000, [&] { return countdown() == nullptr && overlay() != nullptr && control() != nullptr; }));
    CHECK(hud() == nullptr);
    CHECK(waitUntil(3000, [&] { return controlText() == L"300 × 200"; }));  // 选区还是原来那一块
    CHECK(startButton() != nullptr);                                        // ▶ 还在
    CHECK_EQ(topWindows(processId, L"xrec_Border").size(), (size_t)0);  // 倒计时期间摆上的录制框收掉了
    cancelSelector();  // 再按一次热键：回到空闲
    CHECK(waitUntil(3000, [&] { return !!IsWindowVisible(main); }));
    CHECK_EQ(listGifs(outputDir).size(), (size_t)0);  // 什么都没有录

    std::printf("[5] 点窗口 → ▶ → 倒计时 → 录制条 + 录制框（4 条细线 + 4 个角标）→ 结束 → 自动存档 → 预览\n");
    const int tempBefore = tempRecordingCount();
    openSelector();
    clickOverlay(targetX + 60, targetY + 60);
    CHECK(waitUntil(5000, [&] { return control() != nullptr; }));
    clickStart();
    // 倒计时：圆自己消失（数完 3、2、1），然后才是录制条
    CHECK(waitUntil(3000, [&] { return countdown() != nullptr; }));
    if (countdown()) {
        const std::wstring digit = textOf(countdown());
        CHECK(digit == L"3" || digit == L"2" || digit == L"1");
        CHECK(hud() == nullptr);
    }
    CHECK(waitUntil(6000, [&] { return countdown() == nullptr; }));
    recordingStarted();
    CHECK(overlay() == nullptr);
    CHECK(control() == nullptr);
    // 录制中：主窗口的「结束录制」显示且可用，三个大按钮隐藏且禁用
    expectEnabled(false, true, false);
    expectHeroState(false, false, true, true);
    Sleep(1500);
    if (canExclude) {
        CHECK(startsWith(textOf(hud()), L"● 录制中"));
        Sleep(1200);  // 让时间走到 00:02 左右再截
        shootAround(L"hud-recording", hud(), 16);
        shootMainState(L"main-recording", main);
        // 录制框：4 条细线，加上 4 个角标（要 Direct2D 才有）。录制中与录制条一并排除出抓屏。
        // 主窗口这时是藏着的，程序不动它的排除抓屏属性（对着藏着的窗口调 SetWindowDisplayAffinity，之后归它所有的
        // 窗口一显示，系统会把它画成一个空框，见 [12d]）：它一直是 WDA_NONE，藏着的窗口本来就抓不到
        const std::vector<HWND> frames = topWindows(processId, L"xrec_Border");
        const std::vector<HWND> corners = topWindows(processId, L"xrec_BorderCorner");
        std::printf("    录制框：%u 条细线，%u 个角标\n", (unsigned)frames.size(), (unsigned)corners.size());
        CHECK_EQ(frames.size(), (size_t)4);
        CHECK(corners.size() == (size_t)0 || corners.size() == (size_t)4);
        if (expectExcludedInRecording) {
            CHECK_EQ(displayAffinityOf(main), (DWORD)WDA_NONE);
            CHECK_EQ(displayAffinityOf(hud()), 0x11u);
            checkBorderAffinity(0x11u);
        }
        // 录 GIF 时，录制条上应有三个按钮。点「暂停」后时长不再增加，
        // 录制框保持可见，所有窗口都可被抓屏。再点「继续」回到录制状态。
        send(hud(), WM_COMMAND, app::CmdHudPause, 0);
        CHECK(waitUntil(3000, [&] { return startsWith(textOf(hud()), L"已暂停"); }));
        CHECK(waitUntil(2000, [&] { return contains(textOf(status), L"已暂停"); }));
        CHECK_EQ(displayAffinityOf(hud()), (DWORD)WDA_NONE);
        checkBorderAffinity(WDA_NONE);
        CHECK(!topWindows(processId, L"xrec_Border").empty());
        const std::wstring gifPaused = textOf(hud());
        Sleep(1200);
        CHECK(textOf(hud()) == gifPaused);  // 暂停期间时长不走
        shootAround(L"hud-gif-paused", hud(), 16);
        send(hud(), WM_COMMAND, app::CmdHudPause, 0);  // 继续
        CHECK(waitUntil(3000, [&] { return startsWith(textOf(hud()), L"● 录制中"); }));
        if (expectExcludedInRecording) {
            CHECK_EQ(displayAffinityOf(hud()), 0x11u);
            checkBorderAffinity(0x11u);
        }
    }
    // 真按暂停热键 Ctrl+Alt+S，验证系统热键分发。
    // 直接投递 WM_HOTKEY 或点击按钮只能测试程序收到消息后的处理过程。
    // 这一段不依赖抓屏排除能力，应在 canExclude 条件分支外执行。
    // 仅在 realKeysAllowed() 确认用户已空闲 30 秒后注入按键，否则打印 SKIP。
    realPauseAndResume();
    requestStop();
    // 生成期间录制条上写着进度（很短，截不到也不算错）
    waitUntil(2000, [&] { return hud() && startsWith(textOf(hud()), L"正在生成"); });
    shootAround(L"hud-encoding", hud(), 16);
    shootMainState(L"main-encoding", main);
    CHECK(waitUntil(30000, [&] { return preview() != nullptr; }));  // 默认模式：不弹另存为，直接生成并打开预览
    CHECK_EQ(displayAffinityOf(main), (DWORD)WDA_NONE);
    CHECK_EQ(displayAffinityOf(preview()), (DWORD)WDA_NONE);
    Sleep(400);
    shootWindow(L"preview", preview());
    CHECK(hud() == nullptr);
    CHECK_EQ(topWindows(processId, L"xrec_Border").size(), (size_t)0);        // 录制框的细线已经销毁
    CHECK_EQ(topWindows(processId, L"xrec_BorderCorner").size(), (size_t)0);  // 角标也是
    {
        // 文件落在设置的输出目录里，尺寸等于选中的窗口
        const std::vector<std::wstring> files = listGifs(outputDir);
        CHECK_EQ(files.size(), (size_t)1);
        unsigned width = 0;
        unsigned height = 0;
        if (files.size() == 1 && gifSize(outputDir + L"\\" + files[0], &width, &height)) {
            CHECK(width == (unsigned)targetWidth);
            CHECK(height == (unsigned)targetHeight);
            std::printf("    自动存档：%ls（%ux%u）\n", files[0].c_str(), width, height);
        }
        // 预览窗：元信息、三个按钮都在。不点「复制」：会覆盖用户剪贴板里的东西
        CHECK(waitUntil(3000, [&] { return startsWith(previewMeta(), L"320 × 240"); }));
        CHECK(contains(previewMeta(), L"10 帧/秒"));
        CHECK(contains(textOf(GetDlgItem(preview(), preview::InfoPath)), L".gif"));
        CHECK(GetDlgItem(preview(), app::CmdPreviewCopy) != nullptr);
        CHECK(GetDlgItem(preview(), app::CmdPreviewReRecord) != nullptr);
        CHECK(GetDlgItem(preview(), app::CmdPreviewOpenFolder) != nullptr);
    }
    CHECK(tempRecordingCount() == tempBefore);  // 帧缓存的临时文件已经删掉

    if (canExclude) {
        std::printf("[6] 预览「重录」→ 先进选区器（预选上次的区域）→ 拖一下边 → ▶ → 录制条回来 → 「放弃」要点两次才真的放弃\n");
        PostMessageW(main, WM_COMMAND, app::CmdPreviewReRecord, 0);
        // 预览关掉，选区器直接是确认状态：尺寸卡片写着上次的尺寸，▶ 在正中。还没有开始录制，主窗口藏着
        CHECK(waitUntil(5000, [&] { return preview() == nullptr && overlay() != nullptr && control() != nullptr; }));
        CHECK(waitUntil(5000, [&] { return controlText() == L"320 × 240"; }));
        CHECK(waitUntil(5000, [&] { return centredIn(targetX, targetY, targetWidth, targetHeight); }));
        CHECK(hud() == nullptr);
        CHECK(!IsWindowVisible(main));
        // 拖右边线向右 40：360 × 240，▶ 跟着到新的正中。点 ▶ 才真的开始录
        dragOverlay(overlay(), originX + targetX + targetWidth - 2, originY + targetY + 120,
                    originX + targetX + targetWidth + 38, originY + targetY + 120);
        CHECK(waitUntil(5000, [&] { return controlText() == L"360 × 240"; }));
        CHECK(waitUntil(5000, [&] { return centredIn(targetX, targetY, targetWidth + 40, targetHeight); }));
        clickStart();
        recordingStarted();
        CHECK(overlay() == nullptr);
        // 录制中把主窗口从托盘叫出来显示通栏「结束录制」，随后放弃回到空闲：核对可见主窗口下
        // stopButton 切回三个大按钮后，两条缝隙被父窗口刷干净、无绿底残留
        PostMessageW(main, WM_COMMAND, app::CmdTrayOpen, 0);
        CHECK(waitUntil(3000, [&] { return !!IsWindowVisible(main); }));
        expectHeroState(false, false, true, true);
        Sleep(500);
        send(hud(), WM_COMMAND, app::CmdHudDiscard, 0);  // 第一次：只是变成「确认放弃」
        Sleep(400);
        CHECK(hud() != nullptr);  // 还在录
        shootAround(L"hud-confirm-discard", hud(), 16);
        send(hud(), WM_COMMAND, app::CmdHudDiscard, 0);  // 第二次：真的放弃
        CHECK(waitUntil(5000, [&] { return hud() == nullptr; }));
        CHECK(discarded());
        CHECK_EQ(listGifs(outputDir).size(), (size_t)1);  // 放弃不产生文件，上一个还在
        CHECK(tempRecordingCount() == tempBefore);
        // 主窗口已在录制中由 CmdTrayOpen 叫出，此处核对保持可见且三按钮恢复启用（隐藏态重录取消回显仍由 [7b] 覆盖）
        CHECK(waitUntil(3000, [&] {
            return !!IsWindowVisible(main) && !!IsWindowEnabled(GetDlgItem(main, app::CmdSelectAndRecord));
        }));
        expectHeroState(true, true, false, false);
        CHECK_EQ(displayAffinityOf(main), (DWORD)WDA_NONE);
        checkHeroGapsClean("stopButton->3按钮");
    }

    std::printf("[7] 拖框 → ▶ → 录制；Esc 关预览，文件保留\n");
    openSelector();
    dragRegion(120, 150, 300, 200);
    CHECK(waitUntil(3000, [&] { return controlText() == L"300 × 200"; }));
    clickStart();
    recordingStarted();
    Sleep(1500);
    requestStop();
    CHECK(waitUntil(30000, [&] { return preview() != nullptr; }));
    CHECK(waitUntil(3000, [&] { return startsWith(previewMeta(), L"300 × 200"); }));
    PostMessageW(preview(), WM_KEYDOWN, VK_ESCAPE, 0);
    CHECK(waitUntil(5000, [&] { return preview() == nullptr; }));
    CHECK(waitUntil(3000, [&] { return !!IsWindowVisible(main); }));  // 预览窗先销毁，主窗口随后才显示
    CHECK(contains(lastFile(), L"rec_"));  // 关掉预览之后「上次文件」那一行仍显示上次的文件
    CHECK(!contains(textOf(status), L"rec_"));  // 状态行里不再重复文件名
    expectEnabled(true, false, true);  // 有上一次的文件了
    CHECK_EQ(listGifs(outputDir).size(), (size_t)2);
    CHECK(tempRecordingCount() == tempBefore);

    std::printf("[7b] 主窗口「预览上一次」重新打开预览；「重录」后按 Esc 回到空闲、文件还在；预览开着时按热键：先关预览再打开选区器\n");
    PostMessageW(main, WM_COMMAND, MAKEWPARAM(app::CmdPreviewLast, BN_CLICKED),
                 (LPARAM)GetDlgItem(main, app::CmdPreviewLast));
    CHECK(waitUntil(5000, [&] { return preview() != nullptr; }));
    CHECK(waitUntil(3000, [&] { return startsWith(previewMeta(), L"300 × 200"); }));
    CHECK(textOf(status) == L"已保存。");  // 预览期间状态行只说已保存；文件在「上次文件」那一行
    {
        // 预览已经开着时再点一次：从头再放一遍（换了一个新窗口），不会多出第二个
        const HWND first = preview();
        PostMessageW(main, WM_COMMAND, MAKEWPARAM(app::CmdPreviewLast, BN_CLICKED), 0);
        CHECK(waitUntil(5000, [&] { return preview() != nullptr && preview() != first; }));
        CHECK_EQ(topWindows(processId, L"xrec_Preview").size(), (size_t)1);
        CHECK(waitUntil(3000, [&] { return startsWith(previewMeta(), L"300 × 200"); }));
    }
    {
        // 「重录」之后按 Esc：回到空闲，上次的文件还在，主窗口回来；「预览上一次」能把它重新打开
        PostMessageW(main, WM_COMMAND, app::CmdPreviewReRecord, 0);
        CHECK(waitUntil(5000, [&] { return preview() == nullptr && overlay() != nullptr && control() != nullptr; }));
        CHECK(waitUntil(5000, [&] { return controlText() == L"300 × 200"; }));  // 预选的还是上一次那一块
        pressEscape();
        CHECK(waitUntil(3000, [&] { return !!IsWindowVisible(main); }));
        CHECK(contains(lastFile(), L"rec_"));
        expectEnabled(true, false, true);
        CHECK_EQ(listGifs(outputDir).size(), (size_t)2);
        PostMessageW(main, WM_COMMAND, MAKEWPARAM(app::CmdPreviewLast, BN_CLICKED), 0);
        CHECK(waitUntil(5000, [&] { return preview() != nullptr; }));
        CHECK(waitUntil(3000, [&] { return startsWith(previewMeta(), L"300 × 200"); }));
    }
    openSelector();  // 预览开着时按热键：预览先关（文件保留），选区器打开
    CHECK(preview() == nullptr);
    pressEscape();
    CHECK(waitUntil(3000, [&] { return !!IsWindowVisible(main); }));
    CHECK(contains(lastFile(), L"rec_"));
    CHECK_EQ(listGifs(outputDir).size(), (size_t)2);

    std::printf("[8] 混合 DPI 多屏：把主窗口挪到另一块显示器再挪回来\n");
    {
        // 先切到视频页：下面的高度按这一页算（主窗口的高跟着页变）
        clickTab(app::CmdTabVideo, app::CmdVideoAdvanced);
        const UINT dpiBefore = GetDpiForWindow(main);
        // 下面的像素核对要主窗口露在最前面：临时提到最上层，核完改回去（同 [12d] 把预览窗提到最上层，只为让它露出来）
        SetWindowPos(main, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        const int other = moveToOtherDpi(main, dpiBefore);
        if (other == 0) {
            std::printf("    （只有一块显示器，跳过）\n");
        } else if (other == 1) {
            std::printf("    （另一块显示器的 DPI 相同，验证不了缩放）\n");
        } else {
            const UINT dpiAfter = GetDpiForWindow(main);
            RECT client = {};
            GetClientRect(main, &client);
            // 收到 WM_DPICHANGED 后整个界面要按新的 DPI 放大。
            // 窗口用的是系统建议的矩形，边框取整会带来一两像素的出入，所以留一点余量。
            const int expectedWidth = MulDiv(app::kClientWidth, (int)dpiAfter, 96);
            const int expectedHeight = MulDiv(util::pageClientHeight(util::Page::Video, false), (int)dpiAfter, 96);
            CHECK(abs(client.right - expectedWidth) <= 4);
            CHECK(abs(client.bottom - expectedHeight) <= 4);
            CHECK(GetDlgItem(main, app::CmdSelectAndRecord) != nullptr);
            CHECK(GetDlgItem(main, app::CmdChangeHotkey) != nullptr);
            // 换了 DPI 之后标签条、这一页的行还是按新 DPI 排的：标签在按钮下面 60（132 − 72）。
            // 标签在轨道里居中时 130 和 2 是分别换算再相加的，和把 60 整体换算比差得到 1 像素（同 [1c]）
            RECT video = {}, tab = {};
            GetWindowRect(GetDlgItem(main, app::CmdRecordVideo), &video);
            GetWindowRect(GetDlgItem(main, app::CmdTabVideo), &tab);
            CHECK(abs((tab.top - video.bottom) - (LONG)MulDiv(60, (int)dpiAfter, 96)) <= 1);
            // 换了 DPI 之后窗口自己画的那一层（分隔线、标签条的底、分段按钮的底、键帽）要整块重画过。
            // 移动子控件只会重画其覆盖的区域，旧位置可能残留父窗口绘制的内容。
            // 先比对换屏后的实际画面，再调用 shootWindow。
            // 后者使用的 PrintWindow 会触发主窗口重绘，可能掩盖残影。
            checkNoStaleClientPixels(main, "挪到另一块显示器之后");
            shootWindow(L"main-other-dpi", main);
            expectEnabled(true, false, true);
            std::printf("    DPI %u → %u，客户区随之变为 %ld×%ld\n", dpiBefore, dpiAfter, (long)client.right,
                        (long)client.bottom);
        }
        SetWindowPos(main, nullptr, 100, 100, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        Sleep(600);
        CHECK(GetDpiForWindow(main) == dpiBefore);
        RECT client = {};
        GetClientRect(main, &client);
        CHECK(abs(client.right - MulDiv(app::kClientWidth, (int)dpiBefore, 96)) <= 4);
        CHECK(abs(client.bottom - pageHeight(util::Page::Video)) <= 4);
        // 反方向再换一次 DPI（挪回主显示器，窗口缩小）：同样不许留旧画面
        if (other == 2) checkNoStaleClientPixels(main, "挪回主显示器之后");
        SetWindowPos(main, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }

    std::printf("[9] 托盘：关闭主窗口 = 藏进托盘，进程还在；一条消息就能唤回\n");
    send(main, WM_CLOSE, 0, 0);
    Sleep(250);
    CHECK(!IsWindowVisible(main));
    CHECK(WaitForSingleObject(process.hProcess, 0) == WAIT_TIMEOUT);
    PostMessageW(main, app::kMsgActivate, 0, 0);
    CHECK(waitUntil(3000, [&] { return !!IsWindowVisible(main); }));

    std::printf("[10] 单实例：第二个实例自己退出，并把第一个叫到前台\n");
    send(main, WM_CLOSE, 0, 0);
    Sleep(250);
    PROCESS_INFORMATION second = launch(exePath, settingsPath);
    CHECK(second.hProcess != nullptr);
    if (second.hProcess) {
        CHECK(WaitForSingleObject(second.hProcess, 10000) == WAIT_OBJECT_0);
        DWORD exitCode = 1;
        GetExitCodeProcess(second.hProcess, &exitCode);
        CHECK(exitCode == 0);
        // 没有自己退出（这一步失败时）：不能把它的窗口留在屏幕上
        if (WaitForSingleObject(second.hProcess, 0) != WAIT_OBJECT_0) {
            TerminateProcess(second.hProcess, 1);
            WaitForSingleObject(second.hProcess, 3000);
        }
        CloseHandle(second.hThread);
        CloseHandle(second.hProcess);
    }
    CHECK(waitUntil(5000, [&] { return !!IsWindowVisible(main); }));
    CHECK(WaitForSingleObject(process.hProcess, 0) == WAIT_TIMEOUT);  // 第一个实例还在

    std::printf("[10b] 「更改热键」小窗：打开时填着现在的热键；开着时不叠开第二个、不开预览窗；原样保存、取消都不改设置\n");
    {
        const auto hotkeyDialog = [&] { return findTopWindow(processId, hotkeydlg::kWindowClass, main); };
        const std::wstring settingsBefore = readTextFile(settingsPath);
        for (int round = 0; round < 2; ++round) {
            PostMessageW(main, WM_COMMAND, MAKEWPARAM(app::CmdChangeHotkey, BN_CLICKED), 0);
            HWND dialog = nullptr;
            CHECK(waitUntil(5000, [&] { return (dialog = hotkeyDialog()) != nullptr; }));
            if (!dialog) break;
            // 窗口先建出来，里面的控件和文字随后才有
            HWND hotkey = nullptr;
            CHECK(waitUntil(3000, [&] { return (hotkey = GetDlgItem(dialog, hotkeydlg::IdHotkey)) != nullptr; }));
            // 小窗的标题写明改的是哪一个热键（现在只有 GIF 的这一个）
            CHECK(textOf(dialog) == L"更改 GIF 热键");
            // 输入框里现在是 Ctrl+Alt+G。它是用 HKM_SETHOTKEY 填的，窗口文字不跟着变，要问 HKM_GETHOTKEY
            // （WM_USER + 2）：低字节是按键，高字节是修饰键标志（Shift 1、Ctrl 2、Alt 4）。ui_smoke 没有
            // 引入 commctrl.h，按数值发
            const WORD shown = hotkey ? (WORD)send(hotkey, WM_USER + 2, 0, 0) : 0;
            std::printf("    输入框里的热键：按键 0x%02X，修饰键 %d（输入框的窗口文字是空的「%ls」）\n",
                        (unsigned)LOBYTE(shown), (int)HIBYTE(shown), hotkey ? textOf(hotkey).c_str() : L"");
            CHECK(LOBYTE(shown) == 'G' && HIBYTE(shown) == 0x06);
            if (round == 0) {
                Sleep(300);
                shootWindow(L"hotkey-dialog", dialog);
                // 小窗不是真模态（主窗口还点得到），开着的时候热键又是注销的：这段时间不另起流程——再发一次
                // 「更改…」不叠开第二个，「预览上一次」不开预览窗（预览窗不会动主窗口和小窗）
                send(main, WM_COMMAND, MAKEWPARAM(app::CmdChangeHotkey, BN_CLICKED), 0);
                send(main, WM_COMMAND, MAKEWPARAM(app::CmdPreviewLast, BN_CLICKED), 0);
                // 点两个大按钮、投两个热键（这时热键是注销的，消息直接投给主窗口），也都不开选区（同 [11h]）：
                // 拦这些的是 startSelection 开头对 changingHotkey 的检查（这时 advancedOpen 是假的）；入口少测一个，
                // 对应的回归就漏掉
                send(main, WM_COMMAND, MAKEWPARAM(app::CmdSelectAndRecord, BN_CLICKED), 0);
                send(main, WM_COMMAND, MAKEWPARAM(app::CmdRecordVideo, BN_CLICKED), 0);
                PostMessageW(main, WM_HOTKEY, app::kHotkeyId, 0);
                PostMessageW(main, WM_HOTKEY, app::kVideoHotkeyId, 0);
                Sleep(400);
                send(main, WM_NULL, 0, 0);  // 主窗口把排在后面的消息处理完了
                CHECK_EQ(topWindows(processId, hotkeydlg::kWindowClass).size(), (size_t)1);
                CHECK(preview() == nullptr);
                CHECK(overlay() == nullptr);
                CHECK(countdown() == nullptr);
                CHECK(IsWindowVisible(dialog));
                checkDialogSurvivesDpiChange(dialog, "「更改热键」小窗挪到另一块显示器之后");
            }
            // 第一轮点「保存」：和现在的热键一样，直接关窗、什么都不改。第二轮点「取消」
            const int command = round == 0 ? hotkeydlg::IdSave : hotkeydlg::IdCancel;
            PostMessageW(dialog, WM_COMMAND, MAKEWPARAM(command, BN_CLICKED), 0);
            CHECK(waitUntil(5000, [&] { return hotkeyDialog() == nullptr; }));
        }
        CHECK(readTextFile(settingsPath) == settingsBefore);
        CHECK(textOf(status) == L"就绪。");  // 小窗关掉、回到空闲：状态行照旧只有「就绪。」（热键写在大按钮上）
        CHECK(waitUntil(3000, [&] { return !!IsWindowVisible(main); }));
    }

    std::printf("[10b2] 真键盘在「更改暂停热键」小窗里按 Ctrl+Alt+Space：组合收进输入框、系统菜单不冒出来（realKeysAllowed() 放行才按，否则 SKIP）\n");
    {
        const auto hotkeyDialog = [&] { return findTopWindow(processId, hotkeydlg::kWindowClass, main); };
        const std::wstring settingsBefore = readTextFile(settingsPath);
        // 用消息打开小窗（主窗口可见，走的和用户点「更改…」同一条命令）；开窗后小窗自己把焦点放到输入框上
        PostMessageW(main, WM_COMMAND, MAKEWPARAM(app::CmdPauseHotkey, BN_CLICKED), 0);
        HWND dialog = nullptr;
        CHECK(waitUntil(5000, [&] { return (dialog = hotkeyDialog()) != nullptr; }));
        if (dialog) {
            CHECK(textOf(dialog) == L"更改暂停热键");
            const HWND hotkey = waitForControl(dialog, hotkeydlg::IdHotkey);
            CHECK(hotkey != nullptr);
            // 真按 Ctrl+Alt+Space，验证带修饰键的空格能否经系统输入路径到达热键输入框。
            // 只有 realKeysAllowed() 确认用户已空闲至少 30 秒才注入，否则打印 SKIP。
            // 避免真按 Alt+Space，以免触发其他应用已注册的全局快捷键。
            if (realKeysAllowed()) {
                // pressPauseHotkey 会在注入前再次检查用户是否空闲。
                // 若两次检查之间有用户输入，与 [5] 和 [10c] 一样记录 SKIP。
                // SendFailed 表示注入未完成，仍按失败处理。
                const RealPress pressed = pressPauseHotkey(VK_SPACE);
                if (pressed == RealPress::GuardBlocked) {
                    std::printf("    SKIP: 内层复查时守卫没放行（两步之间系统登记了不是测试的输入），"
                                "小窗里的真键盘核对跳过\n");
                } else {
                    CHECK(pressed == RealPress::Pressed);
                    Sleep(400);  // 等小窗线程把组合存进输入框
                    // 跨进程读回输入框里的组合（HKM_GETHOTKEY = WM_USER + 2；低字节是按键、高字节是修饰键
                    // 标志。ui_smoke 没有引入 commctrl.h，修饰键按数值核：Ctrl+Alt = 0x06）
                    const WORD shown = hotkey ? (WORD)send(hotkey, WM_USER + 2, 0, 0) : 0;
                    std::printf("    输入框里的组合：按键 0x%02X，修饰键 0x%02X\n", (unsigned)LOBYTE(shown),
                                (unsigned)HIBYTE(shown));
                    CHECK(LOBYTE(shown) == VK_SPACE);
                    CHECK(HIBYTE(shown) == 0x06);
                    // 系统菜单没有跟着冒出来（Alt+Space 会生成 WM_SYSCHAR；小窗的消息循环把它丢掉了）
                    CHECK(!visibleMenuWindowOwnedBy(dialog));
                }
            } else {
                std::printf("    SKIP: 用户 30 秒内碰过键鼠（在用电脑），小窗里的真键盘核对跳过\n");
            }
            // Esc 关掉（消息级，同 [10c] 的理由）：不保存，设置文件一个字节都没变
            PostMessageW(GetDlgItem(dialog, hotkeydlg::IdHotkey), WM_KEYDOWN, VK_ESCAPE, 0);
            CHECK(waitUntil(5000, [&] { return hotkeyDialog() == nullptr; }));
            CHECK(readTextFile(settingsPath) == settingsBefore);
        }
    }

    std::printf("[10c] 录视频：视频热键 → 选区器 → 点 ▶ → 倒计时 → 「暂停」（时间不走、录制框还在）→ 继续 → 结束 → 自动存档成 .mp4，开播放器\n");
    {
        const int tempBeforeStep = tempRecordingCount();
        const std::vector<std::wstring> mp4Before = listMp4s(outputDir);
        // 「录制视频」大按钮也打开选区器（这条流程的另一个入口），Esc 取消后主窗口回来
        PostMessageW(main, WM_COMMAND, MAKEWPARAM(app::CmdRecordVideo, BN_CLICKED), 0);
        CHECK(waitUntil(5000, [&] { return overlay() != nullptr; }));
        CHECK(!IsWindowVisible(main));
        // 开始录视频：主窗口切到了视频页；Esc 取消之后页不变（下一次录 GIF 才会切回去）
        CHECK(shownControl(app::CmdVideoAdvanced) && !shownControl(app::CmdChangeHotkey));
        tabsEnabled(false);
        pressEscape();
        // 主窗口先可见、按钮随后才刷新：等标签又能点了再断言
        CHECK(waitUntil(3000, [&] { return !!IsWindowVisible(main) && tabsAreEnabled(); }));
        CHECK(shownControl(app::CmdVideoAdvanced));
        tabsEnabled(true);
        // 视频热键：直接投递 WM_HOTKEY（wParam 是 kVideoHotkeyId），不碰真实的键盘
        PostMessageW(main, WM_HOTKEY, app::kVideoHotkeyId, 0);
        CHECK(waitUntil(5000, [&] { return overlay() != nullptr; }));
        clickOverlay(targetX + 60, targetY + 60);
        CHECK(waitUntil(5000, [&] { return control() != nullptr; }));
        clickStart();
        CHECK(waitUntil(3000, [&] { return countdown() != nullptr; }));
        // 倒计时里的状态行写的是这一次流程的热键（视频的）；两个热键在倒计时里都能取消
        CHECK(waitUntil(2000, [&] { return contains(textOf(status), L"再按 Ctrl+Alt+Shift+F9"); }));
        CHECK(!contains(textOf(status), L"Ctrl+Alt+G"));
        CHECK(waitUntil(6000, [&] { return countdown() == nullptr; }));
        recordingStarted();
        CHECK(overlay() == nullptr);
        // 主窗口的状态行（每 250 毫秒刷一次）：视频录制中写的是「● 录制中 … ｜ 已录 N 帧」
        CHECK(waitUntil(2000, [&] {
            return contains(textOf(status), L"● 录制中") && contains(textOf(status), L"已录");
        }));
        Sleep(1500);
        if (canExclude) {
            CHECK(startsWith(textOf(hud()), L"● 录制中"));
            if (expectExcludedInRecording) {
                CHECK_EQ(displayAffinityOf(main), (DWORD)WDA_NONE);  // 主窗口藏着：不碰它的排除抓屏（同录 GIF 那一段）
                CHECK_EQ(displayAffinityOf(hud()), 0x11u);
                checkBorderAffinity(0x11u);
            }
            shootAround(L"hud-video-recording", hud(), 16);
            // 投递暂停热键消息 WM_HOTKEY，wParam 为 kPauseHotkeyId，不注入真实按键。
            // 录制中按下是暂停、暂停中按下是继续。顺带核对程序自己的触发留档（onPauseHotkey 的日志）：
            // 状态 3 是录制中（暂停）、4 是已暂停（继续）
            const size_t logBeforeHotkey = logFileSize();
            PostMessageW(main, WM_HOTKEY, app::kPauseHotkeyId, 0);
            CHECK(waitUntil(3000, [&] { return startsWith(textOf(hud()), L"已暂停"); }));
            CHECK(waitUntil(2000, [&] { return contains(textOf(status), L"已暂停"); }));
            CHECK(logHasNewLine(logBeforeHotkey, "pause hotkey: fired in state 3, action pause"));
            const std::wstring hotkeyPaused = textOf(hud());
            Sleep(1200);
            CHECK(textOf(hud()) == hotkeyPaused);  // 暂停期间时长不走
            PostMessageW(main, WM_HOTKEY, app::kPauseHotkeyId, 0);
            CHECK(waitUntil(3000, [&] { return startsWith(textOf(hud()), L"● 录制中"); }));
            CHECK(logHasNewLine(logBeforeHotkey, "action resume"));
            if (expectExcludedInRecording) {
                CHECK_EQ(displayAffinityOf(hud()), 0x11u);
                checkBorderAffinity(0x11u);
            }
            // 暂停：时长停住不动，录制框还在，且全部切回 WDA_NONE
            send(hud(), WM_COMMAND, app::CmdHudPause, 0);
            CHECK(waitUntil(3000, [&] { return startsWith(textOf(hud()), L"已暂停"); }));
            CHECK(waitUntil(2000, [&] { return contains(textOf(status), L"已暂停"); }));  // 主窗口的状态行也换成了「已暂停 …」
            CHECK_EQ(displayAffinityOf(main), (DWORD)WDA_NONE);
            CHECK_EQ(displayAffinityOf(hud()), (DWORD)WDA_NONE);
            checkBorderAffinity(WDA_NONE);
            const std::wstring pausedText = textOf(hud());
            Sleep(1200);
            CHECK(textOf(hud()) == pausedText);  // 暂停期间时长不走
            shootAround(L"hud-video-paused", hud(), 16);
            CHECK(!topWindows(processId, L"xrec_Border").empty());
            send(hud(), WM_COMMAND, app::CmdHudPause, 0);  // 继续
            CHECK(waitUntil(3000, [&] { return startsWith(textOf(hud()), L"● 录制中"); }));
            if (expectExcludedInRecording) {
                CHECK_EQ(displayAffinityOf(main), (DWORD)WDA_NONE);  // 主窗口藏着：不碰它的排除抓屏（同录 GIF 那一段）
                CHECK_EQ(displayAffinityOf(hud()), 0x11u);
                checkBorderAffinity(0x11u);
            }
        }
        // 后续检查不依赖抓屏排除能力，放在 canExclude 条件分支外。
        // 这样在不支持抓屏排除的系统上也能验证暂停和继续。
        // 直接投递 WM_HOTKEY 和点击按钮只验证程序收到消息后的处理。
        // 真按暂停热键 Ctrl+Alt+S 还能覆盖系统热键分发。
        // 仅在 realKeysAllowed() 确认用户已空闲至少 30 秒后执行，否则打印 SKIP。
        realPauseAndResume();
        // 「更改暂停热键」小窗开着的时候六个热键都注销着，Esc 关掉（不保存）之后要恢复回来：
        // 恢复热键看结果的那条路（restoreHotkey）。小窗开着时真按不暂停是正常的（热键注销着），按了
        // 才断言。开小窗是消息驱动的（主窗口这时藏着，WM_COMMAND 不需要窗口可见）
        PostMessageW(main, WM_COMMAND, MAKEWPARAM(app::CmdPauseHotkey, BN_CLICKED), 0);
        HWND pauseDialog = nullptr;
        CHECK(waitUntil(5000, [&] {
            return (pauseDialog = findTopWindow(processId, hotkeydlg::kWindowClass, main)) != nullptr;
        }));
        if (pauseDialog) {
            CHECK(textOf(pauseDialog) == L"更改暂停热键");
            // Esc 关掉：小窗的输入框把 Esc 转成「取消」（消息级的投递，不是真键；真键守卫要放行的
            // 是往会话里发键的那几步）
            PostMessageW(GetDlgItem(pauseDialog, hotkeydlg::IdHotkey), WM_KEYDOWN, VK_ESCAPE, 0);
            CHECK(waitUntil(5000, [&] {
                return findTopWindow(processId, hotkeydlg::kWindowClass, main) == nullptr;
            }));
            // 关窗时热键注册回去了：真按一遍能暂停、再按一遍回到录制中
            realPauseAndResume();
        }
        requestStop();
        // 停止之后是冲刷、挪文件（很快），然后开播放器（[10c2]）：进到预览的状态——大按钮又能点，
        // 「预览上一次」也能点，状态行是「已保存。」。播放器开着时主窗口藏着，所以这里不去等它可见
        // 三个按钮的状态要等到同时成立再断言：updateControls 是逐个 EnableWindow 的（「开始选区」排在
        // 「预览上一次」前面），只等前一个可能在两个操作之间读到中间状态。
        CHECK(waitUntil(30000, [&] {
            return !!IsWindowEnabled(GetDlgItem(main, app::CmdSelectAndRecord)) &&
                   !!IsWindowEnabled(GetDlgItem(main, app::CmdPreviewLast)) &&
                   !IsWindowEnabled(GetDlgItem(main, app::CmdStop));
        }));
        expectEnabled(true, false, true);
        CHECK(waitUntil(3000, [&] { return textOf(status) == L"已保存。"; }));
        CHECK(contains(lastFile(), L".mp4"));
        std::wstring newMp4;
        for (const std::wstring& name : listMp4s(outputDir)) {
            if (std::find(mp4Before.begin(), mp4Before.end(), name) == mp4Before.end()) newMp4 = name;
        }
        CHECK(!newMp4.empty());
        if (!newMp4.empty()) {
            CHECK(mp4StartsWithFtyp(outputDir + L"\\" + newMp4));
            std::printf("    自动存档：%ls\n", newMp4.c_str());
        }
        CHECK_EQ(listMp4s(outputDir).size(), mp4Before.size() + 1);
        CHECK(tempRecordingCount() == tempBeforeStep);  // 挪走之后临时文件不残留
        CHECK(hud() == nullptr);                        // 录制条收掉了
        CHECK(!IsWindowVisible(main));                  // 播放器开着，流程还没结束：主窗口先不回来（关掉播放器它才回来）
    }

    std::printf("[10c2] 视频存好之后开的是播放器：停在第一帧；播放 / 暂停、+5 秒、进度条都能用；Esc 关掉后主窗口回来；「预览上一次」「重录」\n");
    {
        const size_t mp4Count = listMp4s(outputDir).size();
        const auto player = [&] { return findTopWindow(processId, L"xrec_Player"); };
        // 窗口在第一帧解出来之后才显示（打开解码器要零点几秒）。里面的控件先于窗口建好，取之前照例等一等
        HWND window = nullptr;
        CHECK(waitUntil(10000, [&] { return (window = player()) != nullptr && IsWindowVisible(window); }));
        CHECK_EQ(displayAffinityOf(main), (DWORD)WDA_NONE);
        if (window) {
            CHECK_EQ(displayAffinityOf(window), (DWORD)WDA_NONE);
            const HWND back = waitForControl(window, app::CmdPlayerBack);
            const HWND play = waitForControl(window, app::CmdPlayerToggle);
            const HWND forward = waitForControl(window, app::CmdPlayerForward);
            const UINT dpi = GetDpiForWindow(window);
            const auto at = [&](int value96) { return MulDiv(value96, (int)dpi, 96); };
            const auto sizeOf = [&](HWND control) {
                RECT rect = {};
                GetWindowRect(control, &rect);
                return SIZE{rect.right - rect.left, rect.bottom - rect.top};
            };
            // 播放条有三个图标按钮，快退和快进为 28 × 26，播放为 32 × 26。保留窗口文字以便在 Direct2D 不可用时
            // 用系统按钮显示，并供读屏软件读取。播放与暂停图标也按文字选择，因此还要核对文字。
            CHECK(textOf(back) == L"-5 秒");
            CHECK(textOf(play) == L"▶");  // 停着
            CHECK(textOf(forward) == L"+5 秒");
            SIZE size = sizeOf(back);
            CHECK(size.cx == at(28) && size.cy == at(26));
            size = sizeOf(play);
            CHECK(size.cx == at(32) && size.cy == at(26));
            size = sizeOf(forward);
            CHECK(size.cx == at(28) && size.cy == at(26));
            // 播放器不创建三个倍速按钮。此段视频没有音轨，也不应显示「静音」。
            CHECK(GetDlgItem(window, app::CmdPlayerSpeed1) == nullptr);
            CHECK(GetDlgItem(window, app::CmdPlayerSpeed2) == nullptr);
            CHECK(GetDlgItem(window, app::CmdPlayerSpeed4) == nullptr);
            CHECK(GetDlgItem(window, app::CmdPlayerMute) == nullptr);
            CHECK(textOf(waitForControl(window, app::CmdPreviewCopy)) == L"复制");
            CHECK(textOf(waitForControl(window, app::CmdPreviewReRecord)) == L"重录");
            CHECK(textOf(waitForControl(window, app::CmdPreviewOpenFolder)) == L"打开文件夹");
            // 工具条上的三个图标按钮各为 32 × 26，从左边距起依次排列，间隔 4。
            // 那一行在播放条下面（隔 4）；两个按钮在各自的 30 高里都上下居中，所以顶的差就是 30 + 4
            RECT backRect = {};
            GetWindowRect(back, &backRect);
            MapWindowPoints(nullptr, window, (LPPOINT)&backRect, 2);
            int toolLeft = at(12);
            for (int id : {app::CmdPreviewCopy, app::CmdPreviewReRecord, app::CmdPreviewOpenFolder}) {
                const SIZE box = sizeOf(waitForControl(window, id));
                CHECK(box.cx == at(32) && box.cy == at(26));
                RECT toolRect = {};
                GetWindowRect(GetDlgItem(window, id), &toolRect);
                MapWindowPoints(nullptr, window, (LPPOINT)&toolRect, 2);
                CHECK_EQ((long)toolRect.left, (long)toolLeft);
                CHECK_EQ((long)(toolRect.top - backRect.top), (long)(at(30) + at(4)));
                toolLeft += at(32) + at(4);
            }
            CHECK(contains(textOf(GetDlgItem(window, preview::InfoMeta)), L"帧/秒"));
            CHECK(contains(textOf(GetDlgItem(window, preview::InfoPath)), L".mp4"));
            const HWND time = GetDlgItem(window, preview::InfoTime);
            const std::wstring atStart = textOf(time);
            CHECK(startsWith(atStart, L"00:00 / 00:0"));  // 停在开头；这一段不到 10 秒
            shootWindow(L"player", window);
            // 播放：时间往前走（这一段只有两三秒，走到头会自己停下）。然后停住，时间不再变
            send(play, BM_CLICK, 0, 0);
            CHECK(textOf(play) == L"❚❚");
            CHECK(waitUntil(3000, [&] { return textOf(time) != atStart || textOf(play) == L"▶"; }));
            if (textOf(play) == L"❚❚") send(play, BM_CLICK, 0, 0);
            CHECK(textOf(play) == L"▶");
            const std::wstring paused = textOf(time);
            Sleep(400);
            CHECK(textOf(time) == paused);
            // 「+5 秒」：这一段不到 5 秒，夹到结尾——已播放和总时长一样，还是停着
            send(forward, BM_CLICK, 0, 0);
            std::wstring atEnd;
            CHECK(waitUntil(3000, [&] {
                atEnd = textOf(time);
                const size_t slash = atEnd.find(L" / ");
                return slash != std::wstring::npos && atEnd.compare(0, slash, atEnd, slash + 3) == 0;
            }));
            CHECK(textOf(play) == L"▶");
            // 点进度条靠左的地方（轨道在三个图标之后、时间之前，各留 14）：点在快进按钮右边 24 像素（96 DPI 下），
            // 从结尾回到开头附近，时间跟着变
            RECT forwardRect = {};
            RECT timeRect = {};
            GetWindowRect(forward, &forwardRect);
            GetWindowRect(time, &timeRect);
            MapWindowPoints(nullptr, window, (LPPOINT)&forwardRect, 2);
            MapWindowPoints(nullptr, window, (LPPOINT)&timeRect, 2);
            const int onBarX = forwardRect.right + at(24);
            CHECK(onBarX < timeRect.left - at(14));  // 还在轨道上（时间那一行之前）
            const LPARAM onBar = MAKELPARAM(onBarX, (forwardRect.top + forwardRect.bottom) / 2);
            // 按下和松开连着投递（同 clickOverlay）：按下时窗口抓到鼠标、拿了焦点，系统会补一条带真实指针位置的
            // WM_MOUSEMOVE，它要是赶在松开之前被处理，就成了「拖到了真实指针那儿」——指针在轨道右边时跳回结尾，
            // 后续等待播放时间改变的检查就会超时。
            PostMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, onBar);
            PostMessageW(window, WM_LBUTTONUP, 0, onBar);
            CHECK(waitUntil(3000, [&] { return textOf(time) != atEnd; }));
            CHECK(textOf(play) == L"▶");
            std::printf("    播放器：%ls → %ls → %ls\n", atStart.c_str(), atEnd.c_str(), textOf(time).c_str());
            // Esc 关掉：文件留着，流程结束，主窗口回来。「预览上一次」对视频也能用了
            PostMessageW(window, WM_KEYDOWN, VK_ESCAPE, 0);
            CHECK(waitUntil(5000, [&] { return player() == nullptr; }));
        }
        CHECK(waitUntil(3000, [&] { return !!IsWindowVisible(main); }));
        CHECK(contains(lastFile(), L".mp4"));
        expectEnabled(true, false, true);
        // 主窗口的「预览上一次」：播放器重新打开，停在第一帧（主窗口本来就开着，照样开着）
        PostMessageW(main, WM_COMMAND, MAKEWPARAM(app::CmdPreviewLast, BN_CLICKED),
                     (LPARAM)GetDlgItem(main, app::CmdPreviewLast));
        CHECK(waitUntil(10000, [&] { return (window = player()) != nullptr && IsWindowVisible(window); }));
        CHECK(textOf(status) == L"已保存。");
        if (canExclude && window) {
            // 「重录」：播放器关掉，选区器带着刚才录的那一块打开（直接是确认状态）；点 ▶ 录的是视频
            PostMessageW(main, WM_COMMAND, app::CmdPreviewReRecord, 0);
            CHECK(waitUntil(5000, [&] { return player() == nullptr && overlay() != nullptr && control() != nullptr; }));
            CHECK(waitUntil(5000, [&] { return controlText() == L"320 × 240"; }));  // 预选的还是刚才录的那一块
            CHECK(waitUntil(5000, [&] { return centredIn(targetX, targetY, targetWidth, targetHeight); }));
            clickStart();
            recordingStarted();
            // 录的是视频：状态行是「已录 N 帧」。GIF 的是「已录 N 个画面」，也含「已录」，要靠「帧」字分出来
            CHECK(waitUntil(2000, [&] { return contains(textOf(status), L"已录") && contains(textOf(status), L"帧"); }));
            Sleep(500);
            send(hud(), WM_COMMAND, app::CmdHudDiscard, 0);  // 第一次：只是变成「确认放弃」
            Sleep(400);
            send(hud(), WM_COMMAND, app::CmdHudDiscard, 0);  // 第二次：真的放弃
            CHECK(waitUntil(5000, [&] { return hud() == nullptr; }));
            CHECK(discarded());
            CHECK(waitUntil(3000, [&] { return !!IsWindowVisible(main); }));
        } else if (window) {  // 没有录制条的系统：重录之后没法在录制条上放弃，这一段不试
            PostMessageW(window, WM_KEYDOWN, VK_ESCAPE, 0);
            CHECK(waitUntil(5000, [&] { return player() == nullptr; }));
        }
        CHECK_EQ(listMp4s(outputDir).size(), mp4Count);  // 重录的那一段放弃了，没有多出文件
        expectEnabled(true, false, true);
    }

    std::printf("[10c3] 播放器开着的时候按热键、用托盘菜单的两个命令：播放器关掉、选区器打开，录的还是各自那一种；倒计时里按热键回到选区，Esc 之后主窗口回来\n");
    {
        const auto player = [&] { return findTopWindow(processId, L"xrec_Player"); };
        const size_t mp4Count = listMp4s(outputDir).size();
        // 四个入口：GIF 热键、视频热键、托盘菜单的「录制 GIF」「录制视频」。菜单本身测不到（它在鼠标旁边弹出，要真点），
        // 命令按编号投给主窗口，和菜单选完之后一样
        for (int entry = 0; entry < 4; ++entry) {
            std::printf("    入口 %d/4\n", entry + 1);  // 红了的时候看得出是哪个入口
            // 每一轮都从「主窗口开着、播放器开着」开始
            HWND window = nullptr;
            PostMessageW(main, WM_COMMAND, MAKEWPARAM(app::CmdPreviewLast, BN_CLICKED),
                         (LPARAM)GetDlgItem(main, app::CmdPreviewLast));
            CHECK(waitUntil(10000, [&] { return (window = player()) != nullptr && IsWindowVisible(window); }));
            // 从主窗口的按钮打开的：主窗口照样开着（和 [10c] 录完自动打开的不一样）
            CHECK(IsWindowVisible(main));
            const bool video = entry == 1 || entry == 3;
            if (entry < 2) {
                PostMessageW(main, WM_HOTKEY, video ? app::kVideoHotkeyId : app::kHotkeyId, 0);
            } else {
                PostMessageW(main, WM_COMMAND, MAKEWPARAM(video ? app::CmdTrayRecordVideo : app::CmdTrayRecord, 0), 0);
            }
            // 播放器先关、选区器才开。从这些入口进来不带预选：先点靶子
            CHECK(waitUntil(5000, [&] { return player() == nullptr && overlay() != nullptr; }));
            clickOverlay(targetX + 60, targetY + 60);
            CHECK(waitUntil(5000, [&] { return control() != nullptr; }));
            clickStart();
            CHECK(waitUntil(3000, [&] { return countdown() != nullptr; }));
            // 倒计时里的状态行写着这一次流程是哪一种（同 [10c]）
            CHECK(waitUntil(2000, [&] {
                return contains(textOf(status), video ? L"再按 Ctrl+Alt+Shift+F9" : L"再按 Ctrl+Alt+G");
            }));
            CHECK(!contains(textOf(status), video ? L"Ctrl+Alt+G" : L"F9"));
            // 倒计时里按热键：回到选区器，选区还在（直接是确认状态）。不录，Esc 取消
            PostMessageW(main, WM_HOTKEY, video ? app::kVideoHotkeyId : app::kHotkeyId, 0);
            CHECK(waitUntil(5000, [&] {
                return countdown() == nullptr && overlay() != nullptr && control() != nullptr;
            }));
            CHECK(waitUntil(5000, [&] { return controlText() == L"320 × 240"; }));
            pressEscape();
            // 取消这一条路上选区器销毁后主窗口先刷新控件再显示，等主窗口可见且三个按钮的状态同时成立再断言
            CHECK(waitUntil(3000, [&] {
                return IsWindowVisible(main) && !!IsWindowEnabled(GetDlgItem(main, app::CmdSelectAndRecord)) &&
                       !!IsWindowEnabled(GetDlgItem(main, app::CmdPreviewLast)) &&
                       !IsWindowEnabled(GetDlgItem(main, app::CmdStop));
            }));
            CHECK(player() == nullptr);
            expectEnabled(true, false, true);
        }
        CHECK_EQ(listMp4s(outputDir).size(), mp4Count);  // 这几段都没有录
    }

    std::printf("[10c4] 播放器能最大化、最小化（标题栏右边的按钮）：最大化铺满工作区、进度条拉长；还原回原样；最小化收下去、还原回原样；最大化着 Esc 也关得掉，主窗口回来\n");
    {
        const auto player = [&] { return findTopWindow(processId, L"xrec_Player"); };
        // 从主窗口的「预览上一次」打开（主窗口本来就开着）：上一步最后一段是视频，开的是播放器
        HWND window = nullptr;
        PostMessageW(main, WM_COMMAND, MAKEWPARAM(app::CmdPreviewLast, BN_CLICKED),
                     (LPARAM)GetDlgItem(main, app::CmdPreviewLast));
        CHECK(waitUntil(10000, [&] { return (window = player()) != nullptr && IsWindowVisible(window); }));
        if (window) {
            // 标题栏的按钮是系统的，没法用消息点；按系统菜单里「最大化」「最小化」「还原」那三条的命令码投（点按钮走的就是它们）
            const HWND forward = waitForControl(window, app::CmdPlayerForward);
            const HWND time = waitForControl(window, preview::InfoTime);
            const UINT dpi = GetDpiForWindow(window);
            const auto at = [&](int value96) { return MulDiv(value96, (int)dpi, 96); };
            RECT before = {};
            GetWindowRect(window, &before);
            // 轨道从快进按钮右边 14 像素起到时间之前：两头控件之间的距离跟着轨道拉长
            const auto trackSpan = [&] {
                RECT from = {};
                RECT to = {};
                GetWindowRect(forward, &from);
                GetWindowRect(time, &to);
                return (long)(to.left - from.right);
            };
            const auto backWhereItWas = [&] {
                RECT now = {};
                GetWindowRect(window, &now);
                return EqualRect(&now, &before);
            };
            const long spanBefore = trackSpan();
            send(window, WM_SYSCOMMAND, SC_MAXIMIZE, 0);
            CHECK(waitUntil(5000, [&] { return IsZoomed(window) != 0; }));
            // 铺满没铺满看客户区：最大化的窗口，GetWindowRect 比工作区大一圈（看不见的边框伸到屏幕外面）；
            // 客户区左右和底边跟工作区对齐，顶上是标题栏
            RECT client = {};
            GetClientRect(window, &client);
            POINT origin = {client.left, client.top};
            ClientToScreen(window, &origin);
            OffsetRect(&client, origin.x, origin.y);
            MONITORINFO monitor = {};
            monitor.cbSize = sizeof(monitor);
            GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor);
            CHECK(client.left == monitor.rcWork.left && client.right == monitor.rcWork.right &&
                  client.bottom == monitor.rcWork.bottom && client.top > monitor.rcWork.top &&
                  client.top < monitor.rcWork.top + at(64));
            CHECK(waitUntil(3000, [&] { return trackSpan() > spanBefore + at(200); }));  // 排版是按 WM_SIZE 重排的
            shootWindow(L"player-maximized", window);
            // 还原：回到原来的大小和位置，进度条也是原来的长度
            send(window, WM_SYSCOMMAND, SC_RESTORE, 0);
            CHECK(waitUntil(5000, [&] { return IsZoomed(window) == 0; }));
            CHECK(waitUntil(3000, backWhereItWas));  // 还原有动画：等窗口真的回到原来的地方
            CHECK_EQ(trackSpan(), spanBefore);
            // 最小化：收下去；再还原，还在原来的地方
            send(window, WM_SYSCOMMAND, SC_MINIMIZE, 0);
            CHECK(waitUntil(5000, [&] { return IsIconic(window) != 0; }));
            send(window, WM_SYSCOMMAND, SC_RESTORE, 0);
            CHECK(waitUntil(5000, [&] { return IsIconic(window) == 0 && !IsZoomed(window); }));
            CHECK(waitUntil(3000, backWhereItWas));
            CHECK_EQ(trackSpan(), spanBefore);
            // 最大化着的时候按 Esc 照样关得掉：流程结束，主窗口回来
            send(window, WM_SYSCOMMAND, SC_MAXIMIZE, 0);
            CHECK(waitUntil(5000, [&] { return IsZoomed(window) != 0; }));
            PostMessageW(window, WM_KEYDOWN, VK_ESCAPE, 0);
            CHECK(waitUntil(5000, [&] { return player() == nullptr; }));
        }
        CHECK(IsWindowVisible(main));  // 从主窗口的按钮打开的，主窗口一直开着
        expectEnabled(true, false, true);
    }

    std::printf("[10c5] 带系统声音录一段：播放器上有「静音」，点两下不出事；录完点掉，设置文件里 audio_system=0\n");
    {
        clickTab(app::CmdTabVideo, app::CmdAudioSystem);
        const HWND system = GetDlgItem(main, app::CmdAudioSystem);
        send(system, BM_CLICK, 0, 0);
        CHECK(send(system, BM_GETCHECK, 0, 0) == BST_CHECKED);
        CHECK(waitUntil(3000, [&] { return contains(readTextFile(settingsPath), L"audio_system=1"); }));
        const size_t mp4Before = listMp4s(outputDir).size();
        PostMessageW(main, WM_HOTKEY, app::kVideoHotkeyId, 0);
        CHECK(waitUntil(5000, [&] { return overlay() != nullptr; }));
        clickOverlay(targetX + 60, targetY + 60);
        CHECK(waitUntil(5000, [&] { return control() != nullptr; }));
        clickStart();
        recordingStarted();
        Sleep(1500);
        requestStop();
        const auto player = [&] { return findTopWindow(processId, L"xrec_Player"); };
        HWND window = nullptr;
        CHECK(waitUntil(10000, [&] { return (window = player()) != nullptr && IsWindowVisible(window); }));
        if (window) {
            // 文件里有音轨（录的是系统声音，哪怕当时是静的）：播放器上有「静音」。出没出声这里听不出来，
            // 单元测试用环回核对过（player_plays_the_sound_to_the_output_device）
            HWND mute = waitForControl(window, app::CmdPlayerMute);
            CHECK(mute != nullptr);
            if (mute) {
                CHECK(textOf(mute) == L"静音");
                // 「静音」位于播放条右端，与快退同一行，右侧贴齐边距，
                // 左边离时间标签 4 像素
                const UINT dpi = GetDpiForWindow(window);
                const auto at = [&](int value96) { return MulDiv(value96, (int)dpi, 96); };
                const auto rectOf = [&](HWND control) {
                    RECT rect = {};
                    GetWindowRect(control, &rect);
                    MapWindowPoints(nullptr, window, (LPPOINT)&rect, 2);
                    return rect;
                };
                const RECT muteRect = rectOf(mute);
                const RECT timeRect = rectOf(waitForControl(window, preview::InfoTime));
                const RECT backRect = rectOf(waitForControl(window, app::CmdPlayerBack));
                RECT client = {};
                GetClientRect(window, &client);
                CHECK_EQ((long)(muteRect.left - timeRect.right), (long)at(4));
                CHECK_EQ((long)(client.right - muteRect.right), (long)at(12));
                CHECK_EQ((long)(muteRect.top - backRect.top), 0L);
                shootWindow(L"player-with-sound", window);
                send(mute, BM_CLICK, 0, 0);
                send(mute, BM_CLICK, 0, 0);
            }
            PostMessageW(window, WM_KEYDOWN, VK_ESCAPE, 0);
            CHECK(waitUntil(5000, [&] { return player() == nullptr; }));
        }
        // Esc 之后回到空闲：状态行是空闲的那一句（同 [10c2] 关掉播放器之后），不断言「已保存。」
        CHECK(waitUntil(3000, [&] { return !!IsWindowVisible(main); }));
        CHECK(contains(lastFile(), L".mp4"));
        CHECK_EQ(listMp4s(outputDir).size(), mp4Before + 1);
        send(system, BM_CLICK, 0, 0);
        CHECK(send(system, BM_GETCHECK, 0, 0) == BST_UNCHECKED);
        CHECK(waitUntil(3000, [&] { return contains(readTextFile(settingsPath), L"audio_system=0"); }));
        expectEnabled(true, false, true);
    }

    std::printf("[10d] 视频的设置：帧率分段、画质分段、「高级…」小窗、视频热键小窗\n");
    {
        // 视频的设置在「视频」页上（上一步录的可能不是视频）：先切过去
        clickTab(app::CmdTabVideo, app::CmdVideoAdvanced);
        // 点 30 帧：勾上了、25 那个弹起、设置文件里 video_fps=30；点回 25
        send(GetDlgItem(main, app::CmdVideoFps30), BM_CLICK, 0, 0);
        CHECK(send(GetDlgItem(main, app::CmdVideoFps30), BM_GETCHECK, 0, 0) == BST_CHECKED);
        CHECK(send(GetDlgItem(main, app::CmdVideoFps25), BM_GETCHECK, 0, 0) == BST_UNCHECKED);
        CHECK(waitUntil(3000, [&] { return contains(readTextFile(settingsPath), L"video_fps=30"); }));
        send(GetDlgItem(main, app::CmdVideoFps25), BM_CLICK, 0, 0);
        CHECK(waitUntil(3000, [&] { return contains(readTextFile(settingsPath), L"video_fps=25"); }));

        // 点「画质高」：video_quality=3
        send(GetDlgItem(main, app::CmdQualityHigh), BM_CLICK, 0, 0);
        CHECK(waitUntil(3000, [&] { return contains(readTextFile(settingsPath), L"video_quality=3"); }));

        // 「高级…」小窗：标题、目标码率一格里不是 0（预设换算出来的），改成 3000 / 4500 保存
        PostMessageW(main, WM_COMMAND, MAKEWPARAM(app::CmdVideoAdvanced, BN_CLICKED), 0);
        HWND dialog = nullptr;
        CHECK(waitUntil(5000, [&] {
            return (dialog = findTopWindow(processId, advancedlg::kWindowClass, main)) != nullptr;
        }));
        CHECK(textOf(dialog) == L"视频高级设置");  // ui_smoke 不链接 xrec_core，且此处以简体中文运行
        HWND bitrate = waitForControl(dialog, advancedlg::IdBitrate);  // 窗口先建出来，里面的控件随后才有
        CHECK(bitrate != nullptr);
        wchar_t bitrateText[32] = {};
        send(bitrate, WM_GETTEXT, 32, (LPARAM)bitrateText);
        std::printf("    高级小窗里换算出的目标码率：%ls kbit/s\n", bitrateText);
        CHECK(bitrateText[0] != L'\0' && wcscmp(bitrateText, L"0") != 0);
        Sleep(300);
        shootWindow(L"advanced-dialog", dialog);
        checkDialogSurvivesDpiChange(dialog, "「高级」小窗挪到另一块显示器之后");
        send(bitrate, WM_SETTEXT, 0, (LPARAM)L"3000");
        send(waitForControl(dialog, advancedlg::IdMaxBitrate), WM_SETTEXT, 0, (LPARAM)L"4500");
        PostMessageW(dialog, WM_COMMAND, MAKEWPARAM(advancedlg::IdSave, BN_CLICKED),
                     (LPARAM)GetDlgItem(dialog, advancedlg::IdSave));
        CHECK(waitUntil(5000, [&] {
            return findTopWindow(processId, advancedlg::kWindowClass, main) == nullptr;
        }));
        // 保存之后：四段画质一个都不勾，主窗口上有「自定义」两个字——它只跟着视频页显示：
        // 换到 GIF 页它收起来，换回来又出来
        CHECK(send(GetDlgItem(main, app::CmdQualityHigh), BM_GETCHECK, 0, 0) == BST_UNCHECKED);
        CHECK(send(GetDlgItem(main, app::CmdQualitySmall), BM_GETCHECK, 0, 0) == BST_UNCHECKED);
        CHECK(send(GetDlgItem(main, app::CmdQualityBalanced), BM_GETCHECK, 0, 0) == BST_UNCHECKED);
        CHECK(send(GetDlgItem(main, app::CmdQualityUltra), BM_GETCHECK, 0, 0) == BST_UNCHECKED);
        const HWND customLabel = findStaticText(main, L"自定义");
        CHECK(customLabel != nullptr);
        if (customLabel) CHECK((GetWindowLongPtrW(customLabel, GWL_STYLE) & WS_VISIBLE) != 0);
        shootWindow(L"main-custom-quality", main);
        CHECK(waitUntil(3000, [&] {
            const std::wstring saved = readTextFile(settingsPath);
            return contains(saved, L"video_quality=0") && contains(saved, L"video_bitrate_kbps=3000") &&
                   contains(saved, L"video_max_bitrate_kbps=4500");
        }));
        // 「自定义」只跟着视频页显示：换到 GIF 页它收起来，换回来又出来（画质还是自定义）
        clickTab(app::CmdTabGif, app::CmdChangeHotkey);
        if (customLabel) CHECK((GetWindowLongPtrW(customLabel, GWL_STYLE) & WS_VISIBLE) == 0);
        clickTab(app::CmdTabVideo, app::CmdVideoAdvanced);
        if (customLabel) CHECK((GetWindowLongPtrW(customLabel, GWL_STYLE) & WS_VISIBLE) != 0);
        CHECK(send(GetDlgItem(main, app::CmdQualityBalanced), BM_GETCHECK, 0, 0) == BST_UNCHECKED);
        // 点回「平衡」：video_quality=2
        send(GetDlgItem(main, app::CmdQualityBalanced), BM_CLICK, 0, 0);
        CHECK(send(GetDlgItem(main, app::CmdQualityBalanced), BM_GETCHECK, 0, 0) == BST_CHECKED);
        CHECK(waitUntil(3000, [&] { return contains(readTextFile(settingsPath), L"video_quality=2"); }));

        // 选回画质预设后重开「高级…」，三个输入框应显示该预设换算出的值，不再沿用手填的 3000。
        // 靶子窗口很小，哪一档预设都落在 400 kbit/s 的下限上，小窗里夹成 500，所以只核对「不是 3000」。取消，什么都不改
        PostMessageW(main, WM_COMMAND, MAKEWPARAM(app::CmdVideoAdvanced, BN_CLICKED), 0);
        CHECK(waitUntil(5000, [&] {
            return (dialog = findTopWindow(processId, advancedlg::kWindowClass, main)) != nullptr;
        }));
        HWND preset = waitForControl(dialog, advancedlg::IdBitrate);
        CHECK(preset != nullptr);
        wchar_t presetText[32] = {};
        send(preset, WM_GETTEXT, 32, (LPARAM)presetText);
        std::printf("    点回「平衡」之后小窗里的目标码率：%ls kbit/s\n", presetText);
        CHECK(wcscmp(presetText, L"3000") != 0);
        PostMessageW(dialog, WM_COMMAND, MAKEWPARAM(advancedlg::IdCancel, BN_CLICKED),
                     (LPARAM)GetDlgItem(dialog, advancedlg::IdCancel));
        CHECK(waitUntil(5000, [&] {
            return findTopWindow(processId, advancedlg::kWindowClass, main) == nullptr;
        }));
        CHECK(waitUntil(3000, [&] { return contains(readTextFile(settingsPath), L"video_quality=2"); }));

        // 「高级…」里只切换编码器并保留三个数值时，保存编码器选项，画质预设保持不变。
        PostMessageW(main, WM_COMMAND, MAKEWPARAM(app::CmdVideoAdvanced, BN_CLICKED), 0);
        CHECK(waitUntil(5000, [&] {
            return (dialog = findTopWindow(processId, advancedlg::kWindowClass, main)) != nullptr;
        }));
        clickRadio(dialog, advancedlg::IdEncoderSoftware);
        PostMessageW(dialog, WM_COMMAND, MAKEWPARAM(advancedlg::IdSave, BN_CLICKED),
                     (LPARAM)GetDlgItem(dialog, advancedlg::IdSave));
        CHECK(waitUntil(5000, [&] {
            return findTopWindow(processId, advancedlg::kWindowClass, main) == nullptr;
        }));
        CHECK(send(GetDlgItem(main, app::CmdQualityBalanced), BM_GETCHECK, 0, 0) == BST_CHECKED);  // 还是「平衡」
        CHECK(findStaticText(main, L"自定义") == nullptr);  // 没有变成「自定义」
        CHECK(waitUntil(3000, [&] {
            const std::wstring saved = readTextFile(settingsPath);
            return contains(saved, L"video_quality=2") && contains(saved, L"video_software_encoder=1");
        }));
        // 换回「自动」：video_software_encoder=0，画质还是平衡
        PostMessageW(main, WM_COMMAND, MAKEWPARAM(app::CmdVideoAdvanced, BN_CLICKED), 0);
        CHECK(waitUntil(5000, [&] {
            return (dialog = findTopWindow(processId, advancedlg::kWindowClass, main)) != nullptr;
        }));
        clickRadio(dialog, advancedlg::IdEncoderAuto);
        PostMessageW(dialog, WM_COMMAND, MAKEWPARAM(advancedlg::IdSave, BN_CLICKED),
                     (LPARAM)GetDlgItem(dialog, advancedlg::IdSave));
        CHECK(waitUntil(5000, [&] {
            return findTopWindow(processId, advancedlg::kWindowClass, main) == nullptr;
        }));
        CHECK(send(GetDlgItem(main, app::CmdQualityBalanced), BM_GETCHECK, 0, 0) == BST_CHECKED);
        CHECK(waitUntil(3000, [&] { return contains(readTextFile(settingsPath), L"video_software_encoder=0"); }));

        // 两个小窗不叠开：「更改热键」小窗开着的时候点「高级…」，不开第二个；取消之后反过来也一样
        HWND hotkeyDialog = nullptr;
        PostMessageW(main, WM_COMMAND, MAKEWPARAM(app::CmdChangeVideoHotkey, BN_CLICKED), 0);
        CHECK(waitUntil(5000, [&] {
            return (hotkeyDialog = findTopWindow(processId, hotkeydlg::kWindowClass, main)) != nullptr;
        }));
        PostMessageW(main, WM_COMMAND, MAKEWPARAM(app::CmdVideoAdvanced, BN_CLICKED), 0);
        Sleep(400);
        send(main, WM_NULL, 0, 0);  // 主窗口把排在后面的消息处理完了
        CHECK(findTopWindow(processId, advancedlg::kWindowClass, main) == nullptr);
        PostMessageW(hotkeyDialog, WM_COMMAND, MAKEWPARAM(hotkeydlg::IdCancel, BN_CLICKED),
                     (LPARAM)GetDlgItem(hotkeyDialog, hotkeydlg::IdCancel));
        CHECK(waitUntil(5000, [&] {
            return findTopWindow(processId, hotkeydlg::kWindowClass, main) == nullptr;
        }));
        PostMessageW(main, WM_COMMAND, MAKEWPARAM(app::CmdVideoAdvanced, BN_CLICKED), 0);
        CHECK(waitUntil(5000, [&] {
            return (dialog = findTopWindow(processId, advancedlg::kWindowClass, main)) != nullptr;
        }));
        PostMessageW(main, WM_COMMAND, MAKEWPARAM(app::CmdChangeHotkey, BN_CLICKED), 0);
        Sleep(400);
        send(main, WM_NULL, 0, 0);
        CHECK(findTopWindow(processId, hotkeydlg::kWindowClass, main) == nullptr);
        PostMessageW(dialog, WM_COMMAND, MAKEWPARAM(advancedlg::IdCancel, BN_CLICKED),
                     (LPARAM)GetDlgItem(dialog, advancedlg::IdCancel));
        CHECK(waitUntil(5000, [&] {
            return findTopWindow(processId, advancedlg::kWindowClass, main) == nullptr;
        }));

        // 视频的「更改…」：小窗标题是「更改视频热键」；取消，什么都不改
        PostMessageW(main, WM_COMMAND, MAKEWPARAM(app::CmdChangeVideoHotkey, BN_CLICKED), 0);
        hotkeyDialog = nullptr;
        CHECK(waitUntil(5000, [&] {
            return (hotkeyDialog = findTopWindow(processId, hotkeydlg::kWindowClass, main)) != nullptr;
        }));
        CHECK(textOf(hotkeyDialog) == L"更改视频热键");
        Sleep(300);
        shootWindow(L"hotkey-dialog-video", hotkeyDialog);
        PostMessageW(hotkeyDialog, WM_COMMAND, MAKEWPARAM(hotkeydlg::IdCancel, BN_CLICKED),
                     (LPARAM)GetDlgItem(hotkeyDialog, hotkeydlg::IdCancel));
        CHECK(waitUntil(5000, [&] {
            return findTopWindow(processId, hotkeydlg::kWindowClass, main) == nullptr;
        }));
    }

    std::printf("[10e] 「声音设备」小窗：两个下拉框（第 0 项是「默认」）；开着的时候投热键、点大按钮都不开选区、不叠开第二个；取消不改设置\n");
    {
        const auto devicesDialog = [&] { return findTopWindow(processId, audiodevdlg::kWindowClass, main); };
        const std::wstring settingsBefore = readTextFile(settingsPath);
        clickTab(app::CmdTabVideo, app::CmdAudioDevices);
        PostMessageW(main, WM_COMMAND, MAKEWPARAM(app::CmdAudioDevices, BN_CLICKED), 0);
        HWND dialog = nullptr;
        CHECK(waitUntil(5000, [&] { return (dialog = devicesDialog()) != nullptr; }));
        if (dialog) {
            CHECK(textOf(dialog) == L"声音设备");  // ui_smoke 不链接 xrec_core，且此处以简体中文运行
            const HWND microphone = waitForControl(dialog, audiodevdlg::IdMicrophone);
            const HWND output = waitForControl(dialog, audiodevdlg::IdOutput);
            CHECK(microphone != nullptr && output != nullptr);
            wchar_t item[128] = {};
            if (microphone && output) {
                // 第 0 项是「默认」。测试环境还需至少一个麦克风和一个输出设备。
                CHECK(send(microphone, CB_GETCOUNT, 0, 0) >= 2);
                CHECK(send(output, CB_GETCOUNT, 0, 0) >= 2);
                send(microphone, CB_GETLBTEXT, 0, (LPARAM)item);
                CHECK(wcscmp(item, L"默认") == 0);
            }
            Sleep(300);
            shootWindow(L"audio-devices-dialog", dialog);
            checkDialogSurvivesDpiChange(dialog, "「声音设备」小窗挪到另一块显示器之后");
            // 小窗不挡住主窗口、热键也还注册着：这段时间投热键、点两个大按钮、点「预览上一次」、再点一次「设备…」，
            // 都不另起流程、不叠开第二个（同 [10b]）。拦它们的是 smallDialogOpen（三个标志都看）
            send(main, WM_COMMAND, MAKEWPARAM(app::CmdAudioDevices, BN_CLICKED), 0);
            send(main, WM_COMMAND, MAKEWPARAM(app::CmdPreviewLast, BN_CLICKED), 0);
            send(main, WM_COMMAND, MAKEWPARAM(app::CmdSelectAndRecord, BN_CLICKED), 0);
            send(main, WM_COMMAND, MAKEWPARAM(app::CmdRecordVideo, BN_CLICKED), 0);
            PostMessageW(main, WM_HOTKEY, app::kHotkeyId, 0);
            PostMessageW(main, WM_HOTKEY, app::kVideoHotkeyId, 0);
            Sleep(400);
            send(main, WM_NULL, 0, 0);  // 主窗口把排在后面的消息处理完了
            CHECK_EQ(topWindows(processId, audiodevdlg::kWindowClass).size(), (size_t)1);
            CHECK(preview() == nullptr);
            CHECK(overlay() == nullptr);
            CHECK(countdown() == nullptr);
            CHECK(IsWindowVisible(dialog));
            PostMessageW(dialog, WM_COMMAND, MAKEWPARAM(audiodevdlg::IdCancel, BN_CLICKED), 0);
            CHECK(waitUntil(5000, [&] { return devicesDialog() == nullptr; }));
        }
        CHECK(readTextFile(settingsPath) == settingsBefore);
        CHECK(textOf(status) == L"就绪。");
        // 关掉之后热键照常开选区
        openSelector();
        cancelSelector();
    }

    std::printf("[10f] 「声音」的两个复选框：勾上写 audio_system=1 / audio_microphone=1，点掉写 0\n");
    {
        const HWND system = GetDlgItem(main, app::CmdAudioSystem);
        const HWND microphone = GetDlgItem(main, app::CmdAudioMicrophone);
        send(system, BM_CLICK, 0, 0);
        send(microphone, BM_CLICK, 0, 0);
        CHECK(send(system, BM_GETCHECK, 0, 0) == BST_CHECKED);
        CHECK(send(microphone, BM_GETCHECK, 0, 0) == BST_CHECKED);
        CHECK(waitUntil(3000, [&] {
            const std::wstring saved = readTextFile(settingsPath);
            return contains(saved, L"audio_system=1") && contains(saved, L"audio_microphone=1");
        }));
        send(system, BM_CLICK, 0, 0);
        send(microphone, BM_CLICK, 0, 0);
        CHECK(send(system, BM_GETCHECK, 0, 0) == BST_UNCHECKED);
        CHECK(send(microphone, BM_GETCHECK, 0, 0) == BST_UNCHECKED);
        CHECK(waitUntil(3000, [&] {
            const std::wstring saved = readTextFile(settingsPath);
            return contains(saved, L"audio_system=0") && contains(saved, L"audio_microphone=0");
        }));
    }

    std::printf("[11] 勾上「每次询问保存位置」：恢复旧的另存为流程\n");
    // 复选框在「通用」页上：先切过去。点它；改了就立刻写进设置文件
    clickTab(app::CmdTabCommon, app::CmdAskSavePath);
    send(GetDlgItem(main, app::CmdAskSavePath), BM_CLICK, 0, 0);
    CHECK(waitUntil(3000, [&] { return contains(readTextFile(settingsPath), L"ask_save_path=1"); }));
    // 开始录 GIF（下面的热键）：页自己切到了 GIF
    openSelector();
    CHECK(shownControl(app::CmdFps10) && !shownControl(app::CmdAskSavePath));
    dragRegion(120, 150, 300, 200);
    clickStart();
    recordingStarted();
    Sleep(1500);
    requestStop();
    CHECK(waitUntil(10000, dialogOpen));
    if (canExclude) CHECK(textOf(hud()) == L"请选择保存位置…");

    // 不发送输入时，「另存为」应保持打开，等待用户选择保存位置。
    // 留出观察时间，检查对话框会不会在打开后马上消失。
    // 如果其他软件按程序名拦截弹窗，对话框可能在没有用户操作时被关闭。
    // 此时应出现允许重新选择保存位置的提示，详见 [11c]。
    std::printf("[11b] 不操作，另存为应当一直开着\n");
    Sleep(3000);
    CHECK(saveDialogOpen());
    if (!saveDialogOpen()) {
        // 有别的软件在关它。把程序给出的说明关掉，让后面的步骤还能继续
        std::printf("    它被别的程序关掉了（本机有软件在拦这个程序名的弹窗）\n");
        const HWND open = findTopWindow(processId, L"#32770", main);
        // 说明框的两个按钮：「放弃这次录制」「重新打开「另存为」」
        if (open) clickDialogButton(open, L"重新打开「另存为」");
        CHECK(waitUntil(5000, saveDialogOpen));
    }

    // 模拟那种软件的所作所为：另存为刚打开、用户什么都没做，就被关掉。
    // 这时如果悄悄丢掉录制内容，用户会莫名其妙，所以程序要说明情况，并让用户能重试。
    std::printf("[11c] 另存为被别的程序关掉 → 给出说明 → 选「是」重新打开\n");
    {
        const HWND dialog = findTopWindow(processId, L"#32770", main);
        CHECK(dialog != nullptr);
        Sleep(800);  // 等它完全打开
        if (dialog) send(dialog, WM_CLOSE, 0, 0);  // 测试自己不产生任何键鼠输入

        // 等程序作出反应。有两种可能，取决于对话框关掉之前有没有人真的动过键鼠：
        //   弹出说明框（不是用户关的）；或者按「用户取消」直接放弃（测试期间恰好有人在操作电脑）
        HWND prompt = nullptr;
        CHECK(waitUntil(5000, [&] {
            if (discarded()) return true;
            const HWND open = findTopWindow(processId, L"#32770", main);
            // 靠按钮上的文字认出这个说明框（「重新打开「另存为」」只在它上面有）
            if (open && dialogButton(open, L"重新打开「另存为」")) {
                prompt = open;
            }
            return prompt != nullptr;
        }));
        if (discarded()) {
            std::printf("    SKIP: 测试期间有真实的键鼠输入，程序按「用户取消」处理（符合设计）\n");
            // 重新录一段，让后面的步骤能继续
            openSelector();
            dragRegion(120, 150, 300, 200);
            clickStart();
            recordingStarted();
            Sleep(1500);
            requestStop();
            CHECK(waitUntil(10000, saveDialogOpen));
        } else if (prompt) {
            // 两个按钮都在：破坏性的「放弃这次录制」，和默认的「重新打开「另存为」」
            CHECK(dialogButton(prompt, L"放弃这次录制") != nullptr);
            Sleep(300);  // 对话框先建出来，里面的内容随后才画
            shootWindow(L"dialog-save-closed", prompt);
            // 点「重新打开「另存为」」：录制内容还在，另存为重开
            CHECK(clickDialogButton(prompt, L"重新打开「另存为」"));
            CHECK(waitUntil(5000, saveDialogOpen));  // 提示框销毁、另存为重开都需要一点时间
            expectEnabled(false, false, false);       // 仍在「等待保存」这一步
            std::printf("    说明框已出现；选「是」后另存为重新打开，录制内容还在\n");
        }
    }

    // 用户自己取消：直接放弃这次录制，回到空闲状态，不再追问
    std::printf("[11d] 用户取消另存为 → 直接放弃，不再追问；临时文件删掉\n");
    {
        // 当前这段录制的临时文件此刻还在；放弃之后它应当被删掉
        const int tempFilesBefore = tempRecordingCount();
        CHECK(tempFilesBefore >= 1);
        const HWND dialog = findTopWindow(processId, L"#32770", main);
        CHECK(dialog != nullptr);
        CHECK(userTouched());  // 程序靠「期间有没有键鼠输入」分辨是不是用户关的
        if (dialog) send(dialog, WM_CLOSE, 0, 0);
        // 对话框一关就该直接回到空闲：没有再弹出任何提示，状态栏说明这次录制已放弃
        CHECK(waitUntil(5000, discarded));
        CHECK(!dialogOpen());
        CHECK(hud() == nullptr);
        CHECK(waitUntil(3000, [&] { return !!IsWindowVisible(main); }));
        // 「上一次的文件」可能还是 [10c] 的那个 .mp4：视频也能「预览上一次」（开的是播放器）
        expectEnabled(true, false, true);
        CHECK(tempRecordingCount() == tempFilesBefore - 1);  // 临时文件已经删除
    }

    std::printf("[11e] 帧率 5、缩放 50%，再录一次并真正保存；保存后关掉预览\n");
    // 选项改了立刻生效、立刻保存：点分段按钮上的选项（单选按钮，同一组）。GIF 的设置在「GIF」页上
    clickTab(app::CmdTabGif, app::CmdFps5);
    send(GetDlgItem(main, app::CmdFps5), BM_CLICK, 0, 0);     // 5 帧/秒
    send(GetDlgItem(main, app::CmdScale50), BM_CLICK, 0, 0);  // 50%
    CHECK(send(GetDlgItem(main, app::CmdFps5), BM_GETCHECK, 0, 0) == BST_CHECKED);
    CHECK(send(GetDlgItem(main, app::CmdFps10), BM_GETCHECK, 0, 0) == BST_UNCHECKED);
    CHECK(send(GetDlgItem(main, app::CmdScale50), BM_GETCHECK, 0, 0) == BST_CHECKED);
    shootWindow(L"main-options", main);
    CHECK(waitUntil(3000, [&] {
        const std::wstring saved = readTextFile(settingsPath);
        return contains(saved, L"fps=5") && contains(saved, L"percent=50");
    }));

    // 录一段（300×200 的框），停下，等「另存为」打开。开着「每次询问保存位置」时用
    const auto recordAndAsk = [&] {
        openSelector();
        dragRegion(120, 150, 300, 200);
        clickStart();
        recordingStarted();
        Sleep(1500);
        requestStop();
        CHECK(waitUntil(10000, saveDialogOpen));
    };
    // 在打开的「另存为」里把文件名换成 path 再点「保存」。返回对话框是否已经关掉
    const auto saveAs = [&](const std::wstring& path) -> bool {
        const HWND saveDialog = findTopWindow(processId, L"#32770", main);
        HWND edit = nullptr;
        CHECK(waitUntil(8000, [&] {
            edit = saveDialog ? fileNameEdit(saveDialog) : nullptr;
            return edit != nullptr;
        }));
        if (!edit) return false;
        send(edit, WM_SETTEXT, 0, (LPARAM)path.c_str());
        CHECK(textOf(edit) == path);
        // 按按钮点击通知的完整形式通知对话框。用投递而不是同步发送：目标文件已经存在时，对话框会在处理
        // 这条消息的过程中弹出「确认另存为」，同步发送的话这次调用要等确认框关掉才返回，测试就没法去点它了
        const HWND saveButton = GetDlgItem(saveDialog, IDOK);
        PostMessageW(saveDialog, WM_COMMAND, MAKEWPARAM(IDOK, BN_CLICKED), (LPARAM)saveButton);
        if (!waitUntil(1500, [&] { return !dialogOpen(); })) {
            // 目标文件已经存在：它先问「要不要替换」。替用户回答「是」
            for (HWND candidate : topWindows(processId, L"#32770")) {
                if ((HWND)GetWindowLongPtrW(candidate, GWLP_HWNDPARENT) == saveDialog) {
                    PostMessageW(candidate, WM_COMMAND, IDYES, 0);
                }
            }
            if (!waitUntil(3000, [&] { return !dialogOpen(); })) {
                reportChildDialogs(saveDialog);  // 还没关：多半是弹出了「文件名无效」之类的子对话框
                if (saveButton) PostMessageW(saveButton, BM_CLICK, 0, 0);
            }
        }
        return waitUntil(3000, [&] { return !dialogOpen(); });
    };

    openSelector();
    dragRegion(120, 150, 300, 200);
    clickStart();
    recordingStarted();
    Sleep(1500);
    requestStop();
    CHECK(waitUntil(10000, saveDialogOpen));
    CHECK(saveAs(gifPath));  // 保存 → 生成 → 预览
    CHECK(waitUntil(60000, [&] { return preview() != nullptr; }));
    CHECK(!dialogOpen());
    CHECK(hud() == nullptr);
    CHECK(contains(lastFile(), fileNameOf(gifPath).c_str()));
    CHECK(tempRecordingCount() == tempBefore);
    // 自定义选区 300×200，缩小一半 → 150×100
    {
        unsigned width = 0;
        unsigned height = 0;
        CHECK(gifSize(gifPath, &width, &height));
        CHECK(width == 150);
        CHECK(height == 100);
        std::printf("    GIF %ux%u\n", width, height);
    }
    send(preview(), WM_CLOSE, 0, 0);  // 关闭按钮：预览关掉，文件留着
    CHECK(waitUntil(5000, [&] { return preview() == nullptr; }));
    CHECK(waitUntil(3000, [&] { return !!IsWindowVisible(main); }));
    CHECK(contains(lastFile(), fileNameOf(gifPath).c_str()));
    CHECK_EQ(listGifs(outputDir).size(), (size_t)2);  // 这次是另存为保存的，没进自动存档目录

    // 像用户那样在「另存为」里点取消
    const auto cancelSaveDialog = [&] {
        const HWND dialog = findTopWindow(processId, L"#32770", main);
        CHECK(dialog != nullptr);
        CHECK(userTouched());  // 程序靠「期间有没有键鼠输入」分辨是不是用户关的
        if (dialog) send(dialog, WM_CLOSE, 0, 0);
    };
    // 跳过那两段之前要把另存为取消掉，并且等程序真的回到空闲才能接着按热键。WM_CLOSE 发完返回的时候另存为还没有
    // 关完，程序要等它关了才从「保存中」改回空闲；紧接着按的热键会被当成「另存为还开着」而不理，后面的步骤就连锁失败
    // 因此 [11f] 无法锁定临时文件时，也要像 [11d] 那样等到取消流程结束。
    const auto cancelSaveDialogAndWait = [&] {
        cancelSaveDialog();
        CHECK(waitUntil(5000, discarded));
        CHECK(!dialogOpen());
        CHECK(hud() == nullptr);
        CHECK(waitUntil(3000, [&] { return !!IsWindowVisible(main); }));
    };
    const auto failedHud = [&] { return hud() && textOf(hud()) == L"GIF 生成失败（详见日志）"; };
    // 没有录制条时，程序用对话框问「要换个位置重试吗」：等到它出现
    const auto waitForRetryPrompt = [&] {
        HWND prompt = nullptr;
        CHECK(waitUntil(30000, [&] {
            prompt = findTopWindow(processId, L"#32770", main);
            // 「换个位置重试…」这个按钮只在那一个对话框上有
            return prompt && dialogButton(prompt, L"换个位置重试…");
        }));
        return prompt;
    };

    std::printf("[11f] 生成 GIF 失败（录制的画面读不回来）：录制内容保留，「放弃」才清理\n");
    {
        // 另存为开着的时候，这一段录制的临时文件已经关了：把它占住，接下来的生成一定失败
        const std::vector<std::wstring> before = tempRecordings();
        recordAndAsk();
        DWORD lockError = 0;
        HANDLE lock = lockRecording(before, &lockError);
        if (lock == INVALID_HANDLE_VALUE) {
            std::printf("    SKIP: 占不住这一段录制的临时文件（错误 %lu），跳过\n", lockError);
            cancelSaveDialogAndWait();
        } else {
            DeleteFileW(failPath.c_str());
            CHECK(saveAs(failPath));  // 另存为放行，要到生成 GIF 时才失败
            if (canExclude) {
                CHECK(waitUntil(30000, failedHud));
                CHECK_EQ(tempRecordingCount(), tempBefore + 1);  // 录制内容还留着
                CHECK(GetFileAttributesW(failPath.c_str()) == INVALID_FILE_ATTRIBUTES);  // 没留下半截的文件
                Sleep(300);
                shootAround(L"hud-failed", hud(), 16);
                shootMainState(L"main-failed", main);
                // 「放弃」第一次只是变成「确认放弃」
                send(hud(), WM_COMMAND, app::CmdHudDiscard, 0);
                Sleep(300);
                CHECK(failedHud());
                CHECK_EQ(tempRecordingCount(), tempBefore + 1);
                // 「换个位置重试…」：另存为重新打开。在里面取消 → 回到失败状态，录制内容还在
                send(hud(), WM_COMMAND, app::CmdHudRetry, 0);
                CHECK(waitUntil(10000, saveDialogOpen));
                CHECK(textOf(hud()) == L"请选择新的保存位置…");
                cancelSaveDialog();
                CHECK(waitUntil(5000, [&] { return failedHud() && !dialogOpen(); }));
                CHECK_EQ(tempRecordingCount(), tempBefore + 1);
                CloseHandle(lock);  // 放弃的时候程序要删掉这个临时文件：先松手
                lock = INVALID_HANDLE_VALUE;
                // 真的放弃：连点两次。到这里才清理临时文件
                send(hud(), WM_COMMAND, app::CmdHudDiscard, 0);
                Sleep(300);
                send(hud(), WM_COMMAND, app::CmdHudDiscard, 0);
                CHECK(waitUntil(5000, [&] { return hud() == nullptr; }));
            } else {
                HWND prompt = waitForRetryPrompt();
                CloseHandle(lock);  // 放弃的时候程序要删掉这个临时文件：先松手
                lock = INVALID_HANDLE_VALUE;
                // 「放弃这次录制」
                if (prompt) {
                    Sleep(300);  // 对话框先建出来，里面的内容随后才画
                    shootWindow(L"dialog-retry", prompt);
                }
                CHECK(clickDialogButton(prompt, L"放弃这次录制"));
                CHECK(waitUntil(5000, [&] { return hud() == nullptr; }));
            }
            CHECK(discarded());
            CHECK(tempRecordingCount() == tempBefore);
            CHECK(waitUntil(3000, [&] { return !!IsWindowVisible(main); }));
            expectEnabled(true, false, true);
        }
        if (lock != INVALID_HANDLE_VALUE) CloseHandle(lock);
        DeleteFileW(failPath.c_str());
    }
    CHECK_EQ(listGifs(outputDir).size(), (size_t)2);  // 失败的那一段没有产生文件

    std::printf("[11g] 失败后「换个位置重试…」换个位置：同一份录制内容生成成功\n");
    {
        const std::vector<std::wstring> before = tempRecordings();
        recordAndAsk();
        DWORD lockError = 0;
        HANDLE lock = lockRecording(before, &lockError);
        if (lock == INVALID_HANDLE_VALUE) {
            std::printf("    SKIP: 占不住这一段录制的临时文件（错误 %lu），跳过\n", lockError);
            cancelSaveDialogAndWait();
        } else {
            DeleteFileW(failPath.c_str());
            CHECK(saveAs(failPath));
            HWND prompt = nullptr;
            if (canExclude) {
                CHECK(waitUntil(30000, failedHud));
                CHECK_EQ(tempRecordingCount(), tempBefore + 1);
            } else {
                prompt = waitForRetryPrompt();  // 选「是」：重新打开另存为
            }
            CloseHandle(lock);  // 重试要读得回录制的画面：先松手
            lock = INVALID_HANDLE_VALUE;
            if (canExclude) {
                send(hud(), WM_COMMAND, app::CmdHudRetry, 0);
            } else if (prompt) {
                // 「换个位置重试…」：重新打开另存为
                CHECK(clickDialogButton(prompt, L"换个位置重试…"));
            }
            CHECK(waitUntil(10000, saveDialogOpen));
            CHECK(saveAs(retryPath));  // 这次是个写得进去的位置
            CHECK(waitUntil(60000, [&] { return preview() != nullptr; }));
            // 元信息显示的是 GIF 的实际尺寸和这段录制的帧率（上一步设的帧率 5、缩放 50% 还在生效）
            CHECK(waitUntil(3000, [&] { return startsWith(previewMeta(), L"150 × 100"); }));
            CHECK(contains(previewMeta(), L"5 帧/秒"));
            CHECK(hud() == nullptr);
            CHECK(!dialogOpen());
            CHECK(tempRecordingCount() == tempBefore);
            unsigned width = 0;
            unsigned height = 0;
            CHECK(gifSize(retryPath, &width, &height));
            CHECK(width == 150);  // 300×200 缩小一半
            CHECK(height == 100);
            std::printf("    重试成功：GIF %ux%u\n", width, height);
            send(preview(), WM_CLOSE, 0, 0);
            CHECK(waitUntil(5000, [&] { return preview() == nullptr; }));
            CHECK(waitUntil(3000, [&] { return !!IsWindowVisible(main); }));
            CHECK(contains(lastFile(), fileNameOf(retryPath).c_str()));
        }
        if (lock != INVALID_HANDLE_VALUE) CloseHandle(lock);
        DeleteFileW(failPath.c_str());
        DeleteFileW(retryPath.c_str());
    }
    CHECK_EQ(listGifs(outputDir).size(), (size_t)2);

    // 把选项改回去，确认设置文件跟着变（「每次询问保存位置」在通用页，帧率、缩放在 GIF 页）
    clickTab(app::CmdTabCommon, app::CmdAskSavePath);
    send(GetDlgItem(main, app::CmdAskSavePath), BM_CLICK, 0, 0);
    clickTab(app::CmdTabGif, app::CmdFps10);
    send(GetDlgItem(main, app::CmdFps10), BM_CLICK, 0, 0);
    send(GetDlgItem(main, app::CmdScale100), BM_CLICK, 0, 0);
    CHECK(waitUntil(3000, [&] {
        const std::wstring saved = readTextFile(settingsPath);
        return contains(saved, L"ask_save_path=0") && contains(saved, L"fps=10") &&
               contains(saved, L"percent=100");
    }));

    std::printf("[11h] 「高级…」小窗开着的时候点「预览上一次」、按热键、点大按钮：都不另起一个流程\n");
    {
        // 小窗不是真模态（主窗口没被禁用）：它开着的时候不该另起一个流程，和「更改热键」小窗一样
        PostMessageW(main, WM_COMMAND, MAKEWPARAM(app::CmdVideoAdvanced, BN_CLICKED), 0);
        HWND dialog = nullptr;
        CHECK(waitUntil(5000, [&] {
            return (dialog = findTopWindow(processId, advancedlg::kWindowClass, main)) != nullptr;
        }));
        PostMessageW(main, WM_COMMAND, MAKEWPARAM(app::CmdPreviewLast, BN_CLICKED), 0);
        // 高级设置小窗打开时，投递两个已注册的录制热键或点击两个录制按钮都不应启动选区。
        // smallDialogOpen() 会检查 changingHotkey 和 advancedOpen 等状态，避免同时启动另一流程。
        PostMessageW(main, WM_HOTKEY, app::kHotkeyId, 0);
        PostMessageW(main, WM_HOTKEY, app::kVideoHotkeyId, 0);
        PostMessageW(main, WM_COMMAND, MAKEWPARAM(app::CmdSelectAndRecord, BN_CLICKED), 0);
        PostMessageW(main, WM_COMMAND, MAKEWPARAM(app::CmdRecordVideo, BN_CLICKED), 0);
        Sleep(400);
        send(main, WM_NULL, 0, 0);
        CHECK(preview() == nullptr);
        CHECK(overlay() == nullptr);
        CHECK(countdown() == nullptr);
        CHECK(IsWindowEnabled(GetDlgItem(main, app::CmdPreviewLast)));  // 上一次是 GIF，平时它是能点的
        PostMessageW(dialog, WM_COMMAND, MAKEWPARAM(advancedlg::IdCancel, BN_CLICKED),
                     (LPARAM)GetDlgItem(dialog, advancedlg::IdCancel));
        CHECK(waitUntil(5000, [&] {
            return findTopWindow(processId, advancedlg::kWindowClass, main) == nullptr;
        }));
    }

    std::printf("[11i] 勾着「每次询问保存位置」录视频：另存为存到指定的位置 → 播放器开的是那个文件，没进自动存档目录，临时文件没了；在另存为里取消 → 直接放弃\n");
    {
        const auto player = [&] { return findTopWindow(processId, L"xrec_Player"); };
        const size_t mp4Before = listMp4s(outputDir).size();
        const int tempBeforeStep = tempRecordingCount();
        DeleteFileW(askedVideo.c_str());
        clickTab(app::CmdTabCommon, app::CmdAskSavePath);
        send(GetDlgItem(main, app::CmdAskSavePath), BM_CLICK, 0, 0);
        CHECK(waitUntil(3000, [&] { return contains(readTextFile(settingsPath), L"ask_save_path=1"); }));
        // 视频热键 → 点靶子 → ▶ → 倒计时 → 录一小段 → 结束：不进自动存档目录，弹「另存为」
        const auto recordVideoAndAsk = [&] {
            PostMessageW(main, WM_HOTKEY, app::kVideoHotkeyId, 0);
            CHECK(waitUntil(5000, [&] { return overlay() != nullptr; }));
            clickOverlay(targetX + 60, targetY + 60);
            CHECK(waitUntil(5000, [&] { return control() != nullptr; }));
            clickStart();
            recordingStarted();
            Sleep(700);
            requestStop();
            CHECK(waitUntil(10000, saveDialogOpen));
            if (canExclude) CHECK(textOf(hud()) == L"请选择保存位置…");
        };
        // 在「另存为」里存到指定的位置：挪过去，开播放器
        recordVideoAndAsk();
        CHECK(saveAs(askedVideo));
        HWND window = nullptr;
        CHECK(waitUntil(10000, [&] { return (window = player()) != nullptr && IsWindowVisible(window); }));
        if (window) CHECK(contains(textOf(GetDlgItem(window, preview::InfoPath)), fileNameOf(askedVideo).c_str()));
        CHECK(contains(lastFile(), fileNameOf(askedVideo).c_str()));
        CHECK(mp4StartsWithFtyp(askedVideo));
        CHECK_EQ(listMp4s(outputDir).size(), mp4Before);  // 没进自动存档目录
        CHECK(tempRecordingCount() == tempBeforeStep);    // 临时文件挪走了，不残留
        CHECK(hud() == nullptr);
        CHECK(waitUntil(3000, [&] { return textOf(status) == L"已保存。"; }));
        CHECK(!IsWindowVisible(main));  // 播放器开着，主窗口藏着
        if (window) PostMessageW(window, WM_KEYDOWN, VK_ESCAPE, 0);
        CHECK(waitUntil(5000, [&] { return player() == nullptr; }));
        CHECK(waitUntil(3000, [&] { return !!IsWindowVisible(main); }));
        expectEnabled(true, false, true);
        // 再录一段，在「另存为」里取消：这一段不要了，直接回到空闲（不追问），临时文件删掉
        recordVideoAndAsk();
        cancelSaveDialogAndWait();
        CHECK(tempRecordingCount() == tempBeforeStep);
        CHECK_EQ(listMp4s(outputDir).size(), mp4Before);
        CHECK(GetFileAttributesW(askedVideo.c_str()) != INVALID_FILE_ATTRIBUTES);  // 上一段存好的文件还在
        // 把选项改回去（上一步录的是视频：主窗口现在在视频页，复选框在通用页）
        clickTab(app::CmdTabCommon, app::CmdAskSavePath);
        send(GetDlgItem(main, app::CmdAskSavePath), BM_CLICK, 0, 0);
        CHECK(waitUntil(3000, [&] { return contains(readTextFile(settingsPath), L"ask_save_path=0"); }));
        DeleteFileW(askedVideo.c_str());
    }

    std::printf("[12] 播放器开着的时候退出：解码线程还在，程序照常退出（退出码 0）\n");
    {
        // 再录一小段视频（自动存档），播放器出来、放起来，然后退出。
        // 这时解码线程还在：退出之前主窗口要等它（quit 里 preview::waitForPlayer）——进程退出时别的线程是被直接终止的，
        // 它手里有显卡驱动的东西
        PostMessageW(main, WM_HOTKEY, app::kVideoHotkeyId, 0);
        CHECK(waitUntil(5000, [&] { return overlay() != nullptr; }));
        clickOverlay(targetX + 60, targetY + 60);
        CHECK(waitUntil(5000, [&] { return control() != nullptr; }));
        clickStart();
        recordingStarted();
        Sleep(700);
        requestStop();
        CHECK(waitUntil(3000, [&] { return textOf(status) == L"已保存。"; }));
        const int tempAfterSave = tempRecordingCount();
        HWND window = nullptr;
        CHECK(waitUntil(10000, [&] {
            return (window = findTopWindow(processId, L"xrec_Player")) != nullptr && IsWindowVisible(window);
        }));
        if (window) {
            const HWND play = waitForControl(window, app::CmdPlayerToggle);
            send(play, BM_CLICK, 0, 0);  // 放起来：解码线程在解码
            CHECK(textOf(play) == L"❚❚");
        }
        PostMessageW(main, WM_COMMAND, app::CmdTrayExit, 0);
        CHECK(waitUntil(10000, [&] { return WaitForSingleObject(process.hProcess, 0) == WAIT_OBJECT_0; }));
        DWORD exitCode = 1;
        GetExitCodeProcess(process.hProcess, &exitCode);
        CHECK(exitCode == 0);
        CHECK(tempRecordingCount() == tempAfterSave);
        CloseHandle(process.hThread);  // finish() 收尾时关的是换成新实例之后的那一对
        CloseHandle(process.hProcess);
    }

    std::printf("[12b] 视频挪文件失败（另起一个实例，用第二份设置）：录制条上是失败，「放弃」第一次只是变成「确认放弃」；「换个位置重试…」里取消回到失败状态；松手之后再重试，存到指定的位置、开播放器\n");
    // 这一步和 [12c] 要程序退出，所以放在最后；上一步已经让第一个实例退出了，这里换成一个新起的。下面的辅助函数都是按
    // 引用捕获 processId、main、status 的，换掉这三个变量它们就都指着新的
    // 制造「挪不动」：视频先写进 %TEMP%\xre*.tmp，保存目录也在 %TEMP% 里（同一个盘）时，挪文件就是改个名、要删掉源文件。
    // 录制期间测试握着这个临时文件的句柄（允许读写共享，不然 ffmpeg 正写着它、占不住；不共享删除），停下之后程序就挪不动。
    // 保存目录在别的盘上时挪文件是复制，读源文件不受这个句柄影响——所以第一个实例那一套目录不能用
    DeleteFileW(retryVideoPath.c_str());
    for (const std::wstring& name : listMp4s(outputDir2)) DeleteFileW((outputDir2 + L"\\" + name).c_str());
    CreateDirectoryW(outputDir2.c_str(), nullptr);
    writeSettings(settingsPath2, outputDir2);
    process = launch(exePath, settingsPath2);
    if (!process.hProcess) {
        CHECK(false);
        return finish(1);
    }
    processId = process.dwProcessId;
    main = nullptr;
    status = nullptr;
    CHECK(waitUntil(15000, [&] {
        main = findTopWindow(processId, app::kWindowClass);
        return main != nullptr;
    }));
    if (!main) return finish(1);
    // 窗口先建出来，状态行随后才写上「就绪」
    CHECK(waitUntil(5000, [&] {
        status = findStaticText(main, L"就绪");
        return status != nullptr;
    }));
    if (!status) return finish(1);
    Sleep(300);
    {
        const auto player = [&] { return findTopWindow(processId, L"xrec_Player"); };
        const auto videoFailedHud = [&] { return hud() && textOf(hud()) == L"视频保存失败（详见日志）"; };
        // 视频热键 → 点靶子 → ▶ → 倒计时 → 录一小段
        const auto recordVideo = [&] {
            PostMessageW(main, WM_HOTKEY, app::kVideoHotkeyId, 0);
            CHECK(waitUntil(5000, [&] { return overlay() != nullptr; }));
            clickOverlay(targetX + 60, targetY + 60);
            CHECK(waitUntil(5000, [&] { return control() != nullptr; }));
            clickStart();
            recordingStarted();
        };
        // 录制期间占住这一段的临时文件：before 是录制开始之前临时目录里已有的 xre*.tmp，之后新出现的那个就是这一段的。
        // 编码器要几百毫秒才打开（录制条出来之后才开始建），所以最多等 2 秒。占不住返回无效句柄（调用方跳过），*error 是
        // 最后一次 CreateFileW 的错误码（一直没出现新的临时文件时是 0）
        const auto lockRecordingShared = [&](const std::vector<std::wstring>& before, DWORD* error) {
            *error = 0;
            for (int attempt = 0; attempt < 40; ++attempt) {
                for (const std::wstring& path : tempRecordings()) {
                    if (std::find(before.begin(), before.end(), path) != before.end()) continue;
                    const HANDLE lock = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                                    nullptr, OPEN_EXISTING, 0, nullptr);
                    if (lock != INVALID_HANDLE_VALUE) return lock;
                    *error = GetLastError();
                }
                Sleep(50);
            }
            return INVALID_HANDLE_VALUE;
        };
        // 没占住的那一段照常存好、开播放器：把它关掉，让后面的步骤能继续。savedThere 数着有几段存进了保存目录
        int savedThere = 0;
        const auto closeSavedPlayer = [&] {
            CHECK(waitUntil(30000, [&] { return textOf(status) == L"已保存。"; }));
            HWND saved = nullptr;
            CHECK(waitUntil(10000, [&] { return (saved = player()) != nullptr && IsWindowVisible(saved); }));
            if (saved) PostMessageW(saved, WM_KEYDOWN, VK_ESCAPE, 0);
            CHECK(waitUntil(5000, [&] { return player() == nullptr; }));
            CHECK(waitUntil(3000, [&] { return !!IsWindowVisible(main); }));
            ++savedThere;
        };
        const int tempBeforeStep = tempRecordingCount();
        {
            const std::vector<std::wstring> before = tempRecordings();
            recordVideo();
            DWORD lockError = 0;
            HANDLE lock = lockRecordingShared(before, &lockError);
            // 临时文件在编码器开始打开时就有了，抓帧的线程要等它打开（几百毫秒）才开始：停得太早一帧都录不到
            Sleep(1200);
            requestStop();
            if (lock == INVALID_HANDLE_VALUE) {
                std::printf("    SKIP: 录制期间占不住临时文件（错误 %lu），这一段跳过\n", lockError);
                closeSavedPlayer();
            } else if (canExclude) {
                // 停下之后挪不动：进失败状态。临时文件留着，保存目录里没有文件
                CHECK(waitUntil(10000, videoFailedHud));
                CHECK(waitUntil(3000, [&] { return textOf(status) == L"视频保存失败，可以换个位置重试。"; }));
                CHECK_EQ(tempRecordingCount(), tempBeforeStep + 1);
                CHECK_EQ(listMp4s(outputDir2).size(), (size_t)0);
                Sleep(300);
                shootAround(L"hud-video-failed", hud(), 16);
                // 「放弃」第一次只是变成「确认放弃」：还在失败状态，临时文件还在
                send(hud(), WM_COMMAND, app::CmdHudDiscard, 0);
                Sleep(300);
                CHECK(videoFailedHud());
                CHECK_EQ(tempRecordingCount(), tempBeforeStep + 1);
                // 「换个位置重试…」：另存为重新打开（录制条上是「请选择新的保存位置…」）。在里面取消 → 回到失败状态
                send(hud(), WM_COMMAND, app::CmdHudRetry, 0);
                CHECK(waitUntil(10000, saveDialogOpen));
                CHECK(textOf(hud()) == L"请选择新的保存位置…");
                cancelSaveDialog();
                CHECK(waitUntil(5000, [&] { return videoFailedHud() && !dialogOpen(); }));
                CHECK(waitUntil(3000, [&] { return textOf(status) == L"视频保存失败，可以换个位置重试。"; }));
                CHECK_EQ(tempRecordingCount(), tempBeforeStep + 1);
                // 真的放弃：连点两次。程序要删掉这个临时文件，先松手
                CloseHandle(lock);
                lock = INVALID_HANDLE_VALUE;
                send(hud(), WM_COMMAND, app::CmdHudDiscard, 0);
                Sleep(300);
                send(hud(), WM_COMMAND, app::CmdHudDiscard, 0);
                CHECK(waitUntil(5000, [&] { return hud() == nullptr; }));
                CHECK(discarded());
                CHECK(tempRecordingCount() == tempBeforeStep);
                CHECK(waitUntil(3000, [&] { return !!IsWindowVisible(main); }));
                expectEnabled(true, false, false);  // 这个实例还没有「上一次的文件」
            } else {
                // 没有录制条：失败状态在界面上没有按钮可点，程序用对话框问「再试还是放弃」。选「放弃这次录制」
                HWND prompt = waitForRetryPrompt();
                CloseHandle(lock);
                lock = INVALID_HANDLE_VALUE;
                if (prompt) {
                    Sleep(300);  // 对话框先建出来，里面的内容随后才画
                    shootWindow(L"dialog-video-retry", prompt);
                }
                CHECK(clickDialogButton(prompt, L"放弃这次录制"));
                CHECK(waitUntil(5000, [&] { return !dialogOpen(); }));
                CHECK(discarded());
                CHECK(tempRecordingCount() == tempBeforeStep);
                CHECK(waitUntil(3000, [&] { return !!IsWindowVisible(main); }));
            }
            if (lock != INVALID_HANDLE_VALUE) CloseHandle(lock);
        }
        {
            const std::vector<std::wstring> before = tempRecordings();
            recordVideo();
            DWORD lockError = 0;
            HANDLE lock = lockRecordingShared(before, &lockError);
            // 临时文件在编码器开始打开时就有了，抓帧的线程要等它打开（几百毫秒）才开始：停得太早一帧都录不到
            Sleep(1200);
            requestStop();
            if (lock == INVALID_HANDLE_VALUE) {
                std::printf("    SKIP: 录制期间占不住临时文件（错误 %lu），这一段跳过\n", lockError);
                closeSavedPlayer();
            } else {
                HWND prompt = nullptr;
                if (canExclude) {
                    CHECK(waitUntil(10000, videoFailedHud));
                } else {
                    prompt = waitForRetryPrompt();
                }
                CloseHandle(lock);  // 重试要挪得动：先松手
                lock = INVALID_HANDLE_VALUE;
                if (canExclude) {
                    send(hud(), WM_COMMAND, app::CmdHudRetry, 0);
                } else {
                    CHECK(clickDialogButton(prompt, L"换个位置重试…"));
                }
                CHECK(waitUntil(10000, saveDialogOpen));
                CHECK(saveAs(retryVideoPath));  // 存到 out.gif 旁边（在别的盘上：这次是复制）
                HWND window = nullptr;
                CHECK(waitUntil(10000, [&] { return (window = player()) != nullptr && IsWindowVisible(window); }));
                if (window) {
                    CHECK(contains(textOf(GetDlgItem(window, preview::InfoPath)), fileNameOf(retryVideoPath).c_str()));
                }
                CHECK(mp4StartsWithFtyp(retryVideoPath));
                CHECK(tempRecordingCount() == tempBeforeStep);
                CHECK(hud() == nullptr);
                CHECK(!dialogOpen());
                CHECK(waitUntil(3000, [&] { return textOf(status) == L"已保存。"; }));
                if (window) PostMessageW(window, WM_KEYDOWN, VK_ESCAPE, 0);
                CHECK(waitUntil(5000, [&] { return player() == nullptr; }));
                CHECK(waitUntil(3000, [&] { return !!IsWindowVisible(main); }));
                expectEnabled(true, false, true);
            }
            if (lock != INVALID_HANDLE_VALUE) CloseHandle(lock);
        }
        CHECK_EQ(listMp4s(outputDir2).size(), (size_t)savedThere);  // 失败的那一段没存进去；重试的那一段存到了别处
    }

    std::printf("[12c] 录制中退出：确认后丢弃这一段，程序退出\n");
    // 第二实例在 [12b] 启动时 sweepStaleTempFiles() 会清掉刚好满一天的旧 xre*.tmp，不能沿用第一实例 [5] 的 tempBefore
    const int tempBeforeQuit = tempRecordingCount();
    openSelector();
    dragRegion(120, 150, 300, 200);
    clickStart();
    recordingStarted();
    Sleep(600);
    PostMessageW(main, WM_COMMAND, app::CmdTrayExit, 0);
    {
        HWND prompt = nullptr;
        CHECK(waitUntil(5000, [&] {
            prompt = findTopWindow(processId, L"#32770", main);
            // 「继续录制」这个按钮只在「录制中退出」的确认框上有
            return prompt && dialogButton(prompt, L"继续录制");
        }));
        if (prompt) {
            Sleep(300);  // 对话框先建出来，里面的内容随后才画
            shootWindow(L"dialog-quit-while-recording", prompt);
            // 「放弃并退出」
            CHECK(clickDialogButton(prompt, L"放弃并退出"));
        }
    }
    CHECK(waitUntil(10000, [&] { return WaitForSingleObject(process.hProcess, 0) == WAIT_OBJECT_0; }));
    DWORD exitCode = 1;
    GetExitCodeProcess(process.hProcess, &exitCode);
    CHECK(exitCode == 0);
    CHECK_EQ(listGifs(outputDir).size(), (size_t)2);  // 这一段被丢弃了
    CHECK(tempRecordingCount() == tempBeforeQuit);
    if (target) DestroyWindow(target);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    process = {};

    // ---- 白板端到端测试使用第三个实例，输出和设置分别放在 outputDir2 和 settingsPath2 ----
    DeleteFileW(boardPngPath.c_str());
    for (const std::wstring& name : listGifs(outputDir2)) DeleteFileW((outputDir2 + L"\\" + name).c_str());
    for (const std::wstring& name : listMp4s(outputDir2)) DeleteFileW((outputDir2 + L"\\" + name).c_str());
    CreateDirectoryW(outputDir2.c_str(), nullptr);
    writeSettings(settingsPath2, outputDir2);
    process = launch(exePath, settingsPath2);
    if (!process.hProcess) {
        CHECK(false);
        return finish(1);
    }
    processId = process.dwProcessId;
    main = nullptr;
    status = nullptr;
    CHECK(waitUntil(15000, [&] {
        main = findTopWindow(processId, app::kWindowClass);
        return main != nullptr;
    }));
    if (!main) return finish(1);
    CHECK(waitUntil(5000, [&] {
        status = findStaticText(main, L"就绪");
        return status != nullptr;
    }));
    // 收主窗口进托盘：一来贴近常驻托盘按热键开白板的真实用法，二来主窗口绝不挡住下面的白靶子
    send(main, WM_CLOSE, 0, 0);
    CHECK(waitUntil(3000, [&] { return !IsWindowVisible(main); }));

    std::printf("[12d] 主窗口收在托盘时录视频：播放器出来时、再按热键时，主窗口原来的位置上没有被画上空框；关掉播放器主窗口也不回来\n");
    {
        // 主窗口收进托盘后，用热键录制视频，播放器弹出时主窗口应保持隐藏。
        // 需要检查原位置是否留下只有标题栏、无法点击的空框。
        // 空框可能在 IsWindowVisible 返回假且主窗口没有收到显示事件时出现。
        // 在隐藏的主窗口上调用 SetWindowDisplayAffinity 后，显示从属窗口可能触发这种残影。
        // 分别在播放器弹出和再次打开选区器时检查，因为重新显示主窗口可能清掉残影。
        //
        // 做法：把主窗口挪到主屏工作区右边（播放器开在中间，盖不住它），底下垫一块蓝色的不置顶靶子，抓屏看
        // 那一块是不是还是靶子的颜色——播放器出来时看一次，关掉播放器、再按一次热键、选区器出来时再看一次。
        // 要看得出空框，有两个前提，都要真的动一下鼠标（只在 realKeysAllowed() 放行——用户 30 秒内没碰
        // 键鼠——时做，否则后面的像素核对跳过）：
        // 一、靶子得露在最前面。ui_smoke 是后台进程，它显示的靶子排在别的前台窗口后面（比如用户正开着一个
        //     最大化窗口），所以先在一个一次性的置顶小窗口上点一下——自己成了「最后一次输入的接收者」，才有
        //     权限把靶子放到前台。要用靶子的固定颜色做参照，播放器获得前台时，
        //     下层应用可能因失去焦点而重绘，直接与先前的桌面截图比较会产生误差。
        // 二、播放器也要显示在前台。若 SetForegroundWindow 失败，其他窗口可能同时挡住播放器
        //     和空框，抓屏时就会漏检。用户点击录制条上的「结束」时，程序可获得前台。
        //     测试在录制条左侧的状态文字上点击一次，避开按钮，
        //     使程序线程成为最近一次输入的接收者。
        // 空框不是窗口，挡不住 WindowFromPoint：靶子露着、播放器露着，都用「那一点上最上面是谁」来看
        RECT home = {};
        GetWindowRect(main, &home);
        MONITORINFO primary = {};
        primary.cbSize = sizeof(primary);
        GetMonitorInfoW(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), &primary);
        const int mainWidth = home.right - home.left;
        const int mainHeight = home.bottom - home.top;
        SetWindowPos(main, nullptr, primary.rcWork.right - mainWidth - 24, primary.rcWork.top + 60, 0, 0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        Sleep(100);
        RECT ghost = {};
        GetWindowRect(main, &ghost);
        HANDLE padThread = nullptr;
        HWND pad = openPad(ghost.left - 24, ghost.top - 24, mainWidth + 48, mainHeight + 48, padThread);
        CHECK(pad != nullptr);
        const auto userQuiet = [&] { return idleMilliseconds() >= 2000; };  // 像素核对前等画面稳（自己点的那两下也是输入）
        const auto realInputOk = [&] { return realKeysAllowed(); };  // 真点击前的守卫（用户 30 秒内没碰键鼠）
        // 屏幕上 at 这一点最上面是不是 window 自己或者它里面的控件
        const auto onTopAt = [&](POINT at, HWND window) {
            const HWND hit = WindowFromPoint(at);
            return window && (hit == window || IsChild(window, hit));
        };
        // 在 at 这一点上真的点一下左键（调用方先确认过那一点上是自己的窗口）。点完把指针送回原处
        const auto clickAt = [&](POINT at) {
            POINT saved = {};
            GetCursorPos(&saved);
            SetCursorPos(at.x, at.y);
            Sleep(60);
            INPUT down = {};
            down.type = INPUT_MOUSE;
            down.mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
            inject(&down, 1);
            Sleep(60);
            INPUT up = {};
            up.type = INPUT_MOUSE;
            up.mi.dwFlags = MOUSEEVENTF_LEFTUP;
            inject(&up, 1);
            Sleep(200);
            movePointerTo(saved.x, saved.y);
            Sleep(250);
        };
        // 靶子露在那一块的最上面（没被别的窗口挡着）
        const auto padOnTop = [&] {
            return pad && onTopAt(POINT{ghost.left + 20, ghost.top + 20}, pad) &&
                   onTopAt(POINT{ghost.left - 18, ghost.top - 18}, pad);
        };
        // 把靶子放到前台：先在一个一次性的置顶小窗口（主屏工作区左下角）上点一下。真点击，realInputOk
        // 不放行（用户在用电脑）时不做
        if (pad && realInputOk()) {
            const HWND helper = createTargetWindow(primary.rcWork.left + 200, primary.rcWork.bottom - 200, 80, 40);
            if (helper) {
                ShowWindow(helper, SW_SHOWNOACTIVATE);
                UpdateWindow(helper);
                Sleep(150);
                RECT helperRect = {};
                GetWindowRect(helper, &helperRect);
                const POINT helperCentre = {(helperRect.left + helperRect.right) / 2,
                                           (helperRect.top + helperRect.bottom) / 2};
                if (onTopAt(helperCentre, helper)) {
                    clickAt(helperCentre);
                    SetForegroundWindow(pad);
                    SetWindowPos(pad, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
                    Sleep(200);
                }
                DestroyWindow(helper);
            }
        }
        std::printf("    蓝靶子%s\n", padOnTop() ? "在前台" : "没能放到前台（像素核对会跳过）");

        // 那一块里不是靶子颜色的像素占多少。padShown：这之前（没有东西盖在靶子上面的时候）靶子露在最前面；
        // top 是核对这一刻该压在那一块最上面的窗口——播放器开着时是靶子自己，选区器开着时是它的遮罩
        // （遮罩变暗时那一块和取参照的靶子边上一边暗，不影响）
        const auto checkAgainstPad = [&](const char* when, HWND top, bool padShown) {
            if (!pad || !padShown || !top || !onTopAt(POINT{ghost.left + 20, ghost.top + 20}, top)) {
                std::printf("    SKIP: 蓝靶子被别的窗口挡住了，%s 的像素核对跳过\n", when);
                return;
            }
            if (!waitUntil(3000, userQuiet)) {  // 自己点那两下也算键鼠输入，等它过去
                std::printf("    SKIP: 2 秒内有键鼠活动，%s 的像素核对跳过\n", when);
                return;
            }
            const double off = offColourFraction(ghost, POINT{ghost.left - 18, ghost.top - 18});
            std::printf("    %s：主窗口原来那一块里不是靶子颜色的像素占 %.4f\n", when, off);
            CHECK(off >= 0.0 && off < 0.004);  // 有空框时是 0.9 上下（整块都是白底加浅灰标题栏）
        };

        PostMessageW(main, WM_HOTKEY, app::kVideoHotkeyId, 0);
        CHECK(waitUntil(5000, [&] { return overlay() != nullptr; }));
        dragRegion(600, 300, 320, 240);
        clickStart();
        recordingStarted();
        Sleep(800);
        // 像用户那样在录制条左边的状态文字上（不是按钮）点一下，让程序的播放器拿得到前台。
        // 真点击，realInputOk 不放行（用户在用电脑）、或者录制条被挡着时不点，播放器多半被挡着，
        // 下面的像素核对会跳过
        const HWND bar = hud();
        if (bar && realInputOk()) {
            RECT barRect = {};
            GetWindowRect(bar, &barRect);
            const UINT dpi = GetDpiForWindow(bar);
            const POINT onText = {barRect.left + MulDiv(40, (int)dpi, 96), barRect.top + MulDiv(22, (int)dpi, 96)};
            if (onTopAt(onText, bar)) clickAt(onText);
        }
        requestStop();
        HWND playerWindow = nullptr;
        CHECK(waitUntil(10000, [&] {
            return (playerWindow = findTopWindow(processId, L"xrec_Player")) != nullptr && IsWindowVisible(playerWindow);
        }));
        Sleep(700);  // 等播放器画完、放稳
        RECT playerRect = {};
        if (playerWindow) GetWindowRect(playerWindow, &playerRect);
        CHECK(playerRect.right <= ghost.left || playerRect.left >= ghost.right ||  // 播放器不压着要核对的那一块
              playerRect.bottom <= ghost.top || playerRect.top >= ghost.bottom);
        const POINT playerCentre = {(playerRect.left + playerRect.right) / 2, (playerRect.top + playerRect.bottom) / 2};
        if (!onTopAt(playerCentre, playerWindow)) {
            std::printf("    SKIP: 播放器被别的窗口挡着（没拿到前台），播放器开着 的像素核对跳过\n");
        } else {
            checkAgainstPad("播放器开着", pad, padOnTop());
        }
        CHECK(!IsWindowVisible(main));  // 主窗口是用户自己收起的：播放器开着它不回来
        if (playerWindow) PostMessageW(playerWindow, WM_CLOSE, 0, 0);
        CHECK(waitUntil(5000, [&] { return findTopWindow(processId, L"xrec_Player") == nullptr; }));
        Sleep(500);
        CHECK(waitUntil(1000, [&] { return !!IsWindowEnabled(GetDlgItem(main, app::CmdSelectAndRecord)); }));
        CHECK(!IsWindowVisible(main));  // 关掉播放器它也不回来，要用户自己从托盘打开

        // 再按一次热键：录过一次之后，选区器一出来主窗口原来的位置上也不该有空框。选区器的遮罩盖在靶子上面，
        // 但它起初是透明的（屏幕不变暗），抓屏看得穿。靶子露没露要在遮罩出来之前看
        const bool padShownBeforeSelector = padOnTop();
        PostMessageW(main, WM_HOTKEY, app::kVideoHotkeyId, 0);
        CHECK(waitUntil(5000, [&] { return overlay() != nullptr; }));
        Sleep(500);
        checkAgainstPad("选区器开着", overlay(), padShownBeforeSelector);
        pressEscape();
        CHECK(waitUntil(3000, [&] { return !IsWindowVisible(main); }));  // 从托盘按热键又取消：主窗口照旧藏着

        closePad(pad, padThread);
        SetWindowPos(main, nullptr, home.left, home.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }

    // 不置顶的白靶子放在主屏 (160, 260) 400×300：在工具条默认位置（左上角 (16, 16)，96 DPI 底边 y=109，
    // 168 DPI 底边 y=191，挪 (+60, +40) 后底边 y=231）下面，互不重叠
    const int kBackdropX = 160;
    const int kBackdropY = 260;
    const int kBackdropWidth = 400;
    const int kBackdropHeight = 300;
    backdrop = createBackdropWindow(kBackdropX, kBackdropY, kBackdropWidth, kBackdropHeight);
    CHECK(backdrop != nullptr);
    if (backdrop) {
        ShowWindow(backdrop, SW_SHOWNOACTIVATE);
        UpdateWindow(backdrop);
        SetWindowPos(backdrop, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        Sleep(150);
    }
    const auto backdropClear = [&] {
        return backdrop &&
               WindowFromPoint(POINT{kBackdropX + kBackdropWidth / 2, kBackdropY + kBackdropHeight / 2}) == backdrop;
    };
    const auto canvas = [&] { return findTopWindow(processId, L"xrec_Board"); };
    const auto bar = [&] { return findTopWindow(processId, L"xrec_BoardBar"); };
    // createBar 先建出隐藏在工作区左上角 0×0 的窗口，后才排版、SetWindowPos 到位并 ShowWindow：
    // 必须等到 IsWindowVisible(bar()) 才算真正开完，否则会读到还没挪到位的初始位置
    const auto boardReady = [&] {
        const HWND b = bar();
        return canvas() != nullptr && b != nullptr && IsWindowVisible(b);
    };
    const auto pressBoard = [&] { PostMessageW(main, WM_HOTKEY, app::kBoardHotkeyId, 0); };
    const auto settings2Has = [&](const wchar_t* part) { return contains(readTextFile(settingsPath2), part); };
    // 用户的鼠标万一停在副屏上，工具条会开在副屏：把它挪到主屏左上角（不发 WM_EXITSIZEMOVE，不写设置），
    // 后面「存成 PNG」截的才是白靶子所在的主屏
    const auto ensureBarOnPrimary = [&] {
        const HWND b = bar();
        if (!b) return;
        const HMONITOR primary = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
        if (MonitorFromWindow(b, MONITOR_DEFAULTTONEAREST) != primary) {
            SetWindowPos(b, nullptr, 16, 16, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            Sleep(150);
        }
    };
    // 按住 Ctrl（realKeysAllowed() 放行才按：用户 30 秒内没碰键鼠；连着的几步不重等）在主屏
    // (x1, y1) -> (x2, y2) 画一条线，再松开 Ctrl。没放行（用户在用电脑）时返回 false（调用方 SKIP，不按键盘）
    const auto drawBoardLine = [&](int x1, int y1, int x2, int y2) -> bool {
        const HWND b = canvas();
        if (!b) return false;
        if (!holdModifier(b)) return false;
        const int cx1 = originX + x1;
        const int cy1 = originY + y1;
        const int cx2 = originX + x2;
        const int cy2 = originY + y2;
        PostMessageW(b, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(cx1, cy1));
        PostMessageW(b, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM((cx1 + cx2) / 2, (cy1 + cy2) / 2));
        PostMessageW(b, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(cx2, cy2));
        PostMessageW(b, WM_LBUTTONUP, 0, MAKELPARAM(cx2, cy2));
        Sleep(150);  // 等 12 毫秒重画定时器把这一笔贴上画布
        releaseModifier();
        waitUntil(1000, [&] { return (GetWindowLongPtrW(b, GWL_EXSTYLE) & WS_EX_TRANSPARENT) != 0; });
        return true;
    };
    // 同时按住 Ctrl 绘图和 Shift 约束形状，从主屏的 (x1, y1) 向 (+dx, +dy) 拖出矩形。
    // 落下来的是正方形。realKeysAllowed() 不放行（用户 30 秒内碰过键鼠）、或画布没响应 Ctrl 时返回 false（调用方 SKIP）
    const auto drawBoardConstrainedSquare = [&](int x1, int y1, int dx, int dy) -> bool {
        const HWND b = canvas();
        if (!b) return false;
        if (!holdModifier(b)) return false;             // 先按住 Ctrl（画图按键；里面问过 realKeysAllowed）
        if (!pressShift()) { releaseModifier(); return false; }  // 再按住 Shift（约束键）
        Sleep(80);  // 等程序线程把注入的 Shift 记进键状态，后面投过去的鼠标消息才吸得住
        const int cx1 = originX + x1;
        const int cy1 = originY + y1;
        const int cx2 = cx1 + dx;
        const int cy2 = cy1 + dy;
        PostMessageW(b, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(cx1, cy1));
        PostMessageW(b, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM((cx1 + cx2) / 2, cy2));
        PostMessageW(b, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(cx2, cy2));
        PostMessageW(b, WM_LBUTTONUP, 0, MAKELPARAM(cx2, cy2));
        Sleep(150);  // 等 12 毫秒重画定时器把这一笔贴上画布
        releaseShift();
        releaseModifier();
        waitUntil(1000, [&] { return (GetWindowLongPtrW(b, GWL_EXSTYLE) & WS_EX_TRANSPARENT) != 0; });
        return true;
    };

    std::printf("[13] 白板开合、按住 Ctrl 画一笔、录成 GIF 核对画的东西录进去了\n");
    {
        if (backdrop) SetWindowPos(backdrop, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        Sleep(100);
        const bool clear = backdropClear();
        if (!clear) std::printf("    SKIP: 白靶子被别的窗口挡住了，[13] 的像素核对跳过\n");
        pressBoard();
        CHECK(waitUntil(5000, boardReady));
        if (canvas()) {
            // 刚打开没人按住 Ctrl：画布必须是点穿的，且单独开白板时画布与工具条均不排除抓屏
            CHECK((GetWindowLongPtrW(canvas(), GWL_EXSTYLE) & WS_EX_TRANSPARENT) != 0);
            CHECK_EQ(displayAffinityOf(canvas()), (DWORD)WDA_NONE);
        }
        CHECK_EQ(displayAffinityOf(bar()), (DWORD)WDA_NONE);
        ensureBarOnPrimary();
        const bool drawn = drawBoardLine(kBackdropX + 40, kBackdropY + 150, kBackdropX + 360, kBackdropY + 150);
        if (!drawn) {
            std::printf("    SKIP: 用户 30 秒内碰过键鼠（或画布未响应 Ctrl），[13] 的画笔像素核对跳过\n");
        } else if (clear) {
            // 默认颜色是红 RGB(229, 72, 77)：屏幕上这一笔应该看得见
            CHECK(screenPixelIs(kBackdropX + 200, kBackdropY + 150, 229, 72, 77, 16));
        }
        if (drawn && clear) {
            // 按住 Ctrl 向上滚动一格，刚画的线宽从 6 变为 8。反向滚动一格后恢复为 6。
            // 刚才按放 Ctrl 的那两下是测试自己注入的：realKeysAllowed 只把用户碰的记进账，不用再等空闲
            // （用户这中间一碰键鼠，holdModifier 就不放行了）
            const int columnX = kBackdropX + 200, lineY = kBackdropY + 150;
            const int thin = screenColumnCount(columnX, lineY - 40, 80, 229, 72, 77, 16);
            // 画线刚松开 Ctrl，紧接着再按会触发桌面上的双击 Ctrl 找鼠标，白底和红线一起变暗。
            // 错开两次按键，等完由 holdModifier 重新检查用户是否仍空闲。
            Sleep(650);
            if (holdModifier(canvas())) {
                PostMessageW(canvas(), WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), 0);
                Sleep(150);
                const int thick = screenColumnCount(columnX, lineY - 40, 80, 229, 72, 77, 16);
                std::printf("    wheel: red pixels in the column %d -> %d\n", thin, thick);
                // 6 → 8 的增量按画线所在那块屏的 DPI 放大（168 DPI 是 3、192 DPI 是 4），再留 1 像素给抗锯齿。
                // 别用画布的 GetDpiForWindow：画布横跨两块屏，给的是面积大的那一块的 DPI，笔画按落笔那一块算
                const UINT wheelDpi = GetDpiForWindow(backdrop) ? GetDpiForWindow(backdrop) : 96;
                CHECK(thick > thin && thick - thin <= MulDiv(8, (int)wheelDpi, 96) - MulDiv(6, (int)wheelDpi, 96) + 1);
                PostMessageW(canvas(), WM_MOUSEWHEEL, MAKEWPARAM(0, (WORD)(-(short)WHEEL_DELTA)), 0);
                Sleep(150);
                releaseModifier();
                waitUntil(1000, [&] { return (GetWindowLongPtrW(canvas(), GWL_EXSTYLE) & WS_EX_TRANSPARENT) != 0; });
                CHECK_EQ(screenColumnCount(columnX, lineY - 40, 80, 229, 72, 77, 16), thin);
            } else {
                std::printf("    SKIP: 用户 30 秒内碰过键鼠，滚轮调粗细的核对跳过\n");
            }
        }
        // 验证 Shift 约束和撤销、重做。选中矩形工具（第 3 号），按住 Ctrl 画图，同时按住 Shift
        // 拖一个横竖不等长的框——落下来是正方形；点「撤销」（第 9 号）它消失，「重做」（第 10 号）回来。
        // 核完点「随手画」（第 0 号）把工具切回去，后面录 GIF、[13c] 画线照旧。要 realKeysAllowed() 放行
        if (drawn && clear) {
            Sleep(300);  // 上一段刚按放过 Ctrl：只要用户这中间没碰键鼠，realKeysAllowed 照旧放行
            const HWND boardBar = bar();
            const POINT rectBtn = barButtonCentre(boardBar, 3);   // 矩形
            postClick(boardBar, rectBtn.x, rectBtn.y);
            Sleep(100);
            // 拖 (kBackdropX + 40, kBackdropY + 180) 起 +90、+40：不成比例；约束成正方形 90 × 90。
            // 量的那块窗口留了余量，不把 [13] 那条横线（y = kBackdropY + 150）量进去
            const bool drewSquare = drawBoardConstrainedSquare(kBackdropX + 40, kBackdropY + 180, 90, 40);
            RECT square = {};
            if (drewSquare) {
                Sleep(150);
                square = screenColourBounds(kBackdropX + 20, kBackdropY + 160, 180, 140, 229, 72, 77, 40);
            }
            if (drewSquare && square.right > square.left) {
                const int w = square.right - square.left;
                const int h = square.bottom - square.top;
                std::printf("    shift square: %d × %d\n", w, h);
                CHECK(std::abs(w - h) <= 4);  // 正方形（吸附过的；不吸附是 90 × 40）
                CHECK(w > 92);                // 90 的边加线宽，不是没画上
                // 撤销（第 9 号）：方块消失；重做（第 10 号）：回来
                const POINT undoBtn = barButtonCentre(boardBar, 9);
                postClick(boardBar, undoBtn.x, undoBtn.y);
                CHECK(waitUntil(3000, [&] {
                    const RECT r = screenColourBounds(kBackdropX + 20, kBackdropY + 160, 180, 140, 229, 72, 77, 40);
                    return r.right <= r.left;
                }));
                const POINT redoBtn = barButtonCentre(boardBar, 10);
                postClick(boardBar, redoBtn.x, redoBtn.y);
                CHECK(waitUntil(3000, [&] {
                    const RECT r = screenColourBounds(kBackdropX + 20, kBackdropY + 160, 180, 140, 229, 72, 77, 40);
                    return r.right > r.left && std::abs((r.right - r.left) - (r.bottom - r.top)) <= 4;
                }));
            } else if (drewSquare) {
                std::printf("    SKIP: 正方形没量到（被挡住），Shift 约束与撤销 / 重做的核对跳过\n");
            } else {
                std::printf("    SKIP: 用户 30 秒内碰过键鼠（或画布未响应 Ctrl），Shift 约束与撤销 / 重做的核对跳过\n");
            }
            // 工具切回随手画（第 0 号），后面照旧
            const POINT freeBtn = barButtonCentre(boardBar, 0);
            postClick(boardBar, freeBtn.x, freeBtn.y);
            Sleep(100);
        }
        // 白板开着的时候录这一块成 GIF
        openSelector();
        if (clear) {
            clickOverlay(kBackdropX + kBackdropWidth / 2, kBackdropY + kBackdropHeight / 2);
            CHECK(waitUntil(5000, [&] { return startButton() != nullptr && !controlText().empty(); }));
            CHECK(controlText() == L"400 × 300");
        } else {
            dragRegion(kBackdropX, kBackdropY, kBackdropWidth, kBackdropHeight);
        }
        clickStart();
        recordingStarted();
        if (expectExcludedInRecording) {
            CHECK_EQ(displayAffinityOf(bar()), 0x11u);
            CHECK_EQ(displayAffinityOf(canvas()), (DWORD)WDA_NONE);
        }
        Sleep(800);
        requestStop();
        CHECK(waitUntil(30000, [&] { return preview() != nullptr; }));
        CHECK_EQ(displayAffinityOf(bar()), (DWORD)WDA_NONE);
        CHECK_EQ(displayAffinityOf(main), (DWORD)WDA_NONE);
        CHECK_EQ(displayAffinityOf(preview()), (DWORD)WDA_NONE);
        const std::vector<std::wstring> gifs = listGifs(outputDir2);
        CHECK_EQ(gifs.size(), (size_t)1);
        if (!gifs.empty()) {
            const WicImage img = wicDecode(outputDir2 + L"\\" + gifs[0]);
            CHECK_EQ(img.width, (UINT)kBackdropWidth);
            CHECK_EQ(img.height, (UINT)kBackdropHeight);
            if (drawn && clear) {
                const int redPixels = countColour(img, 229, 72, 77, 24);
                std::printf("    GIF red pixels: %d\n", redPixels);
                CHECK(redPixels >= 200);
            }
        }
        // 关预览窗、热键关白板：两个白板窗口都要没了
        if (preview()) PostMessageW(preview(), WM_KEYDOWN, VK_ESCAPE, 0);
        CHECK(waitUntil(5000, [&] { return preview() == nullptr; }));
        pressBoard();
        CHECK(waitUntil(5000, [&] { return canvas() == nullptr && bar() == nullptr; }));
    }

    std::printf("[13b] 带着白板录屏：三层叠放（选区器 / 录制条在工具条上面、工具条在画布上面、画布在预览窗上面），全程画布还在\n");
    {
        pressBoard();
        CHECK(waitUntil(5000, boardReady));
        ensureBarOnPrimary();
        openSelector();
        CHECK(zIndex(overlay()) >= 0 && zIndex(bar()) >= 0 && zIndex(canvas()) >= 0);
        CHECK(zIndex(overlay()) < zIndex(bar()));
        CHECK(zIndex(bar()) < zIndex(canvas()));
        dragRegion(kBackdropX, kBackdropY, kBackdropWidth, kBackdropHeight);
        clickStart();
        recordingStarted();
        if (canExclude) {
            CHECK(zIndex(hud()) >= 0 && zIndex(bar()) >= 0 && zIndex(canvas()) >= 0);
            CHECK(zIndex(hud()) < zIndex(bar()));
            CHECK(zIndex(bar()) < zIndex(canvas()));
        }
        Sleep(700);
        requestStop();
        CHECK(waitUntil(30000, [&] { return preview() != nullptr; }));
        CHECK(canvas() != nullptr && bar() != nullptr);  // 录完了白板还开着
        CHECK(zIndex(canvas()) >= 0 && zIndex(preview()) >= 0);
        CHECK(zIndex(canvas()) < zIndex(preview()));     // 画布是置顶窗口，仍在预览窗前面
        CHECK_EQ(listGifs(outputDir2).size(), (size_t)2);
        if (preview()) PostMessageW(preview(), WM_KEYDOWN, VK_ESCAPE, 0);
        CHECK(waitUntil(5000, [&] { return preview() == nullptr; }));
        // 白板留着开着给 [13c]
    }

    std::printf("[13c] 换颜色、挪工具条写进设置并记住；存成 PNG 走另存为，WIC 读回核对尺寸和那笔绿线\n");
    bool drewGreen = false;
    bool backdropWasClear = false;
    {
        if (backdrop) SetWindowPos(backdrop, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        Sleep(100);
        backdropWasClear = backdropClear();
        if (!backdropWasClear) std::printf("    SKIP: 白靶子被别的窗口挡住了，[13c] 的像素核对跳过\n");
        // 点工具条按钮 17（绿色：board::kColors[2] = RGB(47, 168, 79)）：设置文件马上记下 board_color=2
        CHECK(bar() != nullptr);
        if (bar()) {
            const POINT greenBtn = barButtonCentre(bar(), 17);
            postClick(bar(), greenBtn.x, greenBtn.y);
            CHECK(waitUntil(3000, [&] { return settings2Has(L"board_color=2\n"); }));
            // 挪工具条（+60, +40）并投递 WM_EXITSIZEMOVE：设置文件记下新坐标
            RECT beforeMove = {};
            GetWindowRect(bar(), &beforeMove);
            const int newX = beforeMove.left + 60;
            const int newY = beforeMove.top + 40;
            SetWindowPos(bar(), nullptr, newX, newY, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            PostMessageW(bar(), WM_EXITSIZEMOVE, 0, 0);
            const std::wstring wantX = L"board_x=" + std::to_wstring(newX) + L"\n";
            const std::wstring wantY = L"board_y=" + std::to_wstring(newY) + L"\n";
            CHECK(waitUntil(3000, [&] { return settings2Has(wantX.c_str()) && settings2Has(wantY.c_str()); }));
            // 关白板再开：工具条还在刚挪过去的位置
            pressBoard();
            CHECK(waitUntil(5000, [&] { return canvas() == nullptr && bar() == nullptr; }));
            pressBoard();
            CHECK(waitUntil(5000, boardReady));
            RECT reopened = {};
            if (bar()) GetWindowRect(bar(), &reopened);
            CHECK_EQ(reopened.left, (LONG)newX);
            CHECK_EQ(reopened.top, (LONG)newY);
        }
        // 接着画一笔：颜色应当仍是记住的绿色
        drewGreen = drawBoardLine(kBackdropX + 40, kBackdropY + 150, kBackdropX + 360, kBackdropY + 150);
        if (!drewGreen) {
            std::printf("    SKIP: 用户 30 秒内碰过键鼠（或画布未响应 Ctrl），[13c] 的绿线像素核对跳过\n");
        } else if (backdropWasClear) {
            CHECK(screenPixelIs(kBackdropX + 200, kBackdropY + 150, 47, 168, 79, 16));
        }
        // 点工具条按钮 12（「存成 PNG」）→ 另存为 → 存成 boardPngPath → WIC 读回核对
        if (bar()) {
            CHECK_EQ(displayAffinityOf(bar()), (DWORD)WDA_NONE);
            // 临时把工具条挪到白靶子上方（不发 WM_EXITSIZEMOVE，不改设置），核对截出的 PNG 不含工具条
            RECT savedBarRect = {};
            GetWindowRect(bar(), &savedBarRect);
            bool movedBarOverBackdrop = false;
            bool verifyBarExcludedInPng = false;
            POINT redDotScreen = {};
            if (backdropWasClear) {
                SetWindowPos(bar(), nullptr, kBackdropX + 20, kBackdropY + 10, 0, 0,
                             SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
                movedBarOverBackdrop = true;
                Sleep(150);
                RECT overRect = {};
                GetWindowRect(bar(), &overRect);
                const POINT redBtn = barButtonCentre(bar(), 15);
                redDotScreen.x = overRect.left + redBtn.x;
                redDotScreen.y = overRect.top + redBtn.y;
                if (redDotScreen.x > kBackdropX + 4 && redDotScreen.x < kBackdropX + kBackdropWidth - 4 &&
                    redDotScreen.y > kBackdropY + 4 && redDotScreen.y < kBackdropY + kBackdropHeight - 4 &&
                    abs(redDotScreen.y - (kBackdropY + 150)) > 16) {
                    // 截屏前工具条在屏幕上应当正常可见（非排除态，红点色块 RGB(229, 72, 77) 可截到）
                    verifyBarExcludedInPng = screenPixelIs(redDotScreen.x, redDotScreen.y, 229, 72, 77, 24);
                    CHECK(verifyBarExcludedInPng);
                }
            }
            DeleteFileW(boardPngPath.c_str());
            MONITORINFO mi = {};
            mi.cbSize = sizeof(mi);
            GetMonitorInfoW(MonitorFromWindow(bar(), MONITOR_DEFAULTTONEAREST), &mi);
            const POINT saveBtn = barButtonCentre(bar(), 13);
            postClick(bar(), saveBtn.x, saveBtn.y);
            CHECK(waitUntil(10000, saveDialogOpen));
            // 截屏瞬间完成后工具条立刻恢复 WDA_NONE（另存为开着时已不排除）
            CHECK_EQ(displayAffinityOf(bar()), (DWORD)WDA_NONE);
            CHECK(saveAs(boardPngPath));
            CHECK(waitUntil(5000, [&] {
                return GetFileAttributesW(boardPngPath.c_str()) != INVALID_FILE_ATTRIBUTES;
            }));
            CHECK_EQ(displayAffinityOf(bar()), (DWORD)WDA_NONE);
            if (movedBarOverBackdrop) {
                SetWindowPos(bar(), nullptr, savedBarRect.left, savedBarRect.top, 0, 0,
                             SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
                Sleep(100);
            }
            const WicImage png = wicDecode(boardPngPath);
            CHECK_EQ(png.width, (UINT)(mi.rcMonitor.right - mi.rcMonitor.left));
            CHECK_EQ(png.height, (UINT)(mi.rcMonitor.bottom - mi.rcMonitor.top));
            if (drewGreen && backdropWasClear) {
                CHECK(wicPixelIs(png, kBackdropX + 200 - mi.rcMonitor.left, kBackdropY + 150 - mi.rcMonitor.top, 47,
                                 168, 79, 8));
            }
            if (verifyBarExcludedInPng && g_shotDirectory.empty()) {
                // 同一坐标在 PNG 里应露出底下的纯白靶子，说明工具条在截图瞬间被排除
                CHECK(wicPixelIs(png, redDotScreen.x - mi.rcMonitor.left, redDotScreen.y - mi.rcMonitor.top, 255, 255,
                                 255, 16));
            }
        }
    }

    std::printf("[13d] 白板的「另存为」开着时和三个小窗一个待遇：热键不开选区器、再点保存不叠开、点退出不退出；取消之后恢复正常\n");
    {
        CHECK(bar() != nullptr);
        if (bar()) {
            const POINT saveBtn = barButtonCentre(bar(), 13);
            postClick(bar(), saveBtn.x, saveBtn.y);
            CHECK(waitUntil(10000, saveDialogOpen));
            // 按 GIF 热键：不能开出选区器
            pressHotkey();
            Sleep(600);
            CHECK(overlay() == nullptr);
            // 再点一次保存按钮：不能叠开第二个另存为
            postClick(bar(), saveBtn.x, saveBtn.y);
            Sleep(600);
            CHECK_EQ(topWindows(processId, L"#32770").size(), (size_t)1);
            // 托盘退出：不退出，另存为还开着
            PostMessageW(main, WM_COMMAND, app::CmdTrayExit, 0);
            Sleep(600);
            CHECK(WaitForSingleObject(process.hProcess, 0) == WAIT_TIMEOUT);
            CHECK(saveDialogOpen());
            // 像用户那样取消另存为（cancelSaveDialog 会先触发 userTouched，避免误判成别的程序关的）
            cancelSaveDialog();
            CHECK(waitUntil(5000, [&] { return !dialogOpen(); }));
            // 取消之后恢复正常：白板还在，GIF 热键又能开选区器
            CHECK(canvas() != nullptr && bar() != nullptr);
            openSelector();
            cancelSelector();
        }
    }

    std::printf("[13e] 托盘菜单的「白板」开合（重开后画布干净）\n");
    {
        // 白板现在开着：点托盘菜单的「白板」收掉，再点一次重开
        PostMessageW(main, WM_COMMAND, app::CmdBoardToggle, 0);
        CHECK(waitUntil(5000, [&] { return canvas() == nullptr && bar() == nullptr; }));
        PostMessageW(main, WM_COMMAND, app::CmdBoardToggle, 0);
        CHECK(waitUntil(5000, boardReady));
        if (drewGreen && backdropWasClear) {
            // 重开是干净的画布：[13c] 那笔绿线不该再出现在白靶子上了
            CHECK(screenPixelIs(kBackdropX + 200, kBackdropY + 150, 255, 255, 255, 16));
        }
        // 普通截图保留白板工具条。截两颗色点验证保存结果，与 [13c] 白板自己导出的行为分开核。
        ensureBarOnPrimary();
        SetWindowPos(bar(), nullptr, 160, 160, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        POINT red = barButtonCentre(bar(), 15), green = barButtonCentre(bar(), 17);
        ClientToScreen(bar(), &red);
        ClientToScreen(bar(), &green);
        CHECK(waitUntil(2000, [&] { return screenPixelIs(red.x, red.y, 229, 72, 77, 24); }));
        const auto shot = [&] { return findTopWindow(processId, L"xrec_Shot"); };
        const auto tools = [&] { return findTopWindow(processId, L"xrec_ShotBar"); };
        PostMessageW(main, WM_HOTKEY, app::kShotHotkeyId, 0);
        CHECK(waitUntil(5000, [&] { return shot() && IsWindowVisible(shot()); }));
        if (shot()) {
            const int x = originX + red.x - 24, y = originY + red.y - 24;
            dragOverlay(shot(), x, y, x + green.x - red.x + 48, y + 48);
            CHECK(waitUntil(3000, [&] { return tools() && IsWindowVisible(tools()); }));
            if (tools()) {
                const POINT save = barButtonCentre(tools(), 13);
                postClick(tools(), save.x, save.y);
                CHECK(waitUntil(5000, [&] { return !shot() && listShotPngs(outputDir2).size() == 1; }));
                const auto files = listShotPngs(outputDir2);
                if (files.size() == 1) {
                    const WicImage png = wicDecode(outputDir2 + L"\\" + files[0]);
                    CHECK(wicPixelIs(png, 24, 24, 229, 72, 77, 24));
                    CHECK(wicPixelIs(png, 24 + green.x - red.x, 24, 47, 168, 79, 24));
                }
            }
        }
        // 收起白板再测 [14] 截图，最后再开着白板测退出
        PostMessageW(main, WM_COMMAND, app::CmdBoardToggle, 0);
        CHECK(waitUntil(5000, [&] { return canvas() == nullptr && bar() == nullptr; }));
    }

    std::printf("[14] 定格选区截图：热键触发 xrec_Shot → 选区（放大镜默认关：拖动中不出现）→ 保存 PNG 并用 WIC 核对尺寸 → Esc 取消恢复主窗口 → 勾上「选区时显示放大镜」再截：拖动中放大镜在、松手收起，Esc 取消、点掉勾 → 贴图开在选区的位置上、原大小，再按不多出一张，拖动、缩放、工具条 → 贴图开着再截一块、贴出第二张，第一张还在 → Esc 只关有焦点的 → 拖过缩过的关掉再贴回到原处 → 开着预览窗 / 播放器截图，它留在定格画面里\n");
    {
        const auto shotCanvas = [&] { return findTopWindow(processId, L"xrec_Shot"); };
        const auto shotBar = [&] { return findTopWindow(processId, L"xrec_ShotBar"); };
        const auto pressShot = [&] { PostMessageW(main, WM_HOTKEY, app::kShotHotkeyId, 0); };

        // 显示主窗口，确认截图时它仍可见并能被截入画面，截图完成后仍保持可见。
        PostMessageW(main, app::kMsgActivate, 0, 0);
        CHECK(waitUntil(3000, [&] { return !!IsWindowVisible(main); }));
        for (const std::wstring& name : listShotPngs(outputDir2)) {
            DeleteFileW((outputDir2 + L"\\" + name).c_str());
        }
        // 选区被方向键挪过没有（见下面方向键微调那一段）；没挪的话，贴图开在哪的核对按没挪的位置算
        bool nudged = false;

        pressShot();
        CHECK(waitUntil(5000, [&] { return shotCanvas() != nullptr; }));
        CHECK(!!IsWindowVisible(main));
        if (shotCanvas()) {
            // 拖出 200 × 150 选区（右边界不含）
            const int sx1 = originX + kBackdropX + 20;
            const int sy1 = originY + kBackdropY + 20;
            const int sx2 = sx1 + 200;
            const int sy2 = sy1 + 150;
            // 量线粗用的 DPI（工具条和选区在同一块屏上）：在点「存成 PNG」之前取，存完工具条就没了
            UINT shotDpi = 96;
            bool drewCircle = false;
            bool circleRestored = false;
            // 按 dragOverlay 说明的顺序连续发送拖动选区的消息。
            // 测试设置未指定 shot_lens，放大镜默认关闭，拖动期间也不应显示。
            // 若放大镜已开启，处理最后一条 WM_MOUSEMOVE 时 showLens 会同步调用 ShowWindow。
            // 前三条消息用同步 send，确保检查时已经处理完毕，避免 PostMessage 造成时序误判。
            // 在拖动中再等待 400 毫秒，超过放大镜的 300 毫秒停留时间后复查一次。
            // 开启后的显示行为在后续勾选放大镜的步骤中验证。
            const auto shotLens = [&] { return findTopWindow(processId, L"xrec_ShotLens"); };
            const auto lensShown = [&] {
                const HWND l = shotLens();
                return l != nullptr && !!IsWindowVisible(l);
            };
            send(shotCanvas(), WM_MOUSEMOVE, 0, MAKELPARAM(sx1 - 1, sy1 - 1));
            send(shotCanvas(), WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(sx1, sy1));
            send(shotCanvas(), WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM((sx1 + sx2) / 2, (sy1 + sy2) / 2));
            CHECK(!lensShown());
            Sleep(400);
            CHECK(!lensShown());
            PostMessageW(shotCanvas(), WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(sx2, sy2));
            PostMessageW(shotCanvas(), WM_LBUTTONUP, 0, MAKELPARAM(sx2, sy2));
            CHECK(waitUntil(5000, [&] {
                const HWND b = shotBar();
                return b != nullptr && IsWindowVisible(b);
            }));
            CHECK(!lensShown());  // 默认关：松手之后也不出现
            Sleep(400);
            CHECK(!lensShown());
            if (shotBar()) {
                // 按方向键将选区向右、向下各移动 2 像素。后续贴图位置的预期坐标也要
                // 相应增加 2。按住 Shift 或 Ctrl 时方向键会收缩或扩展选区，程序读取真实键态，因此只在
                // realKeysAllowed() 放行时移动选区。未放行时按原位置核对。
                if (realKeysAllowed()) {
                    for (int i = 0; i < 2; ++i) PostMessageW(shotCanvas(), WM_KEYDOWN, VK_RIGHT, 0);
                    for (int i = 0; i < 2; ++i) PostMessageW(shotCanvas(), WM_KEYDOWN, VK_DOWN, 0);
                    Sleep(150);
                    nudged = true;
                } else {
                    std::printf("    SKIP: 用户 30 秒内碰过键鼠，方向键微调选区的核对跳过\n");
                }
                // 画蓝色斜线，拖左端拉平，再拖中段到 y = 75，点红色，滚一格从 6 变 8。
                const POINT blueBtn = barButtonCentre(shotBar(), 19);
                postClick(shotBar(), blueBtn.x, blueBtn.y);
                Sleep(100);
                const POINT lineBtn = barButtonCentre(shotBar(), 1);
                postClick(shotBar(), lineBtn.x, lineBtn.y);
                Sleep(100);
                dragOverlay(shotCanvas(), sx1 + 20, sy1 + 85, sx1 + 180, sy1 + 110);
                dragOverlay(shotCanvas(), sx1 + 20, sy1 + 85, sx1 + 20, sy1 + 110);
                dragOverlay(shotCanvas(), sx1 + 100, sy1 + 110, sx1 + 100, sy1 + 75);
                const POINT redBtn = barButtonCentre(shotBar(), 16);
                postClick(shotBar(), redBtn.x, redBtn.y);
                Sleep(150);
                PostMessageW(shotCanvas(), WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), 0);
                Sleep(100);
                shotDpi = GetDpiForWindow(shotBar()) ? GetDpiForWindow(shotBar()) : 96;
                // 选择圆形工具（第 4 号），按住 Shift 拖出扁框，绘制结果应为正圆。
                // Ctrl+Z 撤销、Ctrl+Y 重做：存出来的 PNG 里是重做回来的圆。真按键的守卫是 realKeysAllowed()
                // （用户 30 秒内没碰键鼠；连着的几步只要用户这中间没碰就接着做，见 ui_smoke.cpp 里的说明）
                const POINT ellipseBtn = barButtonCentre(shotBar(), 4);
                postClick(shotBar(), ellipseBtn.x, ellipseBtn.y);
                Sleep(100);
                if (realKeysAllowed() && pressShift()) {
                    Sleep(80);  // 等程序线程把注入的 Shift 记进键状态
                    dragOverlay(shotCanvas(), sx1 + 130, sy1 + 30, sx1 + 170, sy1 + 55);  // 40 × 25 的扁框 → 正圆 40
                    Sleep(150);
                    releaseShift();
                    drewCircle = true;
                } else {
                    std::printf("    SKIP: 用户 30 秒内碰过键鼠，截图里 Shift 画圆与撤销 / 重做的核对跳过\n");
                }
                if (drewCircle) {
                    Sleep(300);
                    if (!tapWithCtrl(shotCanvas(), 'Z')) {
                        std::printf("    SKIP: 用户碰了键鼠，Ctrl+Z / Ctrl+Y 的核对跳过\n");
                    } else {
                        Sleep(300);
                        if (tapWithCtrl(shotCanvas(), 'Y')) circleRestored = true;
                        else std::printf("    SKIP: 用户碰了键鼠，Ctrl+Y 的核对跳过\n");
                    }
                }
                // 点工具条第 13 号按钮（「存成 PNG」；ask_save_path=0 时直接自动存到 outputDir2\shot_*.png）
                const POINT saveBtn = barButtonCentre(shotBar(), 13);
                postClick(shotBar(), saveBtn.x, saveBtn.y);
            }
            CHECK(waitUntil(5000, [&] { return shotCanvas() == nullptr && shotBar() == nullptr; }));
            CHECK(waitUntil(3000, [&] { return !!IsWindowVisible(main); }));
            std::vector<std::wstring> shots;
            CHECK(waitUntil(5000, [&] {
                shots = listShotPngs(outputDir2);
                return shots.size() == 1;
            }));
            CHECK_EQ(shots.size(), (size_t)1);
            if (!shots.empty()) {
                const WicImage png = wicDecode(outputDir2 + L"\\" + shots[0]);
                CHECK_EQ(png.width, (UINT)200);
                CHECK_EQ(png.height, (UINT)150);
                // 线在选区内 y = 75：竖着数 x = 100 这一列上的红色像素，8 像素粗的线（默认 6 滚一格）7 到 10 个
                const int red = columnCountInImage(png, 100, 229, 72, 77, 40);
                std::printf("    shot line: red pixels in the column %d\n", red);
                CHECK(wicPixelIs(png, 35, nudged ? 73 : 75, 229, 72, 77, 40));
                CHECK(wicPixelIs(png, 100, nudged ? 73 : 75, 229, 72, 77, 40));
                CHECK(wicPixelIs(png, 165, nudged ? 73 : 75, 229, 72, 77, 40));
                CHECK(red >= MulDiv(8, (int)shotDpi, 96) - 1 && red <= MulDiv(8, (int)shotDpi, 96) + 2);
                // Shift 吸出来的正圆（选区内 (130, 30)–(170, 70)；选区被方向键往右下挪过 2 像素的话，同一笔画在 PNG 里
                // 往左上错 2，圆在 (128, 28)–(168, 68)）：圆没有下坠的扁边——上顶点有红线，扁椭圆的下顶点所在处
                // 没有。只在「画了圆、而且 Ctrl+Z / Ctrl+Y 都做成了」时核
                if (circleRestored) {
                    const int shift = nudged ? -2 : 0;
                    CHECK(wicPixelIs(png, 150 + shift, 30 + shift, 229, 72, 77, 60));
                    CHECK(!wicPixelIs(png, 150 + shift, 55 + shift, 229, 72, 77, 60));
                }
            }
        }

        // 再次热键打开截图，按 Esc 取消：窗口收掉、主窗口保持显示、不多出文件
        pressShot();
        CHECK(waitUntil(5000, [&] { return shotCanvas() != nullptr; }));
        CHECK(!!IsWindowVisible(main));
        if (shotCanvas()) {
            PostMessageW(shotCanvas(), WM_KEYDOWN, VK_ESCAPE, 0);
        }
        CHECK(waitUntil(5000, [&] { return shotCanvas() == nullptr && shotBar() == nullptr; }));
        CHECK(waitUntil(3000, [&] { return !!IsWindowVisible(main); }));
        CHECK_EQ(listShotPngs(outputDir2).size(), (size_t)1);

        // 用 BM_CLICK 勾选主窗口的「选区时显示放大镜」（复选框
        // 藏在通用页里也收得到这条消息），设置文件写回 shot_lens=1；再截一次，拖动中放大镜在（它是处理
        // WM_MOUSEMOVE 时同步出现的，等到就往下走，超时 1 秒——等的这会儿画布拿着鼠标捕获，口子越短越好），
        // 松手 300 毫秒后收起。Esc 取消之后把勾点掉，恢复默认（写回 shot_lens=0），免得影响后面的步骤
        {
            const auto shotLensOn = [&] { return findTopWindow(processId, L"xrec_ShotLens"); };
            const auto lensShownOn = [&] {
                const HWND l = shotLensOn();
                return l != nullptr && !!IsWindowVisible(l);
            };
            const HWND lensCheck = GetDlgItem(main, app::CmdShotLens);
            CHECK(lensCheck != nullptr);
            send(lensCheck, BM_CLICK, 0, 0);
            CHECK(send(lensCheck, BM_GETCHECK, 0, 0) == BST_CHECKED);
            // [13] 起程序是第三/第四个实例，用的是第二份设置（settingsPath2）：核对写盘要读它
            CHECK(waitUntil(3000, [&] {
                return readTextFile(settingsPath2).find(L"shot_lens=1\n") != std::wstring::npos;
            }));
            pressShot();
            CHECK(waitUntil(5000, [&] { return shotCanvas() != nullptr; }));
            if (shotCanvas()) {
                const int lx1 = originX + kBackdropX + 20;
                const int ly1 = originY + kBackdropY + 190;
                const int lx2 = lx1 + 160;
                const int ly2 = ly1 + 120;
                PostMessageW(shotCanvas(), WM_MOUSEMOVE, 0, MAKELPARAM(lx1, ly1));
                PostMessageW(shotCanvas(), WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(lx1, ly1));
                PostMessageW(shotCanvas(), WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(lx2, ly2));
                CHECK(waitUntil(1000, [&] { return lensShownOn(); }));
                PostMessageW(shotCanvas(), WM_LBUTTONUP, 0, MAKELPARAM(lx2, ly2));
                CHECK(waitUntil(5000, [&] {
                    const HWND b = shotBar();
                    return b != nullptr && IsWindowVisible(b);
                }));
                CHECK(waitUntil(3000, [&] { return !lensShownOn(); }));  // 松手 300 毫秒后收起
                PostMessageW(shotCanvas(), WM_KEYDOWN, VK_ESCAPE, 0);
            }
            CHECK(waitUntil(5000, [&] { return shotCanvas() == nullptr && shotBar() == nullptr; }));
            CHECK(waitUntil(3000, [&] { return !!IsWindowVisible(main); }));
            CHECK_EQ(listShotPngs(outputDir2).size(), (size_t)1);  // Esc 取消：不多出文件
            send(lensCheck, BM_CLICK, 0, 0);
            CHECK(send(lensCheck, BM_GETCHECK, 0, 0) == BST_UNCHECKED);
            CHECK(waitUntil(3000, [&] {
                return readTextFile(settingsPath2).find(L"shot_lens=0\n") != std::wstring::npos;
            }));
        }

        // 截图后按贴图热键 kPinHotkeyId，图片应按原位置和原尺寸置顶显示。
        // 再次按热键不应重复贴出同一张图。滚轮默认缩放，按 E 展开工具条并选中工具后，
        // 滚轮改为调整粗细。再截取另一区域并贴出第二张图，第一张图仍应保留。
        // Esc 只关闭有焦点的那张图。移动和缩放后关闭，再贴时应恢复上次的位置和缩放比例。
        {
            const auto pinWin = [&] { return findTopWindow(processId, L"xrec_Pin"); };
            const auto pinCount = [&] { return (int)topWindows(processId, L"xrec_Pin").size(); };
            PostMessageW(main, WM_HOTKEY, app::kPinHotkeyId, 0);
            HWND pw = nullptr;
            CHECK(waitUntil(5000, [&] {
                pw = pinWin();
                return pw != nullptr && IsWindowVisible(pw);
            }));
            if (pw) {
                CHECK((GetWindowLongPtrW(pw, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0);
                CHECK_EQ(displayAffinityOf(pw), (DWORD)WDA_NONE);
                // 开在刚才选区的地方（上面拖的是主屏 (kBackdropX + 20, kBackdropY + 20) 起的 200 × 150），原大小。
                // 窗口矩形去掉四周留给投影的边才是图画的矩形
                const RECT opened = pinPictureRect(pw);
                std::printf("    pin opened at [%ld, %ld %ld×%ld]\n", opened.left, opened.top,
                            opened.right - opened.left, opened.bottom - opened.top);
                // 选区被方向键往右、往下各挪了 2 像素（上面的微调；没放行就没挪）：贴图开在选区最后的位置
                const int shift = nudged ? 2 : 0;
                CHECK(opened.left == kBackdropX + 20 + shift && opened.top == kBackdropY + 20 + shift);
                CHECK(opened.right == kBackdropX + 220 + shift && opened.bottom == kBackdropY + 170 + shift);
                // 已开着再按一次贴图热键：最后一张截图已经贴着，不重复贴，原贴图窗仍在
                PostMessageW(main, WM_HOTKEY, app::kPinHotkeyId, 0);
                Sleep(200);
                CHECK(pinWin() == pw && IsWindowVisible(pw));
                CHECK_EQ(pinCount(), 1);
                // 滚轮默认缩放贴图。按 E 展开工具条并选中工具后，滚轮改为调整粗细。
                RECT pure = {};
                GetClientRect(pw, &pure);
                PostMessageW(pw, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), 0);
                Sleep(150);
                RECT zoomed = {};
                GetClientRect(pw, &zoomed);
                CHECK(zoomed.right > pure.right);
                PostMessageW(pw, WM_KEYDOWN, 'E', 0);
                HWND pinBar = nullptr;
                CHECK(waitUntil(3000, [&] {
                    pinBar = findTopWindow(processId, L"xrec_PinBar");
                    return pinBar && IsWindowVisible(pinBar);
                }));
                if (pinBar) {
                    const POINT lineBtn = barButtonCentre(pinBar, 1);
                    postClick(pinBar, lineBtn.x, lineBtn.y);
                    Sleep(100);
                    RECT withTool = {};
                    GetClientRect(pw, &withTool);
                    PostMessageW(pw, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), 0);
                    Sleep(150);
                    RECT afterWheel = {};
                    GetClientRect(pw, &afterWheel);
                    CHECK(afterWheel.right == withTool.right && afterWheel.bottom == withTool.bottom);
                    // 再次点击直线按钮取消选中。未选中工具时，滚轮恢复缩放功能。
                    postClick(pinBar, lineBtn.x, lineBtn.y);
                    Sleep(100);
                    RECT withoutTool = {};
                    GetClientRect(pw, &withoutTool);
                    PostMessageW(pw, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), 0);
                    Sleep(150);
                    RECT zoomedAgain = {};
                    GetClientRect(pw, &zoomedAgain);
                    CHECK(zoomedAgain.right > withoutTool.right);
                }
                // Ctrl 加滚轮调节不透明度，只改变显示效果，窗口位置和大小不变。
                // 线上那一点按 90% 混出来；右键菜单里有「不透明度」，选 100% 之后像素回到原色。
                // 真按键之前要 realKeysAllowed() 放行（用户 30 秒内没碰键鼠；连着的几步只要用户这中间没碰就接着做）
                if (realKeysAllowed()) {
                    const RECT pic = pinPictureRect(pw);
                    // 图画上的线在原图 y = 75（整张的高的一半）：缩放到哪一档它都在正中那一行
                    const POINT probe = {pic.left + (pic.right - pic.left) / 2,
                                         pic.top + (pic.bottom - pic.top) / 2};
                    const bool lineVisible = screenPixelIs(probe.x, probe.y, 229, 72, 77, 16);
                    const int wBefore = pic.right - pic.left;
                    // 真按住 Ctrl、向 pin 投滚轮（向下 → 变透明，100 → 90）
                    INPUT ctrlDown = {};
                    ctrlDown.type = INPUT_KEYBOARD;
                    ctrlDown.ki.wVk = VK_CONTROL;
                    const bool ctrlOk = inject(&ctrlDown, 1);
                    if (ctrlOk) {
                        Sleep(80);  // 等程序线程把注入的 Ctrl 记进键状态，滚轮才会走不透明度而不是缩放
                        PostMessageW(pw, WM_MOUSEWHEEL, MAKEWPARAM(0, (WORD)(-(short)WHEEL_DELTA)), 0);
                        Sleep(150);
                        releaseModifier();
                    }
                    const RECT picAfter = pinPictureRect(pw);
                    if (ctrlOk && lineVisible) {
                        std::printf("    pin opacity: picture %ld × %ld -> %ld × %ld\n",
                                    (long)(pic.right - pic.left), (long)(pic.bottom - pic.top),
                                    (long)(picAfter.right - picAfter.left), (long)(picAfter.bottom - picAfter.top));
                        CHECK(picAfter.right - picAfter.left == wBefore);  // 不是缩放
                        // 90% 混白：setOpacity 是同步提交，正常毫秒级上屏；机器忙时窗口线程可能晚一点处理
                        // 滚轮消息，这里等它落上来（最多 2 秒；被用户的窗口挡住时照样红，不放宽）
                        CHECK(waitUntil(2000, [&] { return screenPixelIs(probe.x, probe.y, 232, 90, 95, 14); }));  // 90% 混白
                        // 右键菜单：「不透明度」在「还原大小」下面（DOWN×5、RIGHT 开子菜单、RETURN 选 100%）。
                        // 避免将真实按键发到其他前台窗口。沿用单元测试 drivePinMenuKeys 的方法，
                        // 直接向目标菜单窗口投递 WM_KEYDOWN，不发送 WM_KEYUP，按键间隔 40 毫秒。
                        // 用进程号区分不同应用的 #32768 菜单窗口。
                        // 子菜单是另一个 #32768 窗口，投递 RIGHT 后等它出现，再向它投递 RETURN。
                        // 若真实光标位于菜单即将出现的区域，第一次 DOWN 的起点会受悬停影响，
                        // 此时跳过这项检查。
                        POINT cursor = {};
                        GetCursorPos(&cursor);
                        const RECT menuArea = {probe.x - 200, probe.y - 200, probe.x + 200, probe.y + 200};
                        if (PtInRect(&menuArea, cursor)) {
                            std::printf("    SKIP: 真实光标停在菜单将出现的地方，「不透明度」选 100%% 的核对跳过\n");
                        } else {
                            const auto xrecMenus = [&] {
                                // FindWindowW 起沿 GW_HWNDNEXT 走的是整张顶层窗口表：每一步都要用类名确认真是
                                // 菜单窗口（#32768）——XRec 自己的贴图窗、工具条同属本进程、排在菜单后面，不验类名
                                // 的话会被当成菜单：子菜单没及时出现时 RETURN 空投到贴图上，Esc 兜底会把贴图关掉
                                std::vector<HWND> found;
                                wchar_t cls[32] = {};
                                for (HWND w = FindWindowW(L"#32768", nullptr); w; w = GetWindow(w, GW_HWNDNEXT)) {
                                    if (GetClassNameW(w, cls, 32) == 0 || wcscmp(cls, L"#32768") != 0) continue;
                                    DWORD pid = 0;
                                    if (GetWindowThreadProcessId(w, &pid) && pid == processId) found.push_back(w);
                                }
                                return found;
                            };
                            const auto postVk = [](HWND window, WORD vk) {
                                if (!window || !IsWindow(window)) return false;
                                PostMessageW(window, WM_KEYDOWN, vk, 0);
                                Sleep(40);
                                return true;
                            };
                            PostMessageW(pw, WM_CONTEXTMENU, 0, MAKELPARAM(probe.x, probe.y));
                            CHECK(waitUntil(3000, [&] { return !xrecMenus().empty(); }));
                            const std::vector<HWND> opened = xrecMenus();
                            const HWND menu = opened.empty() ? nullptr : opened[0];
                            bool menuDone = false;
                            if (menu) {
                                HWND target = menu;  // 子菜单没等出来时键投给主菜单（带不下来就走下面的兜底）
                                bool ok = true;
                                for (int i = 0; i < 5 && ok; ++i) ok = postVk(menu, VK_DOWN);
                                if (ok) ok = postVk(menu, VK_RIGHT);
                                for (int i = 0; ok && i < 100; ++i) {  // 等子菜单（另一个 #32768）出现，最多 1 秒
                                    Sleep(10);
                                    for (HWND w : xrecMenus()) {
                                        if (w != menu) { target = w; break; }
                                    }
                                    if (target != menu) break;
                                }
                                if (ok) ok = postVk(target, VK_RETURN);
                                if (ok) ok = waitUntil(3000, [&] { return xrecMenus().empty(); });
                                menuDone = ok;
                            }
                            if (menuDone) {
                                // RETURN 关了菜单、选回 100%：像素等提交落上来（setOpacity 同步提交，机器忙时可能晚一点）
                                CHECK(waitUntil(2000, [&] { return screenPixelIs(probe.x, probe.y, 229, 72, 77, 16); }));  // 100% 回到原色
                            } else {
                                // 没做完：给 XRec 的菜单窗口投 Esc 收掉（单元测试同款，投两遍），像素不核
                                std::printf("    SKIP: 菜单被关掉了或键没能把菜单带下来，「不透明度」选 100%% 的那一步没做完\n");
                                for (HWND w : xrecMenus()) PostMessageW(w, WM_KEYDOWN, VK_ESCAPE, 0);
                                Sleep(100);
                                for (HWND w : xrecMenus()) PostMessageW(w, WM_KEYDOWN, VK_ESCAPE, 0);
                                CHECK(waitUntil(3000, [&] { return xrecMenus().empty(); }));
                            }
                        }
                    } else if (ctrlOk) {
                        std::printf("    SKIP: 线上那一点不是线的颜色（被挡住），不透明度的像素核对跳过\n");
                    }
                }
                // 贴图开着再截一块别的区域（主屏 (kBackdropX + 260, kBackdropY + 20) 起的 120 × 90，离第一张贴图
                // 和它的工具条都远），点「复制」：已有的贴图原样留在屏幕上。再按贴图热键出来第二张，开在新选区的
                // 位置上，第一张贴图仍然可见。
                const int qx1 = kBackdropX + 260;
                const int qy1 = kBackdropY + 20;
                const int qx2 = qx1 + 120;
                const int qy2 = qy1 + 90;
                pressShot();
                CHECK(waitUntil(5000, [&] { return shotCanvas() != nullptr; }));
                if (shotCanvas()) {
                    dragOverlay(shotCanvas(), originX + qx1, originY + qy1, originX + qx2, originY + qy2);
                    CHECK(waitUntil(5000, [&] {
                        const HWND b = shotBar();
                        return b != nullptr && IsWindowVisible(b);
                    }));
                    if (shotBar()) {
                        const POINT copyBtn = barButtonCentre(shotBar(), 14);  // 「复制」（「贴图」12、存成 PNG 13）
                        postClick(shotBar(), copyBtn.x, copyBtn.y);
                    }
                }
                CHECK(waitUntil(5000, [&] { return shotCanvas() == nullptr && shotBar() == nullptr; }));
                CHECK(pinWin() == pw);  // 截图不碰已经开着的贴图
                PostMessageW(main, WM_HOTKEY, app::kPinHotkeyId, 0);
                HWND pw2 = nullptr;
                CHECK(waitUntil(5000, [&] {
                    for (HWND w : topWindows(processId, L"xrec_Pin")) {
                        if (w != pw) pw2 = w;
                    }
                    return pw2 != nullptr && IsWindowVisible(pw2);
                }));
                CHECK_EQ(pinCount(), 2);
                CHECK(IsWindow(pw));
                if (pw2) {
                    const RECT second = pinPictureRect(pw2);
                    CHECK(second.left == qx1 && second.top == qy1 && second.right == qx2 && second.bottom == qy2);
                    // 这一张已经贴着：再按热键不多出第三张
                    PostMessageW(main, WM_HOTKEY, app::kPinHotkeyId, 0);
                    Sleep(200);
                    CHECK_EQ(pinCount(), 2);
                    // 拖动 (+40, +30)、滚轮放大一档：它现在在 moved 这里、110%
                    int side = 0;
                    pinMargins(pw2, &side, nullptr);
                    const int cx = side + 20;
                    const int cy = side + 15;  // 图画上的一点
                    PostMessageW(pw2, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(cx, cy));
                    PostMessageW(pw2, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(cx + 40, cy + 30));
                    PostMessageW(pw2, WM_LBUTTONUP, 0, MAKELPARAM(cx + 40, cy + 30));
                    Sleep(200);
                    PostMessageW(pw2, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), 0);
                    Sleep(200);
                    const RECT moved = pinPictureRect(pw2);
                    CHECK(moved.left != qx1 || moved.top != qy1);  // 拖走了
                    CHECK_EQ(moved.right - moved.left, 132);       // 120 × 110%
                    CHECK_EQ(moved.bottom - moved.top, 99);        // 90 × 110%
                    // Esc 应只关闭有焦点的贴图，另一张仍可见。
                    PostMessageW(pw2, WM_KEYDOWN, VK_ESCAPE, 0);
                    CHECK(waitUntil(5000, [&] { return !IsWindow(pw2); }));
                    CHECK(IsWindow(pw));
                    CHECK_EQ(pinCount(), 1);
                    // 再次按热键，最近的贴图应按移动后的位置和原缩放比例恢复。
                    PostMessageW(main, WM_HOTKEY, app::kPinHotkeyId, 0);
                    HWND pw3 = nullptr;
                    CHECK(waitUntil(5000, [&] {
                        for (HWND w : topWindows(processId, L"xrec_Pin")) {
                            if (w != pw) pw3 = w;
                        }
                        return pw3 != nullptr && IsWindowVisible(pw3);
                    }));
                    if (pw3) {
                        const RECT again = pinPictureRect(pw3);
                        std::printf("    pin reopened at [%ld, %ld %ld×%ld], was [%ld, %ld %ld×%ld]\n", again.left,
                                    again.top, again.right - again.left, again.bottom - again.top, moved.left,
                                    moved.top, moved.right - moved.left, moved.bottom - moved.top);
                        CHECK(again.left == moved.left && again.top == moved.top && again.right == moved.right
                              && again.bottom == moved.bottom);
                        PostMessageW(pw3, WM_KEYDOWN, VK_ESCAPE, 0);
                        CHECK(waitUntil(5000, [&] { return !IsWindow(pw3); }));
                    }
                }
                // 第一张还在：点一下让它拿到焦点（成了选中的），再 Esc 关它。后面的步骤从没有贴图开始
                if (IsWindow(pw)) {
                    postClick(pw, 60, 60);
                    Sleep(150);
                    PostMessageW(pw, WM_KEYDOWN, VK_ESCAPE, 0);
                    CHECK(waitUntil(5000, [&] { return pinCount() == 0; }));
                }
            }
            // 再截一块，点工具条上的「贴图」（第 12 号）。
            // 贴图直接按原位置和原尺寸打开，剪贴板中的测试标记应保持不变。
            {
                const auto pinWin2 = [&] { return findTopWindow(processId, L"xrec_Pin"); };
                const auto pinCount2 = [&] { return (int)topWindows(processId, L"xrec_Pin").size(); };
                CHECK(setClipboardText(L"xrec-e2e-kept"));
                const int rx1 = kBackdropX + 20;
                const int ry1 = kBackdropY + 260;
                const int rx2 = rx1 + 100;
                const int ry2 = ry1 + 80;
                pressShot();
                CHECK(waitUntil(5000, [&] { return shotCanvas() != nullptr; }));
                if (shotCanvas()) {
                    dragOverlay(shotCanvas(), originX + rx1, originY + ry1, originX + rx2, originY + ry2);
                    CHECK(waitUntil(5000, [&] {
                        const HWND b = shotBar();
                        return b != nullptr && IsWindowVisible(b);
                    }));
                    if (shotBar()) {
                        const POINT pinBtn = barButtonCentre(shotBar(), 12);  // 「贴图」
                        postClick(shotBar(), pinBtn.x, pinBtn.y);
                    }
                }
                CHECK(waitUntil(5000, [&] { return shotCanvas() == nullptr && shotBar() == nullptr; }));
                HWND pw4 = nullptr;
                CHECK(waitUntil(5000, [&] {
                    pw4 = pinWin2();
                    return pw4 != nullptr && IsWindowVisible(pw4);
                }));
                CHECK_EQ(pinCount2(), 1);
                if (pw4) {
                    const RECT third = pinPictureRect(pw4);
                    CHECK(third.left == rx1 && third.top == ry1 && third.right == rx2 && third.bottom == ry2);
                    // 点一下拿焦点，再 Esc 关掉（Esc 只关有焦点的那张）
                    postClick(pw4, 50, 40);
                    Sleep(150);
                    PostMessageW(pw4, WM_KEYDOWN, VK_ESCAPE, 0);
                    CHECK(waitUntil(5000, [&] { return pinCount2() == 0; }));
                }
                // Ctrl+T 也会直接贴图。controlHeld 读取真实键态，仅投递键盘消息无法模拟按住 Ctrl。
                // 只有截图窗口位于前台且 realKeysAllowed() 确认用户已空闲至少 30 秒时才注入按键。
                // 通过 inject() 记录测试产生的输入时间，供后续空闲检查区分。
                const int tx1 = kBackdropX + 140;
                const int ty1 = kBackdropY + 260;
                const int tx2 = tx1 + 90;
                const int ty2 = ty1 + 70;
                bool ctrlSent = false;
                pressShot();
                CHECK(waitUntil(5000, [&] { return shotCanvas() != nullptr; }));
                if (shotCanvas()) {
                    dragOverlay(shotCanvas(), originX + tx1, originY + ty1, originX + tx2, originY + ty2);
                    CHECK(waitUntil(5000, [&] {
                        const HWND b = shotBar();
                        return b != nullptr && IsWindowVisible(b);
                    }));
                    if (shotBar()) {
                        if (GetForegroundWindow() == shotCanvas() && realKeysAllowed()) {
                            INPUT ctrlT[4] = {};
                            ctrlT[0].type = INPUT_KEYBOARD; ctrlT[0].ki.wVk = VK_CONTROL;
                            ctrlT[1].type = INPUT_KEYBOARD; ctrlT[1].ki.wVk = 'T';
                            ctrlT[2] = ctrlT[1]; ctrlT[2].ki.dwFlags = KEYEVENTF_KEYUP;
                            ctrlT[3] = ctrlT[0]; ctrlT[3].ki.dwFlags = KEYEVENTF_KEYUP;
                            if (inject(ctrlT, 4)) ctrlSent = true;  // 四下按顺序一次注入：Ctrl 先落下，T 的 WM_KEYDOWN 处理时 controlHeld 才读得到
                        } else {
                            std::printf("    Ctrl+T 没有核（截图窗口不在前台或用户在动键鼠），按 Esc 取消\n");
                            PostMessageW(shotCanvas(), WM_KEYDOWN, VK_ESCAPE, 0);
                        }
                    }
                }
                CHECK(waitUntil(5000, [&] { return shotCanvas() == nullptr && shotBar() == nullptr; }));
                if (ctrlSent) {
                    HWND pw5 = nullptr;
                    CHECK(waitUntil(5000, [&] {
                        pw5 = pinWin2();
                        return pw5 != nullptr && IsWindowVisible(pw5);
                    }));
                    CHECK_EQ(pinCount2(), 1);
                    if (pw5) {
                        const RECT fourth = pinPictureRect(pw5);
                        CHECK(fourth.left == tx1 && fourth.top == ty1 && fourth.right == tx2
                              && fourth.bottom == ty2);
                        postClick(pw5, 45, 35);
                        Sleep(150);
                        PostMessageW(pw5, WM_KEYDOWN, VK_ESCAPE, 0);
                        CHECK(waitUntil(5000, [&] { return pinCount2() == 0; }));
                    }
                }
                // 剪贴板的记号没被动（贴图的出口不碰剪贴板）
                wchar_t kept[64] = {};
                CHECK(clipboardText(kept, 64));
                CHECK(wcscmp(kept, L"xrec-e2e-kept") == 0);
            }
        }

        // 截图时应保留可见的预览窗或播放器，与主窗口一样将它们截入画面。
        // 若提前关闭窗口，DWM 约 200 毫秒的淡出动画会在定格画面中留下半透明残影。用蓝色靶子作背景，将上一次的文件用
        // 「预览上一次」开出来、挪到靶子上，按截图热键——窗口必须还在；选它客户区左下角那一块存成 PNG，里面底边距那一点必须是
        // 预览窗自己的底色。底色接近白，垫白靶子分不出「实心的」和「半透明的影子」；蓝色分得出：影子是蓝和底色的混合，没截进去是蓝色。
        // 核完按 Esc 关掉预览窗，后面照旧；这个 PNG 删掉
        {
            HANDLE padThread = nullptr;
            HWND pad = openPad(kBackdropX - 20, kBackdropY - 20, 720, 640, padThread);
            CHECK(pad != nullptr);
            // 靶子和下面的预览窗都临时提到最上层。用消息让程序开出来的窗口排在当前窗口的后面：有人开着窗口看测试时，
            // 取色点可能被其他窗口遮挡，导致只能跳过像素核对。
            // 最上层只是为了让它们露出来，和截图的修法无关；核完靶子收掉、预览窗按 Esc 关掉，不用改回去
            if (pad) SetWindowPos(pad, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            PostMessageW(main, WM_COMMAND, MAKEWPARAM(app::CmdPreviewLast, BN_CLICKED), 0);
            const auto previewWindow = [&] {
                const HWND video = findTopWindow(processId, L"xrec_Player");
                return video ? video : findTopWindow(processId, L"xrec_Preview");
            };
            HWND window = nullptr;
            CHECK(waitUntil(10000, [&] {
                window = previewWindow();
                return window && IsWindowVisible(window);
            }));
            if (window) {
                // 左上角对到靶子的左上角上（预览窗比靶子小，整个落在它里面），同样提到最上层：它比靶子后提，压在靶子上面
                SetWindowPos(window, HWND_TOPMOST, kBackdropX - 20, kBackdropY - 20, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
                Sleep(500);  // 等它自己的淡入走完
                if (!(GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOPMOST)) {
                    std::printf("    预览窗没能提到最上层（像素核对多半要跳过）\n");
                }
                RECT client = {};
                GetClientRect(window, &client);
                POINT corner = {0, client.bottom};
                ClientToScreen(window, &corner);  // 客户区的左下角（屏幕坐标）
                // 选区：客户区左下角往上、往右的 80 × 42（96 DPI），整个在客户区里。取色点离客户区的左边、下边各 6 像素：
                // 底边距是 12、路径那一行从边距 12 开始，两者都跟着 DPI 放大，取色点永远在窗口色的底上，不碰控件
                const UINT dpi = GetDpiForWindow(window) ? GetDpiForWindow(window) : 96;
                const int width = MulDiv(80, (int)dpi, 96), height = MulDiv(42, (int)dpi, 96);
                const int inset = MulDiv(6, (int)dpi, 96);
                const int sx1 = corner.x, sy1 = corner.y - height, sx2 = corner.x + width, sy2 = corner.y;
                const std::vector<std::wstring> before = listShotPngs(outputDir2);
                const bool covered = WindowFromPoint(POINT{sx1 + inset, sy2 - inset}) == window;
                pressShot();
                CHECK(waitUntil(5000, [&] { return shotCanvas() != nullptr; }));
                CHECK(previewWindow() == window);  // 预览窗没有被关掉
                if (shotCanvas()) {
                    // dragOverlay 的坐标相对虚拟桌面的原点（屏幕坐标加上 originX / originY）
                    dragOverlay(shotCanvas(), originX + sx1, originY + sy1, originX + sx2, originY + sy2);
                    CHECK(waitUntil(5000, [&] {
                        const HWND b = shotBar();
                        return b != nullptr && IsWindowVisible(b);
                    }));
                    if (shotBar()) {
                        const POINT saveBtn = barButtonCentre(shotBar(), 13);  // 「存成 PNG」（「贴图」在 12）
                        postClick(shotBar(), saveBtn.x, saveBtn.y);
                    }
                    CHECK(waitUntil(5000, [&] { return shotCanvas() == nullptr && shotBar() == nullptr; }));
                    CHECK(previewWindow() == window);  // 截图完了它还开着，还是原来那一扇
                    // 多出来的那一个文件就是刚存的。截图是先销毁窗口、再同步通知主窗口存盘的：窗口没了的那一瞬间文件可能
                    // 还没有写完，需等待新文件出现后再核对数量。
                    std::vector<std::wstring> added;
                    CHECK(waitUntil(5000, [&] {
                        added.clear();
                        for (const std::wstring& name : listShotPngs(outputDir2)) {
                            if (std::find(before.begin(), before.end(), name) == before.end()) added.push_back(name);
                        }
                        return added.size() == 1;
                    }));
                    CHECK_EQ(added.size(), (size_t)1);
                    if (added.size() == 1) {
                        const std::wstring path = outputDir2 + L"\\" + added[0];
                        const WicImage png = wicDecode(path);
                        CHECK_EQ(png.width, (UINT)width);
                        CHECK_EQ(png.height, (UINT)height);
                        if (covered && png.width == (UINT)width && png.height == (UINT)height && !png.bgra.empty()) {
                            // 预览窗的底色 #F7F8FA（窗口色 palette.window）：它被截进去了，而且是实的
                            const unsigned char* margin = &png.bgra[((size_t)(height - inset) * png.width + inset) * 4];
                            std::printf("    shot with the preview open: the margin pixel is RGB(%u, %u, %u)\n", margin[2],
                                        margin[1], margin[0]);
                            CHECK(wicPixelIs(png, inset, height - inset, 247, 248, 250, 3));
                        } else if (!covered) {
                            std::printf("    SKIP: 那一点最上面的不是预览窗（被别的窗口挡着），像素的核对跳过\n");
                        }
                        DeleteFileW(path.c_str());
                    }
                }
                // 截图不改变流程：预览窗还开着（预览态），主窗口照旧开着。关掉预览窗回到空闲，后面的步骤照旧
                PostMessageW(window, WM_KEYDOWN, VK_ESCAPE, 0);
                CHECK(waitUntil(5000, [&] { return previewWindow() == nullptr; }));
                CHECK(!!IsWindowVisible(main));
            }
            closePad(pad, padThread);
        }

        // 重开白板再测「开着白板点退出，程序干净退出」。退出前半秒内再滚一格粗细：隔半秒存盘的定时器还没到点，
        // 靠 quit() 退出前补存到设置。此时线宽为 10（截图里滚一格到 8，贴图里
        // 又一格到 10），再滚一格是 12
        PostMessageW(main, WM_COMMAND, app::CmdBoardToggle, 0);
        CHECK(waitUntil(5000, boardReady));
        bool rolledBeforeExit = false;
        if (holdModifier(canvas())) {
            PostMessageW(canvas(), WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), 0);
            Sleep(120);
            releaseModifier();
            rolledBeforeExit = true;
        }
        PostMessageW(main, WM_COMMAND, app::CmdTrayExit, 0);
        CHECK(waitUntil(10000, [&] { return WaitForSingleObject(process.hProcess, 0) == WAIT_OBJECT_0; }));
        DWORD boardExitCode = 1;
        GetExitCodeProcess(process.hProcess, &boardExitCode);
        CHECK_EQ(boardExitCode, (DWORD)0);
        CHECK(canvas() == nullptr && bar() == nullptr);
        // 截图、贴图里滚出来的线宽 10 记进了设置；退出前那一格（12）靠补存也在
        if (rolledBeforeExit) {
            CHECK(settings2Has(L"board_line_width=12\n"));
        } else {
            std::printf("    SKIP: 用户 30 秒内碰过键鼠，退出前补存设置的核对跳过\n");
            CHECK(settings2Has(L"board_line_width=10\n"));
        }
    }

    std::printf("[14e] 按键显示：录 GIF 时按 Ctrl+Shift+K，最后一帧的左下角有深色的牌子；什么键都不按的那一段没有（realKeysAllowed() 放行——用户 30 秒内没碰键鼠——才做，否则 SKIP；四个角上靶子都被挡、或等倒计时的时候碰了键鼠也不按）\n");
    {
        // [14] 的末尾已经退出了程序：按 [15] 的办法重新启动一个（第二份设置带着 key_display=1）。
        // 这一串键不是程序的任何一个热键（Ctrl+Alt+G / Ctrl+Alt+Shift+F9 / Ctrl+Alt+B / Alt+F1 /
        // Ctrl+Alt+Shift+F10 / Ctrl+Alt+S），也不会和它们撞
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        process = launch(exePath, settingsPath2);
        CHECK(process.hProcess != nullptr);
        if (!process.hProcess) return finish(1);
        processId = process.dwProcessId;
        main = nullptr;
        status = nullptr;
        CHECK(waitUntil(15000, [&] {
            main = findTopWindow(processId, app::kWindowClass);
            return main != nullptr;
        }));
        CHECK(waitUntil(5000, [&] {
            status = findStaticText(main, L"就绪");
            return status != nullptr;
        }));
        HANDLE padThread = nullptr;
        // 将靶子置顶，尽量避免普通窗口遮住按键提示的取样区域。
        // 取样前仍需检查实际像素，其他置顶窗口也可能遮住靶子。
        const HWND pad = openPad(targetX, targetY, targetWidth, targetHeight, padThread, true);
        CHECK(pad != nullptr);
        int padX = targetX;
        int padY = targetY;  // 靶子摆到哪儿，这一段就录哪儿（点 ▶ 的坐标跟着它走）
        MONITORINFO primary = {};
        primary.cbSize = sizeof(primary);
        GetMonitorInfoW(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), &primary);
        // 判「被挡」用像素而不只问 WindowFromPoint（offColourFraction / grabRect 那一套）：它跳过提权的
        // 窗口，靶子被提权窗盖住时它照样指着靶子。靶子那一块里「不是靶子色」的像素占比：露出来时接近 0
        const auto padCovered = [&] {
            RECT rect = {};
            if (!pad || !GetWindowRect(pad, &rect)) return true;
            const std::vector<unsigned char> pixels = grabRect(rect);
            if (pixels.empty()) return true;
            size_t off = 0;
            for (size_t i = 0; i < pixels.size() / 4; ++i) {
                const unsigned char* p = &pixels[i * 4];
                if (abs((int)p[0] - 200) > 8 || abs((int)p[1] - 120) > 8 || abs((int)p[2] - 52) > 8) ++off;
            }
            return (double)off / (double)(pixels.size() / 4) >= 0.02;
        };
        // 把靶子摆到露得出来的地方：先试现在的位置，不行换工作区四个角。摆好了更新 padX / padY
        const auto placePad = [&] {
            if (!pad) return false;
            const int margin = 8;
            const POINT candidates[5] = {
                {padX, padY},
                {primary.rcWork.left + margin, primary.rcWork.top + margin},
                {primary.rcWork.right - targetWidth - margin, primary.rcWork.top + margin},
                {primary.rcWork.left + margin, primary.rcWork.bottom - targetHeight - margin},
                {primary.rcWork.right - targetWidth - margin, primary.rcWork.bottom - targetHeight - margin},
            };
            for (const POINT& want : candidates) {
                SetWindowPos(pad, HWND_TOPMOST, want.x, want.y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
                padX = want.x;
                padY = want.y;
                Sleep(200);  // 等靶子自己的线程把它画出来
                if (!padCovered()) return true;
            }
            return false;
        };
        bool segmentClear = false;  // 最近录的这段：靶子摆好了、露得出来（牌子核对才作数）
        bool keysPressed = false;   // 最近录的这段真的发了键（按键的那一段复查都过了才是真）
        const auto newestGifAfter = [&](const std::vector<std::wstring>& before) {
            std::wstring added;
            for (const std::wstring& name : listGifs(outputDir2)) {
                if (std::find(before.begin(), before.end(), name) == before.end()) added = name;
            }
            return added;
        };
        const auto recordOne = [&](bool pressKeys) {
            const std::vector<std::wstring> before = listGifs(outputDir2);
            // 先把靶子摆到露得出来的位置（四个角都试），这一段的录制区跟着它走：两段录的都得是靶子——
            // 选区器预选的是点下那一刻最上面的窗口，靶子被盖住时录到的就是盖在上面的那一个，牌子核不出来。
            // 摆不好这一段就不录
            segmentClear = placePad();
            keysPressed = false;
            if (!segmentClear) {
                std::printf("    SKIP: 四个角上靶子都被别的窗口挡住了，这一段跳过\n");
                return std::wstring();
            }
            PostMessageW(main, WM_HOTKEY, app::kHotkeyId, 0);
            CHECK(waitUntil(5000, [&] { return overlay() != nullptr; }));
            clickOverlay(padX + 60, padY + 60);
            CHECK(waitUntil(5000, [&] { return control() != nullptr; }));
            clickStart();
            recordingStarted();
            Sleep(400);  // 倒计时后头几帧：先有干净的画面
            if (pressKeys && !realKeysAllowed()) {
                // 从摆靶子到这儿隔着开选区器、两次点击和 3 秒倒计时（4–6 秒）：用户这中间碰了键鼠就不按
                // （开选区器、点 ▶ 都是消息驱动的，不算键鼠输入）
                std::printf("    SKIP: 等倒计时的时候用户碰了键鼠，这一段不按键\n");
            } else if (pressKeys) {
                // 真按 Ctrl+Shift+K：按住 800 毫秒再松（10 帧/秒下一拍 100 毫秒，至少有七八帧带着这一串）
                keysPressed = true;
                INPUT downs[3] = {};
                downs[0].type = INPUT_KEYBOARD; downs[0].ki.wVk = VK_CONTROL;
                downs[1].type = INPUT_KEYBOARD; downs[1].ki.wVk = VK_SHIFT;
                downs[2].type = INPUT_KEYBOARD; downs[2].ki.wVk = 'K';
                CHECK(inject(downs, 3));
                Sleep(800);
                INPUT ups[3] = {};
                ups[0].type = INPUT_KEYBOARD; ups[0].ki.wVk = 'K'; ups[0].ki.dwFlags = KEYEVENTF_KEYUP;
                ups[1].type = INPUT_KEYBOARD; ups[1].ki.wVk = VK_SHIFT; ups[1].ki.dwFlags = KEYEVENTF_KEYUP;
                ups[2].type = INPUT_KEYBOARD; ups[2].ki.wVk = VK_CONTROL; ups[2].ki.dwFlags = KEYEVENTF_KEYUP;
                CHECK(inject(ups, 3));
                Sleep(300);  // 牌子留 1.5 秒：停在留着的窗口里
            } else {
                Sleep(800);
            }
            requestStop();
            CHECK(waitUntil(30000, [&] { return preview() != nullptr; }));
            send(preview(), WM_CLOSE, 0, 0);
            CHECK(waitUntil(5000, [&] { return preview() == nullptr; }));
            return newestGifAfter(before);
        };
        // 真按键那一段要 realKeysAllowed() 放行、而且靶子要摆得出来，两条都要；不做的话只跑「没有牌子」
        // 那一段。放行的门槛是用户 30 秒内没碰键鼠（不是 2 秒）：真键会打进当时的前台程序——也就是用户
        // 自己的窗口（Ctrl+Shift+K 在不少编辑器里是「删除一行」），用户停下来看个页面就能轻松超过 2 秒，
        // 2 秒护不住；30 秒没碰键鼠基本可以认为人不在。[14] 的末尾为了核「退出前补存」真的按过一下 Ctrl
        // （holdModifier / releaseModifier），那是测试自己注入的，不算「用户碰的」；只要用户 30 秒内碰过
        // 键鼠，这里就重新等 30 秒空闲（最多等 35 秒，等不到就是用户在用电脑，照旧跳过）。四个角上靶子
        // 都摆不出来就不等——那一段怎么都核不了。发键之前 recordOne 里还复查一次 realKeysAllowed——
        // 从这儿到发键隔着开选区器、两次点击和 3 秒倒计时（4–6 秒），用户这中间碰了键鼠也不按
        const bool placeable = placePad();
        if (placeable) waitUntil(35000, [] { return realKeysAllowed(); });
        const bool idle = placeable && realKeysAllowed();
        if (idle) {
            const std::wstring gif1 = recordOne(true);
            // 外层 placeable 放行了、段内 placePad 又失败（几秒之间靶子被盖住）时不算失败：recordOne 里
            // 已打印 SKIP，与下方 gif2 的处理一致。
            CHECK(!gif1.empty() || !segmentClear);
            if (!gif1.empty()) {
                const WicImage last = wicDecodeLastFrame(outputDir2 + L"\\" + gif1);
                CHECK(last.width > 0 && last.height > 0);
                if (last.width > 0 && last.height > 0) {
                    // 左下角那一块里找牌子（深色的底 RGB(28,30,34)，白字压在上面）：100% 的 320×240 画面上
                    // 牌子大约 100×30，深色的底有近两千个像素
                    int dark = 0;
                    for (UINT y = last.height * 3 / 4; y < last.height; ++y) {
                        for (UINT x = 0; x < last.width / 2; ++x) {
                            const unsigned char* px = &last.bgra[((size_t)y * last.width + x) * 4];
                            if (px[0] < 60 && px[1] < 60 && px[2] < 60) ++dark;
                        }
                    }
                    std::printf("    按了键的最后一帧：左下角深色像素 %d 个\n", dark);
                    if (segmentClear && keysPressed) CHECK(dark > 200);
                }
                DeleteFileW((outputDir2 + L"\\" + gif1).c_str());
            }
        } else if (!placeable) {
            std::printf("    SKIP: 四个角上靶子都被别的窗口挡住了，按了键的那一段跳过\n");
        } else {
            std::printf("    SKIP: 用户 30 秒内碰过键鼠（在用电脑），按了键的那一段跳过\n");
        }
        // 什么键都不按：最后一帧的左下角没有牌子（指针停在靶子中间，不在左下角那一块里）。
        // 靶子摆不出来时这一段跳过（segmentClear 是假），不算失败
        const std::wstring gif2 = recordOne(false);
        CHECK(!gif2.empty() || !segmentClear);
        if (!gif2.empty()) {
            const WicImage last2 = wicDecodeLastFrame(outputDir2 + L"\\" + gif2);
            CHECK(last2.width > 0 && last2.height > 0);
            if (last2.width > 0 && last2.height > 0) {
                int dark2 = 0;
                for (UINT y = last2.height * 3 / 4; y < last2.height; ++y) {
                    for (UINT x = 0; x < last2.width / 2; ++x) {
                        const unsigned char* px = &last2.bgra[((size_t)y * last2.width + x) * 4];
                        if (px[0] < 60 && px[1] < 60 && px[2] < 60) ++dark2;
                    }
                }
                std::printf("    没按键的最后一帧：左下角深色像素 %d 个\n", dark2);
                if (segmentClear) CHECK(dark2 < 50);
            }
            DeleteFileW((outputDir2 + L"\\" + gif2).c_str());
        }
        closePad(pad, padThread);
        // 干净退出，[15] 再起下一个实例
        PostMessageW(main, WM_COMMAND, app::CmdTrayExit, 0);
        CHECK(waitUntil(10000, [&] { return WaitForSingleObject(process.hProcess, 0) == WAIT_OBJECT_0; }));
    }

    std::printf("[15] 静默启动 --minimized：主窗口初始隐藏在托盘，投递 kMsgActivate 唤出主窗口后干净退出\n");
    {
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        process = launch(exePath, settingsPath2, L"--minimized");
        CHECK(process.hProcess != nullptr);
        if (!process.hProcess) return finish(1);
        processId = process.dwProcessId;
        main = nullptr;
        status = nullptr;
        CHECK(waitUntil(15000, [&] {
            main = findTopWindow(processId, app::kWindowClass);
            return main != nullptr;
        }));
        if (!main) return finish(1);
        CHECK(waitUntil(5000, [&] {
            status = findStaticText(main, L"就绪");
            return status != nullptr;
        }));
        Sleep(300);
        CHECK(!IsWindowVisible(main));
        PostMessageW(main, app::kMsgActivate, 0, 0);
        CHECK(waitUntil(3000, [&] { return !!IsWindowVisible(main); }));
        PostMessageW(main, WM_COMMAND, app::CmdTrayExit, 0);
        CHECK(waitUntil(10000, [&] { return WaitForSingleObject(process.hProcess, 0) == WAIT_OBJECT_0; }));
        DWORD minExitCode = 1;
        GetExitCodeProcess(process.hProcess, &minExitCode);
        CHECK_EQ(minExitCode, (DWORD)0);
    }

    std::printf("[16] 语言热切换与持久化：切 English 界面即时全换（主窗口、开着的预览窗）、写回 language=en，重启仍是英文，再切回中文，再切一次日本語（第 3 项）并切回；德文下倒计时的状态行折成两行、窗口跟着高\n");
    {
        // 第四个实例：独立的设置（writeSettings 写了 language=zh-CN）和存档目录，不碰前面步骤的现场。
        // 全部消息驱动（热键、WM_COMMAND、CB_SETCURSEL），不依赖真实键鼠
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        CreateDirectoryW(outputDirLang.c_str(), nullptr);
        writeSettings(settingsPathLang, outputDirLang);
        process = launch(exePath, settingsPathLang);
        CHECK(process.hProcess != nullptr);
        if (!process.hProcess) return finish(1);
        processId = process.dwProcessId;
        main = nullptr;
        status = nullptr;
        CHECK(waitUntil(15000, [&] {
            main = findTopWindow(processId, app::kWindowClass);
            return main != nullptr;
        }));
        if (!main) return finish(1);
        CHECK(waitUntil(5000, [&] {
            status = findStaticText(main, L"就绪");
            return status != nullptr;
        }));

        // 录一段极短 GIF：热键开选区器、拖一块、点 ▶、热键结束，等预览窗出来（后面热切换要核对它跟着换）
        openSelector();
        dragRegion(160, 160, 320, 240);
        CHECK(waitUntil(3000, [&] { return controlText() == L"320 × 240"; }));
        clickStart();
        recordingStarted();
        Sleep(400);
        requestStop();
        CHECK(waitUntil(30000, [&] { return preview() != nullptr; }));
        // 预览期间主窗口藏着：CmdTrayOpen 叫出来，切到「通用」页（语言下拉框空闲、预览时都能换）
        PostMessageW(main, WM_COMMAND, app::CmdTrayOpen, 0);
        CHECK(waitUntil(3000, [&] { return !!IsWindowVisible(main); }));
        clickTab(app::CmdTabCommon, app::CmdLanguage);

        // 当前是中文：下拉框九项（各项用自己的母语名，不跟着界面语言翻），选中「简体中文」。记下切换前的窗口矩形
        const HWND languageCombo = waitForControl(main, app::CmdLanguage);
        CHECK(languageCombo != nullptr);
        wchar_t item[32] = {};
        CHECK_EQ(send(languageCombo, CB_GETCOUNT, 0, 0), (LRESULT)kLanguageCount);
        for (int i = 0; i < kLanguageCount; ++i) {
            send(languageCombo, CB_GETLBTEXT, (WPARAM)i, (LPARAM)item);
            CHECK(wcscmp(item, kLanguageNames[i]) == 0);
        }
        CHECK_EQ(send(languageCombo, CB_GETCURSEL, 0, 0), (LRESULT)0);
        RECT beforeRect = {};
        GetWindowRect(main, &beforeRect);

        // 同时打开主窗口、预览窗和白板，检查切换语言后三个窗口的文案都已刷新。
        PostMessageW(main, WM_HOTKEY, app::kBoardHotkeyId, 0);
        CHECK(waitUntil(5000, [&] {
            const HWND bar = findTopWindow(processId, L"xrec_BoardBar");
            return findTopWindow(processId, L"xrec_Board") != nullptr && bar != nullptr && IsWindowVisible(bar);
        }));

        // 选 English（第 2 项）（CB_SETCURSEL + CBN_SELCHANGE，和用户从下拉框里选一条等价）
        send(languageCombo, CB_SETCURSEL, 2, 0);
        send(main, WM_COMMAND, MAKEWPARAM(app::CmdLanguage, CBN_SELCHANGE), (LPARAM)languageCombo);
        // 主窗口：矩形一动不动（宽度不跳）、三大按钮和标签全换英文。
        // 预览期间 refreshLanguage 按 Preview 状态更新状态行，切换后应显示「Saved.」。
        RECT afterRect = {};
        GetWindowRect(main, &afterRect);
        CHECK_EQ(afterRect.left, beforeRect.left);
        CHECK_EQ(afterRect.top, beforeRect.top);
        CHECK_EQ(afterRect.right, beforeRect.right);
        CHECK_EQ(afterRect.bottom, beforeRect.bottom);
        CHECK(textOf(GetDlgItem(main, app::CmdRecordVideo)) == L"Record Video");
        CHECK(textOf(GetDlgItem(main, app::CmdSelectAndRecord)) == L"Record GIF");
        CHECK(textOf(GetDlgItem(main, app::CmdShot)) == L"Screenshot");
        CHECK(textOf(GetDlgItem(main, app::CmdTabVideo)) == L"Video");
        CHECK(textOf(GetDlgItem(main, app::CmdTabGif)) == L"GIF");
        CHECK(textOf(GetDlgItem(main, app::CmdTabCommon)) == L"General");
        CHECK(textOf(status) == L"Saved.");
        // 开着的预览窗跟着换：标题前缀、三个图标按钮的文字
        CHECK(startsWith(textOf(preview()), L"Preview – "));
        CHECK(textOf(GetDlgItem(preview(), app::CmdPreviewCopy)) == L"Copy");
        CHECK(textOf(GetDlgItem(preview(), app::CmdPreviewReRecord)) == L"Re-record");
        CHECK(textOf(GetDlgItem(preview(), app::CmdPreviewOpenFolder)) == L"Open folder");
        // 设置文件立刻写回 language=en
        CHECK(waitUntil(3000, [&] { return contains(readTextFile(settingsPathLang), L"language=en"); }));

        // 关掉白板和预览窗：预览一关回到空闲，状态行跟着换成「Ready.」；然后干净退出这个实例
        PostMessageW(main, WM_HOTKEY, app::kBoardHotkeyId, 0);
        CHECK(waitUntil(5000, [&] { return findTopWindow(processId, L"xrec_Board") == nullptr; }));
        send(preview(), WM_CLOSE, 0, 0);
        CHECK(waitUntil(5000, [&] { return preview() == nullptr; }));
        CHECK(textOf(status) == L"Ready.");
        PostMessageW(main, WM_COMMAND, app::CmdTrayExit, 0);
        CHECK(waitUntil(10000, [&] { return WaitForSingleObject(process.hProcess, 0) == WAIT_OBJECT_0; }));

        // 同一份设置重启：启动就是英文（持久化生效，状态行一就绪就是「Ready.」），下拉框停在第 2 项
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        process = launch(exePath, settingsPathLang);
        CHECK(process.hProcess != nullptr);
        if (!process.hProcess) return finish(1);
        processId = process.dwProcessId;
        main = nullptr;
        status = nullptr;
        CHECK(waitUntil(15000, [&] {
            main = findTopWindow(processId, app::kWindowClass);
            return main != nullptr;
        }));
        if (!main) return finish(1);
        CHECK(waitUntil(5000, [&] {
            status = findStaticText(main, L"Ready");
            return status != nullptr;
        }));
        clickTab(app::CmdTabCommon, app::CmdLanguage);
        const HWND languageCombo2 = waitForControl(main, app::CmdLanguage);
        CHECK(languageCombo2 != nullptr);
        CHECK_EQ(send(languageCombo2, CB_GETCURSEL, 0, 0), (LRESULT)2);

        // 切回「简体中文」：界面立刻回来，设置写回 zh-CN
        send(languageCombo2, CB_SETCURSEL, 0, 0);
        send(main, WM_COMMAND, MAKEWPARAM(app::CmdLanguage, CBN_SELCHANGE), (LPARAM)languageCombo2);
        CHECK(textOf(GetDlgItem(main, app::CmdRecordVideo)) == L"录制视频");
        CHECK(textOf(GetDlgItem(main, app::CmdSelectAndRecord)) == L"录制 GIF");
        CHECK(textOf(GetDlgItem(main, app::CmdShot)) == L"截图");
        CHECK(textOf(status) == L"就绪。");
        CHECK(waitUntil(3000, [&] { return contains(readTextFile(settingsPathLang), L"language=zh-CN"); }));

        // 再切一次日本語（第 3 项）：三大按钮换成日文、设置写回 language=ja；再切回「简体中文」
        send(languageCombo2, CB_SETCURSEL, 3, 0);
        send(main, WM_COMMAND, MAKEWPARAM(app::CmdLanguage, CBN_SELCHANGE), (LPARAM)languageCombo2);
        CHECK(textOf(GetDlgItem(main, app::CmdRecordVideo)) == L"ビデオを録画");
        CHECK(textOf(GetDlgItem(main, app::CmdSelectAndRecord)) == L"GIF を録画");
        CHECK(textOf(GetDlgItem(main, app::CmdShot)) == L"スクリーンショット");
        CHECK(waitUntil(3000, [&] { return contains(readTextFile(settingsPathLang), L"language=ja"); }));
        send(languageCombo2, CB_SETCURSEL, 0, 0);
        send(main, WM_COMMAND, MAKEWPARAM(app::CmdLanguage, CBN_SELCHANGE), (LPARAM)languageCombo2);
        CHECK(textOf(status) == L"就绪。");
        CHECK(waitUntil(3000, [&] { return contains(readTextFile(settingsPathLang), L"language=zh-CN"); }));

        // 德文（第 4 项）的倒计时提示在 512 像素的状态行中折为两行，主窗口相应增高一行。
        // 简体的所有状态句都放得进一行，所以拿德文看得出差别；文字全部拿宽字符字面量比对（ui_smoke 不链 xrec_core）
        send(languageCombo2, CB_SETCURSEL, 4, 0);
        send(main, WM_COMMAND, MAKEWPARAM(app::CmdLanguage, CBN_SELCHANGE), (LPARAM)languageCombo2);
        CHECK(textOf(GetDlgItem(main, app::CmdRecordVideo)) == L"Video aufzeichnen");
        CHECK(textOf(GetDlgItem(main, app::CmdSelectAndRecord)) == L"GIF aufzeichnen");
        CHECK(textOf(GetDlgItem(main, app::CmdShot)) == L"Screenshot");
        CHECK(textOf(status) == L"Bereit.");  // 空闲那句一行
        CHECK(waitUntil(3000, [&] { return contains(readTextFile(settingsPathLang), L"language=de"); }));
        const UINT mainDpi = GetDpiForWindow(main);
        // 状态行的上下沿分别取整。120 DPI 下 GIF 页一行实际高 22，反算再取整会变成 17。
        const auto scaled = [&](int value) { return MulDiv(value, (int)mainDpi, 96); };
        const auto statusHeight = [&](util::Page page, int lines) {
            const int top = util::kMainPageTop96 + util::pageRowCount(page) * util::kMainRowHeight96 + 20;
            return scaled(top + lines * util::kMainStatusLine96) - scaled(top);
        };
        const auto heightPx = [](HWND window) {
            RECT box = {};
            GetWindowRect(window, &box);
            return (int)(box.bottom - box.top);
        };
        CHECK_EQ(heightPx(status), statusHeight(util::Page::Common, 1));

        // 倒计时：状态行写德文的 CountdownWithKey（热键是设置里的 Ctrl+Alt+G），折成两行，控件高 36，
        // 主窗口比空闲时恰好多一行（18）。记下倒计时窗口的高，和回到空闲之后比——打开选区器时主窗口
        // 已按流程的类型切到 GIF 页（startSelection 里 setPage），页高和通用页不同，不能拿切页前的高比
        openSelector();
        dragRegion(160, 160, 320, 240);
        clickStart();
        CHECK(waitUntil(3000, [&] { return countdown() != nullptr; }));
        CHECK(textOf(status) ==
              L"Countdown läuft. Ctrl+Alt+G erneut drücken, um abzubrechen und zur Auswahl zurückzukehren.");
        CHECK_EQ(heightPx(status), statusHeight(util::Page::Gif, 2));
        const int countdownWindow = heightPx(main);
        const int extra = scaled(util::pageClientHeight(util::Page::Gif, 2))
                          - scaled(util::pageClientHeight(util::Page::Gif, 1));

        // 热键取消（回选区器）、再按热键回空闲：状态行回到一行，窗口比倒计时时恰好矮一行。
        // 主窗口重新显示的动画可能还没走完，GetWindowRect 会量到中间值：轮询等落定，等不到才算红
        pressHotkey();
        CHECK(waitUntil(3000, [&] { return countdown() == nullptr && overlay() != nullptr; }));
        cancelSelector();
        CHECK(waitUntil(3000, [&] { return textOf(status) == L"Bereit." && !!IsWindowVisible(main); }));
        CHECK(waitUntil(3000, [&] { return heightPx(status) == statusHeight(util::Page::Gif, 1); }));
        CHECK_EQ(heightPx(main), countdownWindow - extra);

        // 切回「简体中文」（第 0 项），设置写回 zh-CN，再走下面的干净退出
        send(languageCombo2, CB_SETCURSEL, 0, 0);
        send(main, WM_COMMAND, MAKEWPARAM(app::CmdLanguage, CBN_SELCHANGE), (LPARAM)languageCombo2);
        CHECK(textOf(status) == L"就绪。");
        CHECK(waitUntil(3000, [&] { return contains(readTextFile(settingsPathLang), L"language=zh-CN"); }));

        // 干净退出，清掉这一步的设置文件和生成的 GIF（句柄留给 finish 收）
        PostMessageW(main, WM_COMMAND, app::CmdTrayExit, 0);
        CHECK(waitUntil(10000, [&] { return WaitForSingleObject(process.hProcess, 0) == WAIT_OBJECT_0; }));
        for (const std::wstring& name : listGifs(outputDirLang)) {
            DeleteFileW((outputDirLang + L"\\" + name).c_str());
        }
        RemoveDirectoryW(outputDirLang.c_str());
        DeleteFileW(settingsPathLang.c_str());
    }

    return finish(0);
}
