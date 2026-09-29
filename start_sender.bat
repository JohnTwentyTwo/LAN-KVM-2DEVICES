@echo off
setlocal
:: Start KM Sender pointing to Laptop IP
set "TARGET_IP=%~1"
if "%TARGET_IP%"=="" (
    set /p TARGET_IP="Enter Laptop IP Address: "
)

if "%TARGET_IP%"=="" (
    echo [!] IP address cannot be empty.
    pause
    exit /b 1
)

echo [*] Starting sender to %TARGET_IP% (Default toggle hotkey: ALT + 1)...
start "" "%~dp0sender.exe" %TARGET_IP% %*
