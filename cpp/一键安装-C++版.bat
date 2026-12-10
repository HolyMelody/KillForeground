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

echo [1/6] 停掉正在运行的实例...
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

echo [3/6] 设置开机自启（清掉旧版自启项，避免两个抢热键）...
reg delete "HKCU\Software\Microsoft\Windows\CurrentVersion\Run" /v "结束前台程序" /f >nul 2>&1
reg add "HKCU\Software\Microsoft\Windows\CurrentVersion\Run" /v "KillForeground-Cpp" /t REG_SZ /d "\"%EXE%\" --announce" /f >nul
del /f /q "%APPDATA%\Microsoft\Windows\Start Menu\Programs\Startup\结束前台程序.lnk" >nul 2>&1

echo [4/6] 检查 RustEndTask（只用于任务栏右键的"结束任务"）...
if exist "%RET%" (
  echo        已安装，跳过。
) else if exist "%VENDOR%\install.ps1" (
  powershell -NoProfile -ExecutionPolicy Bypass -File "%VENDOR%\install.ps1" >"%TEMP%\kf_ret_install.log" 2>&1
  if exist "%RET%" (echo        已从本地 vendor 安装完成。) else (echo        [警告] 安装失败，见 %TEMP%\kf_ret_install.log；只影响任务栏右键，热键不受影响。)
) else (
  echo        [警告] 没找到 vendor\RustEndTask；任务栏右键不可用，热键照常。
)

echo [5/6] 关掉 RustEndTask 的卡死自动杀（freeze-guard）...
if exist "%RET%" (
  "%RET%" freeze-guard --mode off >nul 2>&1
  echo        已设为 off：不会再有程序被自动杀掉。
) else (
  echo        无 RustEndTask，跳过。
)

echo [6/6] 启动...
powershell -NoProfile -ExecutionPolicy Bypass -Command "Start-Process -FilePath '%EXE%' -ArgumentList '--announce'"
ping -n 4 127.0.0.1 >nul
tasklist /fi "imagename eq KillForeground.exe" | find /i "KillForeground.exe" >nul
if errorlevel 1 (echo [注意] 进程没起来，直接双击 KillForeground.exe 看报错) else (echo [OK] 已在后台运行)

echo.
echo ------------- 三个功能 -------------
echo   1  任务栏右键 - 结束任务（整棵进程树，需要 RustEndTask）
echo   2  杀前台：Alt+F11   备用：Alt+F12 / Ctrl+Alt+Shift+F12 / Ctrl+Alt+K
echo   3  杀全部：Ctrl+Alt+Shift+Q   倒计时 5 秒，可取消
echo.
echo   托盘图标：双击杀前台，右键菜单。改热键：%LOCALAPPDATA%\KillForeground\settings.ini
echo.
echo   日志：%LOCALAPPDATA%\KillForeground\killfg.log
echo   白名单：%LOCALAPPDATA%\KillForeground\whitelist.txt
echo   命令行：KillForeground.exe --help
echo.
pause