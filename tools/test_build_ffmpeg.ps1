$ErrorActionPreference = 'Stop'
$test = Join-Path (Split-Path -Parent $PSScriptRoot) ('build\ffmpeg check ' + [guid]::NewGuid().ToString('N'))
[void](New-Item -ItemType Directory -Path "$test\tools")
foreach ($file in 'build_ffmpeg.bat', 'build_ffmpeg.sh') {
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot $file) -Destination "$test\tools"
}

function Invoke-ToolProbe([hashtable]$variables, [string]$mustFail = '', [string]$mode = '--check') {
    $start = [Diagnostics.ProcessStartInfo]::new()
    $start.FileName = $env:ComSpec
    $start.Arguments = "/d /c tools\build_ffmpeg.bat $mode 2>&1"
    $start.WorkingDirectory = $test
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.RedirectStandardOutput = $true
    foreach ($item in $variables.GetEnumerator()) { $start.EnvironmentVariables[$item.Key] = $item.Value }
    $job = [Diagnostics.Process]::Start($start)
    $log = $job.StandardOutput.ReadToEnd()
    $job.WaitForExit()
    $code = $job.ExitCode
    $job.Dispose()
    if ((Test-Path -LiteralPath "$test\build") -or (Test-Path -LiteralPath "$test\third_party")) {
        throw "--check changed the build tree"
    }
    if ($mustFail) {
        if (!$code -or !$log.Contains($mustFail)) { throw "Expected $mustFail failure. Exit $code. $log" }
    } elseif ($code) {
        throw "Toolchain probe failed. Exit $code. $log"
    }
    return $log
}

$missing = "$test\not installed"
[IO.File]::WriteAllText("$test\tools\fetch_ffmpeg.sh", "echo fetch-only`nexit 0`n", [Text.Encoding]::ASCII)
$fetch = Invoke-ToolProbe @{ XREC_VCVARS = $missing; XREC_MAKE = $missing } '' '--fetch'
if (!$fetch.Contains('fetch-only')) { throw 'Fetch must use Git Bash without loading the compiler.' }
[IO.File]::WriteAllText("$test\tools\fetch_ffmpeg.sh", "echo download-failed`nexit 7`n", [Text.Encoding]::ASCII)
$null = Invoke-ToolProbe @{} 'download-failed' '--fetch'
foreach ($name in 'XREC_VCVARS', 'XREC_BASH') {
    $null = Invoke-ToolProbe @{ $name = $missing } $name
}
$null = Invoke-ToolProbe @{ XREC_BASH = "$env:SystemRoot\System32\bash.exe" } 'XREC_BASH'

$actual = Invoke-ToolProbe @{}
foreach ($name in 'XREC_VCVARS', 'XREC_BASH', 'XREC_MAKE', 'cl.exe') {
    if (!$actual.Contains($name)) { throw "Missing $name in probe output. $actual" }
}
if ($actual -notmatch 'XREC_MAKE="([^"]+)"') { throw "Missing make path. $actual" }
$make = $Matches[1]
if ($actual -notmatch 'XREC_BASH="([^"]+)"') { throw "Missing Bash path. $actual" }
$bash = $Matches[1]

$bin = "$test\mock tools"
[void](New-Item -ItemType Directory -Path $bin)
$vcvars = "$bin\vcvars64.bat"
[IO.File]::WriteAllLines($vcvars, @('@echo off', 'set "VSCMD_ARG_TGT_ARCH=x64"', 'set "VisualStudioVersion=17.0"',
                                   'set "PATH=%~dp0;%PATH%"', 'exit /b 0'), [Text.Encoding]::ASCII)
[IO.File]::WriteAllText("$bin\cl.exe", 'probe only')
foreach ($invalidMake in $missing, "$env:SystemRoot\System32\where.exe") {
    $null = Invoke-ToolProbe @{ XREC_VCVARS = $vcvars; XREC_MAKE = $invalidMake } 'XREC_MAKE'
}
Copy-Item -LiteralPath $make -Destination "$bin\mingw32-make.exe"
$sdkBin = "$test\Android SDK\ndk\26.0\prebuilt\windows-x86_64\bin"
[void](New-Item -ItemType Directory -Path $sdkBin)
Copy-Item -LiteralPath $make -Destination "$sdkBin\make.exe"
$vars = @{ XREC_VCVARS = $vcvars; XREC_BASH = $bash; XREC_MAKE = "$sdkBin\make.exe" }
$explicit = Invoke-ToolProbe $vars
foreach ($path in $vars.Values) {
    if (!$explicit.Contains($path)) { throw "Override ignored: $path. $explicit" }
}
$vars.XREC_MAKE = ''
$vars.PATH = "$bin;$env:PATH"
$fromPath = Invoke-ToolProbe $vars
if (!$fromPath.Contains("$bin\mingw32-make.exe")) { throw "PATH search failed. $fromPath" }
$vars.XREC_VCVARS = ''
$vars.VSCMD_ARG_TGT_ARCH = 'x64'
$vars.VisualStudioVersion = '17.0'
$vars.PATH = "$bin;$env:SystemRoot\System32;$env:SystemRoot"
$vars.ANDROID_NDK_HOME = "$test\Android SDK\ndk\26.0"
Rename-Item -LiteralPath "$bin\mingw32-make.exe" -NewName 'hidden.exe'
$ndk = Invoke-ToolProbe $vars
if (!$ndk.Contains("$sdkBin\make.exe") -or !$ndk.Contains("$bin\cl.exe")) { throw "Developer prompt or NDK search failed. $ndk" }
$vars.ANDROID_NDK_HOME = ''
$vars.ANDROID_NDK_ROOT = ''
$vars.NDK_HOME = ''
$vars.ANDROID_SDK_ROOT = "$test\Android SDK"
$vars.VSCMD_ARG_TGT_ARCH = 'x86'
$install = "$test\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build"
[void](New-Item -ItemType Directory -Path $install)
Copy-Item -LiteralPath $vcvars -Destination $install
Rename-Item -LiteralPath "$test\tools\build_ffmpeg.bat" -NewName 'probe.bat'
[IO.File]::WriteAllLines("$test\tools\build_ffmpeg.bat", @('@echo off',
    'set "ProgramFiles=%CD%\Program Files"', 'set "ProgramFiles(x86)=%CD%\Program Files (x86)"',
    'tools\probe.bat %*'), [Text.Encoding]::ASCII)
$fallback = Invoke-ToolProbe $vars
if (!$fallback.Contains("$install\vcvars64.bat") -or !$fallback.Contains("$sdkBin\make.exe")) {
    throw "Build Tools or SDK search failed. $fallback"
}
[IO.File]::WriteAllText($vcvars, 'exit /b 1')
$vars.XREC_VCVARS = $vcvars
$null = Invoke-ToolProbe $vars 'XREC_VCVARS'
Write-Output 'FFmpeg tool discovery checks passed.'
