[CmdletBinding()]
param(
    [string]$InstallDir = ''
)

$prevErrorAction = $ErrorActionPreference
$ErrorActionPreference = 'Stop'
$prevInstallDir = $env:RET_INSTALL_DIR

try {
    if (-not [string]::IsNullOrWhiteSpace($InstallDir)) {
        $env:RET_INSTALL_DIR = $InstallDir
    }
    $effectiveRoot = if (-not [string]::IsNullOrWhiteSpace($InstallDir)) {
        $InstallDir
    } else {
        Join-Path $env:LOCALAPPDATA 'RustEndTask'
    }
    $retExe = Join-Path $effectiveRoot 'bin\ret.exe'
    if (-not (Test-Path -LiteralPath $retExe)) {
        throw "RustEndTask does not appear to be installed at $effectiveRoot"
    }
    & $retExe uninstall
    if ($LASTEXITCODE -ne 0) {
        throw "ret uninstall failed with exit code $LASTEXITCODE"
    }
} finally {
    $ErrorActionPreference = $prevErrorAction
    if ($null -eq $prevInstallDir) {
        Remove-Item Env:RET_INSTALL_DIR -ErrorAction SilentlyContinue
    } else {
        $env:RET_INSTALL_DIR = $prevInstallDir
    }
}
