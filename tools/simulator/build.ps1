# Rebuild the BigSmart site simulator in WSL. This does not change the board SDK or flash a device.
[CmdletBinding()]
param(
    [switch]$Check,
    [switch]$Watch,
    [switch]$Native,
    [string]$Distro = 'Debian',
    [ValidateRange(1,128)][int]$Jobs = 6
)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..\..')).Path
if ($Check) {
    & python -B (Join-Path $PSScriptRoot 'build.py') --check
} else {
    $arguments = @('tools/simulator/build.py', '--cache', '-j', $Jobs)
    if ($Native) { $arguments += '--native' }
    if ($Watch) { $arguments += '--watch' }
    & wsl.exe --distribution $Distro --cd $root --exec python3 -B @arguments
}
if ($LASTEXITCODE -ne 0) { throw "Simulator exited with code $LASTEXITCODE" }
