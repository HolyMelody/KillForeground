@echo off
chcp 936 >nul
setlocal
title 结束前台程序 - 一键安装
echo ============================================
echo    结束前台程序  -  一键安装
echo ============================================
echo.

set "ROOT=%~dp0"
set "SRC=%ROOT%bin\结束前台程序.exe"
if not exist "%SRC%" set "SRC=%ROOT%结束前台程序.exe"
if not exist "%SRC%" (
  echo [错误] 找不到 结束前台程序.exe
  echo        请把整个文件夹一起拷过来，不要只拷这一个 bat。
  echo.
  pause
  exit /b 1
)

set "DST=%LOCALAPPDATA%\KillForeground"
set "EXE=%DST%\结束前台程序.exe"
set "HK=Alt+F12;Ctrl+Alt+Shift+F12;Ctrl+Alt+K"
set "AK=Ctrl+Alt+Shift+Q;Ctrl+Alt+Q"

echo [1/4] 关闭正在运行的旧实例...
taskkill /f /im 结束前台程序.exe >nul 2>&1
ping -n 2 127.0.0.1 >nul

echo [2/4] 复制程序到 %DST%
if not exist "%DST%" mkdir "%DST%"
copy /y "%SRC%" "%EXE%" >nul
if not exist "%EXE%" (
  echo [错误] 复制失败，可能被安全软件拦下了，请把本目录加入信任后重试。
  echo.
  pause
  exit /b 1
)

echo [3/4] 设置开机自启...
reg add "HKCU\Software\Microsoft\Windows\CurrentVersion\Run" /v "结束前台程序" /t REG_SZ /d "\"%EXE%\" --hotkey %HK% --all-hotkey %AK% --announce" /f >nul
set "KFDIR=%DST%"
powershell -NoProfile -ExecutionPolicy Bypass -Command "$e=(Get-ChildItem $env:KFDIR -Filter *.exe)[0].FullName; $n=[IO.Path]::GetFileNameWithoutExtension($e); $w=New-Object -ComObject WScript.Shell; $s=$w.CreateShortcut((Join-Path ([Environment]::GetFolderPath('Startup')) ($n + '.lnk'))); $s.TargetPath=$e; $s.Arguments='--hotkey Alt+F12 --all-hotkey Ctrl+Alt+Shift+Q --announce'; $s.Save()" >nul 2>&1

echo [4/4] 启动...
powershell -NoProfile -Command "$e=(Get-ChildItem $env:KFDIR -Filter *.exe)[0].FullName; Start-Process -FilePath $e -ArgumentList '--hotkey','Alt+F12;Ctrl+Alt+Shift+F12;Ctrl+Alt+K','--all-hotkey','Ctrl+Alt+Shift+Q;Ctrl+Alt+Q','--announce'"
ping -n 4 127.0.0.1 >nul

echo.
tasklist /fi "imagename eq 结束前台程序.exe" | find /i "结束前台程序.exe" >nul
if errorlevel 1 (
  echo [注意] 进程没起来，双击 结束前台程序-手动启动.bat 可以看到具体报错。
) else (
  echo [OK] 程序已在后台运行，右下角会闪一条提示告诉你当前生效的键。
)

echo.
echo ---------------- 装好了，就两个键 ----------------
echo   单杀：Alt+F12              结束当前前台窗口对应的那个程序
echo   全关：Ctrl+Alt+Shift+Q     5 秒倒计时后关闭所有用户程序，可取消
echo.
echo   日志：%LOCALAPPDATA%\KillForeground\killfg.log
echo   白名单：%LOCALAPPDATA%\KillForeground\whitelist.txt
echo.
echo   说明：不需要管理员权限；不需要另外安装 RustEndTask，没装会走系统 taskkill。
echo         卸载请双击 一键卸载.bat。
echo.
pause
