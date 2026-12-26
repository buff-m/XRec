// 多语言（i18n）基础模块：零外部依赖、无 STL、无堆分配、多线程无锁读取。
// 词条 ID 和各语言表按相同顺序排列，切换语言时保留原有 ID。
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <stddef.h>
#include <stdint.h>

namespace i18n {

// 支持的界面语言。顺序就是「通用」页语言下拉框里的顺序。后续新增语言：这里追加一项，在 i18n.cpp 注册
// 元数据与 .inc 词表，并在 tests/test_main.cpp 的宽度守卫里登记它自己系统的界面字体
enum class Lang : int {
    ZhCn = 0,  // 简体中文
    ZhTw = 1,  // 繁体中文
    En = 2,    // English
    Ja = 3,    // 日本語
    De = 4,    // Deutsch
    Es = 5,    // Español
    Fr = 6,    // Français
    PtBr = 7,  // Português (Brasil)
    Ru = 8,    // Русский
    Count
};

struct LangMeta {
    Lang lang;
    const char* code;            // settings.ini 规范语言代码："zh-CN"、"en"
    const wchar_t* nativeName;   // 下拉框母语显示名：L"简体中文"、L"English"
    WORD primaryLangId;          // Windows PRIMARYLANGID（如 LANG_CHINESE、LANG_ENGLISH）
    WORD subLangs[3];            // 这一种语言认哪些次语言（SUBLANGID）；subLangCount 为 0 时不限
    int subLangCount;
    const wchar_t* sentenceEnd;  // 补句末标点：L"。" / L"."
    const wchar_t* sentenceGap;  // 句间衔接：L"" / L" "
    const char* colonUtf8;       // 错误细节冒号："：" / ": "
    bool cjkSpacing;             // 中文/日文与拉丁字母之间是否按既有习惯留空格
};

// 宽字符词条 ID（UI 与宽字符核心模块使用）
enum class Id : uint16_t {
#define XREC_STR(name) name,
#define XREC_U8(name)
#include "i18n_ids.inc"
#undef XREC_STR
#undef XREC_U8
    Count
};

// UTF-8 窄字符词条 ID（供 avlog / gifenc / gifdec / videnc / viddec / encodejob 使用）
enum class U8Id : uint16_t {
#define XREC_STR(name)
#define XREC_U8(name) name,
#include "i18n_ids.inc"
#undef XREC_STR
#undef XREC_U8
    Count
};

int languageCount();
const LangMeta& meta(Lang lang);
const LangMeta& currentMeta();

// 多线程安全（内部为原子变量）
Lang language();
void setLanguage(Lang lang);

// 大小写不敏感地解析规范代码（"zh-CN" / "en"），不认识返回 false
bool parseCode(const char* code, Lang* out);

// 纯函数：启动时确定初始语言（优先已保存代码；其次按系统界面语言匹配主语言和次语言；否则回退英文）
Lang resolveInitialLanguage(const char* savedCode, LANGID uiLang);

// O(1) 无锁查表：越界返回空串，缺失项自动回退英文再回退中文
const wchar_t* tr(Id id);
const wchar_t* trFor(Lang lang, Id id);
const char* trU8(U8Id id);
const char* trU8For(Lang lang, U8Id id);

// 位置占位格式化参数（最多 4 个，零堆分配，支持 {0}..{3} 乱序或重复引用）
struct Arg {
    const wchar_t* str = L"";
    wchar_t buf[32] = {};
    Arg() = default;
    Arg(const Arg& other);
    Arg& operator=(const Arg& other);
    Arg(const wchar_t* s);
    Arg(int value);
    Arg(unsigned int value);
    Arg(long value);
    Arg(long long value);
    Arg(unsigned long value);
    Arg(unsigned long long value);
};

void formatArgs(wchar_t* out, size_t outChars, Id id, const Arg* args, int argCount);
void format(wchar_t* out, size_t outChars, Id id);
void format(wchar_t* out, size_t outChars, Id id, const Arg& a0);
void format(wchar_t* out, size_t outChars, Id id, const Arg& a0, const Arg& a1);
void format(wchar_t* out, size_t outChars, Id id, const Arg& a0, const Arg& a1, const Arg& a2);
void format(wchar_t* out, size_t outChars, Id id, const Arg& a0, const Arg& a1, const Arg& a2, const Arg& a3);

void formatU8(char* out, size_t outChars, U8Id id, const char* a0, const char* a1 = nullptr);

namespace detail {

// 直接按给定模板做位置占位替换（供单元测试直接验证边界）
void formatTemplate(wchar_t* out, size_t outChars, const wchar_t* tmpl, const Arg& a0 = Arg(),
                    const Arg& a1 = Arg(), const Arg& a2 = Arg(), const Arg& a3 = Arg());
void formatTemplateU8(char* out, size_t outChars, const char* tmpl, const char* a0 = nullptr,
                      const char* a1 = nullptr);

}  // namespace detail

}  // namespace i18n
