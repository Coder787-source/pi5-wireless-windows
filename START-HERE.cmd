@echo off
rem Starts Build-Pi5Image.ps1 as administrator for the USB SSD on drive D:.
rem Nothing is erased until you type the name of the SSD.
setlocal
cd /d "%~dp0"
net session >nul 2>&1
if errorlevel 1 (
  echo Asking Windows for administrator rights...
  powershell -NoProfile -Command "Start-Process -FilePath '%~f0' -Verb RunAs"
  exit /b
)
set "ISO="
for %%F in ("%USERPROFILE%\Downloads\*arm64*.iso") do set "ISO=%%~fF"
if not defined ISO (
  echo No Windows ARM64 ISO was found in your Downloads folder.
  pause
  exit /b 1
)
echo Windows ISO: %ISO%
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0Build-Pi5Image.ps1" -Iso "%ISO%" -SsdDrive D
echo.
echo Leave this window open and copy the last lines into the chat.
pause
