# KillForeground 安装 / 卸载
#   .\install.ps1 -Install     装到 %LOCALAPPDATA%\KillForeground，写开机自启，启动常驻实例
#   .\install.ps1 -Uninstall   停常驻、删自启；设置、名单、日志默认保留（加 -Purge 才删）
param(
    [switch]$Install,
    [switch]$Uninstall,
    [switch]$Purge
)

$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$dst  = Join-Path $env:LOCALAPPDATA 'KillForeground'
$src  = Join-Path $root 'cpp\KillForeground.exe'
$exe  = Join-Path $dst 'KillForeground.exe'
$runKey = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
$startup = Join-Path $env:APPDATA 'Microsoft\Windows\Start Menu\Programs\Startup'

function Stop-Resident {
    Get-Process KillForeground -ErrorAction SilentlyContinue | ForEach-Object {
        $_.Kill()
        $_.WaitForExit(3000) | Out-Null
    }
    Start-Sleep -Milliseconds 300
}

function Remove-Legacy {
    # 老版本留下的名字和自启项一律清掉，避免两个后端抢热键
    foreach ($n in '结束前台程序', 'KillForeground') {
        $p = Join-Path $startup ($n + '.lnk')
        if (Test-Path -LiteralPath $p) { Remove-Item -LiteralPath $p -Force }
    }
    foreach ($v in '结束前台程序', 'KillForeground', 'KillForeground-Cpp') {
        Remove-ItemProperty -Path $runKey -Name $v -ErrorAction SilentlyContinue
    }
}

function New-DesktopShortcut {
    # 桌面放一个双击入口：不用每次去找安装目录，也不用看黑窗口
    $desk = [Environment]::GetFolderPath('Desktop')
    $lnk  = Join-Path $desk '结束前台程序.lnk'
    $sh   = New-Object -ComObject WScript.Shell
    $s    = $sh.CreateShortcut($lnk)
    $s.TargetPath       = $exe
    $s.Arguments        = '--announce'
    $s.WorkingDirectory = $dst
    $s.IconLocation     = $exe + ',0'
    $s.Description      = 'Alt+F11 结束前台程序；Ctrl+Alt+Shift+F11 关同族；Ctrl+Alt+Q 关闭全部可见程序'
    $s.Save()
    return $lnk
}

function Remove-DesktopShortcut {
    $desk = [Environment]::GetFolderPath('Desktop')
    foreach ($n in '结束前台程序.lnk', 'KillForeground.lnk') {
        $p = Join-Path $desk $n
        if (Test-Path -LiteralPath $p) { Remove-Item -LiteralPath $p -Force }
    }
}

if ($Uninstall) {
    Write-Host '[1/3] 停止常驻实例'
    Stop-Resident
    Write-Host '[2/3] 删除开机自启与老版本残留'
    Remove-Legacy
    Remove-DesktopShortcut
    if ($Purge) {
        Write-Host '[3/3] 删除整个运行目录（含设置、名单、日志）'
        if (Test-Path -LiteralPath $dst) { Remove-Item -LiteralPath $dst -Recurse -Force }
    } else {
        Write-Host ('[3/3] 保留 ' + $dst + ' 里的设置、名单与日志；要一起删就加 -Purge')
    }
    Write-Host '卸载完成'
    exit 0
}

if (-not $Install) {
    Write-Host '用法：.\install.ps1 -Install  |  .\install.ps1 -Uninstall [-Purge]'
    exit 2
}

if (-not (Test-Path -LiteralPath $src)) {
    Write-Host ('找不到 ' + $src + ' —— 先运行 build.bat 编译')
    exit 1
}

Write-Host '[1/6] 停止正在运行的实例'
Stop-Resident

Write-Host ('[2/6] 复制到 ' + $dst)
if (-not (Test-Path -LiteralPath $dst)) { New-Item -ItemType Directory -Path $dst | Out-Null }
Copy-Item -LiteralPath $src -Destination $exe -Force

Write-Host '[3/6] 清理老版本残留'
Remove-Legacy

Write-Host '[4/6] 写开机自启（HKCU Run，不需要管理员）'
Set-ItemProperty -Path $runKey -Name 'KillForeground-Cpp' -Value ('"' + $exe + '" --announce')

Write-Host '[5/6] 在桌面放一个启动入口'
$lnk = New-DesktopShortcut
Write-Host ('      ' + $lnk)

Write-Host '[6/6] 启动常驻实例'
Start-Process -FilePath $exe -ArgumentList '--announce'
Start-Sleep -Seconds 1

& $exe --status
Write-Host ''
Write-Host '安装完成。三个动作：'
Write-Host '  前台程序（连它的后台进程）  Alt+F11 / Alt+F12 / Ctrl+Alt+Shift+F12 / Ctrl+Alt+K'
Write-Host '  同一程序全部实例            Ctrl+Alt+Shift+F11 / Ctrl+Shift+F11'
Write-Host '  关闭全部可见程序            Ctrl+Alt+Shift+Q / Ctrl+Alt+Q（5 秒倒计时，可点窗口取消）'
Write-Host ('改键：托盘菜单「改热键」，或编辑 ' + $dst + '\settings.ini 后点「重新读取设置」')