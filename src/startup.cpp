// 开机自动启动：通过用户启动文件夹中的 XRec.lnk 快捷方式实现，不写注册表。
#include "startup.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <knownfolders.h>
#include <objbase.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <stdio.h>
#include <wchar.h>

#include "i18n.h"

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shell32.lib")

namespace startup {
namespace {

constexpr wchar_t kLinkName[] = L"XRec.lnk";
constexpr wchar_t kArguments[] = L"--minimized";

// COM 引用计数配平：S_OK 和 S_FALSE 都会把当前线程的 COM 计数加 1，退出作用域时配平一次；
// RPC_E_CHANGED_MODE 说明线程已按别的套间初始化过，不动它。
struct ComScope {
    bool balanced = false;
    ComScope() { balanced = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE)); }
    ~ComScope() {
        if (balanced) CoUninitialize();
    }
};

void setError(wchar_t* error, size_t errorChars, const wchar_t* text) {
    if (!error || !errorChars) return;
    wcsncpy_s(error, errorChars, text, _TRUNCATE);
}

void setHrError(wchar_t* error, size_t errorChars, const wchar_t* step, HRESULT hr) {
    if (!error || !errorChars) return;
    wchar_t hex[16] = {};
    _snwprintf_s(hex, 16, _TRUNCATE, L"%08lX", (unsigned long)hr);
    i18n::format(error, errorChars, i18n::Id::CoreErrWithHex, step, hex);
}

void setWin32Error(wchar_t* error, size_t errorChars, const wchar_t* step, DWORD code) {
    if (!error || !errorChars) return;
    i18n::format(error, errorChars, i18n::Id::CoreErrWithCode, step, (unsigned long)code);
}

// 拼出 <directory>\XRec.lnk，directory 结尾带不带反斜杠都可以。
bool buildLinkPath(const wchar_t* directory, wchar_t* out, size_t outChars) {
    if (!directory || !directory[0] || !out || outChars == 0) return false;
    const size_t len = wcslen(directory);
    const bool hasSlash = directory[len - 1] == L'\\' || directory[len - 1] == L'/';
    return _snwprintf_s(out, outChars, _TRUNCATE, hasSlash ? L"%ls%ls" : L"%ls\\%ls", directory, kLinkName) >= 0;
}

// 取 exePath 所在的目录（根盘符保留结尾反斜杠，如 C:\）。
bool parentDirectoryOf(const wchar_t* path, wchar_t* out, size_t outChars) {
    if (!path || !path[0] || !out || outChars == 0) return false;
    out[0] = 0;
    const wchar_t* lastSlash = wcsrchr(path, L'\\');
    const wchar_t* lastFwd = wcsrchr(path, L'/');
    const wchar_t* sep = lastSlash && lastFwd ? (lastSlash > lastFwd ? lastSlash : lastFwd)
                                              : (lastSlash ? lastSlash : lastFwd);
    if (!sep) return false;
    size_t count = (size_t)(sep - path);
    if (count == 2 && path[1] == L':') count = 3;  // 盘符根目录保留反斜杠
    if (count == 0 || count >= outChars) return false;
    wmemcpy(out, path, count);
    out[count] = 0;
    return true;
}

bool startupDirectory(wchar_t* out, size_t outChars) {
    if (!out || outChars == 0) return false;
    out[0] = 0;
    PWSTR folder = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_Startup, 0, nullptr, &folder)) || !folder) return false;
    const bool ok = wcsncpy_s(out, outChars, folder, _TRUNCATE) == 0;
    CoTaskMemFree(folder);
    return ok && out[0] != 0;
}

bool currentExePath(wchar_t* out, size_t outChars) {
    if (!out || outChars == 0) return false;
    out[0] = 0;
    const DWORD length = GetModuleFileNameW(nullptr, out, (DWORD)outChars);
    return length > 0 && length < outChars;
}

}  // namespace

namespace detail {

bool isEnabledIn(const wchar_t* directory) {
    wchar_t lnkPath[MAX_PATH] = {};
    if (!buildLinkPath(directory, lnkPath, MAX_PATH)) return false;
    const DWORD attrs = GetFileAttributesW(lnkPath);
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool setEnabledIn(const wchar_t* directory, const wchar_t* exePath, bool enabled, wchar_t* error,
                  size_t errorChars) {
    if (error && errorChars) error[0] = 0;
    wchar_t lnkPath[MAX_PATH] = {};
    if (!buildLinkPath(directory, lnkPath, MAX_PATH)) {
        setError(error, errorChars, i18n::tr(i18n::Id::CoreErrStartupDirInvalid));
        return false;
    }
    if (!enabled) {
        if (!DeleteFileW(lnkPath)) {
            const DWORD code = GetLastError();
            if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) return true;
            setWin32Error(error, errorChars, i18n::tr(i18n::Id::CoreErrStartupDeleteLnk), code);
            return false;
        }
        return true;
    }
    if (!exePath || !exePath[0]) {
        setError(error, errorChars, i18n::tr(i18n::Id::CoreErrStartupExeInvalid));
        return false;
    }
    wchar_t workDir[MAX_PATH] = {};
    parentDirectoryOf(exePath, workDir, MAX_PATH);

    ComScope com;
    IShellLinkW* link = nullptr;
    IPersistFile* file = nullptr;
    const wchar_t* step = i18n::tr(i18n::Id::CoreErrStartupCreateLink);
    HRESULT hr = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link));
    if (SUCCEEDED(hr)) {
        step = i18n::tr(i18n::Id::CoreErrStartupSetPath);
        hr = link->SetPath(exePath);
    }
    if (SUCCEEDED(hr)) {
        step = i18n::tr(i18n::Id::CoreErrStartupSetArgs);
        hr = link->SetArguments(kArguments);
    }
    if (SUCCEEDED(hr) && workDir[0]) {
        step = i18n::tr(i18n::Id::CoreErrStartupSetWorkDir);
        hr = link->SetWorkingDirectory(workDir);
    }
    if (SUCCEEDED(hr)) {
        step = i18n::tr(i18n::Id::CoreErrStartupSetDesc);
        hr = link->SetDescription(i18n::tr(i18n::Id::StartupDescription));
    }
    if (SUCCEEDED(hr)) {
        step = i18n::tr(i18n::Id::CoreErrStartupQueryPersist);
        hr = link->QueryInterface(IID_PPV_ARGS(&file));
    }
    if (SUCCEEDED(hr)) {
        step = i18n::tr(i18n::Id::CoreErrStartupSaveLink);
        hr = file->Save(lnkPath, TRUE);
    }
    if (file) file->Release();
    if (link) link->Release();
    if (FAILED(hr)) {
        setHrError(error, errorChars, step, hr);
        return false;
    }
    return true;
}

bool readTargetIn(const wchar_t* directory, wchar_t* outPath, size_t outChars) {
    if (outPath && outChars) outPath[0] = 0;
    if (!outPath || outChars == 0) return false;
    wchar_t lnkPath[MAX_PATH] = {};
    if (!buildLinkPath(directory, lnkPath, MAX_PATH)) return false;
    const DWORD attrs = GetFileAttributesW(lnkPath);
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) return false;

    ComScope com;
    IShellLinkW* link = nullptr;
    IPersistFile* file = nullptr;
    wchar_t target[MAX_PATH] = {};
    bool ok = false;
    if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) && link) {
        if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&file))) && file) {
            if (SUCCEEDED(file->Load(lnkPath, STGM_READ))) {
                if (SUCCEEDED(link->GetPath(target, MAX_PATH, nullptr, 0)) && target[0]) {
                    ok = true;
                } else if (SUCCEEDED(link->GetPath(target, MAX_PATH, nullptr, SLGP_RAWPATH)) && target[0]) {
                    ok = true;
                }
            }
            file->Release();
        }
        link->Release();
    }
    if (!ok) return false;
    return wcsncpy_s(outPath, outChars, target, _TRUNCATE) == 0;
}

bool syncPathIn(const wchar_t* directory, const wchar_t* exePath) {
    if (!directory || !directory[0] || !exePath || !exePath[0]) return false;
    if (!isEnabledIn(directory)) return true;
    wchar_t current[MAX_PATH] = {};
    if (readTargetIn(directory, current, MAX_PATH) && _wcsicmp(current, exePath) == 0) return true;
    return setEnabledIn(directory, exePath, true, nullptr, 0);
}

}  // namespace detail

bool isEnabled() {
    wchar_t dir[MAX_PATH] = {};
    return startupDirectory(dir, MAX_PATH) && detail::isEnabledIn(dir);
}

bool setEnabled(bool enabled, wchar_t* error, size_t errorChars) {
    if (error && errorChars) error[0] = 0;
    wchar_t dir[MAX_PATH] = {};
    if (!startupDirectory(dir, MAX_PATH)) {
        setError(error, errorChars, i18n::tr(i18n::Id::CoreErrStartupGetFolder));
        return false;
    }
    wchar_t exePath[MAX_PATH] = {};
    if (enabled && !currentExePath(exePath, MAX_PATH)) {
        setError(error, errorChars, i18n::tr(i18n::Id::CoreErrStartupGetExe));
        return false;
    }
    return detail::setEnabledIn(dir, exePath, enabled, error, errorChars);
}

bool syncPathIfEnabled() {
    wchar_t dir[MAX_PATH] = {};
    if (!startupDirectory(dir, MAX_PATH)) return false;
    if (!detail::isEnabledIn(dir)) return true;
    wchar_t exePath[MAX_PATH] = {};
    if (!currentExePath(exePath, MAX_PATH)) return false;
    return detail::syncPathIn(dir, exePath);
}

}  // namespace startup
