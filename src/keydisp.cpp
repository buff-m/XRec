#include "keydisp.h"

#include <stdio.h>
#include <string.h>
#include <wchar.h>

#include "util.h"

namespace keydisp {
namespace {

bool isModifierKey(UINT vk) {
    return vk == VK_CONTROL || vk == VK_MENU || vk == VK_SHIFT || vk == VK_LWIN || vk == VK_RWIN;
}

// 牌子上的字：修饰键（Ctrl、Alt、Shift、Win 的固定顺序）在前，主键在后，用「 + 」连起来。
// down 是现在按着的键，mainKey 是主键的虚拟键（0 表示没有）。放不下就交空串
void buildLabel(const bool* down, UINT mainKey, wchar_t* out, size_t outChars) {
    const struct {
        UINT vk;
        const wchar_t* name;
    } parts[] = {
        {VK_CONTROL, L"Ctrl"},
        {VK_MENU, L"Alt"},
        {VK_SHIFT, L"Shift"},
        {VK_LWIN, L"Win"},
    };
    wchar_t text[48] = {};
    size_t used = 0;
    for (const auto& part : parts) {
        const bool pressed = part.vk == VK_LWIN ? (down[VK_LWIN] || down[VK_RWIN]) : down[part.vk] != 0;
        if (!pressed) continue;
        if (used) {
            text[used++] = L' ';
            text[used++] = L'+';
            text[used++] = L' ';
        }
        const size_t length = wcslen(part.name);
        if (used + length >= sizeof(text) / sizeof(text[0])) {
            out[0] = 0;
            return;
        }
        wmemcpy(text + used, part.name, length);
        used += length;
    }
    if (mainKey) {
        wchar_t name[48] = {};
        keyName(mainKey, name, 48);
        if (name[0]) {
            if (used) {
                text[used++] = L' ';
                text[used++] = L'+';
                text[used++] = L' ';
            }
            const size_t length = wcslen(name);
            if (used + length >= sizeof(text) / sizeof(text[0])) {
                out[0] = 0;
                return;
            }
            wmemcpy(text + used, name, length);
            used += length;
        }
    }
    wcsncpy(out, text, outChars - 1);
    out[outChars - 1] = 0;
}

}  // namespace

namespace detail {

namespace {
SHORT (*g_keyStateReader)(UINT vk) = nullptr;  // 空：poll 自己调 GetAsyncKeyState
}

void setKeyStateReader(SHORT (*reader)(UINT vk)) { g_keyStateReader = reader; }

}  // namespace detail

bool counts(UINT vk, bool ctrlAltWin) {
    switch (vk) {
        case VK_CONTROL:
        case VK_MENU:
        case VK_SHIFT:
        case VK_LWIN:
        case VK_RWIN:
            return true;  // 修饰键单独按着也算
        case VK_RETURN:
        case VK_ESCAPE:
        case VK_TAB:
        case VK_BACK:
        case VK_DELETE:
        case VK_INSERT:
        case VK_HOME:
        case VK_END:
        case VK_PRIOR:
        case VK_NEXT:
        case VK_UP:
        case VK_DOWN:
        case VK_LEFT:
        case VK_RIGHT:
        case VK_SNAPSHOT:
        case VK_PAUSE:
            return true;  // 功能键：不带修饰键也算
        case VK_LBUTTON:
        case VK_RBUTTON:
        case VK_MBUTTON:
        case VK_XBUTTON1:
        case VK_XBUTTON2:
        case VK_NUMPAD0:
        case VK_NUMPAD1:
        case VK_NUMPAD2:
        case VK_NUMPAD3:
        case VK_NUMPAD4:
        case VK_NUMPAD5:
        case VK_NUMPAD6:
        case VK_NUMPAD7:
        case VK_NUMPAD8:
        case VK_NUMPAD9:
            return false;  // 鼠标键不算（点击有涟漪）；小键盘的数字是打字不算
        default:
            break;
    }
    if (vk >= VK_F1 && vk <= VK_F24) return true;  // F1–F24
    if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) return ctrlAltWin;  // 字母数字：打字不显示
    // 标点和空格（OEM 键的段、空格是 0x20）：带 Ctrl / Alt / Win 的组合里才算
    if (vk == VK_SPACE) return ctrlAltWin;
    if ((vk >= 0xBA && vk <= 0xC0) || (vk >= 0xDB && vk <= 0xDE)) return ctrlAltWin;
    return false;
}

void keyName(UINT vk, wchar_t* out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = 0;
    const struct {
        UINT vk;
        const wchar_t* name;
    } fixed[] = {
        {VK_CONTROL, L"Ctrl"},   {VK_LCONTROL, L"Ctrl"},  {VK_RCONTROL, L"Ctrl"}, {VK_MENU, L"Alt"},
        {VK_LMENU, L"Alt"},      {VK_RMENU, L"Alt"},      {VK_SHIFT, L"Shift"},   {VK_LSHIFT, L"Shift"},
        {VK_RSHIFT, L"Shift"},   {VK_LWIN, L"Win"},       {VK_RWIN, L"Win"},      {VK_RETURN, L"Enter"},
        {VK_ESCAPE, L"Esc"},     {VK_TAB, L"Tab"},        {VK_BACK, L"Backspace"},{VK_DELETE, L"Delete"},
        {VK_INSERT, L"Insert"},  {VK_HOME, L"Home"},      {VK_END, L"End"},       {VK_PRIOR, L"PgUp"},
        {VK_NEXT, L"PgDn"},      {VK_UP, L"Up"},          {VK_DOWN, L"Down"},     {VK_LEFT, L"Left"},
        {VK_RIGHT, L"Right"},    {VK_SNAPSHOT, L"PrtScn"},{VK_PAUSE, L"Pause"},
    };
    for (const auto& item : fixed) {
        if (item.vk != vk) continue;
        wcsncpy(out, item.name, cap - 1);
        out[cap - 1] = 0;
        return;
    }
    if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) {
        out[0] = (wchar_t)vk;
        out[1] = 0;
        return;
    }
    if (vk >= VK_F1 && vk <= VK_F24) {
        _snwprintf_s(out, cap, _TRUNCATE, L"F%u", vk - VK_F1 + 1);
        return;
    }
    // 别的问系统要名字（小键盘、OEM 标点；问不出写成 (0x..)）
    const UINT extended = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC_EX);
    const LONG parameters = (LONG)(((extended & 0xFF) << 16) | ((extended & 0x100) ? 1L << 24 : 0));
    if (!extended || !GetKeyNameTextW(parameters, out, (int)cap)) {
        _snwprintf_s(out, cap, _TRUNCATE, L"(0x%02X)", vk);
    }
}

void prime(State* state, const bool* down) {
    if (!state || !down) return;
    // 现在按着的键记成「已经按着」：不算后来按的，松开再按才显示（5.3）。
    // 上一串剩下的账也清掉：牌子上的字、算数的键、禁声标志
    for (int vk = 8; vk < 256; ++vk) {
        state->down[vk] = down[vk] != 0;
        state->counted[vk] = false;
        state->pressedAt[vk] = 0;
    }
    state->heldSince = 0;
    state->changedAt = 0;
    state->text[0] = 0;
    state->silent = false;
}

void feed(State* state, const bool* down, ULONGLONG now, const hotkey::Combo* own, int ownCount) {
    if (!state || !down) return;
    // 1. 每个键「这一回是什么时候按下去的」：从松开变按下的那一下。prime 记下的「开始前就按着」的键
    //    pressedAt 是 0：它们不算后来按的，松开再按才显示（5.3）
    for (int vk = 8; vk < 256; ++vk) {
        if (down[vk] && !state->down[vk]) state->pressedAt[vk] = now;
    }
    // 2. 按下去的键里挑出算数的（5.3）：修饰键、功能键，以及按着 Ctrl / Alt / Win 时的别的键；
    //    只认这一串里「开始之后按下去」的键。ctrlAltWin 不含 Shift：Shift 加字母数字是打大写字，
    //    按设计 5.3 不显示
    bool ctrlAltWin = false;
    for (int vk = 8; vk < 256; ++vk) {
        if (down[vk] && (vk == VK_CONTROL || vk == VK_MENU || vk == VK_LWIN || vk == VK_RWIN)) ctrlAltWin = true;
    }
    bool countedNow[256] = {};
    int countedCount = 0;
    UINT mainKey = 0;   // 最近按下的主键（不是修饰键）
    ULONGLONG mainAt = 0;
    for (int vk = 8; vk < 256; ++vk) {
        if (!down[vk] || state->pressedAt[vk] == 0 || !counts((UINT)vk, ctrlAltWin)) continue;
        countedNow[vk] = true;
        ++countedCount;
        if (!isModifierKey((UINT)vk) && (!mainKey || state->pressedAt[vk] >= mainAt)) {
            mainKey = (UINT)vk;
            mainAt = state->pressedAt[vk];
        }
    }
    bool hadCounted = false;
    for (int vk = 8; vk < 256; ++vk) {
        if (state->counted[vk]) {
            hadCounted = true;
            break;
        }
    }
    // 3. 这一串从无到有：记下开始按着的时刻，这一串还没显示过主键
    if (countedCount > 0 && !hadCounted) {
        state->heldSince = now;
        state->silent = false;
        state->shownMain = false;
    }
    // 4. 主键加修饰键正好是程序自己的热键：这一串到全部松开之前都不显示（5.3）
    if (mainKey && !state->silent) {
        for (int i = 0; i < ownCount; ++i) {
            if (!own || !own[i].vk || own[i].vk != mainKey) continue;
            const bool ctrl = ((own[i].mods & MOD_CONTROL) != 0) == (down[VK_CONTROL] != 0);
            const bool alt = ((own[i].mods & MOD_ALT) != 0) == (down[VK_MENU] != 0);
            const bool shift = ((own[i].mods & MOD_SHIFT) != 0) == (down[VK_SHIFT] != 0);
            const bool win = ((own[i].mods & MOD_WIN) != 0) == (down[VK_LWIN] != 0 || down[VK_RWIN] != 0);
            if (ctrl && alt && shift && win) {
                state->silent = true;
                state->text[0] = 0;
                break;
            }
        }
    }
    // 5. 没被禁声：有主键写「修饰键 + 主键」（主键取最近按下的那一个），并记下这一串显示过主键了；
    //    没有主键、修饰键已经按了 300 毫秒以上、并且这一串还没显示过主键，就只写修饰键。写了字记下时刻。
    //    松开键不改牌子上的字（Ctrl + C 松开 C 以后还是写着 Ctrl + C，不会先退回 Ctrl）：显示过主键之后
    //    再不碰「只写修饰键」那一支。新的一串（全部松开过）从 shownMain = false 重新来：上一串的字先留着，
    //    满 300 毫秒就换成这一串的
    if (!state->silent) {
        if (mainKey) {
            wchar_t text[48] = {};
            buildLabel(down, mainKey, text, 48);
            if (text[0] && wcscmp(text, state->text) != 0) {
                wcsncpy(state->text, text, 47);
                state->text[47] = 0;
                state->changedAt = now;
            }
            state->shownMain = true;
        } else if (!state->shownMain && state->heldSince && now - state->heldSince >= kModifierDelayMs) {
            wchar_t text[48] = {};
            buildLabel(down, 0, text, 48);
            if (text[0] && wcscmp(text, state->text) != 0) {   // 修饰键变多时牌子跟着写全；没变就不重写
                wcsncpy(state->text, text, 47);
                state->text[47] = 0;
                state->changedAt = now;
            }
        }
    }
    // 6. 这一串全部松开：开始留 1.5 秒，禁声复位
    if (countedCount == 0 && hadCounted) {
        state->changedAt = now;
        state->silent = false;
    }
    // 全部松开之后过了 1.5 秒：把字清掉（visible 在这之前都还是真）
    if (countedCount == 0 && !hadCounted && state->text[0] && now >= state->changedAt + kLingerMs) {
        state->text[0] = 0;
    }
    // 存下这一轮的按着状态，下一次当「上一回」
    for (int vk = 8; vk < 256; ++vk) {
        state->down[vk] = down[vk] != 0;
        state->counted[vk] = countedNow[vk];
    }
}

bool visible(const State* state, ULONGLONG now) {
    if (!state || !state->text[0]) return false;
    // 还有算数的键按着，或者全部松开还没到 1.5 秒
    for (int vk = 8; vk < 256; ++vk) {
        if (state->counted[vk]) return true;
    }
    return now < state->changedAt + kLingerMs;
}

void poll(State* state, ULONGLONG now, const hotkey::Combo* own, int ownCount, bool resume) {
    bool down[256] = {};
    SHORT (*const reader)(UINT) = detail::g_keyStateReader;
    // 扫一遍 vk 8..254（设计文档第 4 节量过：一遍 233–264 微秒，30 帧/秒是单核的 1% 以内）
    for (int vk = 8; vk <= 254; ++vk) {
        const SHORT bits = reader ? reader((UINT)vk) : GetAsyncKeyState(vk);
        if (bits & 0x8000) {
            down[vk] = true;  // 现在按着（高位），老行为不变
        } else if (!resume && (bits & 0x0001)) {
            // 两拍之间整按整松的键（快过一拍：视频 25 帧/秒是 40 毫秒、GIF 10 帧/秒是 100 毫秒）高位
            // 采不到，一个字都不显示；最低位（GetAsyncKeyState 的「自上一次调用以来按过」）把它补上——
            // 这一拍当成按过一下喂给状态机（和按着同样对待），下一拍再读它自然就是松开的。这一位不可靠
            // （别的程序调 GetAsyncKeyState 也会把它清掉；本程序自己的白板读画图修饰键、截图读 Alt，
            // 轮询时也一样消费这位）：这里是「尽量补上」，漏了就退回原来的行为
            // （那一拍不显示），不会出别的错。resume 那一次不看低位：开始之前按过的不算新按的（5.3），
            // 而且这次读本身就把位清掉了
            down[vk] = true;
        }
    }
    if (resume) {
        // 开始录制、暂停之后继续：之前就按着的键不算后来按的（5.3）
        prime(state, down);
        return;
    }
    feed(state, down, now, own, ownCount);
}

void drawLabel(HDC dc, unsigned char* bgrx, int width, int height, const wchar_t* text) {
    if (!dc || !bgrx || width <= 0 || height <= 0 || !text || !text[0]) return;
    // 字的大小跟着画面高的二十四分之一走，夹在 12–22 像素之间（设计 5.3）
    int fontPixels = height / 24;
    if (fontPixels < 12) fontPixels = 12;
    if (fontPixels > 22) fontPixels = 22;
    const int margin = fontPixels / 2;  // 离左边、下边各半个字高
    const int pad = fontPixels / 2;     // 牌子里字四周的留白
    // 字体不走 util::messageFont 的缓存：那是一张没有锁的全局表，这里在录制线程上画，界面线程同时在用。
    // 用同一套 LOGFONT 自己建、画完删掉
    LOGFONTW logic = {};
    if (!util::messageFontLogic(&logic)) return;
    logic.lfHeight = -fontPixels;
    logic.lfWeight = FW_BOLD;
    logic.lfQuality = ANTIALIASED_QUALITY;
    const HFONT font = CreateFontIndirectW(&logic);
    if (!font) return;
    // 先量文字要多宽，算出牌子的矩形；画面放不下就不画（设计 8）
    HGDIOBJ oldFont = SelectObject(dc, font);
    SIZE measured = {};
    const int characters = (int)wcslen(text);
    GetTextExtentPoint32W(dc, text, characters, &measured);
    SelectObject(dc, oldFont);
    const int textWidth = measured.cx > 0 ? measured.cx : 0;
    const int textHeight = measured.cy > fontPixels ? measured.cy : fontPixels;
    const int boxWidth = textWidth + pad * 2;
    const int boxHeight = textHeight + pad * 2;
    if (boxWidth > width - margin || boxHeight > height - margin || boxWidth <= 0 || boxHeight <= 0) {
        DeleteObject(font);
        return;
    }
    const int left = margin;
    const int top = height - margin - boxHeight;
    const RECT box = {left, top, left + boxWidth, top + boxHeight};
    // 牌子底 #1C1E22、一圈 1 像素 #5A6068 的边、白字（设计 6.3）
    const HBRUSH fill = CreateSolidBrush(RGB(28, 30, 34));
    const HBRUSH border = CreateSolidBrush(RGB(90, 96, 104));
    FillRect(dc, &box, fill);
    FrameRect(dc, &box, border);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    RECT textRect = {box.left + pad, box.top, box.right - pad, box.bottom};
    oldFont = SelectObject(dc, font);
    DrawTextW(dc, text, characters, &textRect, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    SelectObject(dc, oldFont);
    DeleteObject(fill);
    DeleteObject(border);
    DeleteObject(font);
    // GDI 写的像素不带 alpha：牌子（字的抗锯齿边缘都在牌子里）整块置回不透明
    GdiFlush();
    for (int y = box.top; y < box.bottom; ++y) {
        unsigned char* row = bgrx + (size_t)y * (size_t)width * 4;
        for (int x = box.left; x < box.right; ++x) {
            row[(size_t)x * 4 + 3] = 255;
        }
    }
}

}  // namespace keydisp
