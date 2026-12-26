// 程序入口。正常启动显示主窗口；带 --selftest 参数时无界面录制一段，写成 GIF 或视频。
#include <windows.h>
#include <shellapi.h>
#include <stdlib.h>

#include "app.h"
#include "framestore.h"
#include "settings.h"
#include "util.h"

namespace {

// 单实例用的互斥量。名字带 Local\ 前缀：只管当前登录会话。
constexpr wchar_t kSingleInstanceMutex[] = L"Local\\XRec.SingleInstance";

// 已经开着另一个实例时，把它叫到前台。返回 true 表示本实例应当直接退出。
bool anotherInstanceIsRunning() {
    // 第一个实例的句柄故意不关：进程活着期间一直占着这个名字
    const HANDLE mutex = CreateMutexW(nullptr, TRUE, kSingleInstanceMutex);
    if (!mutex || GetLastError() != ERROR_ALREADY_EXISTS) return false;
    // 它的主窗口可能还没建出来；找不到就算了，第二个实例照样退出
    const HWND existing = FindWindowW(app::kWindowClass, nullptr);
    if (existing) PostMessageW(existing, app::kMsgActivate, 0, 0);
    CloseHandle(mutex);
    return true;
}

}  // namespace

int APIENTRY wWinMain(_In_ HINSTANCE instance, _In_opt_ HINSTANCE, _In_ PWSTR, _In_ int) {
    // 上次崩溃或被强制结束时，正在录制的临时文件会留在临时目录里，启动时顺手清掉旧的
    sweepStaleTempFiles();

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv && argc >= 3 && wcscmp(argv[1], L"--selftest") == 0) {
        // 命令行自测在单实例检查之前处理：它不开窗口，可以同时跑多个
        const int code = app::runSelfTest(argv + 2, argc - 2);
        LocalFree(argv);
        return code;
    }
    // --settings <路径>：改用另一份设置文件（测试用，也方便做便携副本）。
    // --minimized：开机自启静默常驻托盘，启动时不显示主窗口。
    // 文件对话框之类的要靠绝对路径，所以先转成绝对路径：程序不依赖当前目录。
    bool startMinimized = false;
    bool customSettings = false;
    for (int i = 1; argv && i < argc; ++i) {
        if (wcscmp(argv[i], L"--minimized") == 0) {
            startMinimized = true;
            continue;
        }
        if (wcscmp(argv[i], L"--settings") == 0 && i + 1 < argc) {
            wchar_t absolute[MAX_PATH] = {};
            if (GetFullPathNameW(argv[i + 1], MAX_PATH, absolute, nullptr)) {
                settings::setPath(absolute);
                customSettings = true;
            }
            ++i;
        }
    }
    if (argv) LocalFree(argv);

    if (anotherInstanceIsRunning()) return 0;
    util::logOpen();
    return app::run(instance, startMinimized, customSettings);
}
