cmake_minimum_required(VERSION 3.24)
project(xrec VERSION 1.0.0 LANGUAGES C CXX)

# Windows 清单、文件属性和托盘「关于」都取上面的版本号，第四段留给文件版本。
# 文件属性和「关于」使用同一个公开署名，发布检查会与两份许可比对。
set(XREC_AUTHOR "不良帅呆了")
configure_file(res/version.h.in XRec-version.h @ONLY)
configure_file(res/app.manifest XRec.manifest @ONLY)
set(xrec_manifest "${CMAKE_CURRENT_BINARY_DIR}/XRec.manifest")

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# C 运行库的选择必须与 ffmpeg 静态库一致（见 tools\build_ffmpeg.sh 里的 XREC_CRT）：
#   ON（默认）/MD 依赖 Windows 10 起系统自带的 ucrtbase.dll，exe 小约 275 KB
#   OFF        /MT 运行库静态链入，exe 不依赖系统自带的 C 运行库，可用于更老的 Windows
option(XREC_DYNAMIC_CRT "使用系统自带的 C 运行库（/MD）以减小 exe 体积" ON)
if(MSVC)
    if(XREC_DYNAMIC_CRT)
        set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
    else()
        # 静态运行库：最终的 exe 不依赖 VC 运行库
        set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    endif()
    # 去掉默认的异常与 RTTI 开关，需要的 target 再单独打开
    string(REPLACE "/GR " "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
    string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
    # 体积优先：Release 用 /O1（ favor size）而不是默认的 /O2
    string(REPLACE "/O2" "/O1" CMAKE_C_FLAGS_RELEASE "${CMAKE_C_FLAGS_RELEASE}")
    string(REPLACE "/O2" "/O1" CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE}")
endif()

# 最低 Windows 10：白板的 UpdateLayeredWindowIndirect、GetDpiForMonitor 和测试里的 GetDpiForWindow 要这两个宏才声明
add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS
                        WINVER=0x0A00 _WIN32_WINNT=0x0A00)

# 除主窗口以外的全部模块：核心逻辑、各个界面模块（选区器、录制条、预览窗…）和编码。
# ffmpeg 的头文件只在各个编解码模块（gifenc、videnc、viddec）和 avlog 里引入
add_library(xrec_core STATIC
    src/advancedlg.cpp
    src/audiodevdlg.cpp
    src/audiocap.cpp
    src/audioout.cpp
    src/avlog.cpp
    src/board.cpp
    src/boardui.cpp
    src/border.cpp
    src/capture.cpp
    src/clipboard.cpp
    src/countdown.cpp
    src/dialogs.cpp
    src/encodejob.cpp
    src/framestore.cpp
    src/gifdec.cpp
    src/gifenc.cpp
    src/hotkey.cpp
    src/hotkeydlg.cpp
    src/hud.cpp
    src/i18n.cpp
    src/keydisp.cpp
    src/pin.cpp
    src/player.cpp
    src/pngwrite.cpp
    src/preview.cpp
    src/recorder.cpp
    src/selector.cpp
    src/settings.cpp
    src/shot.cpp
    src/startup.cpp
    src/theme.cpp
    src/tray.cpp
    src/util.cpp
    src/viddec.cpp
    src/videnc.cpp
    src/videorec.cpp
    src/whiteboard.cpp
    src/yuv.cpp
)
target_include_directories(xrec_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(xrec_core PUBLIC xrec_ffmpeg)
# 界面的画法（theme.cpp）：圆角和投影用 Direct2D；给系统按钮换外观、任务对话框（dialogs.cpp）要 comctl32
# GetDpiForMonitor（白板：一笔从哪块屏开始画的）在 Shcore 里（Windows 8.1 起系统自带）
target_link_libraries(xrec_core PUBLIC d2d1 comctl32 ole32 winmm shcore)
if(MSVC)
    target_compile_options(xrec_core PRIVATE /W4 /permissive- /utf-8 /EHs-c- /GR-)
endif()

# 裁剪版 ffmpeg 静态库（由 tools\build_ffmpeg.bat 生成），MSVC 可以直接链接这些 .a 归档
set(FFMPEG_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/third_party/ffmpeg)
set(FFMPEG_LIBS avfilter avformat avcodec avutil)
foreach(name IN LISTS FFMPEG_LIBS)
    if(NOT EXISTS ${FFMPEG_ROOT}/lib/lib${name}.a)
        message(FATAL_ERROR "找不到 third_party/ffmpeg/lib/lib${name}.a：请先运行 tools\\build_ffmpeg.bat")
    endif()
    list(APPEND FFMPEG_LIB_FILES ${FFMPEG_ROOT}/lib/lib${name}.a)
endforeach()

if(MSVC)
    # 核对 ffmpeg 库与本工程选的是同一种 C 运行库。目标文件的默认库标记里，静态是 LIBCMT、动态是 MSVCRT。
    # 两边不一致时 exe 里会同时存在两套运行库状态（堆、文件句柄各算各的），而链接器只给一条 LNK4098 警告。
    get_filename_component(XREC_MSVC_BIN "${CMAKE_LINKER}" DIRECTORY)
    execute_process(COMMAND "${XREC_MSVC_BIN}/dumpbin.exe" -nologo -directives
                    "${FFMPEG_ROOT}/lib/libavutil.a"
        OUTPUT_VARIABLE ffmpeg_directives RESULT_VARIABLE dumpbin_result ERROR_QUIET
        OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(dumpbin_result EQUAL 0)
        set(ffmpeg_crt "")
        if(ffmpeg_directives MATCHES "DEFAULTLIB:LIBCMT")
            set(ffmpeg_crt "static")
        elseif(ffmpeg_directives MATCHES "DEFAULTLIB:MSVCRT")
            set(ffmpeg_crt "dynamic")
        endif()
        if(XREC_DYNAMIC_CRT AND ffmpeg_crt STREQUAL "static")
            message(FATAL_ERROR "third_party/ffmpeg 是按静态运行库（/MT）构建的，与 XREC_DYNAMIC_CRT=ON 不一致。\n"
                "二选一：设置 XREC_CRT=MD 后重新运行 tools\\build_ffmpeg.bat；"
                "或者配置时加 -DXREC_DYNAMIC_CRT=OFF")
        elseif(NOT XREC_DYNAMIC_CRT AND ffmpeg_crt STREQUAL "dynamic")
            message(FATAL_ERROR "third_party/ffmpeg 是按动态运行库（/MD）构建的，与 XREC_DYNAMIC_CRT=OFF 不一致。\n"
                "二选一：设置 XREC_CRT=MT 后重新运行 tools\\build_ffmpeg.bat；"
                "或者配置时加 -DXREC_DYNAMIC_CRT=ON")
        endif()
    endif()
endif()

add_library(xrec_ffmpeg STATIC IMPORTED GLOBAL)
set_target_properties(xrec_ffmpeg PROPERTIES
    IMPORTED_LOCATION ${FFMPEG_ROOT}/lib/libavfilter.a
    INTERFACE_INCLUDE_DIRECTORIES ${FFMPEG_ROOT}/include
    # bcrypt：avutil 的随机数功能用到 BCryptGenRandom 等系统接口
    # mfuuid、strmiids：Media Foundation 的 H.264 编码器（h264_mf）用到的 GUID 和 COM 接口，都是静态库
    INTERFACE_LINK_LIBRARIES "${FFMPEG_LIB_FILES};bcrypt;mfuuid;strmiids"
)

add_executable(xrec_tests tests/test_main.cpp)
target_link_libraries(xrec_tests PRIVATE xrec_core)
# 只排版两份 Markdown 说明。app.rc 另嵌入其原文，其他许可全文只保留一份。
set(license_text "")
set(license_terms "")
foreach(notice IN ITEMS LICENSE.zh-CN.md THIRD_PARTY_NOTICES.md LICENSE
                        LICENSES/FFmpeg-notices.txt LICENSES/LGPL-2.1.txt)
    set(path "${CMAKE_CURRENT_SOURCE_DIR}/${notice}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${path}")
    file(READ "${path}" content)
    if(notice MATCHES "[.]md$")
        string(APPEND license_text "${content}\n")
    else()
        string(APPEND license_terms "${content}\n\n")
    endif()
endforeach()
string(REGEX REPLACE "(^|\n)# " "\\1" license_text "${license_text}")
string(REGEX REPLACE "\n## ([^\n]+)" "\n【\\1】" license_text "${license_text}")
string(REPLACE "\n- " "\n• " license_text "${license_text}")
string(REPLACE "**" "" license_text "${license_text}")
string(REPLACE "`" "" license_text "${license_text}")
# 链接保留名称，长网址与源码路径按首次出现的顺序放到说明后面。
set(link_pattern "\\[([^]]+)\\]\\(([^)]+)\\)")
string(REGEX MATCHALL "${link_pattern}" links "${license_text}")
list(REMOVE_DUPLICATES links)
set(link_index 0)
set(references "")
foreach(link IN LISTS links)
    math(EXPR link_index "${link_index} + 1")
    string(REGEX MATCH "${link_pattern}" match "${link}")
    string(REPLACE "${link}" "${CMAKE_MATCH_1}〔${link_index}〕" license_text "${license_text}")
    string(APPEND references "〔${link_index}〕 ${CMAKE_MATCH_2}\n")
endforeach()
string(APPEND license_text "【参考链接】\n\n${references}\n\n${license_terms}")
# file(CONFIGURE) 只转换模板自身的行尾，变量中的换行要显式转换成 Win32 编辑框需要的 CRLF。
string(REPLACE "\n" "\r\n" license_text "${license_text}")
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/XRec-licenses.txt"
     CONTENT "@license_text@" @ONLY NEWLINE_STYLE CRLF)
target_include_directories(xrec_tests PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
# 测试程序用与正式程序相同的清单：同样的 DPI 感知模式，坐标体系才一致。
# 也带上程序的图标：预览窗和播放器的窗口类要设它（标题栏左上角、任务栏用的），单元测试得拿得到同一个资源才分得出「设了」和「没设」
target_sources(xrec_tests PRIVATE "${xrec_manifest}" res/app.rc)
# 让单元测试能按绝对路径读仓库里的 res/app.ico（构建目录不固定）
target_compile_definitions(xrec_tests PRIVATE XREC_REPO_ROOT="${CMAKE_SOURCE_DIR}")
if(MSVC)
    # 测试代码用了 std::vector，需要标准的异常展开语义
    target_compile_options(xrec_tests PRIVATE /utf-8 /EHsc /GR)
endif()

enable_testing()
add_test(NAME unit COMMAND xrec_tests)

# 正式程序：单个 exe，ffmpeg 已静态链接进去
# 主程序的目标名和输出文件名保持一致，供构建脚本和端到端测试定位。

add_executable(XRec WIN32
    src/app.cpp
    src/main.cpp
    src/selftest.cpp
)
target_sources(XRec PRIVATE "${xrec_manifest}" res/app.rc)
target_include_directories(XRec PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(XRec PRIVATE xrec_core comctl32 comdlg32 shell32)
if(MSVC)
    target_compile_options(XRec PRIVATE /W4 /permissive- /utf-8 /EHs-c- /GR-)
    # 体积优先：只保留真正被引用的函数和数据
    target_link_options(XRec PRIVATE /OPT:REF /OPT:ICF /INCREMENTAL:NO)
    if(XREC_DYNAMIC_CRT)
        # /MD 下，memcpy、栈保护检查这几个最基础的函数默认从 VCRUNTIME140.dll 导入，
        # 而它不是 Windows 自带的。改为静态链入它的静态版本（只有几 KB）。
        target_link_options(XRec PRIVATE /NODEFAULTLIB:vcruntime.lib)
        target_link_libraries(XRec PRIVATE libvcruntime)
    endif()
    # 构建后核对：exe 只能依赖 Windows 自带的 DLL
    get_filename_component(XREC_MSVC_BIN "${CMAKE_LINKER}" DIRECTORY)
    add_custom_command(TARGET XRec POST_BUILD
        COMMAND "${CMAKE_COMMAND}"
                "-DEXE=$<TARGET_FILE:XRec>"
                "-DDUMPBIN=${XREC_MSVC_BIN}/dumpbin.exe"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_imports.cmake"
        VERBATIM)
endif()

# 打开后额外生成链接映射文件，用来分析体积构成：cmake -DXREC_MAP=ON
option(XREC_MAP "生成 XRec.map（体积分析用）" OFF)
if(XREC_MAP AND MSVC)
    target_link_options(XRec PRIVATE
        "/MAP:$<TARGET_FILE_DIR:XRec>/$<TARGET_FILE_BASE_NAME:XRec>.map")
endif()

# 开发用：启动真实的 XRec.exe，用窗口消息驱动它走完整个流程（不属于交付物）
add_executable(ui_smoke tools/ui_smoke.cpp)
target_compile_options(ui_smoke PRIVATE /utf-8 /EHsc /GR)
# 端到端测试直接使用 app.h、preview.h 和构建时生成的版本头文件。
target_include_directories(ui_smoke PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src "${CMAKE_CURRENT_BINARY_DIR}")
# 和正式程序用同样的 DPI 清单，坐标才是同一套
target_sources(ui_smoke PRIVATE "${xrec_manifest}")
# 白板端到端用 WIC 解录出来的 GIF 第 0 帧和存出来的 PNG（只在测试程序里，不进 XRec.exe）
target_link_libraries(ui_smoke PRIVATE ole32 windowscodecs)
add_test(NAME ui_smoke
    COMMAND ui_smoke "$<TARGET_FILE:XRec>" "${CMAKE_CURRENT_SOURCE_DIR}/build/ui_smoke.gif")

# 开发用：重新生成 res/app.ico
# 不进默认构建：改 logo 时手动 cmake --build build/out --config Release --target make_icon
add_executable(make_icon EXCLUDE_FROM_ALL tools/make_icon.cpp)
target_compile_options(make_icon PRIVATE /utf-8 /EHsc /GR)
target_link_libraries(make_icon PRIVATE user32 gdi32)
