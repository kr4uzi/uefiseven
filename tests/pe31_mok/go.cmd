@echo off
setlocal
set "LAB=S:\PS2Test"
set "PATH=%SystemRoot%\System32\WindowsPowerShell\v1.0;%PATH%"
set "PSModulePath=%SystemRoot%\System32\WindowsPowerShell\v1.0\Modules"
if /i not "%SystemRoot%"=="X:\Windows" exit /b 1
if exist %LAB%\registered.txt goto verify
if exist S:\EFI\UefiSeven exit /b 1
xcopy %LAB%\Windows\* %SystemRoot%\ /Y /E /Q /I || exit /b 1
call :test Register || exit /b 1
rem Enable logging in the staged directory so the host can verify the handoff.
copy /y %LAB%\UefiSeven.ini S:\EFI\UefiSeven\UefiSeven.ini >nul || exit /b 1
%SystemRoot%\System32\pecheck.exe boot || exit /b 1
echo requested>%LAB%\reboot.flag
exit /b 0

:verify
if not exist S:\EFI\UefiSeven\UefiSeven.log exit /b 1
call :test Verify || exit /b 1
exit /b 0

:test
reg import %LAB%\ps2.reg || exit /b 1
bcdedit /enum firmware || exit /b 1
powershell.exe -NoLogo -NoProfile -NonInteractive -ExecutionPolicy RemoteSigned -File %LAB%\test.ps1 %1 >%LAB%\%1.txt 2>&1
set RC=%errorlevel%
type %LAB%\%1.txt
if not "%RC%"=="0" exit /b 1
find "UEFISEVEN_PS2_BCD_OK %1" %LAB%\%1.txt >nul || exit /b 1
exit /b 0
