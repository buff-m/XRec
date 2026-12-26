#include "i18n.h"

#include <stdio.h>
#include <string.h>
#include <wchar.h>

namespace i18n {
namespace {

struct WideTable {
    const wchar_t* entries[(size_t)Id::Count] = {};
    size_t count = 0;
};

struct U8Table {
    const char* entries[(size_t)U8Id::Count] = {};
    size_t count = 0;
};

constexpr WideTable buildWideZh() {
    WideTable t = {};
#define W(name, text) t.entries[(size_t)Id::name] = text; ++t.count;
#define U(name, text)
#include "i18n_zh.inc"
#undef W
#undef U
    return t;
}

constexpr U8Table buildU8Zh() {
    U8Table t = {};
#define W(name, text)
#define U(name, text) t.entries[(size_t)U8Id::name] = text; ++t.count;
#include "i18n_zh.inc"
#undef W
#undef U
    return t;
}

constexpr WideTable buildWideEn() {
    WideTable t = {};
#define W(name, text) t.entries[(size_t)Id::name] = text; ++t.count;
#define U(name, text)
#include "i18n_en.inc"
#undef W
#undef U
    return t;
}

constexpr U8Table buildU8En() {
    U8Table t = {};
#define W(name, text)
#define U(name, text) t.entries[(size_t)U8Id::name] = text; ++t.count;
#include "i18n_en.inc"
#undef W
#undef U
    return t;
}

constexpr WideTable buildWideZhTw() {
    WideTable t = {};
#define W(name, text) t.entries[(size_t)Id::name] = text; ++t.count;
#define U(name, text)
#include "i18n_zh_tw.inc"
#undef W
#undef U
    return t;
}

constexpr U8Table buildU8ZhTw() {
    U8Table t = {};
#define W(name, text)
#define U(name, text) t.entries[(size_t)U8Id::name] = text; ++t.count;
#include "i18n_zh_tw.inc"
#undef W
#undef U
    return t;
}

constexpr WideTable buildWideJa() {
    WideTable t = {};
#define W(name, text) t.entries[(size_t)Id::name] = text; ++t.count;
#define U(name, text)
#include "i18n_ja.inc"
#undef W
#undef U
    return t;
}

constexpr U8Table buildU8Ja() {
    U8Table t = {};
#define W(name, text)
#define U(name, text) t.entries[(size_t)U8Id::name] = text; ++t.count;
#include "i18n_ja.inc"
#undef W
#undef U
    return t;
}

constexpr WideTable buildWideDe() {
    WideTable t = {};
#define W(name, text) t.entries[(size_t)Id::name] = text; ++t.count;
#define U(name, text)
#include "i18n_de.inc"
#undef W
#undef U
    return t;
}

constexpr U8Table buildU8De() {
    U8Table t = {};
#define W(name, text)
#define U(name, text) t.entries[(size_t)U8Id::name] = text; ++t.count;
#include "i18n_de.inc"
#undef W
#undef U
    return t;
}

constexpr WideTable buildWideEs() {
    WideTable t = {};
#define W(name, text) t.entries[(size_t)Id::name] = text; ++t.count;
#define U(name, text)
#include "i18n_es.inc"
#undef W
#undef U
    return t;
}

constexpr U8Table buildU8Es() {
    U8Table t = {};
#define W(name, text)
#define U(name, text) t.entries[(size_t)U8Id::name] = text; ++t.count;
#include "i18n_es.inc"
#undef W
#undef U
    return t;
}

constexpr WideTable buildWideFr() {
    WideTable t = {};
#define W(name, text) t.entries[(size_t)Id::name] = text; ++t.count;
#define U(name, text)
#include "i18n_fr.inc"
#undef W
#undef U
    return t;
}

constexpr U8Table buildU8Fr() {
    U8Table t = {};
#define W(name, text)
#define U(name, text) t.entries[(size_t)U8Id::name] = text; ++t.count;
#include "i18n_fr.inc"
#undef W
#undef U
    return t;
}

constexpr WideTable buildWidePtBr() {
    WideTable t = {};
#define W(name, text) t.entries[(size_t)Id::name] = text; ++t.count;
#define U(name, text)
#include "i18n_pt_br.inc"
#undef W
#undef U
    return t;
}

constexpr U8Table buildU8PtBr() {
    U8Table t = {};
#define W(name, text)
#define U(name, text) t.entries[(size_t)U8Id::name] = text; ++t.count;
#include "i18n_pt_br.inc"
#undef W
#undef U
    return t;
}

constexpr WideTable buildWideRu() {
    WideTable t = {};
#define W(name, text) t.entries[(size_t)Id::name] = text; ++t.count;
#define U(name, text)
#include "i18n_ru.inc"
#undef W
#undef U
    return t;
}

constexpr U8Table buildU8Ru() {
    U8Table t = {};
#define W(name, text)
#define U(name, text) t.entries[(size_t)U8Id::name] = text; ++t.count;
#include "i18n_ru.inc"
#undef W
#undef U
    return t;
}

constexpr bool allWideFilled(const WideTable& t) {
    if (t.count != (size_t)Id::Count) return false;
    for (size_t i = 0; i < (size_t)Id::Count; ++i) {
        if (!t.entries[i] || !t.entries[i][0]) return false;
    }
    return true;
}

constexpr bool allU8Filled(const U8Table& t) {
    if (t.count != (size_t)U8Id::Count) return false;
    for (size_t i = 0; i < (size_t)U8Id::Count; ++i) {
        if (!t.entries[i] || !t.entries[i][0]) return false;
    }
    return true;
}

constexpr WideTable kWideZh = buildWideZh();
constexpr U8Table kU8Zh = buildU8Zh();
constexpr WideTable kWideZhTw = buildWideZhTw();
constexpr U8Table kU8ZhTw = buildU8ZhTw();
constexpr WideTable kWideEn = buildWideEn();
constexpr U8Table kU8En = buildU8En();
constexpr WideTable kWideJa = buildWideJa();
constexpr U8Table kU8Ja = buildU8Ja();
constexpr WideTable kWideDe = buildWideDe();
constexpr U8Table kU8De = buildU8De();
constexpr WideTable kWideEs = buildWideEs();
constexpr U8Table kU8Es = buildU8Es();
constexpr WideTable kWideFr = buildWideFr();
constexpr U8Table kU8Fr = buildU8Fr();
constexpr WideTable kWidePtBr = buildWidePtBr();
constexpr U8Table kU8PtBr = buildU8PtBr();
constexpr WideTable kWideRu = buildWideRu();
constexpr U8Table kU8Ru = buildU8Ru();

static_assert(allWideFilled(kWideZh), "i18n_zh.inc wide string table is incomplete");
static_assert(allU8Filled(kU8Zh), "i18n_zh.inc utf8 string table is incomplete");
static_assert(allWideFilled(kWideZhTw), "i18n_zh_tw.inc wide string table is incomplete");
static_assert(allU8Filled(kU8ZhTw), "i18n_zh_tw.inc utf8 string table is incomplete");
static_assert(allWideFilled(kWideEn), "i18n_en.inc wide string table is incomplete");
static_assert(allU8Filled(kU8En), "i18n_en.inc utf8 string table is incomplete");
static_assert(allWideFilled(kWideJa), "i18n_ja.inc wide string table is incomplete");
static_assert(allU8Filled(kU8Ja), "i18n_ja.inc utf8 string table is incomplete");
static_assert(allWideFilled(kWideDe), "i18n_de.inc wide string table is incomplete");
static_assert(allU8Filled(kU8De), "i18n_de.inc utf8 string table is incomplete");
static_assert(allWideFilled(kWideEs), "i18n_es.inc wide string table is incomplete");
static_assert(allU8Filled(kU8Es), "i18n_es.inc utf8 string table is incomplete");
static_assert(allWideFilled(kWideFr), "i18n_fr.inc wide string table is incomplete");
static_assert(allU8Filled(kU8Fr), "i18n_fr.inc utf8 string table is incomplete");
static_assert(allWideFilled(kWidePtBr), "i18n_pt_br.inc wide string table is incomplete");
static_assert(allU8Filled(kU8PtBr), "i18n_pt_br.inc utf8 string table is incomplete");
static_assert(allWideFilled(kWideRu), "i18n_ru.inc wide string table is incomplete");
static_assert(allU8Filled(kU8Ru), "i18n_ru.inc utf8 string table is incomplete");

// 两张表的顺序就是枚举 Lang 的顺序
constexpr const WideTable* kWideTables[] = {&kWideZh, &kWideZhTw, &kWideEn, &kWideJa, &kWideDe,
                                            &kWideEs, &kWideFr, &kWidePtBr, &kWideRu};
constexpr const U8Table* kU8Tables[] = {&kU8Zh, &kU8ZhTw, &kU8En, &kU8Ja, &kU8De,
                                        &kU8Es, &kU8Fr, &kU8PtBr, &kU8Ru};

// 简体认大陆、新加坡；繁体认台湾、香港、澳门；其余不限次语言（葡萄牙文不分地区：葡萄牙的系统也给巴西葡萄牙文）。
// 标点和拼接：中文、日文用全角的句号和冒号、句间不加空格；法文冒号前留一个不断行的空格（U+00A0）
// 两个只在理论上会碰到的边界（更多语言的设计第 3 节）：系统的界面语言要是报成「中性的」中文（LANGID 0x0004，次语言是 0），
// 简体、繁体的次语言表里都没有 0，会回退英文——真实的系统报的都是具体的次语言（大陆 0x0804、台湾 0x0404 这些）；
// SUBLANG_DEFAULT 的值是 1，和 SUBLANG_CHINESE_TRADITIONAL 相同，所以「中文的默认次语言」落到繁体——这是对的，不是写错
constexpr LangMeta kMetas[] = {
    {Lang::ZhCn, "zh-CN", L"简体中文", LANG_CHINESE, {SUBLANG_CHINESE_SIMPLIFIED, SUBLANG_CHINESE_SINGAPORE, 0}, 2,
     L"。", L"", "：", true},
    {Lang::ZhTw, "zh-TW", L"繁體中文", LANG_CHINESE,
     {SUBLANG_CHINESE_TRADITIONAL, SUBLANG_CHINESE_HONGKONG, SUBLANG_CHINESE_MACAU}, 3, L"。", L"", "：", true},
    {Lang::En, "en", L"English", LANG_ENGLISH, {0, 0, 0}, 0, L".", L" ", ": ", false},
    {Lang::Ja, "ja", L"日本語", LANG_JAPANESE, {0, 0, 0}, 0, L"。", L"", "：", true},
    {Lang::De, "de", L"Deutsch", LANG_GERMAN, {0, 0, 0}, 0, L".", L" ", ": ", false},
    {Lang::Es, "es", L"Español", LANG_SPANISH, {0, 0, 0}, 0, L".", L" ", ": ", false},
    {Lang::Fr, "fr", L"Français", LANG_FRENCH, {0, 0, 0}, 0, L".", L" ", "\xC2\xA0: ", false},
    {Lang::PtBr, "pt-BR", L"Português (Brasil)", LANG_PORTUGUESE, {0, 0, 0}, 0, L".", L" ", ": ", false},
    {Lang::Ru, "ru", L"Русский", LANG_RUSSIAN, {0, 0, 0}, 0, L".", L" ", ": ", false},
};

// 三张表都让编译器自己数个数：少写或多写一种语言，这里当场编译失败
static_assert(sizeof(kWideTables) / sizeof(kWideTables[0]) == (size_t)Lang::Count, "kWideTables count mismatch");
static_assert(sizeof(kU8Tables) / sizeof(kU8Tables[0]) == (size_t)Lang::Count, "kU8Tables count mismatch");
static_assert(sizeof(kMetas) / sizeof(kMetas[0]) == (size_t)Lang::Count, "kMetas count mismatch");

volatile LONG g_lang = (LONG)Lang::ZhCn;

bool validLang(int value) { return value >= 0 && value < (int)Lang::Count; }

void formatTemplateImpl(wchar_t* out, size_t outChars, const wchar_t* tmpl, const Arg* args, int argCount) {
    if (!out || outChars == 0) return;
    out[0] = 0;
    if (!tmpl) return;
    size_t pos = 0;
    const size_t limit = outChars - 1;
    auto pushChar = [&](wchar_t ch) {
        if (pos < limit) out[pos++] = ch;
    };
    for (const wchar_t* p = tmpl; *p && pos < limit; ++p) {
        if (p[0] == L'{' && p[1] == L'{') {
            pushChar(L'{');
            ++p;
            continue;
        }
        if (p[0] == L'}' && p[1] == L'}') {
            pushChar(L'}');
            ++p;
            continue;
        }
        if (p[0] == L'{' && p[1] >= L'0' && p[1] <= L'9' && p[2] == L'}') {
            const int idx = (int)(p[1] - L'0');
            if (idx >= 0 && idx < argCount && args && args[idx].str) {
                for (const wchar_t* s = args[idx].str; *s && pos < limit; ++s) out[pos++] = *s;
            }
            p += 2;
            continue;
        }
        pushChar(*p);
    }
    out[pos] = 0;
}

void formatTemplateU8Impl(char* out, size_t outChars, const char* tmpl, const char* const* args, int argCount) {
    if (!out || outChars == 0) return;
    out[0] = 0;
    if (!tmpl) return;
    size_t pos = 0;
    const size_t limit = outChars - 1;
    auto pushChar = [&](char ch) {
        if (pos < limit) out[pos++] = ch;
    };
    for (const char* p = tmpl; *p && pos < limit; ++p) {
        if (p[0] == '{' && p[1] == '{') {
            pushChar('{');
            ++p;
            continue;
        }
        if (p[0] == '}' && p[1] == '}') {
            pushChar('}');
            ++p;
            continue;
        }
        if (p[0] == '{' && p[1] >= '0' && p[1] <= '9' && p[2] == '}') {
            const int idx = (int)(p[1] - '0');
            if (idx >= 0 && idx < argCount && args && args[idx]) {
                for (const char* s = args[idx]; *s && pos < limit; ++s) out[pos++] = *s;
            }
            p += 2;
            continue;
        }
        pushChar(*p);
    }
    // 若截断停在多字节 UTF-8 字符的中间，回退到该字符开头，保证输出始终是合法 UTF-8
    if (pos > 0) {
        size_t start = pos;
        while (start > 0 && ((unsigned char)out[start - 1] & 0xC0) == 0x80) --start;
        if (start > 0) {
            const unsigned char lead = (unsigned char)out[start - 1];
            size_t expected = 1;
            if ((lead & 0xE0) == 0xC0) expected = 2;
            else if ((lead & 0xF0) == 0xE0) expected = 3;
            else if ((lead & 0xF8) == 0xF0) expected = 4;
            if (pos - (start - 1) < expected) pos = start - 1;
        }
    }
    out[pos] = 0;
}

}  // namespace

Arg::Arg(const Arg& other) {
    memcpy(buf, other.buf, sizeof(buf));
    // 数值构造时 str 指向自身 buf，拷贝后须重绑到新对象的 buf，避免原临时对象销毁后悬空
    str = (other.str == other.buf) ? buf : other.str;
}

Arg& Arg::operator=(const Arg& other) {
    if (this != &other) {
        memcpy(buf, other.buf, sizeof(buf));
        str = (other.str == other.buf) ? buf : other.str;
    }
    return *this;
}

Arg::Arg(const wchar_t* s) : str(s ? s : L"") {}
Arg::Arg(int value) {
    _snwprintf_s(buf, 32, _TRUNCATE, L"%d", value);
    str = buf;
}
Arg::Arg(unsigned int value) {
    _snwprintf_s(buf, 32, _TRUNCATE, L"%u", value);
    str = buf;
}
Arg::Arg(long value) {
    _snwprintf_s(buf, 32, _TRUNCATE, L"%ld", value);
    str = buf;
}
Arg::Arg(long long value) {
    _snwprintf_s(buf, 32, _TRUNCATE, L"%lld", value);
    str = buf;
}
Arg::Arg(unsigned long value) {
    _snwprintf_s(buf, 32, _TRUNCATE, L"%lu", value);
    str = buf;
}
Arg::Arg(unsigned long long value) {
    _snwprintf_s(buf, 32, _TRUNCATE, L"%llu", value);
    str = buf;
}

int languageCount() { return (int)Lang::Count; }

const LangMeta& meta(Lang lang) {
    const int idx = validLang((int)lang) ? (int)lang : (int)Lang::En;
    return kMetas[idx];
}

const LangMeta& currentMeta() { return meta(language()); }

Lang language() {
    const LONG raw = InterlockedCompareExchange(&g_lang, 0, 0);
    return validLang((int)raw) ? (Lang)raw : Lang::ZhCn;
}

void setLanguage(Lang lang) {
    if (!validLang((int)lang)) return;
    InterlockedExchange(&g_lang, (LONG)lang);
}

bool parseCode(const char* code, Lang* out) {
    if (!code || !code[0]) return false;
    for (int i = 0; i < (int)Lang::Count; ++i) {
        if (_stricmp(code, kMetas[i].code) == 0) {
            if (out) *out = kMetas[i].lang;
            return true;
        }
    }
    return false;
}

Lang resolveInitialLanguage(const char* savedCode, LANGID uiLang) {
    Lang parsed = Lang::En;
    if (parseCode(savedCode, &parsed)) return parsed;
    // 从上往下找第一个「主语言相同、并且次语言对得上（或者这一种不限次语言）」的；都对不上回退英文
    const WORD primary = PRIMARYLANGID(uiLang);
    const WORD sub = SUBLANGID(uiLang);
    for (int i = 0; i < (int)Lang::Count; ++i) {
        if (kMetas[i].primaryLangId != primary) continue;
        if (kMetas[i].subLangCount == 0) return kMetas[i].lang;
        for (int s = 0; s < kMetas[i].subLangCount; ++s) {
            if (kMetas[i].subLangs[s] == sub) return kMetas[i].lang;
        }
    }
    return Lang::En;
}

const wchar_t* trFor(Lang lang, Id id) {
    if ((size_t)id >= (size_t)Id::Count) return L"";
    const int idx = validLang((int)lang) ? (int)lang : (int)Lang::En;
    const wchar_t* s = kWideTables[idx]->entries[(size_t)id];
    if (s && s[0]) return s;
    s = kWideTables[(int)Lang::En]->entries[(size_t)id];
    if (s && s[0]) return s;
    s = kWideTables[(int)Lang::ZhCn]->entries[(size_t)id];
    return s ? s : L"";
}

const wchar_t* tr(Id id) { return trFor(language(), id); }

const char* trU8For(Lang lang, U8Id id) {
    if ((size_t)id >= (size_t)U8Id::Count) return "";
    const int idx = validLang((int)lang) ? (int)lang : (int)Lang::En;
    const char* s = kU8Tables[idx]->entries[(size_t)id];
    if (s && s[0]) return s;
    s = kU8Tables[(int)Lang::En]->entries[(size_t)id];
    if (s && s[0]) return s;
    s = kU8Tables[(int)Lang::ZhCn]->entries[(size_t)id];
    return s ? s : "";
}

const char* trU8(U8Id id) { return trU8For(language(), id); }

void formatArgs(wchar_t* out, size_t outChars, Id id, const Arg* args, int argCount) {
    formatTemplateImpl(out, outChars, tr(id), args, argCount);
}

void format(wchar_t* out, size_t outChars, Id id) { formatArgs(out, outChars, id, nullptr, 0); }

void format(wchar_t* out, size_t outChars, Id id, const Arg& a0) { formatArgs(out, outChars, id, &a0, 1); }

void format(wchar_t* out, size_t outChars, Id id, const Arg& a0, const Arg& a1) {
    const Arg args[2] = {a0, a1};
    formatArgs(out, outChars, id, args, 2);
}

void format(wchar_t* out, size_t outChars, Id id, const Arg& a0, const Arg& a1, const Arg& a2) {
    const Arg args[3] = {a0, a1, a2};
    formatArgs(out, outChars, id, args, 3);
}

void format(wchar_t* out, size_t outChars, Id id, const Arg& a0, const Arg& a1, const Arg& a2, const Arg& a3) {
    const Arg args[4] = {a0, a1, a2, a3};
    formatArgs(out, outChars, id, args, 4);
}

void formatU8(char* out, size_t outChars, U8Id id, const char* a0, const char* a1) {
    const char* args[2] = {a0, a1};
    formatTemplateU8Impl(out, outChars, trU8(id), args, 2);
}

namespace detail {

void formatTemplate(wchar_t* out, size_t outChars, const wchar_t* tmpl, const Arg& a0, const Arg& a1, const Arg& a2,
                    const Arg& a3) {
    const Arg args[4] = {a0, a1, a2, a3};
    formatTemplateImpl(out, outChars, tmpl, args, 4);
}

void formatTemplateU8(char* out, size_t outChars, const char* tmpl, const char* a0, const char* a1) {
    const char* args[2] = {a0, a1};
    formatTemplateU8Impl(out, outChars, tmpl, args, 2);
}

}  // namespace detail

}  // namespace i18n
