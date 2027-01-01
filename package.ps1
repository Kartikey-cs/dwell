# Makes the zip people download: .dist\Dwell-<version>.zip, for a GitHub release.
# Build first (see README.md). Inside the zip: the three programs, the extension, the installer,
# README.md and LICENSE. Whoever downloads it extracts it and double-clicks "Install Dwell.cmd".
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$build = Join-Path $root 'build'

$files = 'Dwell-Tracker.exe', 'viewer.exe', 'dwell-web.exe'
foreach ($f in $files) {
	if (-not (Test-Path (Join-Path $build $f))) { throw "build\$f is missing: build Dwell first." }
}
$version = (Get-Item (Join-Path $build 'Dwell-Tracker.exe')).VersionInfo.ProductVersion

$stage = Join-Path $root ".dist\Dwell-$version"
$zip = Join-Path $root ".dist\Dwell-$version.zip"
if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
New-Item -ItemType Directory -Force $stage | Out-Null

foreach ($f in $files) { Copy-Item (Join-Path $build $f) $stage }
Copy-Item (Join-Path $root 'extension') (Join-Path $stage 'extension') -Recurse
foreach ($f in 'install.ps1', 'Install Dwell.cmd', 'README.md', 'LICENSE') { Copy-Item (Join-Path $root $f) $stage }

if (Test-Path $zip) { Remove-Item $zip -Force }
Compress-Archive -Path $stage -DestinationPath $zip
Remove-Item $stage -Recurse -Force
Write-Host "Made $zip"
