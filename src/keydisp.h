// 按键显示（录制辅助设计文档 5.3、6.3）：轮询按着的键，把现在按着的组合画成画面左下角的一块小牌子。
// 只做逻辑和往一帧 BGRX 上画牌子，不碰窗口。轮询只在录制线程上、只在开关开着时进行（GetAsyncKeyState，
// 不装钩子；开关关着时一次都不调）。纯函数的 counts / keyName / prime / feed / visible 留给单元测试直接调，
// poll 经键态读法（detail::setKeyStateReader，生产的读法就是 GetAsyncKeyState）读真实键盘、drawLabel 往帧上画
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <stddef.h>

#include "hotkey.h"

namespace keydisp {

constexpr int kMaxOwnHotkeys = 6;
constexpr ULONGLONG kLingerMs = 1500;        // 全部松开以后还显示多久
constexpr ULONGLONG kModifierDelayMs = 300;  // 只按着修饰键时要按住多久才显示

struct State {
    bool down[256] = {};            // 上一次喂进去的时候每个键按着没有
    bool counted[256] = {};         // 现在按着、而且按 5.3 算数的键
    ULONGLONG pressedAt[256] = {};  // 每个键这一回是什么时候按下去的；0 表示「开始之前就按着」（prime 记的）
    ULONGLONG heldSince = 0;        // 当前这一串是从什么时候开始按着的
    ULONGLONG changedAt = 0;        // 牌子上的字最后一次变化、或者全部松开的时刻
    wchar_t text[48] = {};          // 牌子上的字；空串是不显示
    bool silent = false;            // 这一串是程序自己的热键：全部松开之前不显示
    bool shownMain = false;         // 这一串显示过带主键的牌子了（6.3 第 5 步）；新的一串开始时复位
};

// 这个键算不算数（5.3）。ctrlAltWin 是现在有没有按着 Ctrl、Alt、Win
bool counts(UINT vk, bool ctrlAltWin);
// 键的名字：修饰键、功能键用固定的英文写法，字母数字是它们自己，别的问系统。纯函数
void keyName(UINT vk, wchar_t* out, size_t cap);
// 开始录制、暂停之后继续：把现在按着的键记成「已经按着」，它们不算后来按的，松开再按才显示（5.3）
void prime(State* state, const bool* down);
// 喂一帧按键状态（纯函数，测试直接调）：down 是 256 个键现在按着没有，own 是程序自己的热键
void feed(State* state, const bool* down, ULONGLONG now, const hotkey::Combo* own, int ownCount);
// 现在该不该显示
bool visible(const State* state, ULONGLONG now);
// 读一遍键盘再 feed（GetAsyncKeyState）。开关开着时每拍调一次。现在按着的看高位；两拍之间整按整松的
// 键（快过一拍）靠最低位「自上一次调用以来按过」补上——这一位不可靠（别的程序调 GetAsyncKeyState 也会
// 把它清掉；本程序自己的白板读画图修饰键、截图读 Alt，轮询时也一样消费这位），补上是尽力，漏了退回
// 原来的行为。resume 为真（开始录制、暂停之后继续的那一次）先 prime：
// 之前就按着的键不算后来按的，之前按过又松了的也不算。纯函数的 prime 和 feed 留给测试直接调
void poll(State* state, ULONGLONG now, const hotkey::Combo* own, int ownCount, bool resume = false);
// 把 text 画成一帧画面（32 位自上而下的 BGRX）左下角的小牌子。字的大小按画面的高定；放不下就不画。
// dc 是这一帧所在的 DC（位图已经选在里面）。牌子和牌子上字写过的像素，第 4 个字节置成 255
void drawLabel(HDC dc, unsigned char* bgrx, int width, int height, const wchar_t* text);

namespace detail {

// 键态的读法（GetAsyncKeyState 的替换口子）：poll 一律经它取键态。传空指针恢复成真的读。
// 单元测试的复位装一个「都没按」的函数、不要装空指针——默认读法读的是真键盘，用户碰巧按着键
// 时会把用例带偏（和 setConstraintReader 那几个口子一个规矩）
void setKeyStateReader(SHORT (*reader)(UINT vk));

}  // namespace detail

}  // namespace keydisp
