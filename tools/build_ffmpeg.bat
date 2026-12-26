@echo off
setlocal EnableExtensions DisableDelayedExpansion
if not "%~2"=="" goto usage
if not "%~1"=="" if not "%~1"=="--check" if not "%~1"=="--fetch" goto usage
for %%I in ("%~dp0..") do set "ROOT=%%~fI"

set "GIT_BASH="
if defined XREC_BASH (
    call :try_bash "%XREC_BASH%"
) else (
    for /f "delims=" %%G in ('where.exe "$PATH:git.exe" 2^>nul') do (
        call :try_bash "%%~dpG..\bin\bash.exe"
        call :try_bash "%%~dpG..\..\bin\bash.exe"
    )
    call :try_bash "%ProgramFiles%\Git\bin\bash.exe"
    call :try_bash "%ProgramFiles(x86)%\Git\bin\bash.exe"
    call :try_bash "%LOCALAPPDATA%\Programs\Git\bin\bash.exe"
)
if not defined GIT_BASH (
    echo [build_ffmpeg] Git for Windows Bash not found. Set XREC_BASH to Git\bin\bash.exe. 1>&2
    exit /b 1
)

if "%~1"=="--fetch" goto fetch
set "VCVARS=%XREC_VCVARS%"
if defined VCVARS goto setup
if "%VisualStudioVersion%"=="17.0" if /i "%VSCMD_ARG_TGT_ARCH%"=="x64" (
    for %%I in (cl.exe) do if not "%%~$PATH:I"=="" goto ready
)
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" for %%I in (vswhere.exe) do set "VSWHERE=%%~$PATH:I"
if defined VSWHERE (
    for /f "delims=" %%V in ('"%VSWHERE%" -version [17.0^,18.0^) -products * -latest -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath') do (
        if exist "%%V\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%%V\VC\Auxiliary\Build\vcvars64.bat"
    )
)
for %%D in (Community Professional Enterprise BuildTools) do (
    if not defined VCVARS for %%F in ("%ProgramFiles%\Microsoft Visual Studio\2022\%%D\VC\Auxiliary\Build\vcvars64.bat") do if exist "%%~fF" set "VCVARS=%%~fF"
)

:setup
if not defined VCVARS goto no_msvc
if not exist "%VCVARS%" goto no_msvc
call "%VCVARS%" >nul
if errorlevel 1 goto no_msvc

:ready
if not defined VCVARS set "VCVARS=already loaded"
for %%I in (cl.exe) do set "CL_EXE=%%~$PATH:I"
if not defined CL_EXE goto no_msvc
if /i not "%VSCMD_ARG_TGT_ARCH%"=="x64" goto no_msvc
echo [build_ffmpeg] XREC_VCVARS="%VCVARS%"
echo [build_ffmpeg] cl.exe="%CL_EXE%"
echo [build_ffmpeg] XREC_BASH="%GIT_BASH%"
"%GIT_BASH%" --noprofile --norc "%ROOT%\tools\build_ffmpeg.sh" "%ROOT%" "%ROOT%\build\ffmpeg-src" "%~1"
exit /b %errorlevel%

:fetch
"%GIT_BASH%" --noprofile --norc "%ROOT%\tools\fetch_ffmpeg.sh"
exit /b %errorlevel%

:try_bash
if defined GIT_BASH exit /b
if not exist "%~f1" exit /b
if exist "%~dp1..\usr\bin\cygpath.exe" set "GIT_BASH=%~f1"
if exist "%~dp1cygpath.exe" set "GIT_BASH=%~f1"
exit /b

:no_msvc
echo [build_ffmpeg] VS 2022 x64 C++ tools unavailable. Set XREC_VCVARS to vcvars64.bat. 1>&2
exit /b 1

:usage
echo Usage: %~nx0 [--check ^| --fetch] 1>&2
exit /b 2
