@echo off
chcp 936 >nul
title 结束前台程序 - 卸载
echo 正在卸载 结束前台程序 ...
taskkill /f /im 结束前台程序.exe >nul 2>&1
ping -n 2 127.0.0.1 >nul
reg delete "HKCU\Software\Microsoft\Windows\CurrentVersion\Run" /v "结束前台程序" /f >nul 2>&1
del /f /q "%APPDATA%\Microsoft\Windows\Start Menu\Programs\Startup\结束前台程序.lnk" >nul 2>&1
rd /s /q "%LOCALAPPDATA%\KillForeground" >nul 2>&1
echo 已删除：开机自启项、启动文件夹快捷方式、程序目录（含日志与白名单）。
echo.
pause
