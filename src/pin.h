#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "whiteboard.h"

// 悬浮贴图与按需标注模块。
// 独立管理无边框永远置顶贴图窗 xrec_Pin、按需展开的浮动工具条 xrec_PinBar、原地文字框 xrec_PinText，
// 支持左键拖动、滚轮缩放（25%..400%，最小边 48px）、右键菜单、9 种标注工具（含马赛克与文字），
// 以及导出合成后的原图分辨率 BGRX。
namespace pin {

enum class ExportAction { Copy, Save };

struct ExportResult {
    ExportAction action = ExportAction::Copy;
    const unsigned char* bgrx = nullptr;  // 合成标注后的原图分辨率 BGRX（仅在消息处理期间有效）
    int width = 0;
    int height = 0;
};

// 同步通知宿主贴图导出（SendMessageW）：wParam = (WPARAM)ExportAction，lParam = (LPARAM)const ExportResult*。
// ExportResult::bgrx 仅在消息处理期间有效；贴图窗保持打开不关闭。
constexpr UINT kMsgPinExport = WM_APP + 17;

// 标注的粗细变了（滚轮、快捷档）：PostMessage 给宿主，lParam 是 board::packWidths 打包的四个值（线、荧光笔、
// 文字、马赛克，各占一个字节）
constexpr UINT kMsgPinWidths = WM_APP + 19;

// 用户拖动 / 缩放了贴图之后，贴图同步通知宿主「我现在在这」（SendMessageW）：wParam = 贴图的编号，
// lParam = (LPARAM)const Placed*，只在消息处理期间有效。宿主只记「当前这最后一张截图」的（设计文档 3.3）
struct Placed {
    POINT topLeft = {0, 0};  // 图画左上角在屏幕上的位置
    int scalePercent = 100;
};
constexpr UINT kMsgPinPlaced = WM_APP + 20;

// 贴图开在哪
struct Placement {
    RECT screen = {0, 0, 0, 0};   // 截图时选区在屏幕上的位置（物理像素）：没调整过时图画开在它的左上角
    bool adjusted = false;        // 这张截图被用户拖动 / 缩放过：下面两项有效
    POINT topLeft = {0, 0};       // 那时图画的左上角在屏幕上的位置
    int scalePercent = 100;       // 那时的缩放
};

// 显示一张置顶贴图窗（原图 BGRX 自上而下，每行 width * 4 字节），开在 placement 指的地方：没调整过是截图时的
// 位置、原大小（不缩小）；调整过是记下的位置和缩放。要开的地方整个落在所有显示器之外时，钳回最近那块显示器的
// 工作区（尺寸不变）。能同时开很多张，每按一次新开一张。
// id 是宿主给这张图的编号（isShowing 按它找；报位置时带回去）。
// preference 非空时沿用其颜色与粗细偏好；默认进入纯贴图态（不显示工具条）。
bool show(HWND owner, const unsigned char* bgrx, int width, int height, const Placement& placement, int id,
          const whiteboard::Preference* preference = nullptr);
// 关闭全部贴图窗及各自的工具条、文字框并释放全部内存。
void close();
bool isOpen();             // 还有贴图开着
bool isShowing(int id);    // 这个编号的贴图还开着
int count();               // 开着几张

// 截图定格的那一瞬不画阴影（设计文档 5.2）：主窗口在 shot::begin 前后调。
// 返回真：有选中的贴图重画过，调用方要等它上了屏再抓屏
bool setShadowsSuspended(bool suspended);

// 语言切换后的热刷新：遍历每一张开着的贴图，换它工具条全部按钮的悬停提示并重画工具条（没开着就是无事）
void refreshLanguage();

namespace detail {

// 缩放百分比钳位到 [25, 400]。
int clampScalePercent(int percent);
// 客户区坐标（[0, viewW) × [0, viewH)）映射到原图坐标（[0, imgW) × [0, imgH)）。
POINT mapClientToImage(POINT client, int viewW, int viewH, int imgW, int imgH);
// 贴图想开在哪一块（设计文档 3.2、3.3）：没调整过是 screen 的左上角、原大小；调整过是 topLeft、按 scalePercent。
// 返回缩放的百分比。纯函数
int wantedRect(const Placement& placement, int imgW, int imgH, RECT* out);
// 图画在屏幕上的矩形（不含窗口四周留给投影的边）；那张已经关了返回假
bool imageRect(HWND pin, RECT* out);
// 窗口四周的边：左、上、右各 side 像素，下 bottom 像素（按贴图所在显示器的 DPI 算）
bool margins(HWND pin, int* side, int* bottom);
bool isSelected(HWND pin);           // 有键盘焦点（选中的）：焦点在它的窗口上，或者在它的文字框里
void resetSize(HWND pin = nullptr);  // 右键菜单「还原大小（100%）」做的那一件事；测试用
// 现在的缩放；那张已经关了返回 0
int scalePercent(HWND pin);
// 下面的读取函数都能用 pin 指明是哪一张，不指明就是最新的那张；那张已经关了返回空 / 假 / 0：
HWND window();                               // 最新的那张的贴图窗
HWND barWindow(HWND pin = nullptr);
HWND textWindow(HWND pin = nullptr);         // 原地文字框 xrec_PinText（没开着时为空）
HWND editWindow(HWND pin = nullptr);         // 文字框里的编辑框
bool barButtonRect(int index, RECT* out, HWND pin = nullptr);
// 测试用：读回四类粗细；画布上最后一笔的粗细（96 DPI 的像素；文字是字号），没有返回 -1
board::Widths widths(HWND pin = nullptr);
int lastStrokeWidth96(HWND pin = nullptr);
// 测试用：工具条右下角现在显示的提示文字（指向模块里共用的一块缓冲，下一次调用之前有效）
const wchar_t* barHint(HWND pin = nullptr);
// 「约束键（Shift）按着吗」。生产是 GetKeyState；单元测试换成自己说了算的（不去真按键盘）。
// 传空指针恢复成真的读
void setConstraintReader(bool (*reader)());
// 「Ctrl 按着吗」（重做、复制 / 存成都走它；不透明度也用它）。
// 生产是 GetKeyState；单元测试换成自己说了算的（测试里按不下真的 Ctrl）。传空指针恢复成真的读
void setControlKeyReader(bool (*reader)());
// 这张贴图的不透明度（20–100）；那张已经关了返回 0
int opacityPercent(HWND pin = nullptr);
// 右键菜单「不透明度」那一项的文字（制表符后面是快捷键，Windows 菜单把它靠右对齐显示）；测试核对用
const wchar_t* opacityMenuLabel();
// 「重做」等按钮现在能不能点（不指明 pin 是最新的那张；那张已经关了返回假）
bool barButtonEnabled(int index, HWND pin = nullptr);

}  // namespace detail

}  // namespace pin
