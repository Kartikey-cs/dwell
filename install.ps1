# Installs Dwell for this Windows user. No administrator rights needed; nothing outside your user.
# Double-click "Install Dwell.cmd" to run it, or: powershell -ExecutionPolicy Bypass -File install.ps1
#
#   Programs    %LOCALAPPDATA%\Programs\Dwell  (Dwell-Tracker.exe, viewer.exe, dwell-web.exe, extension)
#   Your data   %LOCALAPPDATA%\Dwell           (dwell.db and logs: kept; only uninstalling can delete it, if you say so)
#   Startup     Dwell-Tracker.exe in your startup apps (Task Manager > Startup apps lists it)
#   Start menu  a "Dwell" shortcut to the viewer
#   Browsers    the extension's helper, registered for Chrome, Edge and Brave
#   Settings    Dwell in Settings > Apps > Installed apps, where you can uninstall it
#
# Run it again to update: it stops the tracker, replaces the programs and starts it again.
# Uninstall: from Settings > Apps, or  install.ps1 -Uninstall
param([switch]$Uninstall)
$ErrorActionPreference = 'Stop'

$app = Join-Path $env:LOCALAPPDATA 'Programs\Dwell'
$data = Join-Path $env:LOCALAPPDATA 'Dwell'
$exes = 'Dwell-Tracker.exe', 'viewer.exe', 'dwell-web.exe'
$host_name = 'dwell.web'
$ext_id = 'biifiofjclamnmghmgpabbikhhkbplaj' # fixed by "key" in extension\manifest.json
$run = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
$run_ok = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Explorer\StartupApproved\Run'
$uninst = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\Dwell'
$shortcut = Join-Path ([Environment]::GetFolderPath('Programs')) 'Dwell.lnk'
$browser_keys = @(
	'HKCU:\Software\Google\Chrome\NativeMessagingHosts',
	'HKCU:\Software\Microsoft\Edge\NativeMessagingHosts',
	'HKCU:\Software\BraveSoftware\Brave-Browser\NativeMessagingHosts'
)

function Say($text) { Write-Host "  $text" }

function Ask($question, $yes) {
	$hint = if ($yes) { '[Y/n]' } else { '[y/N]' }
	$a = Read-Host "  $question $hint"
	if ($a -eq '') { return $yes }
	return $a -match '^(y|yes)$'
}

# Stop the tracker (it saves first) and close the viewer, so their files can be replaced.
function Stop-Dwell($tracker) {
	if ($tracker -and (Test-Path $tracker)) {
		& $tracker --quit | Out-Null
	}
	# Only Dwell's own viewer: the installed one, or the one beside the new programs.
	$mine = @((Join-Path $app 'viewer.exe'), (Join-Path $src 'viewer.exe'))
	Get-Process viewer -ErrorAction SilentlyContinue | Where-Object { $mine -contains $_.Path } | ForEach-Object {
		$_.CloseMainWindow() | Out-Null
		$_.WaitForExit(5000) | Out-Null
	}
}

function Remove-Quietly($path) {
	if (Test-Path $path) { Remove-Item $path -Recurse -Force -ErrorAction SilentlyContinue }
}

$src = $PSScriptRoot
Write-Host ''
if ($Uninstall) {
	Write-Host 'Removing Dwell'
	Stop-Dwell (Join-Path $app 'Dwell-Tracker.exe')
	Remove-ItemProperty $run -Name 'Dwell' -ErrorAction SilentlyContinue
	Remove-ItemProperty $run_ok -Name 'Dwell' -ErrorAction SilentlyContinue
	foreach ($k in $browser_keys) { Remove-Quietly "$k\$host_name" }
	Remove-Quietly $shortcut
	Remove-Quietly $uninst
	Remove-Quietly $app
	if (Test-Path $app) {
		Say "Some files are still in use, most likely the browser helper. Close your browsers, then delete $app"
	}
	Say 'Dwell is removed. Remove the extension from your browsers yourself (their Extensions page).'
	Write-Host ''
	if (Ask 'Also delete your recorded time and Dwell''s settings? This cannot be undone.' $false) {
		Remove-Quietly $data
		Remove-Quietly 'HKCU:\Software\Dwell'
		Say 'Your data and settings are deleted.'
	} else {
		Say "Your data is kept in $data, in case you install Dwell again."
	}
	Write-Host ''
	Read-Host '  Press Enter to close' | Out-Null
	return
}

# Where the programs come from: beside this script (a release zip), or build\ (built from source).
$src = $PSScriptRoot
if (-not (Test-Path (Join-Path $src 'Dwell-Tracker.exe'))) { $src = Join-Path $PSScriptRoot 'build' }
foreach ($e in $exes) {
	if (-not (Test-Path (Join-Path $src $e))) {
		Write-Host "  $e is missing. Use a release zip, or build Dwell first (see README.md)." -ForegroundColor Red
		exit 1
	}
}
$ext_src = Join-Path $PSScriptRoot 'extension'
if ($src -ne $app -and -not (Test-Path $ext_src)) {
	Write-Host '  The extension folder is missing next to this script.' -ForegroundColor Red
	exit 1
}

Write-Host 'Installing Dwell'

# 1. Stop what is running: the installed tracker, or any other copy (such as one from build\).
Stop-Dwell (Join-Path $src 'Dwell-Tracker.exe')

# 2. Copy the programs. A browser may be using the helper: a running program can't be
#    overwritten but can be renamed, and the browser picks up the new one when it reconnects.
if ($src -ne $app) {
	New-Item -ItemType Directory -Force $app | Out-Null
	foreach ($e in $exes) {
		$to = Join-Path $app $e
		try {
			Copy-Item (Join-Path $src $e) $to -Force
		} catch {
			$old = "$to.old"
			Remove-Quietly $old
			Rename-Item $to (Split-Path $old -Leaf)
			Copy-Item (Join-Path $src $e) $to -Force
		}
	}
	Remove-Quietly (Join-Path $app 'extension')
	Copy-Item $ext_src (Join-Path $app 'extension') -Recurse -Force
	Copy-Item $PSCommandPath (Join-Path $app 'install.ps1') -Force
	# Files from a downloaded zip are marked as from the internet; these are the ones you chose to install.
	Get-ChildItem $app -Recurse -File | Unblock-File
}
Get-ChildItem $app -Filter '*.old' | ForEach-Object { Remove-Quietly $_.FullName }
$tracker = Join-Path $app 'Dwell-Tracker.exe'
$viewer = Join-Path $app 'viewer.exe'
Say "Programs: $app"

# 3. Start menu.
$sh = New-Object -ComObject WScript.Shell
$lnk = $sh.CreateShortcut($shortcut)
$lnk.TargetPath = $viewer
$lnk.WorkingDirectory = $app
$lnk.Description = 'See where your time went'
$lnk.Save()
Say 'Start menu: Dwell'

# 4. Start at sign-in. If you switched Dwell off in Task Manager before, it stays off.
Set-ItemProperty $run -Name 'Dwell' -Value "`"$tracker`""
Say 'Starts when you sign in (Task Manager > Startup apps > Dwell-Tracker)'

# 5. The browser helper, for Chrome, Edge and Brave. The host manifest is UTF-8 without a BOM.
$helper = Join-Path $app 'dwell-web.exe'
$json = Join-Path $app "$host_name.json"
$manifest = [ordered]@{
	name            = $host_name
	description     = 'Dwell site helper'
	path            = $helper
	type            = 'stdio'
	allowed_origins = @("chrome-extension://$ext_id/")
} | ConvertTo-Json
[IO.File]::WriteAllText($json, $manifest, (New-Object Text.UTF8Encoding $false))
foreach ($k in $browser_keys) {
	$p = "$k\$host_name"
	if (-not (Test-Path $p)) { New-Item -Path $p -Force | Out-Null }
	Set-ItemProperty -Path $p -Name '(default)' -Value $json
}
# Earlier versions kept the helper beside the data; it is not needed there any more.
Remove-Quietly (Join-Path $data 'dwell-web.exe')
Remove-Quietly (Join-Path $data 'dwell.web.json')

# 6. Settings > Apps, with an Uninstall button.
$version = (Get-Item $tracker).VersionInfo.ProductVersion
$size = [int]((Get-ChildItem $app -Recurse -File | Measure-Object Length -Sum).Sum / 1KB)
if (-not (Test-Path $uninst)) { New-Item $uninst -Force | Out-Null }
$props = @{
	DisplayName     = 'Dwell'
	DisplayVersion  = "$version"
	DisplayIcon     = $viewer
	InstallLocation = $app
	UninstallString = "powershell.exe -NoProfile -ExecutionPolicy Bypass -File `"$app\install.ps1`" -Uninstall"
}
foreach ($n in $props.Keys) { Set-ItemProperty $uninst -Name $n -Value $props[$n] }
foreach ($n in 'NoModify', 'NoRepair', 'EstimatedSize') {
	$v = if ($n -eq 'EstimatedSize') { $size } else { 1 }
	New-ItemProperty $uninst -Name $n -Value $v -PropertyType DWord -Force | Out-Null
}

# 7. Start tracking now.
Start-Process $tracker
Say 'Tracking: Dwell''s clock icon is in the notification area, by the clock (maybe under ^)'
Write-Host ''
Write-Host 'Dwell is installed.' -ForegroundColor Green
Write-Host ''

# 8. Websites, optional: the browser has to load the extension itself.
if (Ask 'Also track which websites you use? (Chrome, Edge or Brave)' $true) {
	$ext = Join-Path $app 'extension'
	Set-Clipboard $ext
	# Open the extensions page in your default browser if it is one of the three, else the first found.
	$browsers = [ordered]@{
		ChromeHTML = @('chrome.exe', 'chrome://extensions')
		MSEdgeHTM  = @('msedge.exe', 'edge://extensions')
		BraveHTML  = @('brave.exe', 'brave://extensions')
	}
	$choice = (Get-ItemProperty 'HKCU:\Software\Microsoft\Windows\Shell\Associations\UrlAssociations\https\UserChoice' -ErrorAction SilentlyContinue).ProgId
	$order = @($browsers.Keys | Where-Object { $_ -eq $choice }) + @($browsers.Keys | Where-Object { $_ -ne $choice })
	$opened = $null
	foreach ($b in $order) {
		$exe = $browsers[$b][0]
		$path = (Get-ItemProperty "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\App Paths\$exe" -ErrorAction SilentlyContinue).'(default)'
		if (-not $path) { $path = (Get-ItemProperty "HKCU:\SOFTWARE\Microsoft\Windows\CurrentVersion\App Paths\$exe" -ErrorAction SilentlyContinue).'(default)' }
		if ($path) {
			Start-Process $path $browsers[$b][1]
			$opened = $browsers[$b][1]
			break
		}
	}
	Write-Host ''
	if ($opened) { Say "Your browser is showing $opened. There:" } else { Say 'Open chrome://extensions (edge://extensions in Edge, brave://extensions in Brave). There:' }
	Say '  1. Turn on Developer mode (top right, or bottom left in Edge).'
	Say '  2. Click Load unpacked.'
	Say '  3. Paste this folder into the address bar of the window that opens, and choose Select Folder:'
	Say "     $ext   (already copied)"
	Say 'Use Chrome with several profiles? Do this once in each profile you use.'
	Write-Host ''
}

Start-Process $viewer
