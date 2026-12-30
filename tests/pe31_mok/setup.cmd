@echo off
wpeinit
set RC=%errorlevel%
drvload %SystemRoot%\inf\msports.inf >nul
>COM1 echo UEFISEVEN_SETUP_WPEINIT_%RC%
if not "%RC%"=="0" goto end
for %%i in (C D E F G H I J K L M N O P Q R T U V Y Z) do if exist %%i:\pe-local-test\pecheck.exe (
    call :install %%i:
    goto end
)
>COM1 echo ERROR installation source missing
:end
wpeutil shutdown
exit /b

:install
set "SRC=%1"
set "DATA=%1\pe-local-test\"
set "ESP=S:\EFI\Microsoft\Boot"
set "STEP=check"
"%DATA%pecheck.exe" boot >COM1 2>&1
if errorlevel 1 goto failed
if exist W:\ goto failed
if exist S:\ goto failed
set "STEP=disk id"
set "PART="
for %%N in (0 1) do (
    "%DATA%pecheck.exe" check %%N @TOKEN@ >COM1 2>&1
    if not errorlevel 1 set "PART=part%%N.txt"
)
if not defined PART goto failed
set "STEP=partition"
>COM1 echo UEFISEVEN_PARTITION
diskpart /s "%DATA%%PART%" >COM1 2>&1
if errorlevel 1 goto failed
if not exist S:\ goto failed
if not exist W:\ goto failed
md W:\scratch || goto failed
set "STEP=apply"
>COM1 echo UEFISEVEN_APPLY
"%DATA%pecheck.exe" apply %SRC% >COM1 2>&1
if errorlevel 1 goto failed
copy /y "%DATA%local.cmd" W:\Windows\System32\startnet.cmd >nul || goto failed
copy /y "%DATA%pecheck.exe" W:\Windows\System32\pecheck.exe >nul || goto failed
set "STEP=copy EFI files"
md "%ESP%" 2>nul
md "%ESP%\Fonts" 2>nul
copy /y W:\Windows\Boot\EFI\bootmgfw.efi "%ESP%\bootmgfw.efi" >nul || goto failed
copy /y W:\Windows\Boot\Fonts\wgl4_boot.ttf "%ESP%\Fonts\wgl4_boot.ttf" >nul || goto failed
set "STEP=create BCD"
>COM1 echo UEFISEVEN_BCDEDIT
set "STORE=%ESP%\BCD"
set "OS={5298d55b-d60b-4462-b361-85ce52d8bb9d}"
set "BCD=bcdedit /store %STORE%"
bcdedit /createstore "%STORE%" >COM1 2>&1 || goto failed
%BCD% /create {bootmgr} /d "Windows Boot Manager" >COM1 2>&1 || goto failed
%BCD% /set {bootmgr} device partition=S: >COM1 2>&1 || goto failed
%BCD% /set {bootmgr} path \EFI\Microsoft\Boot\bootmgfw.efi >COM1 2>&1 || goto failed
set "STEP=osloader"
%BCD% /create %OS% /d "WinPE 3.1 on NTFS" /application osloader >COM1 2>&1 || goto failed
%BCD% /set %OS% device partition=W: >COM1 2>&1 || goto failed
%BCD% /set %OS% osdevice partition=W: >COM1 2>&1 || goto failed
%BCD% /set %OS% path \Windows\System32\winload.efi >COM1 2>&1 || goto failed
%BCD% /set %OS% systemroot \Windows >COM1 2>&1 || goto failed
%BCD% /set %OS% detecthal yes >COM1 2>&1 || goto failed
%BCD% /set %OS% winpe yes >COM1 2>&1 || goto failed
%BCD% /displayorder %OS% /addfirst >COM1 2>&1 || goto failed
%BCD% /default %OS% >COM1 2>&1 || goto failed
%BCD% /timeout 0 >COM1 2>&1 || goto failed
%BCD% /enum all >COM1 2>&1 || goto failed
set "STEP=fallback"
md S:\EFI\Boot || goto failed
copy "%DATA%UefiSeven.efi" S:\EFI\Boot\BOOTX64.EFI >nul || goto failed
copy "%DATA%UefiSeven.ini" S:\EFI\Boot\UefiSeven.ini >nul || goto failed
copy "%ESP%\bootmgfw.efi" S:\EFI\Boot\BOOTX64.original.efi >nul || goto failed
>COM1 echo UEFISEVEN_INSTALLED
exit /b 0
:failed
>COM1 echo UEFISEVEN_INSTALL_FAILED_%STEP%
exit /b 1
