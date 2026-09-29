@echo off
:: Chay voi quyen Administrator tren Laptop
cd /d "%~dp0"
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0setup_receiver.ps1"
