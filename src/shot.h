#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "whiteboard.h"

// 定格选区截图与原图标注模块。
// 触发后立即静默抓取整张虚拟桌面并铺在全屏顶层窗口 xrec_Shot 上定格，支持窗口快照预选、框选、
// 调整/平移选区、9 种标注工具（含马赛克与原地文字框）、浮动工具条 xrec_ShotBar，以及最终选区合成回传（连同选区在屏幕上的位置）。
namespace shot {

enum class Action { Cancel, Copy, Save, Pin };

struct Result {
    Action action = Action::Cancel;
    const unsigned char* bgrx = nullptr;  // action != Cancel 时有效（紧凑 BGRX，自上而下，每行 width * 4）
    int width = 0;
    int height = 0;
    // 选区在屏幕上的矩形，坐标单位为物理像素。
    // action != Cancel 时有效，首次贴图按这个矩形定位。
    RECT screen = {};
};

// 同步通知宿主截图结束（SendMessageW）：wParam = (WPARAM)Action，lParam = (LPARAM)const Result*。
// Result::bgrx 仅在消息处理期间有效，消息返回后由本模块释放。
constexpr UINT kMsgShotFinished = WM_APP + 16;

// 标注的粗细变了（滚轮、快捷档）：PostMessage 给宿主，lParam 是 board::packWidths 打包的四个值（线、荧光笔、
// 文字、马赛克，各占一个字节）。发完这条截图可能马上就关了，宿主不要回头问
constexpr UINT kMsgShotWidths = WM_APP + 18;

// 开启一次定格截图会话（已打开时直接返回 true）。
// preference 非空时沿用其颜色与粗细偏好（默认不激活标注工具，先进入选区调整态）。
// lens 为假（设置里的开关，默认关）时这次会话不建、不显示放大镜：拖框 / 拖边角 / 平移、按住 Alt 都不出，
// 复制色值和单按 Shift 切格式也自然不起作用。
// infoDialog 非空时，截图窗口归这个可点选的对话框所有，结束通知仍发给 owner。
bool begin(HWND owner, const whiteboard::Preference* preference = nullptr, bool lens = true, HWND infoDialog = nullptr);
// 强行关闭并清理全部窗口与内存，不向宿主发送 kMsgShotFinished。
void close();
bool isOpen();

namespace detail {

// 计算工具条位置：默认放选区下方，下方放不下翻到上方，再放不下贴选区底内侧，水平钳回 monitorWork。
POINT placeBar(RECT selection, int barW, int barH, int gap, RECT monitorWork);
// 整体平移选区并钳回 screen（保持宽高不变）。
RECT moveSelection(RECT selection, int dx, int dy, RECT screen);
HWND window();
HWND barWindow();
bool barButtonRect(int index, RECT* out);
// 测试用：限定定格与交互区域（屏幕坐标）；宽或高 <= 0 时恢复整张虚拟桌面。
void setArea(int left, int top, int width, int height);
// 测试用：读回四类粗细；画布上最后一笔的粗细（96 DPI 的像素；文字是字号），没有返回 -1
board::Widths widths();
int lastStrokeWidth96();
// 测试用：工具条右下角现在显示的提示文字
const wchar_t* barHint();
// 放大镜的卡片摆在哪：默认在光标右下方 gap 像素处；右边放不下
// 翻到光标左边、下边放不下翻到上边；翻完还出界时钳回 monitorWork。返回卡片（不含投影留白）的矩形。纯函数
RECT lensCardRect(POINT cursor, SIZE card, int gap, const RECT& monitorWork);
// 「#3E63DD」（大写）或「rgb(62, 99, 221)」。纯函数
void formatColorText(COLORREF color, bool hex, wchar_t* out, size_t cap);
// 定格底图上 (x, y) 那一点的颜色；出界先夹到定格的屏幕里再取。会话没开着（没有底图）返回 0
COLORREF origPixelAt(int x, int y);
// 放大镜测试接口。会话未开始或放大镜未显示时，
// 返回假 / 空串（不是空指针：用例直接拿去 wcscmp，条件不成立时要的是断言红，不是崩）。
// 文字指向模块里共用的一块缓冲，下一次调用之前有效
bool lensVisible();
bool lensRect(RECT* out);            // 放大镜窗口在屏幕上的矩形
int lensRefreshCount();              // 测试口：到眼下为止放大镜真正重画了几次（刷新合并的用例看它）
const wchar_t* lensColorText();      // 色值那一截（formatColorText 的输出）
const wchar_t* lensCoordText();      // 坐标那一截（L"440, 380"）
const wchar_t* lensNote();           // 「已复制 / 复制失败」，没有时是空串
// 测试口：读取最近一次鼠标消息对应的取样点（刷新合并到定时器之后，
// 用例泵消息等 tick 时可能被系统补发的真实光标 WM_MOUSEMOVE 改掉，用例要先现读它再核对位置）
bool lensSamplePoint(POINT* out);
// 「约束键（Shift）按着吗」。生产是 GetKeyState；单元测试换成自己说了算的（不去真按键盘）。
// 传空指针恢复成真的读
void setConstraintReader(bool (*reader)());
// 「Ctrl 按着吗」（Ctrl+Z / Ctrl+Shift+Z / Ctrl+Y / Ctrl+C / Ctrl+S 都走它）。生产是 GetKeyState；
// 单元测试换成自己说了算的（测试里按不下真的 Ctrl）。传空指针恢复成真的读
void setControlKeyReader(bool (*reader)());
// 「Alt 按着吗」（kTimerLens 的续期条件：按住 Alt 时放大镜不收）。生产是 GetAsyncKeyState；
// 单元测试换成自己说了算的——测试里的 Alt 是合成消息，真键状态看不见，悬停选窗那支又不续
// lensHoldUntil。若读取真实键态，放大镜会在 300 毫秒后收起，导致测试偶发失败。
// 传空指针恢复读取真实键态。
void setAltKeyReader(bool (*reader)());
// 「重做」等按钮现在能不能点（白板的 detail 里有同名的；截图、贴图之前没有，新用例要它）
bool barButtonEnabled(int index);
// 测试用：读回当前的选区（屏幕坐标）。会话没开着、还没有选区时返回假
bool selection(RECT* out);

}  // namespace detail

}  // namespace shot
