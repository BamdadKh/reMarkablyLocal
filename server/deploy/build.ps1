# Builds the desktop app and the tablet program from this checkout and publishes them for your devices. Run on
# the server machine after build-tools.ps1 (update.ps1 does it after each pull). A kind is only built when its
# source has changed, and a build that failed is not tried again until it changes once more.
#
# The tablet build also needs your tablet's original interface files that tablet/reconstructed/patches change,
# in %USERPROFILE%\reMarkablyLocal-tools\tablet-originals. Without them the interface is left out.
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$tools = Join-Path $env:USERPROFILE 'reMarkablyLocal-tools'
$work = Join-Path $tools 'work'
$log = Join-Path $root 'logs\build.log'
$python = Join-Path $tools 'py\Scripts\python.exe'
if (-not (Test-Path $python)) { return } # not set up to build
New-Item -ItemType Directory -Force $work, (Split-Path $log) | Out-Null

function Write-Log($line) { "$(Get-Date -Format s) $line" | Add-Content -Encoding utf8 $log }
# Runs a program, keeping its output in the log; throws if it fails.
function Invoke-Logged($program) {
    & $program @args 2>&1 | ForEach-Object { "$_" } | Add-Content -Encoding utf8 $log
    if ($LASTEXITCODE) { throw "$(Split-Path -Leaf $program) failed ($LASTEXITCODE)" }
}
function Get-Version([string[]]$paths) {
    [int](git -C $root -c "safe.directory=$($root -replace '\\', '/')" rev-list --count HEAD -- $paths)
}
function New-Stage($kind) {
    $stage = Join-Path $work "stage-$kind"
    if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
    (New-Item -ItemType Directory $stage).FullName
}

$qt = Join-Path $tools 'qt\6.10.3\mingw_64'
$mingw = Join-Path $tools 'qt\Tools\mingw1310_64\bin'
$env:PATH = "$mingw;$qt\bin;$tools\py\Scripts;$env:USERPROFILE\.cargo\bin;$env:PATH"

function Build-App($version) {
    Invoke-Logged node (Join-Path $root 'desktop-app\tools\setup.js')
    Invoke-Logged node (Join-Path $root 'site\setup.js')
    $build = Join-Path $work 'build-app'
    $cmake = Join-Path $tools 'py\Lib\site-packages\cmake\data\bin\cmake.exe'
    Invoke-Logged $cmake -S (Join-Path $root 'desktop-app') -B $build -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_PREFIX_PATH=$qt"
    Invoke-Logged $cmake --build $build
    $stage = New-Stage app
    Copy-Item (Join-Path $build 'reMarkablyLocal.exe') $stage
    Invoke-Logged "$qt\bin\windeployqt.exe" --release --qmldir (Join-Path $root 'desktop-app\resources') --no-translations (Join-Path $stage 'reMarkablyLocal.exe')
    Invoke-Logged node (Join-Path $root 'server\src\main.ts') publish app $stage $version
}

function Build-Tablet($version) {
    $stage = New-Stage tablet
    New-Item -ItemType Directory (Join-Path $stage 'proxy') | Out-Null

    # zig compiles the C parts and links for the tablet (aarch64, glibc 2.34)
    $zigcc = Join-Path $work 'zigcc.py'
    @'
import subprocess, sys
args = [a for a in sys.argv[1:] if not (a.startswith('--target=') or a == '-Wl,--fix-cortex-a53-843419')]
sys.exit(subprocess.call([sys.executable, '-m', 'ziglang', 'cc', '-target', 'aarch64-linux-gnu.2.34', *args]))
'@ | Set-Content -Encoding ascii $zigcc
    "@`"$python`" `"$zigcc`" %*" | Set-Content -Encoding ascii "$work\zigcc.cmd"
    "@`"$python`" -m ziglang ar %*" | Set-Content -Encoding ascii "$work\zigar.cmd"
    $env:CC_aarch64_unknown_linux_gnu = "$work\zigcc.cmd"
    $env:AR_aarch64_unknown_linux_gnu = "$work\zigar.cmd"
    $env:CARGO_TARGET_AARCH64_UNKNOWN_LINUX_GNU_LINKER = "$work\zigcc.cmd"
    $env:CARGO_TARGET_DIR = Join-Path $work 'cargo'
    Invoke-Logged cargo +stable-x86_64-pc-windows-gnu build --release --manifest-path (Join-Path $root 'tablet\proxy\Cargo.toml') --target aarch64-unknown-linux-gnu
    Copy-Item (Join-Path $work 'cargo\aarch64-unknown-linux-gnu\release\rml-proxy') (Join-Path $stage 'proxy')

    $originals = Join-Path $tools 'tablet-originals'
    if (Test-Path $originals) {
        $overrides = New-Stage overrides
        foreach ($patch in Get-ChildItem (Join-Path $root 'tablet\reconstructed\patches') -Filter *.patch) {
            $file = (Get-Content $patch.FullName -TotalCount 1) -replace '^--- a/', ''
            $target = Join-Path $overrides $file
            New-Item -ItemType Directory -Force (Split-Path $target) | Out-Null
            $text = [IO.File]::ReadAllText((Join-Path $originals $file)) -replace "`r", ''
            [IO.File]::WriteAllText($target, $text)
            # git may have checked the patch out with Windows line endings
            $lf = Join-Path $work 'patch.tmp'
            [IO.File]::WriteAllText($lf, ([IO.File]::ReadAllText($patch.FullName) -replace "`r", ''))
            Invoke-Logged 'C:\Program Files\Git\usr\bin\patch.exe' -s $target -i $lf
        }
        # the time of the last change to the interface: the same source then gives the same file
        $env:SOURCE_DATE_EPOCH = git -C $root -c "safe.directory=$($root -replace '\\', '/')" log -1 --format=%ct -- tablet/reconstructed
        Invoke-Logged $python -I (Join-Path $root 'tablet\reconstructed\tools\rcc_pack.py') $overrides (Join-Path $stage 'override.rcc')
        Invoke-Logged $python -m ziglang cc -target aarch64-linux-gnu.2.34 -shared -fPIC -O2 -o (Join-Path $stage 'qrc_override.so') (Join-Path $root 'tablet\reconstructed\preload\qrc_override.c') -ldl
        # zig may leave debug files beside the library
        Get-ChildItem $stage -File | Where-Object { $_.Name -notin 'override.rcc', 'qrc_override.so' } | Remove-Item
    }
    Invoke-Logged node (Join-Path $root 'server\src\main.ts') publish tablet $stage $version
}

$kinds = @{
    app = @{ paths = @('desktop-app'); build = ${function:Build-App} }
    tablet = @{ paths = @('tablet/proxy', 'tablet/reconstructed'); build = ${function:Build-Tablet} }
}
foreach ($kind in 'tablet', 'app') {
    $version = Get-Version $kinds[$kind].paths
    $stamp = Join-Path $work "$kind.tried"
    if ((Test-Path $stamp) -and [int](Get-Content $stamp) -eq $version) { continue }
    Write-Log "building $kind $version"
    try {
        & $kinds[$kind].build $version
        Write-Log "published $kind $version"
    } catch {
        Write-Log "$kind $version failed: $_"
    }
    Set-Content $stamp $version # after, so a build the machine was switched off in is done again
}
