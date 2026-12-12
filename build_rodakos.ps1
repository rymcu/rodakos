[CmdletBinding()]
param(
    [string]$Board = "rymcu_bigsmart",
    [string]$Product = "",
    [string]$Amend = "",
    [string]$BuildDir = "",
    [switch]$Isolated
)

# RodakOS - 冷启动构建脚本
#
# 功能: 清理构建目录、经 generate_board_config.ps1 生成板级配置（支持 -Product 与 -Amend），然后构建主应用

$repoRoot = $PSScriptRoot
$boardsRoot = Join-Path $repoRoot "components/rodakos_hal_boards/boards"
$boardJsonFiles = Get-ChildItem -LiteralPath $boardsRoot -Filter "board.json" -Recurse -File |
    Sort-Object FullName

$supportedBoards = [ordered]@{}
foreach ($jsonFile in $boardJsonFiles) {
    $raw = Get-Content -LiteralPath $jsonFile.FullName -Raw -Encoding UTF8 | ConvertFrom-Json
    $supportedBoards[$raw.board] = @{
        Chip              = [string]$raw.chip
        Compiler          = [string]$raw.compiler
        Headless          = [bool]$raw.headless
        PartitionFile     = [string]$raw.partition_file
        SdkconfigDefaults = @($raw.sdkconfig_defaults | ForEach-Object { [string]$_ })
    }
}

$extraRequiredFiles = @()
if (-not [string]::IsNullOrWhiteSpace($Product)) {
    $productJson = if ([System.IO.Path]::IsPathRooted($Product)) {
        Join-Path $Product "product.json"
    } else {
        Join-Path $repoRoot "products/$Product/product.json"
    }
    if (-not (Test-Path -LiteralPath $productJson -PathType Leaf)) {
        Write-Host "❌ 未找到产品清单：$productJson" -ForegroundColor Red
        exit 1
    }
    $productRaw = Get-Content -LiteralPath $productJson -Raw -Encoding UTF8 | ConvertFrom-Json
    $Product = [string]$productRaw.product
    $Board = [string]$productRaw.board
    if ([string]::IsNullOrWhiteSpace($Amend) -and $productRaw.PSObject.Properties.Name -contains "amend_dir") {
        $Amend = [string]$productRaw.amend_dir
    }
    if ($productRaw.PSObject.Properties.Name -contains "sdkconfig_defaults_user" -and
        -not [string]::IsNullOrWhiteSpace([string]$productRaw.sdkconfig_defaults_user)) {
        $extraRequiredFiles += [string]$productRaw.sdkconfig_defaults_user
    }
}

if (-not $supportedBoards.Contains($Board)) {
    Write-Host "❌ 不支持的板型：$Board（支持：$($supportedBoards.Keys -join ', ')）" -ForegroundColor Red
    exit 1
}

if (-not $env:IDF_PATH) {
    Write-Host "❌ 未检测到 ESP-IDF 环境" -ForegroundColor Red
    Write-Host "请先激活 ESP-IDF 环境：" -ForegroundColor Yellow
    Write-Host "  . .\activate_idf.ps1" -ForegroundColor White
    exit 1
}

$ErrorActionPreference = "Stop"
$boardMeta = $supportedBoards[$Board]
& (Join-Path $repoRoot "assert_idf6_environment.ps1")

if (-not (Get-Command $boardMeta.Compiler -ErrorAction SilentlyContinue)) {
    throw "未检测到目标芯片 $($boardMeta.Chip) 所需的编译器 $($boardMeta.Compiler)，请检查 ESP-IDF 工具链激活状态"
}

$isIsolated = $Isolated -or (-not [string]::IsNullOrWhiteSpace($BuildDir)) -or (-not [string]::IsNullOrWhiteSpace($Product))
if ($isIsolated) {
    $defaultSubdir = if (-not [string]::IsNullOrWhiteSpace($Product)) { "build/$Product" } else { "build/$Board" }
    $targetBuildRel = if ([string]::IsNullOrWhiteSpace($BuildDir)) { $defaultSubdir } else { $BuildDir }
    if ([System.IO.Path]::IsPathRooted($targetBuildRel)) {
        $resolvedBuildDir = $targetBuildRel
    } else {
        $resolvedBuildDir = Join-Path $repoRoot $targetBuildRel
    }
    $sdkconfigPath = Join-Path $resolvedBuildDir "sdkconfig"
    $lockPath = Join-Path $resolvedBuildDir "dependencies.lock"
} else {
    $resolvedBuildDir = Join-Path $repoRoot "build"
    $sdkconfigPath = Join-Path $repoRoot "sdkconfig"
    $lockPath = $null
}

$targetLabel = if (-not [string]::IsNullOrWhiteSpace($Product)) { "$Product [$Board]" } else { $Board }
Write-Host "========================================" -ForegroundColor Cyan
if ($isIsolated) {
    Write-Host "RodakOS 自动化构建脚本 ($targetLabel / $($boardMeta.Chip) / 隔离目录: $resolvedBuildDir)" -ForegroundColor Cyan
} else {
    Write-Host "RodakOS 自动化构建脚本 ($targetLabel / $($boardMeta.Chip))" -ForegroundColor Cyan
}
Write-Host "========================================" -ForegroundColor Cyan
Write-Host ""

Push-Location $repoRoot
try {
    # 1. 检查必要文件
    Write-Host "[1/5] 检查必要文件..." -ForegroundColor Yellow
    $requiredFiles = @($boardMeta.PartitionFile) + $boardMeta.SdkconfigDefaults + $extraRequiredFiles
    foreach ($reqFile in $requiredFiles) {
        $reqPath = if ([System.IO.Path]::IsPathRooted($reqFile)) { $reqFile } else { Join-Path $repoRoot $reqFile }
        if (-not (Test-Path -LiteralPath $reqPath)) {
            Write-Host "  ❌ 缺少 $reqFile" -ForegroundColor Red
            exit 1
        }
        Write-Host "  ✅ $reqFile 存在" -ForegroundColor Green
    }

    # 2. 清理旧构建目录
    Write-Host "[2/5] 清理旧构建目录..." -ForegroundColor Yellow
    if (Test-Path -LiteralPath $resolvedBuildDir) {
        Remove-Item -Recurse -Force -LiteralPath $resolvedBuildDir
    }
    Write-Host "  ✅ 旧构建目录已清理 ($resolvedBuildDir)" -ForegroundColor Green

    # 3. 生成板级配置并重新配置
    Write-Host "[3/5] 生成板级配置并重新配置 ($targetLabel)..." -ForegroundColor Yellow
    $genArgs = @{ Board = $Board }
    if (-not [string]::IsNullOrWhiteSpace($Product)) {
        $genArgs["Product"] = $Product
    }
    if (-not [string]::IsNullOrWhiteSpace($Amend)) {
        $genArgs["Amend"] = $Amend
    }
    if ($isIsolated) {
        $genArgs["BuildDir"] = $resolvedBuildDir
        $genArgs["Isolated"] = $true
    }
    & (Join-Path $repoRoot "generate_board_config.ps1") @genArgs
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    Write-Host "  ✅ 板级配置生成完成" -ForegroundColor Green

    # 4. 验证生成配置
    Write-Host "[4/5] 验证生成配置..." -ForegroundColor Yellow
    $generatedCmake = Join-Path $repoRoot "components/gen_bmgr_codes/CMakeLists.txt"
    $selectedBoardCmake = Join-Path $resolvedBuildDir "rodakos_selected_board.cmake"
    if (-not (Test-Path -LiteralPath $generatedCmake) -or
        -not (Test-Path -LiteralPath $selectedBoardCmake)) {
        Write-Host "  ❌ 缺少 Board Manager 生成组件或板型选择记录" -ForegroundColor Red
        exit 1
    }
    Write-Host "  ✅ Board Manager 生成组件与板型记录可用" -ForegroundColor Green

    # 5. 构建项目
    Write-Host "[5/5] 构建项目 ($targetLabel)..." -ForegroundColor Yellow
    if ($isIsolated) {
        $sdkconfigPosix = $sdkconfigPath.Replace('\', '/')
        $lockPosix = $lockPath.Replace('\', '/')
        $idfArgs = @("-B", $resolvedBuildDir, "-D", "SDKCONFIG=$sdkconfigPosix", "-D", "RODAKOS_DEPENDENCIES_LOCK=$lockPosix")
        if (-not [string]::IsNullOrWhiteSpace($Product)) {
            $idfArgs += @("-D", "RODAKOS_PRODUCT=$Product")
        }
        $idfArgs += "build"
        & idf.py @idfArgs
    } else {
        & idf.py build
    }
    if ($LASTEXITCODE -ne 0) {
        Write-Host "  ❌ 构建失败" -ForegroundColor Red
        exit 1
    }
    Write-Host "  ✅ 构建成功！" -ForegroundColor Green
} finally {
    Pop-Location
}

$binDisplay = Join-Path $resolvedBuildDir "rodakos.bin"
Write-Host ""
Write-Host "========================================" -ForegroundColor Cyan
if (-not $boardMeta.Headless -and [string]::IsNullOrWhiteSpace($Product)) {
    Write-Host "构建完成！首次迁移请生成并烧录 merged 镜像：" -ForegroundColor Cyan
    Write-Host "  .\build_ota_bundle.ps1" -ForegroundColor White
    Write-Host "  .\flash_and_test.ps1 -Port COM3 -Erase" -ForegroundColor White
    Write-Host "日常 Rodak OTA 仅上传 $binDisplay。" -ForegroundColor Cyan
} else {
    Write-Host "构建完成 ($targetLabel / $($boardMeta.Chip)，4MB Direct A/B 分区)！" -ForegroundColor Cyan
    Write-Host "日常 Direct A/B OTA 仅上传 $binDisplay。" -ForegroundColor Cyan
}
Write-Host "========================================" -ForegroundColor Cyan
