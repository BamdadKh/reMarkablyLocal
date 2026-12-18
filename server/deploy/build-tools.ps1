# Installs what a server machine needs to build the app and the tablet program, for the signed-in user:
# Python, Qt 6.10.3 with its MinGW compiler, CMake, Ninja, Zig and Rust. Everything but Python and Rust goes
# into %USERPROFILE%\reMarkablyLocal-tools. Safe to run again. The official reMarkable app must be installed.
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$tools = Join-Path $env:USERPROFILE 'reMarkablyLocal-tools'
New-Item -ItemType Directory -Force $tools | Out-Null
function Run { & $args[0] $args[1..($args.Count - 1)]; if ($LASTEXITCODE) { throw "$($args[0]) failed ($LASTEXITCODE)" } }

$python = Join-Path $tools 'py\Scripts\python.exe'
if (-not (Test-Path $python)) {
    $system = Join-Path $env:LOCALAPPDATA 'Programs\Python\Python312\python.exe'
    if (-not (Test-Path $system)) {
        Run winget install --id Python.Python.3.12 --exact --scope user --silent --accept-source-agreements --accept-package-agreements
    }
    Run $system -m venv (Join-Path $tools 'py')
}
Run $python -m pip install --quiet aqtinstall cmake ninja ziglang

$qt = Join-Path $tools 'qt'
if (-not (Test-Path "$qt\6.10.3\mingw_64\lib\cmake\Qt6WebSockets")) {
    Run $python -m aqt install-qt windows desktop 6.10.3 win64_mingw -m qtpdf qtwebsockets -O $qt
}
if (-not (Test-Path "$qt\Tools\mingw1310_64\bin\g++.exe")) {
    Run $python -m aqt install-tool windows desktop tools_mingw1310 -O $qt
}

$rustup = Join-Path $env:USERPROFILE '.cargo\bin\rustup.exe'
if (-not (Test-Path $rustup)) {
    Run winget install --id Rustlang.Rustup --exact --silent --accept-source-agreements --accept-package-agreements
}
# the GNU host toolchain links with the MinGW above, so no Visual Studio is needed
Run $rustup toolchain install stable-x86_64-pc-windows-gnu --profile minimal
Run $rustup target add aarch64-unknown-linux-gnu --toolchain stable-x86_64-pc-windows-gnu
'build tools ready'
