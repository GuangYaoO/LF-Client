@echo off
setlocal
rem Start NetEase Cloud Music with the CDP debug port, so DDNet's island can read
rem the exact playback position and the highlighted lyric line.
rem No plugin, no modification of the player itself.

set "NCM="
for /f "tokens=2,*" %%a in ('reg query "HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\App Paths\cloudmusic.exe" /ve 2^>nul ^| findstr "REG_SZ"') do set "NCM=%%b"
if not defined NCM for /f "tokens=2,*" %%a in ('reg query "HKCU\SOFTWARE\Microsoft\Windows\CurrentVersion\App Paths\cloudmusic.exe" /ve 2^>nul ^| findstr "REG_SZ"') do set "NCM=%%b"
if not defined NCM set "NCM=D:\LenovoSoftstore\Install\wangyiyunyinyue\cloudmusic.exe"
if not exist "%NCM%" if exist "C:\Program Files (x86)\Netease\CloudMusic\cloudmusic.exe" set "NCM=C:\Program Files (x86)\Netease\CloudMusic\cloudmusic.exe"
if not exist "%NCM%" if exist "C:\Program Files\Netease\CloudMusic\cloudmusic.exe" set "NCM=C:\Program Files\Netease\CloudMusic\cloudmusic.exe"

if not exist "%NCM%" (
    echo cloudmusic.exe not found, please edit NCM in this file.
    pause
    exit /b 1
)

echo Restarting NetEase with --remote-debugging-port=9222 ...
taskkill /IM cloudmusic.exe /F >nul 2>&1
ping -n 4 127.0.0.1 >nul
start "" "%NCM%" --remote-debugging-port=9222
exit /b 0
