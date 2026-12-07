@echo off
rem Re-run only the decompile export on the already-analyzed Ghidra project (no re-analysis).
pushd "%~dp0\..\..\.."
set "ROOT=%CD%"
set "JAVA_HOME=%ROOT%\toolchain\jdk\jdk-25.0.5.1+2"
set "PATH=%JAVA_HOME%\bin;%PATH%"
set GHIDRA_HEADLESS_MAXMEM=20G
set "PROJ=%ROOT%\extracted\ghidra_project"
if exist "%PROJ%\DONE" del "%PROJ%\DONE"
call "%ROOT%\toolchain\ghidra\ghidra_12.2_PUBLIC\support\analyzeHeadless.bat" "%PROJ%" reMarkable ^
  -process reMarkable.exe -noanalysis -readOnly ^
  -scriptPath "%ROOT%\desktop-app\tools\ghidra" -postScript DecompileAll.java "%ROOT%\extracted\decompiled" ^
  -log "%PROJ%\decompile.log" -scriptlog "%PROJ%\script.log" < nul > "%PROJ%\stdout_decompile.txt" 2>&1
echo done > "%PROJ%\DONE"
popd
