# Runs the server and its Cloudflare tunnel on a Windows machine from boot, without anyone signing in.
# Run it there, as an administrator, from a copy of the repository:
#   powershell -File server\deploy\windows-service.ps1 -Credentials <tunnel id>.json
# The tasks run as you, without administrator rights and without a stored password.
param(
    # The tunnel's credentials file, as made by "cloudflared tunnel create".
    [string]$Credentials,
    [int]$Port = 8484,
    # For a backup destination on another machine (\\server\share). Asks for your Windows password, which the
    # backup task then keeps: without it a task cannot sign in to the network.
    [switch]$BackupToShare,
    # When the daily backup runs.
    [string]$BackupAt = '03:30',
    [switch]$Uninstall
)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$logs = Join-Path $root 'logs'
$tasks = 'reMarkablyLocal server', 'reMarkablyLocal tunnel'
$updater = 'reMarkablyLocal update'
$backup = 'reMarkablyLocal backup'

function Stop-Ours {
    foreach ($name in $tasks) { Stop-ScheduledTask -TaskName $name -ErrorAction SilentlyContinue }
    # Stopping a task can leave its child running. Only processes started by these scripts are matched.
    Get-CimInstance Win32_Process -Filter "Name='cmd.exe' or Name='node.exe' or Name='cloudflared.exe'" |
        Where-Object { $_.CommandLine -match 'run-server\.cmd|run-tunnel\.cmd|src\\main\.ts serve|remarkablylocal\.yml' } |
        ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
}

Stop-Ours
if ($Uninstall) {
    foreach ($name in $tasks + $updater + $backup) { Unregister-ScheduledTask -TaskName $name -Confirm:$false -ErrorAction SilentlyContinue }
    return
}

$node = (Get-Command node).Source
$cloudflared = (Get-Command cloudflared).Source
$config = Join-Path $env:USERPROFILE '.cloudflared\remarkablylocal.yml'
New-Item -ItemType Directory -Force $logs, (Split-Path $config) | Out-Null

if ($Credentials) {
    # A config of our own: cloudflared's default config.yml may belong to another tunnel.
    $file = (Resolve-Path $Credentials).Path
    @(
        "tunnel: $([IO.Path]::GetFileNameWithoutExtension($file))"
        "credentials-file: $file"
        "protocol: http2"
        "ingress:"
        "  - service: http://127.0.0.1:$Port"
    ) | Set-Content -Encoding ascii $config
} elseif (-not (Test-Path $config)) {
    throw 'No tunnel set up yet: pass -Credentials <tunnel id>.json'
}

# Each program is restarted a few seconds after it exits. The log is started over once it passes 10 MB.
function Write-Loop($file, $folder, $log, $command) {
    @(
        '@echo off'
        "cd /d `"$folder`""
        ':loop'
        "for %%F in (`"$log`") do if %%~zF GTR 10485760 move /y `"$log`" `"$log.old`" >nul"
        "$command >> `"$log`" 2>&1"
        'ping -n 6 127.0.0.1 >nul'
        'goto loop'
    ) | Set-Content -Encoding ascii $file
}
Write-Loop (Join-Path $root 'run-server.cmd') (Join-Path $root 'server') (Join-Path $logs 'server.log') "`"$node`" src\main.ts serve"
Write-Loop (Join-Path $root 'run-tunnel.cmd') $root (Join-Path $logs 'tunnel.log') "`"$cloudflared`" tunnel --config `"$config`" run"

$principal = New-ScheduledTaskPrincipal -UserId "$env:COMPUTERNAME\$env:USERNAME" -LogonType S4U -RunLevel Limited
$settings = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries `
    -StartWhenAvailable -ExecutionTimeLimit ([TimeSpan]::Zero) -MultipleInstances IgnoreNew
foreach ($pair in @(($tasks[0], 'run-server.cmd'), ($tasks[1], 'run-tunnel.cmd'))) {
    $action = New-ScheduledTaskAction -Execute 'cmd.exe' -Argument "/c `"$(Join-Path $root $pair[1])`""
    Register-ScheduledTask -TaskName $pair[0] -Action $action -Trigger (New-ScheduledTaskTrigger -AtStartup) `
        -Principal $principal -Settings $settings -Force | Out-Null
    Start-ScheduledTask -TaskName $pair[0]
}
# Back the data folder up once a day, to "backup.to" in config.json. Until that is set the task only logs
# that there is no destination.
$backupLog = Join-Path $logs 'backup.log'
@(
    '@echo off'
    "cd /d `"$(Join-Path $root 'server')`""
    "`"$node`" src\main.ts backup >> `"$backupLog`" 2>&1"
) | Set-Content -Encoding ascii (Join-Path $root 'run-backup.cmd')
$daily = @{
    TaskName = $backup
    Action   = New-ScheduledTaskAction -Execute 'cmd.exe' -Argument "/c `"$(Join-Path $root 'run-backup.cmd')`""
    Trigger  = New-ScheduledTaskTrigger -Daily -At $BackupAt
    # StartWhenAvailable: a run missed while the computer was off happens when it is back.
    Settings = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries `
        -StartWhenAvailable -ExecutionTimeLimit (New-TimeSpan -Hours 4) -MultipleInstances IgnoreNew
}
if ($BackupToShare) {
    $me = "$env:COMPUTERNAME\$env:USERNAME"
    $password = (Get-Credential -UserName $me -Message 'Password for the backup task').GetNetworkCredential().Password
    Register-ScheduledTask @daily -User $me -Password $password -RunLevel Limited -Force | Out-Null
} else {
    Register-ScheduledTask @daily -Principal $principal -Force | Out-Null
}
# In a git checkout, look for a new version every five minutes.
if (Test-Path (Join-Path $root '.git')) {
    $action = New-ScheduledTaskAction -Execute 'conhost.exe' `
        -Argument "--headless powershell.exe -NoProfile -ExecutionPolicy Bypass -File `"$(Join-Path $PSScriptRoot 'update.ps1')`""
    $every = New-ScheduledTaskTrigger -Once -At (Get-Date) -RepetitionInterval (New-TimeSpan -Minutes 5)
    $limits = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries `
        -StartWhenAvailable -ExecutionTimeLimit (New-TimeSpan -Hours 1) -MultipleInstances IgnoreNew
    Register-ScheduledTask -TaskName $updater -Action $action -Trigger $every -Principal $principal `
        -Settings $limits -Force | Out-Null
}
"installed; logs in $logs"
