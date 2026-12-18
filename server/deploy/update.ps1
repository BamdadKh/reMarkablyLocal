# Brings a server machine's checkout up to the latest main and restarts the server on it. Run by the
# "reMarkablyLocal update" task that windows-service.ps1 adds. New code is tested first, so a broken commit
# leaves the running version alone.
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$log = Join-Path $root 'logs\update.log'
function Write-Log($line) { "$(Get-Date -Format s) $line" | Add-Content -Encoding utf8 $log }
# The checkout may have been cloned by an administrator, which git otherwise refuses for the plain task.
function Invoke-Git { git -C $root -c "safe.directory=$($root -replace '\\', '/')" @args }

# Whatever happens to the pull, what is checked out gets built for your devices (build.ps1 skips what is done).
function Invoke-Build { & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'build.ps1') }

Invoke-Git fetch --quiet origin main
if ($LASTEXITCODE) { Write-Log 'fetch failed'; return }
$old = Invoke-Git rev-parse HEAD
$new = Invoke-Git rev-parse origin/main
if ($old -eq $new) { Invoke-Build; return }
if ((Invoke-Git rev-parse --abbrev-ref HEAD) -ne 'main' -or (Invoke-Git status --porcelain --untracked-files=no)) {
    Write-Log 'not updating: the checkout has local changes or is not on main'
    return
}

$trial = Join-Path $env:TEMP "reMarkablyLocal-trial-$PID"
Invoke-Git worktree add --quiet --detach $trial $new
try {
    Push-Location (Join-Path $trial 'server')
    $output = cmd /c 'node --test --test-reporter=dot 2>&1'
    $failed = $LASTEXITCODE
    Pop-Location
} finally {
    Invoke-Git worktree remove --force $trial
}
if ($failed) {
    Write-Log "not updating to $new`: its tests fail"
    $output | Select-Object -Last 30 | Add-Content -Encoding utf8 $log
    return
}

Invoke-Git merge --quiet --ff-only $new
if ($LASTEXITCODE) { Write-Log "could not fast-forward to $new"; return }
Write-Log "updated $old -> $new"
if (Invoke-Git diff --name-only $old $new -- server site) {
    # The task that runs the server starts it again within a few seconds.
    Get-CimInstance Win32_Process -Filter "Name='node.exe'" |
        Where-Object { $_.CommandLine -match 'src\\main\.ts serve' } |
        ForEach-Object { Stop-Process -Id $_.ProcessId -Force }
    Write-Log 'server restarted'
}
Invoke-Build
