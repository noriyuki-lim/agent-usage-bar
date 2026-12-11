[CmdletBinding()]
param(
    [Parameter(Mandatory)]
    [ValidatePattern('^\d+\.\d+\.\d+(?:-[0-9A-Za-z.-]+)?$')]
    [string] $Version
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$exe = & (Join-Path $PSScriptRoot 'build.ps1') | Select-Object -Last 1
if (!(Test-Path -LiteralPath $exe -PathType Leaf)) { throw 'Build did not produce an executable.' }

$name = "agent-usage-bar-$Version-windows-x64.zip"
$archive = Join-Path (Split-Path -Parent $exe) $name
$files = @($exe, (Join-Path $root 'README.md'))
$license = Join-Path $root 'LICENSE'
if (Test-Path -LiteralPath $license -PathType Leaf) { $files += $license }
$docs = Join-Path $root 'docs'
if (Test-Path -LiteralPath $docs -PathType Container) { $files += $docs }
Compress-Archive -LiteralPath $files -DestinationPath $archive -Force

$sha256 = (Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash.ToLowerInvariant()
"$sha256  $name" | Set-Content -LiteralPath "$archive.sha256" -Encoding ascii
Write-Output $archive
