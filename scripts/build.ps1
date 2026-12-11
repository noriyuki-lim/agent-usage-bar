[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vs) { throw 'MSVC x64 Build Tools were not found.' }

Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64'
$build = Join-Path $root 'build'
$dist = Join-Path $root 'dist'
New-Item -ItemType Directory -Force $build, $dist | Out-Null
$sources = (Get-ChildItem (Join-Path $root 'src') -Filter '*.cpp').FullName
$assets = Join-Path $root 'assets'
$icons = @(foreach ($provider in 'claude', 'codex', 'antigravity') {
    if (Test-Path -LiteralPath (Join-Path $assets "$provider.png") -PathType Leaf) {
        "/DICON_$($provider.ToUpperInvariant())"
    }
})
$exe = Join-Path $dist 'agent-usage-bar.exe'
Push-Location $build
try {
    $resources = @()
    if ($icons.Count) {
        $resource = Join-Path $build 'assets.res'
        & rc.exe /nologo /i $assets @icons /fo $resource (Join-Path $root 'src/assets.rc')
        if ($LASTEXITCODE -ne 0) { throw "Resource compilation failed with exit code $LASTEXITCODE" }
        $resources += $resource
    }
    & cl.exe /nologo /std:c++20 /utf-8 /EHsc /W4 /WX /O2 /GL /MT /MP /DUNICODE /D_UNICODE /DNOMINMAX /DWIN32_LEAN_AND_MEAN @sources @resources "/Fe:$exe" /link /LTCG /SUBSYSTEM:WINDOWS /OPT:REF /OPT:ICF user32.lib gdi32.lib gdiplus.lib shell32.lib advapi32.lib wtsapi32.lib ole32.lib dwmapi.lib shlwapi.lib
    if ($LASTEXITCODE -ne 0) { throw "Build failed with exit code $LASTEXITCODE" }
    Write-Output $exe
} finally {
    Pop-Location
}
