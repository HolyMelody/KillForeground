# 安装：部署 exe 到本机 + 设置开机自启 + 立即启动
# 用法：右键「使用 PowerShell 运行」，或 powershell -ExecutionPolicy Bypass -File install.ps1
param(
    [string]$Hotkey = "Ctrl+Alt+K"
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
Set-ItemProperty -Path $run -Name "结束前台程序" -Value "`"$exe`" --hotkey $Hotkey"

Start-Process $exe -ArgumentList "--hotkey", $Hotkey

Write-Host "[完成] 已部署到 $exe" -ForegroundColor Green
Write-Host "       热键：$Hotkey（开机自启已写入 HKCU\...\Run）"

# 自检热键是否注册成功
Start-Sleep -Milliseconds 900
$self = Join-Path $env:TEMP "killfg_selftest.txt"
if (Test-Path $self) { Remove-Item $self -Force }
Write-Host ""
Write-Host "提示：若按键无反应，先停进程再自检："
Write-Host "  Stop-Process -Name 结束前台程序 -Force"
Write-Host "  & `"$exe`" --hotkey $Hotkey --selftest; Get-Content `"$self`""