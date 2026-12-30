@echo off
if /i not "%SystemRoot%"=="X:\Windows" exit /b 1
reg import X:\ps2.reg || exit /b 1
set "PATH=%SystemRoot%\System32\WindowsPowerShell\v1.0;%PATH%"
set "PSModulePath=%SystemRoot%\System32\WindowsPowerShell\v1.0\Modules"
exit /b 0
