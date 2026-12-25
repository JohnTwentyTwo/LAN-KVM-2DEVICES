@echo off
setlocal
cd /d "%~dp0"

:: Tu dong bo sung MinGW64 vao PATH neu chua co
where g++ >nul 2>&1
if %ERRORLEVEL% NEQ 0 (
    if exist "C:\msys64\mingw64\bin\g++.exe" (
        set "PATH=C:\msys64\mingw64\bin;%PATH%"
    )
)

echo [*] Building KM Peer (Bidirectional + System Tray + UIAccess)...

windres km_peer.rc km_peer_res.o
if %ERRORLEVEL% NEQ 0 (
    echo [!] Failed to compile km_peer.rc
    exit /b 1
)

g++ -O3 -s -static -mwindows -municode -o km_peer.exe km_peer.cpp km_peer_res.o -lws2_32 -luser32 -lgdi32 -lshell32
if %ERRORLEVEL% NEQ 0 (
    echo [!] Failed to build km_peer.exe
    exit /b 1
)

del /f /q km_peer_res.o >nul 2>&1

echo [v] Build successful: km_peer.exe
