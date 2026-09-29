@echo off
echo [*] Starting KM Receiver...
echo [*] Ports in use: UDP 7777 (Input), TCP 7778 (Clipboard)
start "" "%~dp0receiver.exe"
echo [v] Receiver is running silently in background.
