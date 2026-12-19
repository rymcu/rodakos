[CmdletBinding()]
param(
    [string]$Board = "rymcu_bigsmart",
    [string]$Product = "",
    [string]$Amend = "",
    [switch]$ValidateOnly,
    [string]$BuildDir = "",
    [string]$UserDefaults = "",
    [switch]$Isolated
)

$ErrorActionPreference = "Stop"

$repoRoot = $PSScriptRoot
$boardsRoot = Join-Path $repoRoot "components/rodakos_hal_boards/boards"
$boardJsonFiles = Get-ChildItem -LiteralPath $boardsRoot -Filter "board.json" -Recurse -File |
    Sort-Object FullName

$supportedBoards = [ordered]@{}
foreach ($jsonFile in $boardJsonFiles) {
    $raw = Get-Content -LiteralPath $jsonFile.FullName -Raw -Encoding UTF8 | ConvertFrom-Json
    $boardDirAbs = $jsonFile.Directory.FullName
    $boardRelDir = $boardDirAbs.Substring($repoRoot.Length).TrimStart('\', '/').Replace('\', '/')
    $supportedBoards[$raw.board] = @{
        BoardRelDir       = $boardRelDir
        Chip              = [string]$raw.chip
        Compiler          = [string]$raw.compiler
        Headless          = [bool]$raw.headless
        PartitionFile     = [string]$raw.partition_file
        SdkconfigDefaults = @($raw.sdkconfig_defaults | ForEach-Object { [string]$_ })
    }
}

$productJsonPath = $null
$productUserDefaultsRel = if ([string]::IsNullOrWhiteSpace($UserDefaults)) { "" } else { $UserDefaults }
if (-not [string]::IsNullOrWhiteSpace($Product)) {
    $candidateProductJson = if ([System.IO.Path]::IsPathRooted($Product)) {
        Join-Path $Product "product.json"
    } else {
        Join-Path $repoRoot "products/$Product/product.json"
    }
    if (-not (Test-Path -LiteralPath $candidateProductJson -PathType Leaf)) {
        throw "未找到 RodakOS 产品清单：$candidateProductJson"
    }
    $productRaw = Get-Content -LiteralPath $candidateProductJson -Raw -Encoding UTF8 | ConvertFrom-Json
    $productJsonPath = $candidateProductJson
    $Product = [string]$productRaw.product
    $Board = [string]$productRaw.board
    if ([string]::IsNullOrWhiteSpace($Amend) -and $productRaw.PSObject.Properties.Name -contains "amend_dir" -and
        -not [string]::IsNullOrWhiteSpace([string]$productRaw.amend_dir)) {
        $Amend = [string]$productRaw.amend_dir
    }
    if ([string]::IsNullOrWhiteSpace($productUserDefaultsRel) -and
        $productRaw.PSObject.Properties.Name -contains "sdkconfig_defaults_user" -and
        -not [string]::IsNullOrWhiteSpace([string]$productRaw.sdkconfig_defaults_user)) {
        $productUserDefaultsRel = [string]$productRaw.sdkconfig_defaults_user
    }
}

if (-not $supportedBoards.Contains($Board)) {
    $validNames = $supportedBoards.Keys -join ", "
    throw "RodakOS 不支持板型：$Board（支持：$validNames）"
}

function Resolve-AmendDirectory {
    param([string]$RawAmend)
    if ([string]::IsNullOrWhiteSpace($RawAmend)) {
        return $null
    }
    $candidate = if ([System.IO.Path]::IsPathRooted($RawAmend)) {
        $RawAmend
    } else {
        $repoCandidate = Join-Path $repoRoot $RawAmend
        if (-not (Test-Path -LiteralPath $repoCandidate -PathType Container) -and
            -not [string]::IsNullOrWhiteSpace($productJsonPath)) {
            $productCandidate = Join-Path (Split-Path -Parent $productJsonPath) $RawAmend
            if (Test-Path -LiteralPath $productCandidate -PathType Container) {
                $productCandidate
            } else {
                $repoCandidate
            }
        } else {
            $repoCandidate
        }
    }
    if (-not (Test-Path -LiteralPath $candidate -PathType Container)) {
        throw "未找到 Board Manager amend 目录：$candidate"
    }
    $manifest = Join-Path $candidate "board_amend.yaml"
    if (-not (Test-Path -LiteralPath $manifest -PathType Leaf)) {
        throw "Board Manager amend 目录缺少 board_amend.yaml：$manifest"
    }
    return (Resolve-Path -LiteralPath $candidate).Path
}

function Get-AmendDirectoryHash {
    param([string]$AmendDirPath)
    if ([string]::IsNullOrWhiteSpace($AmendDirPath)) {
        return "none"
    }
    $sha256 = [System.Security.Cryptography.SHA256]::Create()
    try {
        $builder = [System.Text.StringBuilder]::new()
        $files = Get-ChildItem -LiteralPath $AmendDirPath -Recurse -File | Sort-Object FullName
        foreach ($file in $files) {
            $rel = $file.FullName.Substring($AmendDirPath.Length).TrimStart('\', '/').Replace('\', '/')
            $bytes = [System.IO.File]::ReadAllBytes($file.FullName)
            $fileHash = [System.BitConverter]::ToString($sha256.ComputeHash($bytes)).Replace('-', '').ToLowerInvariant()
            [void]$builder.AppendLine("$rel`:$fileHash")
        }
        $combined = [System.Text.Encoding]::UTF8.GetBytes($builder.ToString())
        return [System.BitConverter]::ToString($sha256.ComputeHash($combined)).Replace('-', '').ToLowerInvariant()
    } finally {
        $sha256.Dispose()
    }
}

$amendPath = Resolve-AmendDirectory -RawAmend $Amend
$amendHash = Get-AmendDirectoryHash -AmendDirPath $amendPath

$boardMeta = $supportedBoards[$Board]
$boardManagerRoot = Join-Path $repoRoot "components/esp_board_manager"
$boardPath = Join-Path $repoRoot $boardMeta.BoardRelDir
$genDir = Join-Path $repoRoot "components/gen_bmgr_codes"
$generatedCmake = Join-Path $genDir "CMakeLists.txt"
$genAmendStamp = Join-Path $genDir ".rodakos_amend_hash"

$isIsolated = $Isolated -or (-not [string]::IsNullOrWhiteSpace($BuildDir)) -or (-not [string]::IsNullOrWhiteSpace($Product))
if ($isIsolated) {
    $defaultSubdir = if (-not [string]::IsNullOrWhiteSpace($Product)) { "build/$Product" } else { "build/$Board" }
    $targetBuildRel = if ([string]::IsNullOrWhiteSpace($BuildDir)) { $defaultSubdir } else { $BuildDir }
    if ([System.IO.Path]::IsPathRooted($targetBuildRel)) {
        $buildDir = $targetBuildRel
    } else {
        $buildDir = Join-Path $repoRoot $targetBuildRel
    }
    $sdkconfigPath = Join-Path $buildDir "sdkconfig"
    $lockPath = Join-Path $buildDir "dependencies.lock"
} else {
    $buildDir = Join-Path $repoRoot "build"
    $sdkconfigPath = Join-Path $repoRoot "sdkconfig"
    $lockPath = $null
}

$selectedBoardCmake = Join-Path $buildDir "rodakos_selected_board.cmake"
$fixPaths = Join-Path $repoRoot "fix_gen_paths.ps1"
$partitionPath = Join-Path $repoRoot $boardMeta.PartitionFile

if (-not (Test-Path -LiteralPath $boardManagerRoot) -or
    -not (Test-Path -LiteralPath $boardPath) -or
    -not (Test-Path -LiteralPath $fixPaths) -or
    -not (Test-Path -LiteralPath $partitionPath)) {
    throw "Board Manager、板级目录、分区表或生成路径修复脚本缺失：$Board"
}

foreach ($requiredYaml in @("board_info.yaml", "board_peripherals.yaml", "board_devices.yaml")) {
    $yamlPath = Join-Path $boardPath $requiredYaml
    if (-not (Test-Path -LiteralPath $yamlPath -PathType Leaf)) {
        throw "板级目录缺少必要配置文件：$yamlPath"
    }
}

function Get-FirstRegexGroup {
    param(
        [string]$FilePath,
        [string]$Pattern
    )
    if (-not (Test-Path -LiteralPath $FilePath -PathType Leaf)) {
        return $null
    }
    $match = Select-String -LiteralPath $FilePath -Pattern $Pattern | Select-Object -First 1
    if ($match -and $match.Matches.Count -gt 0) {
        return $match.Matches[0].Groups[1].Value
    }
    return $null
}

$expectedPartition = $boardMeta.PartitionFile
$effectiveDefaultsList = [System.Collections.Generic.List[string]]::new()
foreach ($defaultsRel in $boardMeta.SdkconfigDefaults) {
    $defaultsPath = Join-Path $repoRoot $defaultsRel
    if (-not (Test-Path -LiteralPath $defaultsPath -PathType Leaf)) {
        throw "缺少板级默认配置文件：$defaultsPath"
    }
    $effectiveDefaultsList.Add($defaultsRel)
}
if (-not [string]::IsNullOrWhiteSpace($productUserDefaultsRel)) {
    $effectiveUserDefaults = $productUserDefaultsRel
    $userDefaultsPath = if ([System.IO.Path]::IsPathRooted($productUserDefaultsRel)) {
        $productUserDefaultsRel
    } else {
        $repoDefaultsCandidate = Join-Path $repoRoot $productUserDefaultsRel
        if (-not (Test-Path -LiteralPath $repoDefaultsCandidate -PathType Leaf) -and
            -not [string]::IsNullOrWhiteSpace($productJsonPath)) {
            $productDefaultsCandidate = Join-Path (Split-Path -Parent $productJsonPath) $productUserDefaultsRel
            if (Test-Path -LiteralPath $productDefaultsCandidate -PathType Leaf) {
                $resolvedUserDefaults = (Resolve-Path -LiteralPath $productDefaultsCandidate).Path
                if ($resolvedUserDefaults.StartsWith($repoRoot, [System.StringComparison]::OrdinalIgnoreCase)) {
                    $effectiveUserDefaults = $resolvedUserDefaults.Substring($repoRoot.Length).TrimStart('\', '/').Replace('\', '/')
                } else {
                    $effectiveUserDefaults = $resolvedUserDefaults.Replace('\', '/')
                }
                $productDefaultsCandidate
            } else {
                $repoDefaultsCandidate
            }
        } else {
            $repoDefaultsCandidate
        }
    }
    if (-not (Test-Path -LiteralPath $userDefaultsPath -PathType Leaf)) {
        throw "缺少产品级 sdkconfig.defaults.user：$userDefaultsPath"
    }
    $effectiveDefaultsList.Add($effectiveUserDefaults)
    $userPartOverride = Get-FirstRegexGroup -FilePath $userDefaultsPath -Pattern '^CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="([^"]+)"'
    if (-not [string]::IsNullOrWhiteSpace($userPartOverride)) {
        if ([System.IO.Path]::IsPathRooted($userPartOverride) -or $userPartOverride.Contains("..")) {
            throw "自定义分区表路径必须是仓库根目录下的相对文件：$userPartOverride"
        }
        $overridePartPath = Join-Path $repoRoot $userPartOverride
        if (-not (Test-Path -LiteralPath $overridePartPath -PathType Leaf)) {
            throw "缺少自定义分区表文件：$overridePartPath"
        }
        $expectedPartition = $userPartOverride
    }
}

if ($ValidateOnly) {
    $modeLabel = if ($isIsolated) { " isolatedBuild=$buildDir" } else { "" }
    $productLabel = if (-not [string]::IsNullOrWhiteSpace($Product)) { " product=$Product" } else { "" }
    $amendLabel = if ($amendPath) { " amendHash=$amendHash" } else { "" }
    Write-Host "Validated board '$Board': chip=$($boardMeta.Chip) partition=$expectedPartition defaults=$($effectiveDefaultsList -join ';')$productLabel$amendLabel$modeLabel" -ForegroundColor Green
    return
}

if (-not $env:IDF_PATH) {
    throw "未检测到 ESP-IDF 环境，请先执行 . .\activate_idf.ps1"
}

function Write-SelectedBoardCmake {
    New-Item -ItemType Directory -Force -Path $buildDir | Out-Null
    $defaultsEntries = @(
        foreach ($defaultsRel in $effectiveDefaultsList) {
            if ([System.IO.Path]::IsPathRooted($defaultsRel)) {
                '    "' + $defaultsRel.Replace('\', '/') + '"'
            } else {
                '    "${CMAKE_SOURCE_DIR}/' + $defaultsRel.Replace('\', '/') + '"'
            }
        }
    ) -join "`n"
    $linesList = [System.Collections.Generic.List[string]]::new()
    $linesList.Add("# Auto-generated by generate_board_config.ps1. Do not commit.")
    $linesList.Add("set(RODAKOS_BOARD `"$Board`" CACHE STRING `"Selected RodakOS board`" FORCE)")
    $linesList.Add("set(IDF_TARGET `"$($boardMeta.Chip)`" CACHE STRING `"IDF Build Target`" FORCE)")
    $linesList.Add("set(RODAKOS_AMEND_HASH `"$amendHash`" CACHE STRING `"Board Manager amend hash`" FORCE)")
    if (-not [string]::IsNullOrWhiteSpace($Product)) {
        $linesList.Add("set(RODAKOS_PRODUCT `"$Product`" CACHE STRING `"Selected RodakOS product`" FORCE)")
        if ($productJsonPath) {
            $pjPosix = (Resolve-Path -LiteralPath $productJsonPath).Path.Replace('\', '/')
            $linesList.Add("set(RODAKOS_PRODUCT_JSON `"$pjPosix`" CACHE FILEPATH `"Selected RodakOS product.json`" FORCE)")
        }
    }
    if ($lockPath) {
        $lockPosix = $lockPath.Replace('\', '/')
        $linesList.Add("set(RODAKOS_DEPENDENCIES_LOCK `"$lockPosix`" CACHE FILEPATH `"Isolated RodakOS dependencies.lock`" FORCE)")
    }
    $linesList.Add("set(RODAKOS_SELECTED_SDKCONFIG_DEFAULTS")
    $linesList.Add($defaultsEntries)
    $linesList.Add(")")
    $linesList.Add("")
    [System.IO.File]::WriteAllText(
        $selectedBoardCmake,
        ($linesList -join "`n"),
        (New-Object System.Text.UTF8Encoding($false))
    )
}

$cmakeBoard = Get-FirstRegexGroup -FilePath $selectedBoardCmake -Pattern 'set\(RODAKOS_BOARD\s+"([^"]+)"'
$cmakeAmendHash = Get-FirstRegexGroup -FilePath $selectedBoardCmake -Pattern 'set\(RODAKOS_AMEND_HASH\s+"([^"]+)"'
$cmakeProduct = Get-FirstRegexGroup -FilePath $selectedBoardCmake -Pattern 'set\(RODAKOS_PRODUCT\s+"([^"]+)"'
$genBoard = Get-FirstRegexGroup -FilePath (Join-Path $genDir "gen_board_info.c") -Pattern '\.name\s*=\s*"([^"]+)"'
$recordedGenAmendHash = if (Test-Path -LiteralPath $genAmendStamp -PathType Leaf) {
    (Get-Content -LiteralPath $genAmendStamp -Raw -Encoding UTF8).Trim()
} elseif ($genBoard) {
    "none"
} else {
    $null
}
$sdkconfigBoard = Get-FirstRegexGroup -FilePath $sdkconfigPath -Pattern '^CONFIG_ESP_BOARD_NAME="([^"]+)"'
$sdkconfigTarget = Get-FirstRegexGroup -FilePath $sdkconfigPath -Pattern '^CONFIG_IDF_TARGET="([^"]+)"'
$sdkconfigPartition = Get-FirstRegexGroup -FilePath $sdkconfigPath -Pattern '^CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="([^"]+)"'

$expectedProduct = if ([string]::IsNullOrWhiteSpace($Product)) { "" } else { $Product }
$recordedProduct = if ([string]::IsNullOrWhiteSpace($cmakeProduct)) { "" } else { $cmakeProduct }

$sdkconfigExists = Test-Path -LiteralPath $sdkconfigPath -PathType Leaf
$buildBoardChanged = ($cmakeBoard -and $cmakeBoard -ne $Board) -or
                     ($cmakeAmendHash -and $cmakeAmendHash -ne $amendHash) -or
                     ($cmakeBoard -and $recordedProduct -ne $expectedProduct) -or
                     ($sdkconfigExists -and [string]::IsNullOrWhiteSpace($sdkconfigBoard)) -or
                     ($sdkconfigBoard -and $sdkconfigBoard -ne $Board) -or
                     ($sdkconfigTarget -and $sdkconfigTarget -ne $boardMeta.Chip) -or
                     ($sdkconfigPartition -and $sdkconfigPartition -ne $expectedPartition)
$genBoardChanged = ($genBoard -and $genBoard -ne $Board) -or
                   ($recordedGenAmendHash -and $recordedGenAmendHash -ne $amendHash)

# Read-only diagnostic: name each recorded fact that triggers the cleanup below, so a reused
# build directory or shared gen_bmgr_codes can be traced. It does not change any condition.
if ($buildBoardChanged -or $genBoardChanged) {
    $guardFacts = @(
        @("selected_board.cmake RODAKOS_BOARD", $cmakeBoard, $Board),
        @("selected_board.cmake RODAKOS_AMEND_HASH", $cmakeAmendHash, $amendHash),
        @("selected_board.cmake RODAKOS_PRODUCT", $(if ($cmakeBoard) { $recordedProduct } else { $null }), $expectedProduct),
        @("sdkconfig CONFIG_ESP_BOARD_NAME", $sdkconfigBoard, $Board),
        @("sdkconfig CONFIG_IDF_TARGET", $sdkconfigTarget, $boardMeta.Chip),
        @("sdkconfig CONFIG_PARTITION_TABLE_CUSTOM_FILENAME", $sdkconfigPartition, $expectedPartition),
        @("gen_bmgr_codes gen_board_info.c board", $genBoard, $Board),
        @("gen_bmgr_codes .rodakos_amend_hash", $recordedGenAmendHash, $amendHash)
    )
    foreach ($fact in $guardFacts) {
        if ($fact[1] -and $fact[1] -ne $fact[2]) {
            Write-Host "Board Manager guard: $($fact[0]) recorded '$($fact[1])', selected '$($fact[2])'" -ForegroundColor Yellow
        }
    }
}

if ($isIsolated) {
    if ($genBoardChanged) {
        Write-Host "检测到 Board Manager 板型或 amend 变更 -> $Board (amend=$amendHash)，清理 components/gen_bmgr_codes..." -ForegroundColor Yellow
        if (Test-Path -LiteralPath $genDir) {
            Remove-Item -Recurse -Force -LiteralPath $genDir
        }
    }
    if ($buildBoardChanged) {
        Write-Host "检测到隔离构建目录配置变更 -> $Board ($($boardMeta.Chip))，清理 $buildDir..." -ForegroundColor Yellow
        if (Test-Path -LiteralPath $buildDir) {
            Remove-Item -Recurse -Force -LiteralPath $buildDir
        }
    }
} elseif ($buildBoardChanged -or $genBoardChanged) {
    Write-Host "检测到板型、目标芯片或 amend 切换 -> $Board ($($boardMeta.Chip))，清理旧配置与构建缓存..." -ForegroundColor Yellow
    if (Test-Path -LiteralPath $buildDir) {
        Remove-Item -Recurse -Force -LiteralPath $buildDir
    }
    if (Test-Path -LiteralPath $genDir) {
        Remove-Item -Recurse -Force -LiteralPath $genDir
    }
    if (Test-Path -LiteralPath $sdkconfigPath) {
        Remove-Item -Force -LiteralPath $sdkconfigPath
    }
}

$originalExtraActionsPath = $env:IDF_EXTRA_ACTIONS_PATH
$originalIdfTarget = $env:IDF_TARGET
$originalSdkconfigDefaults = $env:SDKCONFIG_DEFAULTS
$extraActionPaths = @($originalExtraActionsPath -split ';') |
    Where-Object { -not [string]::IsNullOrWhiteSpace($_) }
if ($extraActionPaths -notcontains $boardManagerRoot) {
    $env:IDF_EXTRA_ACTIONS_PATH = (@($boardManagerRoot) + $extraActionPaths) -join ';'
}
$passes = if (Test-Path -LiteralPath $generatedCmake) { 1 } else { 2 }

Push-Location $repoRoot
try {
    for ($pass = 1; $pass -le $passes; ++$pass) {
        Write-Host "Board Manager generation pass $pass/$passes ($Board -> $($boardMeta.Chip))..." -ForegroundColor Yellow
        if ($amendPath) {
            & idf.py bmgr -b $Board -c $boardPath -a $amendPath
        } else {
            & idf.py bmgr -b $Board -c $boardPath
        }
        if ($LASTEXITCODE -ne 0) {
            throw "Board Manager 配置生成失败（pass $pass/$passes）"
        }
        & $fixPaths
        if ($LASTEXITCODE -ne 0) {
            throw "Board Manager 生成路径修复失败（pass $pass/$passes）"
        }
    }

    [System.IO.File]::WriteAllText(
        $genAmendStamp,
        "$amendHash`n",
        (New-Object System.Text.UTF8Encoding($false))
    )

    Write-SelectedBoardCmake
    $env:IDF_TARGET = $boardMeta.Chip
    $reconfigureDefaults = [System.Collections.Generic.List[string]]::new()
    $bmgrDefaultsRel = "components/gen_bmgr_codes/board_manager.defaults"
    if (Test-Path -LiteralPath (Join-Path $repoRoot $bmgrDefaultsRel) -PathType Leaf) {
        $reconfigureDefaults.Add($bmgrDefaultsRel)
    }
    foreach ($defRel in $effectiveDefaultsList) {
        if (-not $reconfigureDefaults.Contains($defRel)) {
            $reconfigureDefaults.Add($defRel)
        }
    }
    $env:SDKCONFIG_DEFAULTS = ($reconfigureDefaults -join ';')

    if ($isIsolated) {
        $sdkconfigPosix = $sdkconfigPath.Replace('\', '/')
        $lockPosix = $lockPath.Replace('\', '/')
        $idfArgs = @("-B", $buildDir, "-D", "SDKCONFIG=$sdkconfigPosix", "-D", "RODAKOS_DEPENDENCIES_LOCK=$lockPosix")
        if (-not [string]::IsNullOrWhiteSpace($Product)) {
            $idfArgs += @("-D", "RODAKOS_PRODUCT=$Product")
        }
        $idfArgs += "reconfigure"
        & idf.py @idfArgs
    } else {
        & idf.py reconfigure
    }
    if ($LASTEXITCODE -ne 0) {
        throw "Board Manager 生成后的项目重新配置失败"
    }
} finally {
    Pop-Location
    $env:IDF_EXTRA_ACTIONS_PATH = $originalExtraActionsPath
    $env:IDF_TARGET = $originalIdfTarget
    $env:SDKCONFIG_DEFAULTS = $originalSdkconfigDefaults
}
