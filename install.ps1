# 安装：部署 exe 到本机 + 设置开机自启 + 立即启动
# 用法：右键「使用 PowerShell 运行」，或 powershell -ExecutionPolicy Bypass -File install.ps1
param(
    [string]$Hotkey = "Alt+F12;Ctrl+Alt+Shift+F12;Ctrl+Alt+K",
    [string]$AllHotkey = "Ctrl+Alt+Shift+Q;Ctrl+Alt+Q"
)

$ErrorActionPreference = "Stop"
$src = Join-Path $PSScriptRoot "bin\结束前台程序.exe"
if (-not (Test-Path $src)) {
    Write-Host "[错误] 找不到 $src，请先运行 build.bat 编译，或从 release 下载。" -ForegroundColor Red
    exit 1
}

$dir = Join-Path $env:LOCALAPPDATA "KillForeground"
New-Item -ItemType Directory -Force -Path $dir | Out-Null
$exe = Join-Path $dir "结束前台程序.exe"

# 结束已在运行的实例，否则覆盖会失败
Get-Process 结束前台程序 -ErrorAction SilentlyContinue | Stop-Process -Force
Start-Sleep -Milliseconds 400
Copy-Item $src $exe -Force

$run = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Run"
Set-ItemProperty -Path $run -Name "结束前台程序" -Value "`"$exe`" --hotkey $Hotkey --all-hotkey $AllHotkey --announce"

# 第二道保险：启动文件夹快捷方式（Run 项被禁用或被拦时还能起来）
$startup = [Environment]::GetFolderPath("Startup")
$ws = New-Object -ComObject WScript.Shell
$lnk = $ws.CreateShortcut((Join-Path $startup "结束前台程序.lnk"))
$lnk.TargetPath = $exe
$lnk.Arguments = "--hotkey " + $Hotkey + " --all-hotkey " + $AllHotkey + " --announce"
$lnk.WorkingDirectory = (Split-Path $exe)
$lnk.Save()

Start-Process $exe -ArgumentList "--hotkey", $Hotkey, "--all-hotkey", $AllHotkey, "--announce"

Write-Host "[完成] 已部署到 $exe" -ForegroundColor Green
Write-Host "       单杀热键：$Hotkey（取第一个没被占用的）"
Write-Host "       全关热键：$AllHotkey（5 秒倒计时，可取消）"
Write-Host "       开机自启：HKCU\...\Run + 启动文件夹，双保险"
Write-Host "       日志：$env:LOCALAPPDATA\KillForeground\killfg.log"

# 自检热键是否注册成功
Start-Sleep -Milliseconds 900
$self = Join-Path $env:TEMP "killfg_selftest.txt"
if (Test-Path $self) { Remove-Item $self -Force }
Write-Host ""
Write-Host "提示：若按键无反应，先停进程再自检："
Write-Host "  Stop-Process -Name 结束前台程序 -Force"
Write-Host "  & `"$exe`" --hotkey $Hotkey --selftest; Get-Content `"$self`""
