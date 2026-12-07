#!/bin/bash
# Installs user-space reverse-engineering tools into ~/re-tools inside WSL (no sudo needed).
set -euo pipefail
T=~/re-tools; mkdir -p $T && cd $T
[ -d jdk ] || { curl -fsSL -o jdk.tgz "https://github.com/adoptium/temurin25-binaries/releases/download/jdk-25.0.5.1%2B2/OpenJDK25U-jdk_x64_linux_hotspot_25.0.5.1_2.tar.gz" && mkdir jdk && tar -xzf jdk.tgz -C jdk --strip-components=1 && rm jdk.tgz; }
[ -d ghidra ] || { curl -fsSL -o g.zip "https://github.com/NationalSecurityAgency/ghidra/releases/download/Ghidra_12.2_build/ghidra_12.2_PUBLIC_20261016.zip" && python3 -c "import zipfile,sys;zipfile.ZipFile('g.zip').extractall('.')" && mv ghidra_12.2_PUBLIC ghidra && rm g.zip && find ghidra -path "*/os/linux_x86_64/*" -type f -exec chmod +x {} + ; chmod +x ghidra/support/* ghidra/ghidraRun; }
$T/jdk/bin/java -version 2>&1 | head -1; ls $T/ghidra/support/analyzeHeadless
# zig = self-contained aarch64 cross C/C++ compiler (for device-side shims and daemons)
[ -d zig ] || { mkdir zig && curl -fsSL "https://ziglang.org/download/0.17.1/zig-x86_64-linux-0.17.1.tar.xz" | tar -xJ -C zig --strip-components=1; }
$T/zig/zig version
