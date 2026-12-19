[CmdletBinding()]
param(
    [string]$BindHost = "127.0.0.1",
    [int]$Port = 8765,
    [switch]$NoBrowser,
    [switch]$CheckEnv
)

# RodakOS Visual Configuration, Two-Stage Trimming & Local Build Studio launcher

$ErrorActionPreference = "Stop"
$repoRoot = $PSScriptRoot
$serverScript = Join-Path $repoRoot "tools\configurator\server.py"

$pythonCmd = Get-Command python -ErrorAction SilentlyContinue
if (-not $pythonCmd) {
    $pythonCmd = Get-Command py -ErrorAction SilentlyContinue
}
if (-not $pythonCmd) {
    Write-Host "❌ 未检测到 Python 3，请先安装 Python 3.10+ 或激活 ESP-IDF Python 环境。" -ForegroundColor Red
    exit 1
}

$pyArgs = @($serverScript, "--host", $BindHost, "--port", "$Port", "--repo-root", $repoRoot)
if ($NoBrowser) {
    $pyArgs += "--no-browser"
}
if ($CheckEnv) {
    $pyArgs += "--check-env"
}

& $pythonCmd.Source @pyArgs
exit $LASTEXITCODE
