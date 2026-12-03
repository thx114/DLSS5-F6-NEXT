@echo off
set "DXC="
setlocal DisableDelayedExpansion
set "DXC_DIR=%F6_DXC_HOME%"
if not defined DXC_DIR if exist "%~dp0dxc-home.txt" set /p "DXC_DIR=" <"%~dp0dxc-home.txt"
if not "%DXC_DIR:~1,2%"==":\" if not "%DXC_DIR:~1,2%"==":/" if not "%DXC_DIR:~0,2%"=="\\" goto missing
for %%I in ("%DXC_DIR%") do set "DXC_DIR=%%~fI"
for %%I in (dxc.exe dxcompiler.dll dxil.dll) do (
    if not exist "%DXC_DIR%\%%I" goto missing
    if exist "%DXC_DIR%\%%I\" goto missing
)
endlocal & set "DXC=%DXC_DIR%\dxc.exe"
exit /b 0

:missing
>&2 echo Missing or invalid DXC toolchain at "%DXC_DIR%". Set F6_DXC_HOME to a complete absolute toolchain directory.
exit /b 1
