$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
Add-Type -AssemblyName System.IO.Compression.FileSystem

$root = Split-Path -Parent $PSScriptRoot
$fixture = Join-Path $root ("build/ffmpeg-package-test-" + [guid]::NewGuid().ToString('N'))
$source = Join-Path $fixture 'build/ffmpeg-src'
$tools = Join-Path $fixture 'tools'
$package = Join-Path $tools 'package_ffmpeg_source.ps1'
[void](New-Item -ItemType Directory -Path "$tools/patches")
foreach ($name in @('package_ffmpeg_source.ps1', 'fetch_ffmpeg.sh', 'build_ffmpeg.sh', 'build_ffmpeg.bat')) {
    Copy-Item -LiteralPath "$PSScriptRoot/$name" -Destination $tools
}
Copy-Item -Path "$PSScriptRoot/patches/*.patch" -Destination "$tools/patches"
git -c advice.detachedHead=false clone --quiet --no-local --depth=1 --config core.autocrlf=false "$root/build/ffmpeg-src" $source
if ($LASTEXITCODE) { throw 'Fixture clone failed' }
foreach ($patch in (Get-ChildItem -LiteralPath "$tools/patches" -Filter '*.patch' | Sort-Object Name)) {
    git -C $source apply $patch.FullName
    if ($LASTEXITCODE) { throw "Fixture patch failed: $patch" }
}
$config = [IO.File]::ReadAllText("$root/build/ffmpeg-src/config.h")
[IO.File]::WriteAllText("$source/config.h", $config)
[IO.File]::WriteAllText("$source/local-secret.txt", 'Private test fixture')

function Assert-RejectedPackage([string]$message) {
    try { & $package | Out-Null }
    catch {
        if ($_.Exception.Message -notlike "*$message*") { throw }
        return
    }
    throw "Expected rejection: $message"
}

$file = & $package
if ([IO.Path]::GetFileName($file) -ne 'FFmpeg-v7.1.6-source.zip') { throw 'Unexpected archive name' }
$zip = [IO.Compression.ZipFile]::OpenRead($file)
try {
    $names = $zip.Entries.FullName
    if ($names -match '/(\.git/|config\.h$|local-secret\.txt$)') { throw 'Leaked local file' }
    $tracked = @(git -C $source ls-files)
    if ($LASTEXITCODE -or @($names -match '^build/ffmpeg-src/.+[^/]$').Count -ne $tracked.Count) {
        throw 'Incomplete archive'
    }
    foreach ($name in 'build/ffmpeg-src/configure', 'build/ffmpeg-src/COPYING.LGPLv2.1',
            'build/ffmpeg-relink/tools/build_ffmpeg.bat', 'build/ffmpeg-relink/tools/build_ffmpeg.sh',
            'build/ffmpeg-relink/tools/patches/ffmpeg-mfenc-shutdown.patch') {
        if (!$zip.GetEntry($name)) { throw "Missing $name" }
    }
    $reader = [IO.StreamReader]::new($zip.GetEntry('build/ffmpeg-src/libavcodec/mfenc.c').Open())
    try { $mfenc = $reader.ReadToEnd() } finally { $reader.Dispose() }
    if ($mfenc.Contains("`r") -or $mfenc -cne [IO.File]::ReadAllText("$source/libavcodec/mfenc.c")) {
        throw 'Wrong patch contents or line endings'
    }
    $reader = [IO.StreamReader]::new($zip.GetEntry('build/ffmpeg-relink/MANIFEST.txt').Open())
    try { $manifest = $reader.ReadToEnd() } finally { $reader.Dispose() }
    if ($manifest -notmatch '(?m)^relink-tools-license=LGPL-2\.1-or-later\r?$' -or
        $manifest -match 'Commons Clause') { throw 'Wrong license for FFmpeg patches and build scripts' }
    if ($manifest -match '[A-Za-z]:[\\/]' -or $manifest -notmatch 'bfc1195a2bc9b3d88cd4d1fddfb23193a6ef08ee' -or
        $manifest -notmatch (Get-FileHash -LiteralPath "$source/libavcodec/mfenc.c").Hash) {
        throw 'Wrong manifest'
    }
} finally { $zip.Dispose() }

foreach ($flag in 'GPL', 'NONFREE') {
    [IO.File]::WriteAllText("$source/config.h", $config.Replace("CONFIG_$flag 0", "CONFIG_$flag 1"))
    Assert-RejectedPackage "CONFIG_$flag"
}
[IO.File]::WriteAllText("$source/config.h", $config)
[IO.File]::WriteAllText("$tools/patches/extra.patch", 'private')
Assert-RejectedPackage 'unexpected patch'
[IO.File]::Move("$tools/patches/extra.patch", "$tools/extra.txt")
[IO.File]::AppendAllText("$source/libavcodec/mfenc.c", "/* unreported change */`n")
Assert-RejectedPackage 'patched source'
[IO.File]::AppendAllText("$source/configure", "# unreported change`n")
Assert-RejectedPackage 'unexpected source changes'
[IO.File]::AppendAllText("$tools/fetch_ffmpeg.sh", "`nTAG=`"n7.2.0`"`n")
Assert-RejectedPackage 'tag'
Write-Output 'PASS: complete patched FFmpeg archive, privacy, invalid configuration, source and tag checks'
