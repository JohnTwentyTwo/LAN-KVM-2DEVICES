@echo off
setlocal
cd /d "%~dp0"

echo ========================================================
echo         KM AUDIO SENDER - TRUYEN AM THANH LAPTOP -^> PC
echo ========================================================
echo.

set "TARGET_PC_IP=%~1"

if "%TARGET_PC_IP%"=="" (
    set /p TARGET_PC_IP="Nhap IP cua PC (vi du 100.x.x.x hoac 192.168.1.x): "
)

if "%TARGET_PC_IP%"=="" (
    echo [!] Chua nhap IP PC.
    pause
    exit /b 1
)

echo.
echo [*] Dang ket noi va truyen am thanh ve PC: %TARGET_PC_IP%:7779 ...
echo [i] De dung truyen am thanh, hay dong cua so nay hoac tat audio_sender.exe.
echo.

"%~dp0audio_sender.exe" %TARGET_PC_IP%

echo.
echo [!] Tien trinh audio_sender da dung.
pause
