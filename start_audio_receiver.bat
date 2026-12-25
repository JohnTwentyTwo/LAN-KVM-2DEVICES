@echo off
cd /d "%~dp0"
echo ========================================================
echo         KM AUDIO RECEIVER - NHAN AM THANH TU LAPTOP
echo ========================================================
echo.
echo [*] Dang khoi chay Audio Receiver tai cong UDP 7779...
start "" "%~dp0audio_receiver.exe"
echo [v] Da mo cong nhan am thanh (UDP 7779).
echo [i] Am thanh tu Laptop se tu dong phat ra loa/tai nghe PC.
