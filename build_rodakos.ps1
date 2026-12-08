[CmdletBinding()]
param(
    [string]$Board = "rymcu_bigsmart"
)

# RodakOS - 冷启动构建脚本
#
# 功能: 清理构建目录、经 generate_board_config.ps1 生成板级配置，然后构建主应用

$supportedBoards = [ordered]@{
    "rymcu_bigsmart" = @{
        Chip          = "esp32s3"
        Compiler      = "xtensa-esp32s3-elf-gcc"
        Headless      = $false
        PartitionFile = "partitions_16m.csv"
    }
    "rymcu_esp32_devkitc" = @{
        Chip          = "esp32"
        Compiler      = "xtensa-esp32-elf-gcc"
        Headless      = $true
        PartitionFile = "partitions_4m_ab.csv"
    }
    "rymcu_esp32c3_devkitm_1" = @{
        Chip          = "esp32c3"
        Compiler      = "riscv32-esp-elf-gcc"
        Headless      = $true
        PartitionFile = "partitions_4m_ab.csv"
    }
    "rymcu_esp32s3_devkitc_1" = @{
        Chip          = "esp32s3"
        Compiler      = "xtensa-esp32s3-elf-gcc"
        Headless      = $true
        PartitionFile = "partitions_4m_ab.csv"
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
$repoRoot = $PSScriptRoot
$boardMeta = $supportedBoards[$Board]
& (Join-Path $repoRoot "assert_idf6_environment.ps1")

if (-not (Get-Command $boardMeta.Compiler -ErrorAction SilentlyContinue)) {
    throw "未检测到目标芯片 $($boardMeta.Chip) 所需的编译器 $($boardMeta.Compiler)，请检查 ESP-IDF 工具链激活状态"
}

Write-Host "========================================" -ForegroundColor Cyan
Write-Host "RodakOS 自动化构建脚本 ($Board / $($boardMeta.Chip))" -ForegroundColor Cyan
Write-Host "========================================" -ForegroundColor Cyan
Write-Host ""

Push-Location $repoRoot
try {
    # 1. 检查必要文件
    Write-Host "[1/5] 检查必要文件..." -ForegroundColor Yellow
    $requiredFiles = @($boardMeta.PartitionFile)
    if ($boardMeta.Headless) {
        $requiredFiles += "sdkconfig.defaults.headless"
    } else {
        $requiredFiles += "sdkconfig.defaults"
    }
    foreach ($reqFile in $requiredFiles) {
        if (-not (Test-Path -LiteralPath (Join-Path $repoRoot $reqFile))) {
            Write-Host "  ❌ 缺少 $reqFile" -ForegroundColor Red
            exit 1
        }
        Write-Host "  ✅ $reqFile 存在" -ForegroundColor Green
    }

    # 2. 清理旧构建目录
    Write-Host "[2/5] 清理旧构建目录..." -ForegroundColor Yellow
    if (Test-Path -LiteralPath "build") {
        Remove-Item -Recurse -Force -LiteralPath "build"
    }
    Write-Host "  ✅ 旧构建目录已清理" -ForegroundColor Green

    # 3. 生成板级配置并重新配置
    Write-Host "[3/5] 生成板级配置并重新配置 ($Board)..." -ForegroundColor Yellow
    & (Join-Path $repoRoot "generate_board_config.ps1") -Board $Board
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    Write-Host "  ✅ 板级配置生成完成" -ForegroundColor Green

    # 4. 验证生成配置
    Write-Host "[4/5] 验证生成配置..." -ForegroundColor Yellow
    $generatedCmake = Join-Path $repoRoot "components/gen_bmgr_codes/CMakeLists.txt"
    $selectedBoardCmake = Join-Path $repoRoot "build/rodakos_selected_board.cmake"
    if (-not (Test-Path -LiteralPath $generatedCmake) -or
        -not (Test-Path -LiteralPath $selectedBoardCmake)) {
        Write-Host "  ❌ 缺少 Board Manager 生成组件或板型选择记录" -ForegroundColor Red
        exit 1
    }
    Write-Host "  ✅ Board Manager 生成组件与板型记录可用" -ForegroundColor Green

    # 5. 构建项目
    Write-Host "[5/5] 构建项目 ($Board)..." -ForegroundColor Yellow
    & idf.py build
    if ($LASTEXITCODE -ne 0) {
        Write-Host "  ❌ 构建失败" -ForegroundColor Red
        exit 1
    }
    Write-Host "  ✅ 构建成功！" -ForegroundColor Green
} finally {
    Pop-Location
}

Write-Host ""
Write-Host "========================================" -ForegroundColor Cyan
if (-not $boardMeta.Headless) {
    Write-Host "构建完成！首次迁移请生成并烧录 merged 镜像：" -ForegroundColor Cyan
    Write-Host "  .\build_ota_bundle.ps1" -ForegroundColor White
    Write-Host "  .\flash_and_test.ps1 -Port COM3 -Erase" -ForegroundColor White
    Write-Host "日常 Rodak OTA 仅上传 build\rodakos.bin。" -ForegroundColor Cyan
} else {
    Write-Host "构建完成 ($Board / $($boardMeta.Chip)，4MB Direct A/B 分区)！" -ForegroundColor Cyan
    Write-Host "日常 Direct A/B OTA 仅上传 build\rodakos.bin。" -ForegroundColor Cyan
}
Write-Host "========================================" -ForegroundColor Cyan
