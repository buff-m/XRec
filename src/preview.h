// 预览窗：循环播放刚生成的 GIF。窗口能拉着边框拉伸、能最小化和最大化：画面区是客户区最上面的一整条黑底，画面在里面
// 等比居中（区大了就放大、小了就缩小），下面是工具条（复制 / 重录 / 打开文件夹，三个带提示的图标按钮）和信息、路径两行；
// 解码和复制失败时，原因写在信息行上，
// 不额外增加行数，以免错误提示改变画面区的大小。
// 按钮不在这里处理：转发成主窗口的 WM_COMMAND（命令 ID 见 app.h）。
// 主窗口只跟这个文件打交道：视频文件（.mp4）交给播放器（player.cpp），给出去的 Preview* 照样能用
// （destroy / setCopied / setCopyFailed 都会转过去，关掉时通知的也是同一条消息）。
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace theme {
class Canvas;
struct ButtonState;  // 一次绘制时按钮的状态（theme.h）。paintToolButton 的参数用
}

namespace player {
struct Player;
}

namespace preview {

// 预览窗和播放器里只读文字控件的 ID（按钮用的是 app.h 里的命令 ID）。InfoTime（「已播放 / 总时长」）只有播放器有。
// 要说的东西（复制失败的原因、文件解不开的原因）不单独占一行，写在信息行（InfoMeta）里
enum InfoControl { InfoMeta = 201, InfoPath = 202, InfoTime = 204 };

// 复制的结果：定「复制」按钮画成什么（自动复制成功之后是对勾，失败时按钮不变）和信息行上的说明
enum class CopyState { Normal, Copied, Failed };

struct Preview;

// 打开预览窗，循环播放 path。path 是视频文件（.mp4）时开的是播放器，停在第一帧（这时 fps 用不上）。
// region 是这次录制的区域：窗口在它所在的显示器上居中；
// fps 只用来显示。copy 是「复制」按钮最初的样子（自动复制模式下已经不是「复制」）。
// note 是录的时候声音出的事（可以为空），播放器把它写在信息行上（「录视频的声音」设计文档 6.4）；GIF 预览窗不用它。
// 文件解不开（被改动、太大）时窗口照样打开，只是画面处显示「无法预览」。
// 失败（窗口建不出来）返回 nullptr。
Preview* show(HWND owner, const wchar_t* path, RECT region, int fps, CopyState copy, const wchar_t* note);
void destroy(Preview* preview);  // 传空指针什么也不做；不会通知 owner
// 预览窗自己关掉时（关闭按钮、Esc、复制后的自动关窗），在关闭的过程中**同步**给 owner 发
// app::kMsgPreviewClosed：处理这条消息返回之后，owner 手里的指针就已经失效了

// 复制成功：按钮变成「已复制」的样子（淡底的对勾）。byUser 为真（用户点的「复制」）时，约 0.6 秒后自动关窗并通知 owner。
void setCopied(Preview* preview, bool byUser);
// 复制失败：按钮不变，原因写在信息行上（红字），不关窗
void setCopyFailed(Preview* preview);
// 语言切换后按当前语言刷新窗口：视频把手转给播放器（note 的含义见 player::refreshLanguage），
// GIF 预览窗换标题、三个按钮的文字和悬停提示、元信息、解不开的原因，再整窗重画。传空指针无事
void refreshLanguage(Preview* preview, const wchar_t* note = nullptr);
// 退出程序之前调用：等播放器的解码线程退出（最多 timeoutMs 毫秒），在 destroy 之后。
// 原因和上限见 player.h 的 waitForDecoder
void waitForPlayer(DWORD timeoutMs);

// GIF 预览窗和播放器（player.cpp）共用的几样：窗口的样式、排版的数字、窗口的排法、工具条那一行。
// 主窗口不用这里的东西。尺寸都是 96 DPI 下的像素
namespace detail {

// 播放器收掉了（player.cpp 的 destroy 里调用）：show 为它给主窗口的那个把手里不再留着它的指针。
// 只清指着这一个播放器的把手：收掉的不是它的话（现在不会有第二个播放器）把手不能跟着失效
void videoClosed(player::Player* player);

// 给两个窗口的类设上程序的图标（标题栏左上角、任务栏、Alt+Tab 用的；图标是 exe 里的 1 号资源，同主窗口）。
// 大图标是 LoadIcon 的默认档；小图标按系统的小图标尺寸从图标文件里另挑一档（里面有 16 / 24 / 32 / 48 / 256），标题栏用的是它，
// 不劳系统把大图标缩小。类的 hInstance 要先填好
void setProgramIcon(WNDCLASSEXW* cls);

// 两个窗口的样式：有标题栏、最小化和最大化按钮、能拖着边框拉伸。扩展样式让它不再是「工具窗口」：
// 任务栏上有它的按钮、Alt+Tab 里也有它。窗口仍然由主窗口拥有（在主窗口上面、跟着程序退出）
constexpr DWORD kWindowStyle =
    WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_THICKFRAME;
constexpr DWORD kWindowExStyle = WS_EX_APPWINDOW;

// 窗口最窄这么宽（客户区）：再窄工具条（播放器还有播放条）就放不下了
constexpr int kMinimumWidth96 = 400;
// 拉伸时画面区（客户区最上面那一整条，画面在里面居中）最少这么高
constexpr int kMinimumPictureHeight96 = 120;
// 文件解不开时：画面区的高是 kPlaceholderHeight96（宽就是窗口的宽），「无法预览 / 无法播放」写在正中一块
// kPlaceholderWidth96 宽的地方（它还在画面区的正中）
constexpr int kPlaceholderWidth96 = 320;
constexpr int kPlaceholderHeight96 = 200;
// 画面区的底色，和文件解不开时那一行字的颜色。画面正常时黑边不跟高对比度走（画面自己就不跟）；
// 解不开时那一块跟系统走（见 drawPlaceholder）
constexpr COLORREF kStageColor = RGB(0, 0, 0);
constexpr COLORREF kStageText = RGB(0xC2, 0xC8, 0xD0);

constexpr int kMargin96 = 12;         // 左右和底下的边距：播放条、工具条、信息、路径这几行留的（画面区不留）
constexpr int kLineHeight96 = 18;     // 信息、路径一行的高
constexpr int kRowHeight96 = 30;      // 工具条、播放条一行的高（里面的按钮 26 高）
constexpr int kButtonHeight96 = 26;   // 工具条、播放条上的图标按钮
constexpr int kIconButtonWidth96 = 32;  // 工具条上三个图标按钮的宽（同播放条上的「播放」「静音」）
constexpr int kOptionHeight96 = 22;   // 播放器倍速那一组的三个分段按钮（排在 26 高的轨道里）
// 画面下面那些一共多高：播放条（只有视频有，紧贴画面区）、间隔 4、工具条、信息、路径，连它们之间的间隔和底边距——
// GIF 90、视频 120
constexpr int belowHeight96(bool video) { return video ? 120 : 90; }
// 同上，按窗口的 DPI 换算。一项一项换算再相加，和排版时一项一项排出来的结果一致（整块换算的话四舍五入会差一两个像素）
int belowHeight(HWND window, bool video);

// 拉伸的下限：整扇窗口至少这么大——客户区宽 kMinimumWidth96、高是画面区 kMinimumPictureHeight96 和画面下面那些
// 加起来（给 WM_GETMINMAXINFO 的 ptMinTrackSize；按窗口现在所在显示器的 DPI 换算外框）
void minimumTrackSize(HWND window, bool video, POINT* size);

// 96 DPI 下的像素换算到这个窗口的 DPI
int scaled(HWND window, int value96);
// 新建一个子控件（文字控件、按钮）：位置和大小先都是 0，由各窗口的排版函数排。字用 font
HWND addChild(HWND parent, const wchar_t* className, const wchar_t* text, DWORD style, int id, HFONT font);
// 只把 outer 里落在 inner 之外的四条边刷成一种颜色（inner 那一块不碰）。画在窗口 DC 上和画在画布上各一个
void fillAround(HDC dc, const RECT& outer, const RECT& inner, HBRUSH brush);
void fillAround(theme::Canvas& canvas, const RECT& outer, const RECT& inner, COLORREF color);
// 文件解不开时画面区那一块：黑的底（高对比度下是窗口色），imageRect 的正中一行浅灰字（「无法预览」「无法播放」）。
// stage 是画面区、update 是要画的那一块（都是客户区坐标），background 是窗口的底色（画面区以外铺它）。
// 全是 GDI，不依赖 Direct2D
void drawPlaceholder(HDC dc, const RECT& update, const RECT& stage, const RECT& imageRect, UINT dpi,
                     const wchar_t* text, COLORREF background);
// 「复制」按钮的窗口文字（平常「复制」，自动复制成功之后「已复制」；失败时不变），和要写进信息行的说明（没有就是空串）
void copyText(CopyState copy, const wchar_t** label, const wchar_t** note);
// 工具条那一行：「复制」「重录」「打开文件夹」，三个图标按钮（32 宽、26 高）在 30 高的一行里，从 (left, top) 起横着排，
// 之间留 4。三个一样宽，位置不会变
void layoutButtonRow(HWND window, HWND (&buttons)[3], int left, int top);
// 工具条上三个图标按钮的画法（styleButton 的 painter，GIF 预览窗和播放器共用）：哪一个是哪一个按命令 ID 定；
// 「复制」在复制成功之后画的是一个对勾（看 copy 指着的那个结果）。context 传一个 ToolIcon
struct ToolIcon {
    int command;            // app::CmdPreviewCopy / CmdPreviewReRecord / CmdPreviewOpenFolder
    const CopyState* copy;  // 只有「复制」用，别的按钮给空指针
};
void paintToolButton(theme::Canvas& canvas, const RECT& client, const theme::ButtonState& state, void* context);
// 悬停提示（系统的工具提示控件）：给 buttons 里的每个控件登记一条，文字就是控件自己的窗口文字，鼠标停约半秒出来。
// 建不出来返回空：没有提示，别的不受影响。提示控件归 window 所有，窗口销毁时跟着销毁
HWND createToolTips(HWND window, const HWND* buttons, int count);
// 某个控件的窗口文字变了之后（「复制」→「已复制」）提示跟着换。tips 为空什么都不做
void updateToolTip(HWND tips, HWND control);
// 按客户区的大小定窗口的大小（外框按 kWindowStyle / kWindowExStyle 算），放在 region 所在的显示器上。
// center 为真（刚打开）时在工作区居中，窗口比工作区还高时顶对齐；为假（挪到了缩放比例不同的显示器上）时
// 左上角保持不动——用户把窗口拖到哪儿就留在哪儿——只别伸到屏幕外面
void placeWindow(HWND window, RECT region, int clientWidth, int clientHeight, bool center);

}  // namespace detail

}  // namespace preview
