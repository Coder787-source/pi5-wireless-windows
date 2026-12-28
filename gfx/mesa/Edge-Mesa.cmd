@echo off
rem Opens Edge with Mesa for WebGL, in its own profile. Page drawing stays on
rem the processor, because Mesa cannot share surfaces with Windows yet.
rem Experimental: do not sign in to anything in this window.
set PI5_MESA=1
set "EDGE=%ProgramFiles(x86)%\Microsoft\Edge\Application\msedge.exe"
if not exist "%EDGE%" set "EDGE=%ProgramFiles%\Microsoft\Edge\Application\msedge.exe"
start "" "%EDGE%" --user-data-dir="%LOCALAPPDATA%\Pi5EdgeMesa" --no-first-run --disable-sync --ignore-gpu-blocklist --use-angle=d3d11 --disable-gpu-compositing --disable-gpu-rasterization --new-window about:blank
