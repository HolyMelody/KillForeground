@echo off
chcp 936 >nul
title 启动 结束前台程序
setlocal
set "EXE=%LOCALAPPDATA%\KillForeground\KillForeground.exe"
if not exist "%EXE%" set "EXE=%~dp0cpp\KillForeground.exe"
if not exist "%EXE%" (
  echo [错误] 找不到 KillForeground.exe
  echo 请先双击 一键安装.bat 完成部署。
  pause
  exit /b 1
)
echo 正在启动：%EXE%
start "" "%EXE%" --announce
exit /b 0
