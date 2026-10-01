@echo off
setlocal
cd /d "%~dp0"

:: Neu co truyen tham so IP truc tiep tu command line
if not "%~1"=="" (
    start "" "%~dp0sender.exe" %*
    exit /b 0
)

:: Khoi chay giao dien quan ly profile & auto-start
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0sender_manager.ps1"
