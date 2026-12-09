@echo off
chcp 936 >nul
title KillForeground - 卸载
echo 正在卸载...
taskkill /f /im KillForeground.exe >nul 2>&1
taskkill /f /im 结束前台程序.exe >nul 2>&1
ping -n 2 127.0.0.1 >nul
reg delete "HKCU\Software\Microsoft\Windows\CurrentVersion\Run" /v "结束前台程序" /f >nul 2>&1
reg delete "HKCU\Software\Microsoft\Windows\CurrentVersion\Run" /v "KillForeground-Cpp" /f >nul 2>&1
del /f /q "%APPDATA%\Microsoft\Windows\Start Menu\Programs\Startup\结束前台程序.lnk" >nul 2>&1
del /f /q "%APPDATA%\Microsoft\Windows\Start Menu\Programs\Startup\KillForeground.lnk" >nul 2>&1
rd /s /q "%LOCALAPPDATA%\KillForeground" >nul 2>&1
echo 已删除：自启项、启动快捷方式、程序目录（含日志与白名单）。
echo.
set "RET=%LOCALAPPDATA%\RustEndTask\bin\ret.exe"
if not exist "%RET%" (
  echo RustEndTask 未安装，无需处理。
  pause
  exit /b 0
)
echo RustEndTask 也一起移除吗？（任务栏右键结束任务、卡死自动杀 都由它提供）
choice /c YN /m "  移除输入 Y，保留输入 N"
if errorlevel 2 goto keep
"%RET%" uninstall >nul 2>&1
rd /s /q "%LOCALAPPDATA%\RustEndTask" >nul 2>&1
echo 已移除 RustEndTask。
goto done
:keep
echo 已保留 RustEndTask。
:done
pause
