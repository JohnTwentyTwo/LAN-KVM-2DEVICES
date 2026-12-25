@echo off
setlocal
cd /d "%~dp0"

set "USER_STARTUP=%APPDATA%\Microsoft\Windows\Start Menu\Programs\Startup"

:: Tu dong xin quyen Administrator neu chua co
net session >nul 2>&1
if %ERRORLEVEL% NEQ 0 (
    echo [*] Dang yeu cau quyen Administrator de cai dat KM Peer...
    powershell -NoProfile -ExecutionPolicy Bypass -Command "Start-Process -FilePath 'powershell.exe' -Verb RunAs -ArgumentList @('-NoProfile','-ExecutionPolicy','Bypass','-File','%~dp0setup_peer.ps1','-StartupDir','%USER_STARTUP%') + $args" -- %*
    exit /b 0
)

powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0setup_peer.ps1" -StartupDir "%USER_STARTUP%" %*
