// 开机自动启动（通过用户启动文件夹里的 XRec.lnk 快捷方式，不写注册表）。
#pragma once
#include <stddef.h>

namespace startup {

// 当前用户启动文件夹里是否存在 XRec.lnk
bool isEnabled();

// 开启或关闭开机自动启动：开启时写入指向当前 exe、带 --minimized 参数的 XRec.lnk；
// 关闭时删除 XRec.lnk（原本就不存在也视为成功）。失败时返回 false 并将中文原因写入 error。
bool setEnabled(bool enabled, wchar_t* error, size_t errorChars);

// 若开机自启已开启且 XRec.lnk 指向的路径与当前 exe 路径不一致（不区分大小写），
// 自动重写 XRec.lnk 指向当前 exe，适配绿色单文件移动目录后的场景。
bool syncPathIfEnabled();

namespace detail {

// 以下函数把启动目录和目标 exe 路径参数化，供单元测试在临时目录中验证，不触碰真实启动文件夹。
bool isEnabledIn(const wchar_t* directory);
bool setEnabledIn(const wchar_t* directory, const wchar_t* exePath, bool enabled, wchar_t* error,
                  size_t errorChars);
bool readTargetIn(const wchar_t* directory, wchar_t* outPath, size_t outChars);
bool syncPathIn(const wchar_t* directory, const wchar_t* exePath);

}  // namespace detail
}  // namespace startup
