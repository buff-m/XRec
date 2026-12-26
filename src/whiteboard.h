#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "board.h"

// 白板的画布与浮动工具条：画布盖住整个虚拟桌面、平时点穿、按住修饰键才接鼠标；工具条置顶不激活，仅在录制中或白板截图瞬态按需排除出抓屏。
// 支持随手画 / 直线 / 箭头 / 矩形 / 圆形 / 荧光笔 / 文字框与文字笔画 / 橡皮、撤销与清空、颜色与粗细切换。
// 颜色和粗细等偏好与截图、贴图共用。
namespace whiteboard {

struct Preference {
    board::Tool tool = board::Tool::Freehand;
    int colorIndex = 0;   // 0..4（board::kColors 的下标）
    board::Widths widths;  // 四类各记一个粗细（线、荧光笔、文字、马赛克；滚轮设计文档 4.2）
};

struct Config {
    Preference preference;
    int modifier = 0;           // 0 = Ctrl，1 = Shift，2 = Alt
    bool hasBarPosition = false;
    int barX = 0;
    int barY = 0;
};

// 打开画布（已经开着就是无事）。owner 是主窗口（窗口被连带销毁时画布自己收尾）。
// config 非空时按其中的工具偏好与修饰键初始化（越界项钳位到合法范围）。
// 失败返回 false（窗口、位图建不出来），什么都不留
bool begin(HWND owner, const Config* config = nullptr);
// 关掉：窗口、位图、笔画全放掉，再打开是一张空的
void close();
bool isOpen();
// 撤销上一步（正在画一笔或正在擦时不动作）
void undo();
// 重做上一步被撤销的（正在画一笔或正在擦时不动作）
void redo();
// 清空画布上全部活着的笔画，算撤销栈里的一步（正在画一笔或正在擦时不动作）
void clear();
// 文字框开着就确定落字并关闭；没开无事（供工具条按钮及后续复制 / 保存调用）
void commitText();
// 把欠着的重画立刻做掉（平时重画合在 12 毫秒的定时器里）：复制、保存要抄屏幕，先调它，抄到的才是现在画布上的样子。
// 没开着、没欠着都是无事
void flushRepaint();
// 切换画画时按住的修饰键：0 = Ctrl，1 = Shift，2 = Alt（越界按 0）
void setModifier(int modifier);
// 真正处于录制抓帧（Recording）状态时为 true：工具条和悬停提示动态切为排除抓屏（老系统退回隐藏）。
// 跨白板开合保留，录制中打开白板会在显示前直接生效。
void setRecordingExcluded(bool active);
// 白板「复制为图片 / 存成 PNG」抓屏前临时排除工具条与悬停提示。
// 若本次调用使工具条从未排除变为排除（或隐藏），返回 true（调用方需等 DWM 刷新再抓屏）；若已在排除态返回 false。
bool beginSnapshotExclusion();
// 结束白板截图的临时排除；若当前仍在录制中则维持排除态不撤销。
void endSnapshotExclusion();
// 当前的工具、颜色下标与四类粗细
Preference preference();
// 工具条当前窗口左上角屏幕坐标，供主窗口 kMsgBoardMoved 记住位置
bool barPosition(POINT* out);
// 工具条所在显示器的整个 rcMonitor 矩形，供复制 / 保存截图
bool monitorRect(RECT* out);
// 复制反馈：0 正常、1 已复制、2 复制失败；非 0 时 2 秒后自动恢复正常
void setCopyFeedback(int state);
// 保存反馈：0 正常、1 已保存、2 保存失败；非 0 时 2 秒后自动恢复正常
void setSaveFeedback(int state);
// 语言切换后的热刷新（白板开着才有事）：换全部按钮的悬停提示文字并重画工具条
void refreshLanguage();

namespace detail {

// 「修饰键按着吗」。生产是 GetAsyncKeyState（左右两个键都算）；单元测试换成自己说了算的，不去真按键盘
typedef bool (*ModifierReader)();
void setModifierReader(ModifierReader reader);
// 「约束键按着吗」：画图按键是 Shift 时约束键是 Ctrl，其余是 Shift。
// 生产是 GetAsyncKeyState；单元测试换成自己说了算的，不去真按键盘。传空指针恢复成真的读
void setConstraintReader(ModifierReader reader);
// 约束键是哪一个：画图按键是 Shift（modifier == 1）时是 Ctrl，其余是 Shift。纯函数，测试只测这个映射；
// 默认读法按真键状态去读它，和画图按键的 modifierHeld 一样不在单元测试里真按
int constraintKey(int modifier);
// 测试用：现在按住的是哪一个键（0 Ctrl、1 Shift、2 Alt）；有没有欠着的重画
int modifier();
bool repaintPending();
// 测试用：关掉就只走 GDI 的兜底画法（模拟 Direct2D 用不了的机器）。默认开着
void setRenderer(bool enabled);
// 测试用：换工具（工具条上点按钮改的是同一个状态）。默认随手画
void setTool(board::Tool tool);
// 测试用：换颜色（0..4），越界忽略
void setColor(int colorIndex);
// 测试用：换四类粗细（不在档上的取最近的一档）；读回四类粗细
void setWidths(const board::Widths& widths);
board::Widths widths();
// 测试用：画布上最后一笔的粗细（96 DPI 的像素；文字是字号），没有返回 -1
int lastStrokeWidth96();
// 测试用：工具条右下角现在显示的提示文字
const wchar_t* barHint();
// 测试用：往当前打开的画布表里加一笔文字并排重画
bool addTextStroke(COLORREF color, int size96, UINT dpi, RECT bounds, const wchar_t* text,
                   const unsigned char* coverage);
// 测试用：把画布限定在虚拟桌面里的一块（屏幕坐标）。宽或高是 0 就是整个虚拟桌面（默认）。
// 单元测试用一小块：盖住整个桌面、又不点穿的窗口会把用户正在点的鼠标吃掉，每读一个像素也要贴一整张位图
void setArea(int left, int top, int width, int height);
// 测试用：把画布「重建」到虚拟桌面里的一块（屏幕坐标），走的就是 WM_DISPLAYCHANGE 那一条路
// （真的拔屏、改分辨率造不出来）。宽或高不是正数、或者新的位图分不出来返回假
bool rebuildCanvas(int left, int top, int width, int height);
// 测试用：画布窗口、浮动工具条窗口、当前打开的文字框外层窗口及里面的 EDIT 控件
HWND window();
HWND barWindow();
bool barButtonRect(int index, RECT* out);
bool barButtonEnabled(int index);
bool barLayered();
HWND textWindow();
HWND editWindow();

}  // namespace detail

}  // namespace whiteboard
