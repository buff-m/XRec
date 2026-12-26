// 全局热键：注册、启动时的回退顺序、文字格式化、和热键控件（msctls_hotkey32）互转。
// 只用 RegisterHotKey，不安装任何键盘钩子。
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <stddef.h>

#include "i18n.h"

namespace hotkey {

struct Combo {
    UINT mods = MOD_CONTROL | MOD_ALT;  // MOD_ALT / MOD_CONTROL / MOD_SHIFT / MOD_WIN 的组合
    UINT vk = 'G';
};

constexpr UINT kNoRepeat = 0x4000;  // MOD_NOREPEAT：按住不放只触发一次

// 至少带一个修饰键，键值在合法范围内。
bool valid(Combo combo);

// 格式化成「Ctrl+Alt+G」这样的文字。vk 为 0（没有可用热键）时随当前语言写「（无）」（中文）/「(None)」（英文）。
// 功能键的名字（空格这类）按当前语言输出
void formatText(Combo combo, wchar_t* text, size_t textChars);

// 同上，但语言由调用方指定：日志里要用（log.txt 的启动热键行永远是英文，
// ui_smoke [1] 按英文核对，界面语言换成哪种都不变）
void formatTextFor(i18n::Lang lang, Combo combo, wchar_t* text, size_t textChars);

// 把组合拆成一个个键的名字（画键帽用）：修饰键在前，顺序固定是 Ctrl、Alt、Shift、Win，最后是主键。
// vk 为 0（没有可用热键）时 partCount 返回 0
int partCount(Combo combo);
// 第 index 个键的名字（index 小于 partCount），如「Ctrl」「G」
void partText(Combo combo, int index, wchar_t* text, size_t textChars);

// 和 msctls_hotkey32 控件互转。控件里没有热键时 fromControl 返回的 Combo 的 vk 为 0。
Combo fromControl(HWND control);
void toControl(HWND control, Combo combo);

// 依次尝试 combos 里的组合，注册第一个成功的（带 MOD_NOREPEAT），结果写进 chosen（可为空）。
// 全部失败返回 false；已有的注册保持不动。
bool registerFirst(HWND window, int id, const Combo* combos, int count, Combo* chosen);
void unregister(HWND window, int id);

// 按「首选 → Ctrl+Alt+Shift+<fallbackVk> → Ctrl+Shift+<fallbackVk>」生成最多 3 个候选组合，
// 跳过不合法的组合、去掉与 avoid 中已生效组合（vk != 0）冲突的项，以及候选自身的重复项。返回写入 out 的个数
int buildCandidates(Combo preferred, UINT fallbackVk, const Combo* avoid, int avoidCount, Combo out[3]);

}  // namespace hotkey
