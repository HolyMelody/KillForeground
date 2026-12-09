@echo off
chcp 936 >nul
setlocal
title KillForeground C++ 版 - 一键安装
echo ============================================
echo    KillForeground  C++ 版 - 一键安装
echo ============================================
echo.

set "ROOT=%~dp0"
set "SRC=%ROOT%KillForeground.exe"
if not exist "%SRC%" (
  echo [错误] 找不到 KillForeground.exe，先双击 build.bat 编译一次。
  pause
  exit /b 1
)

set "DST=%LOCALAPPDATA%\KillForeground"
set "EXE=%DST%\KillForeground.exe"
set "RET=%LOCALAPPDATA%\RustEndTask\bin\ret.exe"
set "VENDOR=%ROOT%..\vendor\RustEndTask"

echo [1/6] 停掉正在运行的实例（C# 版和 C++ 版都停）...
taskkill /f /im KillForeground.exe >nul 2>&1
taskkill /f /im 结束前台程序.exe >nul 2>&1
ping -n 2 127.0.0.1 >nul

echo [2/6] 复制到 %DST%
if not exist "%DST%" mkdir "%DST%"
copy /y "%SRC%" "%EXE%" >nul
if not exist "%EXE%" (
  echo [错误] 复制失败，可能被安全软件拦了，把本目录加进信任再试。
  pause
  exit /b 1
)

echo [3/6] 设置开机自启（并移除 C# 版的旧自启项，避免两个抢热键）...
reg delete "HKCU\Software\Microsoft\Windows\CurrentVersion\Run" /v "结束前台程序" /f >nul 2>&1
reg add "HKCU\Software\Microsoft\Windows\CurrentVersion\Run" /v "KillForeground-Cpp" /t REG_SZ /d "\"%EXE%\" --trim --announce" /f >nul
del /f /q "%APPDATA%\Microsoft\Windows\Start Menu\Programs\Startup\结束前台程序.lnk" >nul 2>&1
set "KFDIR=%DST%"
powershell -NoProfile -ExecutionPolicy Bypass -Command "$e=(Get-ChildItem $env:KFDIR -Filter KillForeground.exe)[0].FullName; $w=New-Object -ComObject WScript.Shell; $s=$w.CreateShortcut((Join-Path ([Environment]::GetFolderPath('Startup')) 'KillForeground.lnk')); $s.TargetPath=$e; $s.Arguments='--trim --announce'; $s.Save()" >nul 2>&1

echo [4/6] 检查 RustEndTask（结束任务的后端）...
if exist "%RET%" (
  echo        已安装，跳过。
) else if exist "%VENDOR%\install.ps1" (
  powershell -NoProfile -ExecutionPolicy Bypass -File "%VENDOR%\install.ps1" >"%TEMP%\kf_ret_install.log" 2>&1
  if exist "%RET%" (echo        已从本地 vendor 安装完成。) else (echo        [警告] 安装失败，见 %TEMP%\kf_ret_install.log，会退回系统 taskkill。)
) else (
  echo        [警告] 没找到 vendor\RustEndTask，会退回系统 taskkill（照样能杀）。
)

echo [5/6] 打开卡死自动监控（freeze-guard）...
if exist "%RET%" (
  "%RET%" freeze-guard --mode auto-kill >nul 2>&1
  echo        程序无响应 10 秒后自动倒计时 5 秒杀掉（期间可取消）
) else (
  echo        无 RustEndTask，跳过。
)

echo [6/6] 启动...
powershell -NoProfile -ExecutionPolicy Bypass -Command "Start-Process -FilePath '%EXE%' -ArgumentList '--trim --announce'"
ping -n 4 127.0.0.1 >nul
tasklist /fi "imagename eq KillForeground.exe" | find /i "KillForeground.exe" >nul
if errorlevel 1 (echo [注意] 进程没起来，直接双击 KillForeground.exe 看报错) else (echo [OK] 已在后台运行)

echo.
echo ------------- 三个入口 -------------
echo   手动单杀：Alt+F11（F12 备用）
echo   手动全关：Ctrl+Alt+Shift+Q
echo   被动兜底：程序卡死 10 秒自动倒计时杀
echo.
echo   日志：%LOCALAPPDATA%\KillForeground\killfg.log
echo   白名单：%LOCALAPPDATA%\KillForeground\whitelist.txt
echo.
echo   已启用 --trim：空闲时把不用的内存页交还系统（老机器省内存，第一击慢约 10 ms）
pause
