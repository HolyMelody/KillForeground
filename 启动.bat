@echo off
chcp 936 >nul
title 启动 结束前台程序
setlocal

set "EXE=%LOCALAPPDATA%\KillForeground\结束前台程序.exe"
set "LOG=%LOCALAPPDATA%\KillForeground\killfg.log"
set "HK=Alt+F12;Ctrl+Alt+Shift+F12;Ctrl+Alt+K"

echo.
echo   ============================================
echo      结束前台程序  -  手动启动
echo   ============================================
echo.

if not exist "%EXE%" (
    echo   [错误] 找不到程序：%EXE%
    echo   请先运行项目里的 install.ps1 完成部署。
    echo.
    pause
    exit /b 1
)

tasklist /fi "imagename eq 结束前台程序.exe" 2>nul | find /i "结束前台程序.exe" >nul
if not errorlevel 1 (
    echo   程序已经在运行，不用再启动。
    echo.
    goto SHOWLOG
)

echo   正在启动...
powershell -NoProfile -WindowStyle Hidden -Command "Start-Process -FilePath '%EXE%' -ArgumentList @('--hotkey','%HK%','--announce')"
ping -n 3 127.0.0.1 >nul

tasklist /fi "imagename eq 结束前台程序.exe" 2>nul | find /i "结束前台程序.exe" >nul
if errorlevel 1 (
    echo   [失败] 启动后进程不在，可能被安全软件拦下了。
    echo   可以右键这个 bat「以管理员身份运行」再试一次。
) else (
    echo   [成功] 已启动，右下角会闪一条提示告诉你生效的热键。
    echo   候选链：%HK%
)

:SHOWLOG
echo.
echo   ---------- 最近 8 行日志 ----------
if exist "%LOG%" (
    powershell -NoProfile -Command "Get-Content -LiteralPath '%LOG%' -Tail 8 -Encoding UTF8" 2>nul
) else (
    echo   （还没有日志文件，说明程序从未成功启动过）
)
echo   -----------------------------------
echo.
echo   日志完整路径：%LOG%
echo.
pause