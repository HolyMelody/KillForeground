@echo off
chcp 936 >nul
set "EXE=%LOCALAPPDATA%\KillForeground\KillForeground.exe"
if not exist "%EXE%" (
  echo [????] ????????? ??????.bat
  pause
  exit /b 1
)
start "" "%EXE%" --announce