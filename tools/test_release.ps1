param([string]$Exe = 'dist\XRec.exe')
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (-not [IO.Path]::IsPathRooted($Exe)) { $Exe = Join-Path $root $Exe }
$bytes = [IO.File]::ReadAllBytes($Exe)
$text = [Text.Encoding]::UTF8.GetString($bytes)
$wide = [Text.Encoding]::Unicode.GetString($bytes)
$failures = @()
$project = [IO.File]::ReadAllText((Join-Path $root 'CMakeLists.txt'))
$version = [regex]::Match($project, '(?m)^project\(xrec\s+VERSION\s+(\d+\.\d+\.\d+)\s').Groups[1].Value
$info = [Diagnostics.FileVersionInfo]::GetVersionInfo($Exe)
if (!$version -or $info.FileVersion -cne "$version.0" -or $info.ProductVersion -cne $version) {
    $failures += 'FileVersion or ProductVersion does not match the project version'
}
foreach ($kind in 'File','Product') {
    $parts = foreach ($part in 'Major','Minor','Build','Private') { $info."$($kind)$($part)Part" }
    if (($parts -join '.') -ne "$version.0") { $failures += "Invalid numeric $kind version" }
}
$license = [IO.File]::ReadAllLines((Join-Path $root 'LICENSE'))
$copyright = $license[1]
$holder = [regex]::Match($copyright, '^Copyright \(c\) [0-9]{4} (.+)$').Groups[1].Value
if (!$holder -or $license -cnotcontains "Licensor: $holder" -or
    ![IO.File]::ReadAllText((Join-Path $root 'LICENSE.zh-CN.md')).Contains($holder) -or
    $info.CompanyName -cne $holder -or $info.LegalCopyright -cne $copyright) {
    $failures += 'XRec publisher or copyright does not match the license'
}
if ($info.ProductName -cne 'XRec' -or $info.OriginalFilename -cne 'XRec.exe' -or
    $info.FileDescription -notlike '*XRec*') {
    $failures += 'Missing or unexpected XRec product metadata'
}
if ($bytes.Length -gt 3145728) { $failures += 'EXE exceeds 3 MiB' }
foreach ($path in @($root, $env:USERPROFILE)) {
    if (!$path) { continue }
    foreach ($form in @($path, $path.Replace('\','/'))) {
        if ($text.IndexOf($form, [StringComparison]::OrdinalIgnoreCase) -ge 0 -or
            $wide.IndexOf($form, [StringComparison]::OrdinalIgnoreCase) -ge 0) {
            $failures += 'EXE contains a local build or profile path'
        }
    }
}
$text = $text.Replace("`r`n", "`n")
foreach ($notice in 'LICENSE','LICENSE.zh-CN.md','THIRD_PARTY_NOTICES.md','LICENSES\LGPL-2.1.txt','LICENSES\FFmpeg-notices.txt') {
    $file = Join-Path $root $notice
    if (!(Test-Path -LiteralPath $file -PathType Leaf)) { $failures += "Missing $notice"; continue }
    $expected = [IO.File]::ReadAllText($file).Replace("`r`n", "`n").Trim()
    if (!$expected -or !$text.Contains($expected)) { $failures += "EXE missing or stale $notice" }
}
if ($failures.Count) { throw ($failures -join [Environment]::NewLine) }
Write-Output "PASS: $($bytes.Length) bytes, version $version, licenses and local paths checked."
