# Keeps the desktop app on this computer up to date: pulls main, rebuilds when the app's source has changed
# and replaces the copy in dist\. Build the app once first, as in README.md; this reuses that build folder's
# Qt, compiler and CMake.
#   powershell -ExecutionPolicy Bypass -File tools\update-app.ps1 -Install     check at sign-in and hourly
#   powershell -ExecutionPolicy Bypass -File tools\update-app.ps1              check now
#   powershell -ExecutionPolicy Bypass -File tools\update-app.ps1 -Uninstall
# A checkout with local changes, or on another branch, is never touched. While the app is open the new
# version waits for a later run.
param([switch]$Install, [switch]$Uninstall)
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$task = 'reMarkablyLocal app update'

if ($Uninstall) { Unregister-ScheduledTask -TaskName $task -Confirm:$false; return }
if ($Install) {
    $action = New-ScheduledTaskAction -Execute 'conhost.exe' `
        -Argument "--headless powershell.exe -NoProfile -ExecutionPolicy Bypass -File `"$PSCommandPath`""
    $me = "$env:USERDOMAIN\$env:USERNAME"
    $triggers = @(
        New-ScheduledTaskTrigger -AtLogOn -User $me
        New-ScheduledTaskTrigger -Once -At (Get-Date) -RepetitionInterval (New-TimeSpan -Hours 1)
    )
    $settings = New-ScheduledTaskSettingsSet -StartWhenAvailable -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries
    $principal = New-ScheduledTaskPrincipal -UserId $me -LogonType Interactive -RunLevel Limited
    Register-ScheduledTask -TaskName $task -Action $action -Trigger $triggers -Settings $settings `
        -Principal $principal -Force | Out-Null
    "installed the task '$task'"
    return
}

$build = Join-Path $root 'build'
$dist = Join-Path $root 'dist'
$stamp = Join-Path $build 'updated-to.txt'
$log = Join-Path $build 'update.log'
$cache = Join-Path $build 'CMakeCache.txt'
if (-not (Test-Path $cache)) { throw 'Build the app once first (see README.md).' }
function Write-Log($line) { "$(Get-Date -Format s) $line" | Add-Content -Encoding utf8 $log; $line }

if ((git -C $root rev-parse --abbrev-ref HEAD) -ne 'main' -or (git -C $root status --porcelain)) {
    Write-Log 'skipped: the checkout has local changes or is not on main'
    return
}
git -C $root pull --quiet --ff-only origin main
if ($LASTEXITCODE) { Write-Log 'pull failed'; return }

$head = git -C $root rev-parse HEAD
$built = if (Test-Path $stamp) { Get-Content $stamp -TotalCount 1 }
if ($built -eq $head) { return }
if ($built) {
    git -C $root diff --quiet $built $head -- desktop-app
    if ($LASTEXITCODE -eq 0) { Set-Content $stamp $head; return }
}
$exe = Join-Path $dist 'reMarkablyLocal.exe'
if (Get-Process reMarkablyLocal -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $exe }) {
    Write-Log 'an update is waiting for the app to be closed'
    return
}

function Read-Cache($name) {
    $line = Select-String -Path $cache -Pattern "^$name(:\w+)?=(.*)$" | Select-Object -First 1
    if ($line) { $line.Matches[0].Groups[2].Value }
}
$cmake = Read-Cache 'CMAKE_COMMAND'
$compiler = Split-Path (Read-Cache 'CMAKE_CXX_COMPILER')
$qt = (Resolve-Path (Join-Path (Read-Cache 'Qt6_DIR') '..\..\..\bin')).Path
$env:PATH = "$compiler;$qt;$(Split-Path (Read-Cache 'CMAKE_MAKE_PROGRAM'));$env:PATH"

Write-Log "building $head"
if ($built -and (git -C $root diff --name-only $built $head -- desktop-app/tools/setup.js)) {
    node (Join-Path $root 'desktop-app\tools\setup.js') 2>&1 | Add-Content -Encoding utf8 $log
}
& $cmake --build $build 2>&1 | Add-Content -Encoding utf8 $log
if ($LASTEXITCODE) { Write-Log 'build failed (see above); keeping the current app'; return }
New-Item -ItemType Directory -Force $dist | Out-Null
Copy-Item (Join-Path $build 'reMarkablyLocal.exe') $exe -Force
if (-not $?) { Write-Log 'could not replace the app'; return }
& (Join-Path $qt 'windeployqt.exe') --release --qmldir (Join-Path $root 'desktop-app\resources') --no-translations $exe 2>&1 | Add-Content -Encoding utf8 $log
if ($LASTEXITCODE) { Write-Log 'windeployqt failed'; return }
Set-Content $stamp $head
Write-Log "app updated to $head"
