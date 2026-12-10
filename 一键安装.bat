@echo off
chcp 936 >nul
setlocal enabledelayedexpansion
title 结束前台程序 - 一键安装
echo ============================================
echo    结束前台程序  -  一键安装（完整包）
echo ============================================
echo.

set "ROOT=%~dp0"
if exist "%ROOT%cpp\KillForeground.exe" (
  echo 检测到 C++ 版，转交给 cpp\一键安装-C++版.bat
  call "%ROOT%cpp\一键安装-C++版.bat"
  exit /b %errorlevel%
)
set "SRC=%ROOT%bin\结束前台程序.exe"
if not exist "%SRC%" set "SRC=%ROOT%结束前台程序.exe"
if not exist "%SRC%" (
  echo [错误] 找不到 结束前台程序.exe
  echo        请把整个文件夹一起拷过来，不要只拷 bat。
  pause
  exit /b 1
)

set "DST=%LOCALAPPDATA%\KillForeground"
set "EXE=%DST%\结束前台程序.exe"
set "RETROOT=%LOCALAPPDATA%\RustEndTask"
set "RET=%RETROOT%\bin\ret.exe"
set "VENDOR=%ROOT%vendor\RustEndTask"
set "HK=Alt+F12;Ctrl+Alt+Shift+F12;Ctrl+Alt+K"
set "AK=Ctrl+Alt+Shift+Q;Ctrl+Alt+Q"

echo [1/6] 关闭正在运行的旧实例...
taskkill /f /im 结束前台程序.exe >nul 2>&1
ping -n 2 127.0.0.1 >nul

echo [2/6] 复制程序到 %DST%
if not exist "%DST%" mkdir "%DST%"
copy /y "%SRC%" "%EXE%" >nul
if not exist "%EXE%" (
  echo [错误] 复制失败，可能被安全软件拦下了，把本目录加入信任后重试。
  pause
  exit /b 1
)

echo [3/6] 设置开机自启...
reg add "HKCU\Software\Microsoft\Windows\CurrentVersion\Run" /v "结束前台程序" /t REG_SZ /d "\"%EXE%\" --hotkey %HK% --all-hotkey %AK% --announce" /f >nul
set "KFDIR=%DST%"
powershell -NoProfile -ExecutionPolicy Bypass -Command "$e=(Get-ChildItem $env:KFDIR -Filter *.exe)[0].FullName; $n=[IO.Path]::GetFileNameWithoutExtension($e); $w=New-Object -ComObject WScript.Shell; $s=$w.CreateShortcut((Join-Path ([Environment]::GetFolderPath('Startup')) ($n + '.lnk'))); $s.TargetPath=$e; $s.Arguments='--hotkey Alt+F12 --all-hotkey Ctrl+Alt+Shift+Q --announce'; $s.Save()" >nul 2>&1

echo [4/6] 安装内置 RustEndTask（右键结束任务 + 卡死自动杀的后端）...
if exist "%RET%" (
  echo        已安装，跳过。
) else if exist "%VENDOR%\install.ps1" (
  powershell -NoProfile -ExecutionPolicy Bypass -File "%VENDOR%\install.ps1" >"%TEMP%\kf_ret_install.log" 2>&1
  if exist "%RET%" (
    echo        已从本地 vendor\RustEndTask 安装完成，无需联网。
  ) else (
    echo        [警告] 安装失败，详情见 %TEMP%\kf_ret_install.log
    echo                手动热键仍可用，会自动退回系统 taskkill。
  )
) else (
  echo        [警告] 没找到 vendor\RustEndTask 文件夹，请把整套文件夹拷过来。
  echo                手动热键仍可用，会自动退回系统 taskkill。
)

echo [5/6] 关掉卡死自动监控（freeze-guard）...
if exist "%RET%" (
  "%RET%" freeze-guard --mode off >nul 2>&1
  if errorlevel 1 (
    echo        设置失败，可手动执行：
    echo        "%RET%" freeze-guard --mode off
  ) else (
    echo        已设为 off：程序不会因为被判定无响应而被自动杀掉
  )
) else (
  echo        无 RustEndTask，跳过。
)

echo [6/6] 启动...
powershell -NoProfile -Command "$e=(Get-ChildItem $env:KFDIR -Filter *.exe)[0].FullName; Start-Process -FilePath $e -ArgumentList '--hotkey','Alt+F12;Ctrl+Alt+Shift+F12;Ctrl+Alt+K','--all-hotkey','Ctrl+Alt+Shift+Q;Ctrl+Alt+Q','--announce'"
ping -n 4 127.0.0.1 >nul

echo.
tasklist /fi "imagename eq 结束前台程序.exe" | find /i "结束前台程序.exe" >nul
if errorlevel 1 (
  echo [注意] 进程没起来，双击 结束前台程序-手动启动.bat 能看到具体报错。
) else (
  echo [OK] 程序已在后台运行，任务管理器里约 1 MB（空闲时自动交还系统）。
)

echo.
echo ------------- 装好了，三个入口 -------------
echo   手动单杀：Alt+F12              结束当前前台窗口对应的那个程序
echo   手动全关：Ctrl+Alt+Shift+Q     5 秒倒计时后关闭所有用户程序，可取消
echo   被动兜底：程序卡死 10 秒        自动倒计时杀掉（RustEndTask 已内置）
echo.
echo   顺带得到的：任务栏右键菜单里多了「结束任务」，任务栏中键点程序也能关。
echo   日志：%LOCALAPPDATA%\KillForeground\killfg.log
echo   白名单：%LOCALAPPDATA%\KillForeground\whitelist.txt
echo.
echo   卸载请双击 一键卸载.bat（会一并询问是否移除 RustEndTask）。
echo.
pause
