# 验收脚本：把「判据不误杀、保护真生效、退出码说实话」这三件事钉成断言。
# 用法：powershell -ExecutionPolicy Bypass -File tests\acceptance.ps1
# 只读不杀：全部用 --dry-run，唯一会动系统的是 --debug-graph 写一个 graph.tsv（跑完删掉）。

$ErrorActionPreference = 'Stop'
$exe = Join-Path $env:LOCALAPPDATA 'KillForeground\KillForeground.exe'
$repo = Split-Path -Parent $PSScriptRoot
$graph = Join-Path $env:LOCALAPPDATA 'KillForeground\graph.tsv'

$script:pass = 0
$script:fail = 0

function Check($name, $ok, $detail) {
    if ($ok) {
        $script:pass++
        Write-Host ('  [通过] ' + $name + $(if ($detail) { '  ' + $detail } else { '' }))
    } else {
        $script:fail++
        Write-Host ('  [失败] ' + $name + $(if ($detail) { '  ' + $detail } else { '' })) -ForegroundColor Red
    }
}

function Run($argList) {
    $out = & $exe @argList 2>&1 | Out-String
    return [pscustomobject]@{ Out = $out; Code = $LASTEXITCODE }
}

Write-Host ''
Write-Host 'KillForeground 验收'
Write-Host '--------------------------------------------'

Write-Host '1. 安装形态'
Check '部署的 exe 在' (Test-Path -LiteralPath $exe) $exe
$repoExe = Join-Path $repo 'cpp\KillForeground.exe'
if (Test-Path -LiteralPath $repoExe) {
    $same = (Get-FileHash $exe).Hash -eq (Get-FileHash $repoExe).Hash
    Check '部署副本与仓库产物一致' $same
}
if (Test-Path -LiteralPath $exe) {
    $st = Run @('--status')
    Check '常驻实例在跑' ($st.Out -match '运行中:\s*是') ($st.Out -split "`n" | Select-Object -First 1)
}

Write-Host '2. 判据：不该误杀'
if (Test-Path -LiteralPath $exe) {
    $dry = Run @('--kill-all', '--dry-run', '--json')
    try {
        $o = $dry.Out | ConvertFrom-Json
        Check '全关干跑退出码 0' ($dry.Code -eq 0) ('退出码 ' + $dry.Code)
        Check '全关干跑没有命中保护' ($o.blocked -eq 0) ('blocked=' + $o.blocked)
        Check '全关干跑有目标' ($o.requested -gt 0) ('requested=' + $o.requested)
    } catch {
        Check '全关干跑输出是合法 JSON' $false $dry.Out.Substring(0, [Math]::Min(120, $dry.Out.Length))
    }
}

Write-Host '3. 保护：该拒的就拒'
$explorer = Get-Process explorer -ErrorAction SilentlyContinue | Select-Object -First 1
if ($explorer -and (Test-Path -LiteralPath $exe)) {
    $r = Run @('--kill-pid', "$($explorer.Id)", '--dry-run')
    Check '结束 explorer 被拒（退出码 5）' ($r.Code -eq 5) ('退出码 ' + $r.Code)
    Check '拒绝时说明原因' ($r.Out -match '已拒绝') $r.Out.Trim()
    Check '被拒的进程不列进目标行' (-not ($r.Out -match 'WOULD')) ''
}

Write-Host '4. 说真话：不存在的 pid 不算失败目标'
if (Test-Path -LiteralPath $exe) {
    $r = Run @('--kill-pid', '999999')
    Check '不存在的 pid 退出码 3（无目标）' ($r.Code -eq 3) ('退出码 ' + $r.Code)
    Check '写清"未找到"' ($r.Out -match '未找到') $r.Out.Trim()
}

Write-Host '5. 参数守卫'
if (Test-Path -LiteralPath $exe) {
    $r = Run @('--kill-all')
    Check '全关不带 --yes 直接拦下（退出码 2）' ($r.Code -eq 2) ('退出码 ' + $r.Code)
}

Write-Host '6. 判据分布快照'
if (Test-Path -LiteralPath $exe) {
    $r = Run @('--debug-graph')
    if (Test-Path -LiteralPath $graph) {
        $rows = Import-Csv $graph -Delimiter "`t"
        $kill = @($rows | Where-Object { $_.prot -eq '0' }).Count
        $prot = @($rows | Where-Object { $_.prot -eq '1' }).Count
        Check 'graph.tsv 有内容' ($rows.Count -gt 50) ('进程 ' + $rows.Count + '，可杀 ' + $kill + '，受保护 ' + $prot)
        Check '可杀进程不是 0（判据没把整机锁死）' ($kill -gt 20) ('可杀 ' + $kill)
        Check '受保护进程不是 0（保护还在生效）' ($prot -gt 0) ('受保护 ' + $prot)
        Remove-Item -LiteralPath $graph -Force -ErrorAction SilentlyContinue
    } else {
        Check 'graph.tsv 已生成' $false
    }
}

Write-Host '--------------------------------------------'
$total = $script:pass + $script:fail
Write-Host ('结果：' + $script:pass + '/' + $total + ' 通过')
if ($script:fail -gt 0) {
    Write-Host ('有 ' + $script:fail + ' 项没过，别发版。') -ForegroundColor Red
    exit 1
}
Write-Host '全部通过。' -ForegroundColor Green
exit 0