@echo off
setlocal
wpeinit
set RC=%errorlevel%
drvload %SystemRoot%\inf\msports.inf >nul
>COM1 echo UEFISEVEN_LOCAL_WPEINIT_%RC%
>COM1 echo SystemRoot=%SystemRoot%
%SystemRoot%\System32\pecheck.exe boot >COM1 2>&1
if errorlevel 1 goto failed
if not "%RC%"=="0" goto failed
if exist S:\PS2Test\go.cmd goto start
if exist S:\ goto failed
> "%TEMP%\mount.txt" echo select disk 0
>>"%TEMP%\mount.txt" echo select partition 1
>>"%TEMP%\mount.txt" echo assign letter=S
>>"%TEMP%\mount.txt" echo exit
diskpart /s "%TEMP%\mount.txt" >COM1 2>&1
if not exist S:\PS2Test\go.cmd goto failed
:start
call S:\PS2Test\go.cmd >COM1 2>&1
if errorlevel 1 goto failed
if exist S:\PS2Test\reboot.flag (
    del S:\PS2Test\reboot.flag
    >COM1 echo UEFISEVEN_GUEST_REBOOT
    wpeutil reboot
    exit /b
)
>COM1 echo UEFISEVEN_LOCAL_DONE
wpeutil shutdown
exit /b
:failed
>COM1 echo ERROR local test
wpeutil shutdown
exit /b
