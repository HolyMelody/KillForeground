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
set "RET=%LOCALAPPDATA%\RustEndTask\bin\ret.exe"
set "HK=Alt+F12;Ctrl+Alt+Shift+F12;Ctrl+Alt+K"
set "AK=Ctrl+Alt+Shift+Q;Ctrl+Alt+Q"

echo [1/5] 关闭正在运行的旧实例...
taskkill /f /im 结束前台程序.exe >nul 2>&1
ping -n 2 127.0.0.1 >nul

echo [2/5] 复制程序到 %DST%
if not exist "%DST%" mkdir "%DST%"
copy /y "%SRC%" "%EXE%" >nul
if not exist "%EXE%" (
  echo [错误] 复制失败，可能被安全软件拦下了，请把本目录加入信任后重试。
  echo.
  pause
  exit /b 1
)

echo [3/5] 设置开机自启...
reg add "HKCU\Software\Microsoft\Windows\CurrentVersion\Run" /v "结束前台程序" /t REG_SZ /d "\"%EXE%\" --hotkey %HK% --all-hotkey %AK% --announce" /f >nul
set "KFDIR=%DST%"
powershell -NoProfile -ExecutionPolicy Bypass -Command "$e=(Get-ChildItem $env:KFDIR -Filter *.exe)[0].FullName; $n=[IO.Path]::GetFileNameWithoutExtension($e); $w=New-Object -ComObject WScript.Shell; $s=$w.CreateShortcut((Join-Path ([Environment]::GetFolderPath('Startup')) ($n + '.lnk'))); $s.TargetPath=$e; $s.Arguments='--hotkey Alt+F12 --all-hotkey Ctrl+Alt+Shift+Q --announce'; $s.Save()" >nul 2>&1

echo [4/5] 检查 RustEndTask（被动自动杀卡死程序，可选）...
if exist "%RET%" (
  "%RET%" freeze-guard --mode auto-kill >nul 2>&1
  if errorlevel 1 (
    echo        检测到 RustEndTask，但设置自动监控失败，可手动执行：
    echo        "%RET%" freeze-guard --mode auto-kill
  ) else (
    echo        已设置：程序无响应 10 秒后自动倒计时 5 秒杀掉（期间可取消）
  )
) else (
  echo        未安装 RustEndTask，跳过。不影响手动热键使用。
  echo        想要"程序卡死自动被杀"，去装它：
  echo        https://github.com/yebisu0529-ship-it/RustEndTask/releases
  echo        装完再跑一次本脚本，会自动帮你开好自动监控。
)

echo [5/5] 启动...
powershell -NoProfile -Command "$e=(Get-ChildItem $env:KFDIR -Filter *.exe)[0].FullName; Start-Process -FilePath $e -ArgumentList '--hotkey','Alt+F12;Ctrl+Alt+Shift+F12;Ctrl+Alt+K','--all-hotkey','Ctrl+Alt+Shift+Q;Ctrl+Alt+Q','--announce'"
ping -n 4 127.0.0.1 >nul

echo.
tasklist /fi "imagename eq 结束前台程序.exe" | find /i "结束前台程序.exe" >nul
if errorlevel 1 (
  echo [注意] 进程没起来，双击 结束前台程序-手动启动.bat 可以看到具体报错。
) else (
  echo [OK] 程序已在后台运行，占用约 1 MB 常驻内存（空闲时自动交还系统）。
)

echo.
echo ---------------- 装好了，三个入口 ----------------
echo   手动单杀：Alt+F12              结束当前前台窗口对应的那个程序
echo   手动全关：Ctrl+Alt+Shift+Q     5 秒倒计时后关闭所有用户程序，可取消
echo   被动兜底：程序卡死 10 秒        由 RustEndTask 自动倒计时杀掉（需已安装）
echo.
echo   日志：%LOCALAPPDATA%\KillForeground\killfg.log
echo   白名单：%LOCALAPPDATA%\KillForeground\whitelist.txt
echo.
echo   卸载请双击 一键卸载.bat。
echo.
pause
