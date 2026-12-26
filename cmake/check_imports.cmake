# 构建后核对：XRec.exe 只能依赖 Windows 自带的 DLL。
# 这样 exe 拷到没装过开发环境的机器上也能直接运行。
#
# 用法（由 CMakeLists.txt 在链接后自动调用）:
#   cmake -DEXE=<exe 路径> -DDUMPBIN=<dumpbin.exe 路径> -P check_imports.cmake
if(NOT EXE OR NOT DUMPBIN)
    message(FATAL_ERROR "check_imports: 需要 -DEXE=<exe> 和 -DDUMPBIN=<dumpbin.exe>")
endif()
if(NOT EXISTS "${EXE}")
    message(FATAL_ERROR "check_imports: 找不到 exe: ${EXE}")
endif()
if(NOT EXISTS "${DUMPBIN}")
    message(FATAL_ERROR "check_imports: 找不到 dumpbin: ${DUMPBIN}")
endif()

execute_process(COMMAND "${DUMPBIN}" -nologo -dependents "${EXE}"
    OUTPUT_VARIABLE output RESULT_VARIABLE result ERROR_VARIABLE errors)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "check_imports: dumpbin 运行失败 (${result}): ${errors}")
endif()

# 允许依赖的系统 DLL（不含扩展名，不区分大小写）
set(allowed
    kernel32 user32 gdi32 advapi32 shell32 ole32 oleaut32 comctl32 comdlg32 d2d1
    shlwapi cabinet dwmapi bcrypt ntdll msvcrt version winmm ws2_32 imm32 shcore
    ucrtbase)

string(REGEX MATCHALL "[A-Za-z0-9_.-]+\\.[Dd][Ll][Ll]" names "${output}")
set(offenders "")
foreach(name IN LISTS names)
    string(TOLOWER "${name}" lower)
    string(REGEX REPLACE "\\.dll$" "" stem "${lower}")
    # api-ms-win-* 是系统 API 集的名字，加载时会映射到系统 DLL（例如 C 运行库 → ucrtbase.dll）
    if(stem MATCHES "^api-ms-win-")
        continue()
    endif()
    if(NOT stem IN_LIST allowed)
        list(APPEND offenders "${name}")
    endif()
endforeach()

if(offenders)
    get_filename_component(exe_name "${EXE}" NAME)
    message(FATAL_ERROR "${exe_name} 依赖了 Windows 不自带的 DLL: ${offenders}")
endif()
