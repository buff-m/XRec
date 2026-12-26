#include "hotkey.h"

#include <stdio.h>
#include <string.h>

#include <commctrl.h>

#include "i18n.h"

namespace hotkey {
namespace {

// 把按键写成文字：字母和数字用大写字符，F1–F24 写成 F<n>，常见功能键按给定语言输出，其余的问系统要名字
void keyName(i18n::Lang lang, UINT vk, wchar_t* name, size_t nameChars) {
    if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) {
        name[0] = (wchar_t)vk;
        name[1] = 0;
        return;
    }
    if (vk >= VK_F1 && vk <= VK_F24) {
        _snwprintf_s(name, nameChars, _TRUNCATE, L"F%u", vk - VK_F1 + 1);
        return;
    }
    const wchar_t* known = nullptr;
    switch (vk) {
        case VK_SPACE:  known = i18n::trFor(lang, i18n::Id::KeySpace); break;
        case VK_RETURN: known = i18n::trFor(lang, i18n::Id::KeyEnter); break;
        case VK_ESCAPE: known = i18n::trFor(lang, i18n::Id::KeyEsc); break;
        case VK_TAB:    known = i18n::trFor(lang, i18n::Id::KeyTab); break;
        case VK_BACK:   known = i18n::trFor(lang, i18n::Id::KeyBackspace); break;
        case VK_DELETE: known = i18n::trFor(lang, i18n::Id::KeyDelete); break;
        case VK_INSERT: known = i18n::trFor(lang, i18n::Id::KeyInsert); break;
        case VK_HOME:   known = i18n::trFor(lang, i18n::Id::KeyHome); break;
        case VK_END:    known = i18n::trFor(lang, i18n::Id::KeyEnd); break;
        case VK_PRIOR:  known = i18n::trFor(lang, i18n::Id::KeyPageUp); break;
        case VK_NEXT:   known = i18n::trFor(lang, i18n::Id::KeyPageDown); break;
        case VK_UP:     known = i18n::trFor(lang, i18n::Id::KeyUp); break;
        case VK_DOWN:   known = i18n::trFor(lang, i18n::Id::KeyDown); break;
        case VK_LEFT:   known = i18n::trFor(lang, i18n::Id::KeyLeft); break;
        case VK_RIGHT:  known = i18n::trFor(lang, i18n::Id::KeyRight); break;
    }
    if (known) {
        wcsncpy_s(name, nameChars, known, _TRUNCATE);
        return;
    }
    // 小键盘、方向键这类要分左右键的，得把「扩展键」标志放在参数的高位
    const UINT extended = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC_EX);
    const LONG parameters = (LONG)(((extended & 0xFF) << 16) | ((extended & 0x100) ? 1L << 24 : 0));
    if (!extended || !GetKeyNameTextW(parameters, name, (int)nameChars)) {
        _snwprintf_s(name, nameChars, _TRUNCATE, L"(0x%02X)", vk);
    }
}

// 热键控件里修饰键的标志位（HOTKEYF_*）和 RegisterHotKey 的 MOD_* 数值并不相同：
// Shift、Alt 两个位是互换的，所以两边要各转一次。控件里没有 Win 修饰键。
UINT controlFlags(UINT mods) {
    UINT flags = 0;
    if (mods & MOD_SHIFT) flags |= HOTKEYF_SHIFT;
    if (mods & MOD_CONTROL) flags |= HOTKEYF_CONTROL;
    if (mods & MOD_ALT) flags |= HOTKEYF_ALT;
    return flags;
}

UINT registerMods(UINT flags) {
    UINT mods = 0;
    if (flags & HOTKEYF_SHIFT) mods |= MOD_SHIFT;
    if (flags & HOTKEYF_CONTROL) mods |= MOD_CONTROL;
    if (flags & HOTKEYF_ALT) mods |= MOD_ALT;
    return mods;
}

}  // namespace

// 和 settings.cpp 里的 validHotkey 是同一条规则（settings 不依赖 hotkey 模块，所以各写了一份；改规则时两处一起改）
bool valid(Combo combo) {
    constexpr UINT known = MOD_ALT | MOD_CONTROL | MOD_SHIFT | MOD_WIN;
    return combo.vk >= 1 && combo.vk <= 0xFE && (combo.mods & known) != 0 && (combo.mods & ~known) == 0;
}

void formatTextFor(i18n::Lang lang, Combo combo, wchar_t* text, size_t textChars) {
    if (!text || textChars == 0) return;
    if (!combo.vk) {
        wcsncpy_s(text, textChars, i18n::trFor(lang, i18n::Id::HotkeyNone), _TRUNCATE);
        return;
    }
    wchar_t name[64] = {};
    keyName(lang, combo.vk, name, 64);
    _snwprintf_s(text, textChars, _TRUNCATE, L"%ls%ls%ls%ls%ls",
                 combo.mods & MOD_CONTROL ? L"Ctrl+" : L"", combo.mods & MOD_ALT ? L"Alt+" : L"",
                 combo.mods & MOD_SHIFT ? L"Shift+" : L"", combo.mods & MOD_WIN ? L"Win+" : L"", name);
}

void formatText(Combo combo, wchar_t* text, size_t textChars) {
    formatTextFor(i18n::language(), combo, text, textChars);
}

int partCount(Combo combo) {
    if (!combo.vk) return 0;
    const UINT modifiers[] = {MOD_CONTROL, MOD_ALT, MOD_SHIFT, MOD_WIN};
    int count = 1;  // 主键
    for (UINT modifier : modifiers) {
        if (combo.mods & modifier) ++count;
    }
    return count;
}

void partText(Combo combo, int index, wchar_t* text, size_t textChars) {
    if (!text || textChars == 0) return;
    // 顺序和 formatText 一样
    const struct {
        UINT mod;
        const wchar_t* name;
    } modifiers[] = {{MOD_CONTROL, L"Ctrl"}, {MOD_ALT, L"Alt"}, {MOD_SHIFT, L"Shift"}, {MOD_WIN, L"Win"}};
    int seen = 0;
    for (const auto& modifier : modifiers) {
        if (!(combo.mods & modifier.mod)) continue;
        if (seen == index) {
            wcsncpy_s(text, textChars, modifier.name, _TRUNCATE);
            return;
        }
        ++seen;
    }
    keyName(i18n::language(), combo.vk, text, textChars);
}

Combo fromControl(HWND control) {
    // 返回值的低字节是按键，高字节是修饰键标志
    const WORD value = (WORD)SendMessageW(control, HKM_GETHOTKEY, 0, 0);
    Combo combo;
    combo.vk = LOBYTE(value);
    combo.mods = registerMods(HIBYTE(value));
    return combo;
}

void toControl(HWND control, Combo combo) {
    // 修饰键标志放在 wParam 低字的高字节里。放进高 16 位（MAKEWPARAM）会被控件整个忽略掉
    SendMessageW(control, HKM_SETHOTKEY, MAKEWORD(combo.vk, controlFlags(combo.mods)), 0);
}

bool registerFirst(HWND window, int id, const Combo* combos, int count, Combo* chosen) {
    if (chosen) {
        *chosen = Combo{};
        chosen->vk = 0;
    }
    if (!combos || count <= 0) return false;
    for (int i = 0; i < count; ++i) {
        if (valid(combos[i]) && RegisterHotKey(window, id, combos[i].mods | kNoRepeat, combos[i].vk)) {
            if (chosen) *chosen = combos[i];
            return true;
        }
    }
    return false;
}

void unregister(HWND window, int id) {
    UnregisterHotKey(window, id);
}

int buildCandidates(Combo preferred, UINT fallbackVk, const Combo* avoid, int avoidCount, Combo out[3]) {
    if (!out) return 0;
    const Combo raw[3] = {
        preferred,
        {MOD_CONTROL | MOD_ALT | MOD_SHIFT, fallbackVk},
        {MOD_CONTROL | MOD_SHIFT, fallbackVk},
    };
    int count = 0;
    for (int i = 0; i < 3; ++i) {
        if (!valid(raw[i])) continue;
        bool conflict = false;
        if (avoid) {
            for (int j = 0; j < avoidCount; ++j) {
                if (avoid[j].vk && avoid[j].mods == raw[i].mods && avoid[j].vk == raw[i].vk) {
                    conflict = true;
                    break;
                }
            }
        }
        if (conflict) continue;
        bool duplicate = false;
        for (int k = 0; k < count; ++k) {
            if (out[k].mods == raw[i].mods && out[k].vk == raw[i].vk) {
                duplicate = true;
                break;
            }
        }
        if (duplicate) continue;
        out[count++] = raw[i];
    }
    return count;
}

}  // namespace hotkey
