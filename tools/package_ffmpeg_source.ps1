$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
Add-Type -AssemblyName System.IO.Compression.FileSystem

$root = Split-Path -Parent $PSScriptRoot
$source = Join-Path $root 'build/ffmpeg-src'
$mfenc = 'libavcodec/mfenc.c'
$tag = 'n7.1.6'
$commit = 'bfc1195a2bc9b3d88cd4d1fddfb23193a6ef08ee'

function Invoke-SourceGit {
    $result = git --no-replace-objects -C $source @args
    if ($LASTEXITCODE) { throw "FFmpeg git command failed: $args" }
    return $result
}

$fetch = Get-Content -LiteralPath "$PSScriptRoot/fetch_ffmpeg.sh" -Encoding UTF8
$tagId = Invoke-SourceGit rev-parse "refs/tags/$tag"
if (@($fetch -cmatch '^TAG=').Count -ne 1 -or $fetch -cnotcontains "TAG=`"$tag`"" -or
    $fetch -cnotcontains "EXPECTED_TAG=`"$tagId`"" -or
    (Invoke-SourceGit rev-parse "refs/tags/$tag^{}") -cne $commit -or (Invoke-SourceGit rev-parse HEAD) -cne $commit) {
    throw 'FFmpeg tag, commit or fetch script mismatch'
}
$changed = @(Invoke-SourceGit -c core.safecrlf=false diff --no-ext-diff --name-only $commit)
if ($changed.Count -ne 1 -or $changed[0] -cne $mfenc) { throw 'FFmpeg unexpected source changes' }
$expected = @('ffmpeg-mfenc-notice.patch', 'ffmpeg-mfenc-shutdown.patch', 'ffmpeg-mfenc-types-kept.patch')
$patches = @(Get-ChildItem -LiteralPath "$PSScriptRoot/patches" -Filter '*.patch' -File | Sort-Object Name)
if (($patches | ForEach-Object Name) -join ';' -cne ($expected -join ';')) {
    throw 'FFmpeg missing or unexpected patch'
}

$config = Get-Content -LiteralPath "$source/config.h" -Encoding ASCII
foreach ($setting in 'CONFIG_GPL 0', 'CONFIG_NONFREE 0', 'CONFIG_VERSION3 0', 'CONFIG_LIBX264 0',
                      'CONFIG_SHARED 0', 'CONFIG_STATIC 1', 'FFMPEG_LICENSE "LGPL version 2.1 or later"') {
    if ($config -cnotcontains "#define $setting") { throw "FFmpeg expected $setting" }
}
$options = $config -cmatch '^#define FFMPEG_CONFIGURATION '
if ("$options" -cnotmatch ' -(MD|MT)\b') { throw 'Missing FFmpeg C runtime configuration' }
$runtime = $Matches[1]

$work = Join-Path $root ('build/ffmpeg-package-' + [guid]::NewGuid().ToString('N'))
[void](New-Item -ItemType Directory -Path "$work/libavcodec")
$candidate = "$work/source.tmp"
$prefix = 'build/ffmpeg-src/'
$backup = 'build/ffmpeg-relink/'
Invoke-SourceGit -c core.autocrlf=false archive --format=zip "--prefix=$prefix" "--output=$candidate" $commit
$zip = [IO.Compression.ZipFile]::Open($candidate, 'Update')
try {
    $entry = $zip.GetEntry("$prefix$mfenc")
    [IO.Compression.ZipFileExtensions]::ExtractToFile($entry, "$work/$mfenc")
    $oldCeiling = $env:GIT_CEILING_DIRECTORIES
    try {
        $env:GIT_CEILING_DIRECTORIES = (Split-Path -Parent $work).Replace('\', '/')
        foreach ($patch in $patches) {
            git -c core.autocrlf=false -C $work apply $patch.FullName
            if ($LASTEXITCODE) { throw "FFmpeg patch failed: $($patch.Name)" }
        }
    } finally { $env:GIT_CEILING_DIRECTORIES = $oldCeiling }
    git -c core.autocrlf=false diff --no-index --quiet --ignore-cr-at-eol "$work/$mfenc" "$source/$mfenc"
    if ($LASTEXITCODE) { throw 'FFmpeg patched source differs from build tree' }

    $entry.Delete()
    [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, "$work/$mfenc", "$prefix$mfenc")
    $manifest = @(
        "FFmpeg $tag"
        "tag.object=$tagId"
        "commit=$commit"
        'license=LGPL-2.1-or-later'
        'relink-tools-license=LGPL-2.1-or-later'
        'license-text=build/ffmpeg-src/COPYING.LGPLv2.1'
        "XREC_CRT=$runtime"
        'configure=build/ffmpeg-relink/tools/build_ffmpeg.sh'
        ''
        'SHA256'
        "$((Get-FileHash -LiteralPath "$work/$mfenc").Hash)  $prefix$mfenc"
    )
    $inputs = @('build_ffmpeg.bat', 'build_ffmpeg.sh') + @($patches | ForEach-Object { "patches/$($_.Name)" })
    foreach ($name in $inputs) {
        $path = Join-Path $PSScriptRoot $name
        [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, $path, "${backup}tools/$name")
        $manifest += "$((Get-FileHash -LiteralPath $path).Hash)  ${backup}tools/$name"
    }
    $writer = [IO.StreamWriter]::new($zip.CreateEntry("${backup}MANIFEST.txt").Open())
    try { $writer.WriteLine(($manifest -join "`n")) } finally { $writer.Dispose() }
} finally { $zip.Dispose() }

$output = Join-Path $work "FFmpeg-v$($tag.Substring(1))-source.zip"
Move-Item -LiteralPath $candidate -Destination $output
Write-Output $output
