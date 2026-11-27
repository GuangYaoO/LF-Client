@echo off
setlocal
rem 把社区图标里 pnglite 不兼容的 PNG（调色板格式）转成 RGBA8，消除启动时的警告弹窗
set "PY=%USERPROFILE%/.workbuddy-ai/binaries/python/versions/3.13.12/python.exe"
if not exist "%PY%" set "PY=python"
"%PY%" "%~dp0../tools/fix_community_icons.py" --apply
echo.
pause
