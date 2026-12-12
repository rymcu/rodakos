# RodakOS - 板级组件生成路径归一化
# 用途: 在 idf.py bmgr (含 -a/--amend) 后修正生成代码中的绝对路径为相对路径
#
$ErrorActionPreference = "Stop"
$repoRoot = $PSScriptRoot
$genDir = Join-Path $repoRoot "components/gen_bmgr_codes"
$repoForward = $repoRoot.Replace('\', '/')
$repoBackward = $repoForward.Replace('/', '\')
$boardForward = "$repoForward/components/rodakos_hal_boards"
$boardBackward = $boardForward.Replace('/', '\')

Write-Host "修正生成代码中的路径..." -ForegroundColor Yellow

if (-not (Test-Path $genDir)) {
    Write-Host "❌ $genDir 不存在，请先运行 idf.py bmgr" -ForegroundColor Red
    exit 1
}

$componentManifest = Join-Path $genDir "idf_component.yml"
$generatedCmake = Join-Path $genDir "CMakeLists.txt"
$portableFiles = @($componentManifest, $generatedCmake)
$missingPortableFiles = @(
    $portableFiles | Where-Object { -not (Test-Path -LiteralPath $_ -PathType Leaf) }
)
if ($missingPortableFiles.Count -gt 0) {
    throw "Board Manager 生成配置不完整，缺少文件：$($missingPortableFiles -join ', ')"
}

# 1. 修正 idf_component.yml
$content = Get-Content -Raw -LiteralPath $componentManifest
$content = $content.Replace($boardForward, '../rodakos_hal_boards')
$content = $content.Replace($boardBackward, '../rodakos_hal_boards')
$content = $content.Replace($repoForward, '../..')
$content = $content.Replace($repoBackward, '../..')
$content = $content.Replace('\', '/')
[System.IO.File]::WriteAllText(
    $componentManifest,
    $content,
    (New-Object System.Text.UTF8Encoding($false))
)
Write-Host "  ✅ idf_component.yml 路径已修正" -ForegroundColor Green

# 2. 修正 CMakeLists.txt
# rodakos_hal_boards 拥有所有仓库内板型的板级源码编译归属；移除 gen_bmgr_codes 对仓库内板级目录的重复 SRC_DIRS 扫描，但保留 amend 的 INCLUDE_DIRS 与 target_sources。
$content = Get-Content -Raw -LiteralPath $generatedCmake
$content = $content.Replace($boardForward,
                            '${CMAKE_SOURCE_DIR}/components/rodakos_hal_boards')
$content = $content.Replace($boardBackward,
                            '${CMAKE_SOURCE_DIR}/components/rodakos_hal_boards')
$content = $content.Replace($repoForward, '${CMAKE_SOURCE_DIR}')
$content = $content.Replace($repoBackward, '${CMAKE_SOURCE_DIR}')
$content = [regex]::Replace(
    $content,
    '(?m)^(\s*SRC_DIRS\s+"\.")(?:\s+"(?:\.\./rodakos_hal_boards|\$\{CMAKE_SOURCE_DIR\}/components/rodakos_hal_boards)/boards/[^"]+")+\s*$',
    '$1'
)
[System.IO.File]::WriteAllText(
    $generatedCmake,
    $content,
    (New-Object System.Text.UTF8Encoding($false))
)
Write-Host "  ✅ CMakeLists.txt 路径已修正" -ForegroundColor Green

# 3. 修正 Kconfig.projbuild 与 board_manager.defaults 中可能出现的仓库绝对路径注释
foreach ($auxName in @("Kconfig.projbuild", "board_manager.defaults")) {
    $auxFile = Join-Path $genDir $auxName
    if (Test-Path -LiteralPath $auxFile -PathType Leaf) {
        $auxContent = Get-Content -Raw -LiteralPath $auxFile
        $auxContent = $auxContent.Replace($repoForward, '.')
        $auxContent = $auxContent.Replace($repoBackward, '.')
        [System.IO.File]::WriteAllText(
            $auxFile,
            $auxContent,
            (New-Object System.Text.UTF8Encoding($false))
        )
    }
}

$absolutePathPatterns = @([regex]::Escape($repoRoot), [regex]::Escape($repoForward))
$remainingAbsolutePath = Select-String -LiteralPath $portableFiles `
    -Pattern $absolutePathPatterns | Select-Object -First 1
if ($remainingAbsolutePath) {
    throw "生成配置仍包含仓库绝对路径：$($remainingAbsolutePath.Path):$($remainingAbsolutePath.LineNumber)"
}

Write-Host ""
Write-Host "✅ 所有路径修正完成！可以运行 idf.py build 了" -ForegroundColor Green
