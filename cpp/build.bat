@echo off
chcp 936 >nul
title 编译 KillForeground (C++ 版)
setlocal
cd /d "%~dp0"

set "GPP="
for %%d in ("E:\app\MinGW\bin" "C:\msys64\mingw64\bin" "C:\MinGW\bin") do (
  if exist "%%~d\g++.exe" if not defined GPP set "GPP=%%~d\g++.exe"
)
if not defined GPP (
  where g++ >nul 2>&1 && set "GPP=g++"
)
if not defined GPP (
  echo [错误] 没找到 g++。装一个 MinGW-w64，或把 g++.exe 所在目录加进 PATH。
  pause
  exit /b 1
)

echo 用 %GPP% 编译...
"%GPP%" -std=c++17 -municode -mwindows -Os -s -static -Wall ^
  -o KillForeground.exe KillForeground.cpp ^
  -luser32 -lgdi32 -lshell32 -lpsapi -ladvapi32
if errorlevel 1 (
  echo [失败] 编译出错，看上面提示。
  pause
  exit /b 1
)
echo.
echo [OK] 编译完成：
for %%f in (KillForeground.exe) do echo      %%~ff  %%~zf 字节
echo.
echo 直接双击 KillForeground.exe 就能用（默认热键 Alt+F12 / Ctrl+Alt+Shift+Q）。
echo 要开机自启和卡死自动杀，双击 一键安装-C++版.bat。
pause
