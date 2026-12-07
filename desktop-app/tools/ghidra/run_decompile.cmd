@echo off
rem Full Ghidra headless analysis + decompilation of original\reMarkable.exe
rem Output: extracted\decompiled\<namespace>\*.c   Log: extracted\ghidra_project\analysis.log
pushd "%~dp0\..\..\.."
set "ROOT=%CD%"
set "JAVA_HOME=%ROOT%\toolchain\jdk\jdk-25.0.5.1+2"
set "PATH=%JAVA_HOME%\bin;%PATH%"
set GHIDRA_HEADLESS_MAXMEM=20G
set "PROJ=%ROOT%\extracted\ghidra_project"
if not exist "%PROJ%" mkdir "%PROJ%"
if not exist "%ROOT%\toolchain\ghidra_tmp" mkdir "%ROOT%\toolchain\ghidra_tmp"
set "TEMP=%ROOT%\toolchain\ghidra_tmp"
set "TMP=%ROOT%\toolchain\ghidra_tmp"
if exist "%PROJ%\DONE" del "%PROJ%\DONE"
call "%ROOT%\toolchain\ghidra\ghidra_12.2_PUBLIC\support\analyzeHeadless.bat" "%PROJ%" reMarkable ^
  -import "%ROOT%\original\reMarkable.exe" -overwrite -analysisTimeoutPerFile 10800 ^
  -scriptPath "%ROOT%\desktop-app\tools\ghidra" -postScript DecompileAll.java "%ROOT%\extracted\decompiled" ^
  -log "%PROJ%\analysis.log" -scriptlog "%PROJ%\script.log" < nul > "%PROJ%\stdout.txt" 2>&1
echo done > "%PROJ%\DONE"
popd
