@echo off
rem Build XRec.exe (Release), run the tests, and copy the exe to dist\.
rem
rem Prerequisite (once): third_party\ffmpeg must exist. If it does not, run
rem     tools\build_ffmpeg.bat --fetch
rem     tools\build_ffmpeg.bat
rem
rem ASCII only on purpose: cmd.exe misreads UTF-8 comments in some code pages.
setlocal
for %%I in ("%~dp0.") do set "ROOT=%%~fI"

if not exist "%ROOT%\third_party\ffmpeg\lib\libavfilter.a" (
    echo [build] third_party\ffmpeg is missing: %ROOT%\third_party\ffmpeg\lib\libavfilter.a 1>&2
    echo         Run these once first:  tools\build_ffmpeg.bat --fetch  then  tools\build_ffmpeg.bat 1>&2
    exit /b 1
)

rem CMake is normally on PATH; fall back to its default install location.
set "CMAKE=cmake"
set "CTEST=ctest"
where cmake >nul 2>nul
if errorlevel 1 (
    if exist "%ProgramFiles%\CMake\bin\cmake.exe" (
        set "CMAKE=%ProgramFiles%\CMake\bin\cmake.exe"
        set "CTEST=%ProgramFiles%\CMake\bin\ctest.exe"
    ) else (
        echo [build] cmake not found on PATH and not in "%ProgramFiles%\CMake\bin" 1>&2
        exit /b 1
    )
)

echo [build] configure
"%CMAKE%" -S "%ROOT%" -B "%ROOT%\build\out" -DXREC_MAP=ON
if errorlevel 1 exit /b 1

echo [build] compile
"%CMAKE%" --build "%ROOT%\build\out" --config Release
if errorlevel 1 exit /b 1

echo [build] test
"%CTEST%" --test-dir "%ROOT%\build\out" -C Release --output-on-failure
if errorlevel 1 exit /b 1

if not exist "%ROOT%\dist" mkdir "%ROOT%\dist"
copy /y "%ROOT%\build\out\Release\XRec.exe" "%ROOT%\dist\XRec.exe" >nul
if errorlevel 1 exit /b 1
for %%F in ("%ROOT%\dist\XRec.exe") do echo [build] done: %%~fF  ^(%%~zF bytes^)
exit /b 0
