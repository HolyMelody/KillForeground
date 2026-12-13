@echo off
chcp 936 >nul
setlocal
cd /d "%~dp0"
set "GPP=E:\app\MinGW\bin\g++.exe"
if not exist "%GPP%" set "GPP=g++"
echo [1/2] ???? cpp\KillForeground.cpp
"%GPP%" -std=c++17 -municode -mwindows -Os -s -static -ffunction-sections -fdata-sections -Wl,--gc-sections -Wall -Wextra -o cpp\KillForeground.exe cpp\KillForeground.cpp -luser32 -lgdi32 -lshell32 -lpsapi -ladvapi32
if errorlevel 1 (
  echo [???] ????????????????????
  pause
  exit /b 1
)
echo [2/2] ???
for %%F in (cpp\KillForeground.exe) do echo      %%~fF  %%~zF ???
echo ?????????? ??????.bat
pause