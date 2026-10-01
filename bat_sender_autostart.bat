@echo off
cd /d "%~dp0"
echo [*] Dang cai dat tu dong khoi dong cho KM Sender...
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0sender_manager.ps1" -Action "autostart-enable"
pause
