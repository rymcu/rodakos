# RodakOS - 跨板型统一安全刷写与保留 NVS 增量刷写脚本
#
# 支持两种分区架构：
#   1. 16 MiB Immutable Recovery 布局 (partitions_16m.csv, rymcu_bigsmart):
#      - 自动解析 partition-table.bin，严禁把主应用写入 0x20000 (recovery factory 槽)；
#      - PreserveNvs / AppOnly 模式先只读校验板端 0x8000 分区表与 0x20000 Recovery 镜像头，
#        通过后仅增量刷写 0xf000 (otadata) + 0x2a0000 (app/ota_0)，100% 保留 0x9000 NVS、
#        0x12000 ota_state 与 0x20000 Recovery；
#      - SignedBundle 模式联动 build_ota_bundle.ps1 -BuildDir 与 flash_and_test.ps1 守卫刷写。
#   2. 4/8/16 MiB Direct A/B 布局 (partitions_*_ab.csv, ESP32 / ESP32-C3 / ESP32-S3 DevKits & Products):
#      - PreserveNvs 模式先只读探针校验板端 Bootloader 与分区表：若已匹配则自动升级为仅刷
#        0xf000 (otadata) + 0x20000 (ota_0) 快速增量；若引导或分区表变更则更新引导+分区表+ota_0，
#        全程跳过并保留 0x9000 NVS；
#      - AppOnly 模式严格要求板端 Bootloader 与分区表已匹配，仅写 otadata + ota_0；
#      - EraseAll 模式在擦除整片前默认自动备份板端 0x9000 NVS 到 build/device-backup/。

param(
    [string]$Port = "",
    [string]$BuildDir = "",
    [string]$Board = "",
    [string]$Product = "",
    [ValidateSet("PreserveNvs", "AppOnly", "SignedBundle", "EraseAll", "VerifyOnly")]
    [string]$Mode = "PreserveNvs",
    [switch]$Erase,
    [switch]$VerifyOnly,
    [switch]$VerifyBoot,
    [ValidateRange(5, 120)]
    [int]$CaptureSeconds = 40,
    [int]$Baud = 460800,
    [switch]$SkipNvsBackup,
    [string]$SigningKeyPath = "",
    [string]$VerificationKeyPath = "",
    [string]$SigningTaskNo = "",
    [string]$SigningVersion = "",
    [switch]$DevelopmentPackage,
    [switch]$AllowHomeHardwareTestPopulation,
    [switch]$AllowReleaseFaultInjection,
    [switch]$DryRun
)

$ErrorActionPreference = "Stop"
$repoRoot = $PSScriptRoot

if ($Erase -and $VerifyOnly) {
    throw "-Erase 与 -VerifyOnly 不能同时指定"
}
if ($Erase) {
    if ($PSBoundParameters.ContainsKey("Mode") -and $Mode -notin @("EraseAll", "SignedBundle")) {
        throw "-Erase 不能与 -Mode $Mode 同时使用"
    }
    if ($Mode -ne "SignedBundle") {
        $Mode = "EraseAll"
    }
}
if ($VerifyOnly) {
    if ($PSBoundParameters.ContainsKey("Mode") -and $Mode -notin @("VerifyOnly", "SignedBundle")) {
        throw "-VerifyOnly 不能与 -Mode $Mode 同时使用"
    }
    if ($Mode -ne "SignedBundle") {
        $Mode = "VerifyOnly"
    }
}

if (-not $DryRun -and [string]::IsNullOrWhiteSpace($Port)) {
    throw "请通过 -Port 指定目标串口（例如 -Port COM6 或 -Port COM8）"
}

if (-not $env:IDF_PATH) {
    throw "未检测到 ESP-IDF 环境，请先执行 . .\activate_idf.ps1 -Version v6.0.2"
}
& (Join-Path $repoRoot "assert_idf6_environment.ps1") -SkipCompiler

function Resolve-TargetBuildDir {
    if (-not [string]::IsNullOrWhiteSpace($BuildDir)) {
        if ([System.IO.Path]::IsPathRooted($BuildDir)) {
            return [System.IO.Path]::GetFullPath($BuildDir)
        }
        return [System.IO.Path]::GetFullPath((Join-Path $repoRoot $BuildDir))
    }
    if (-not [string]::IsNullOrWhiteSpace($Product)) {
        $prodLeaf = Split-Path -Leaf $Product.TrimEnd('\', '/')
        $candStudio = Join-Path $repoRoot "build/studio_$prodLeaf"
        $candProd = Join-Path $repoRoot "build/$prodLeaf"
        if ((Test-Path -LiteralPath (Join-Path $candProd "rodakos.bin") -PathType Leaf) -or
            -not (Test-Path -LiteralPath (Join-Path $candStudio "rodakos.bin") -PathType Leaf)) {
            return [System.IO.Path]::GetFullPath($candProd)
        }
        return [System.IO.Path]::GetFullPath($candStudio)
    }
    if (-not [string]::IsNullOrWhiteSpace($Board)) {
        $candIso = [System.IO.Path]::GetFullPath((Join-Path $repoRoot "build/$Board"))
        if (Test-Path -LiteralPath (Join-Path $candIso "rodakos.bin") -PathType Leaf) {
            return $candIso
        }
        $rootBuild = [System.IO.Path]::GetFullPath((Join-Path $repoRoot "build"))
        $rootSel = Join-Path $rootBuild "rodakos_selected_board.cmake"
        if ((Test-Path -LiteralPath (Join-Path $rootBuild "rodakos.bin") -PathType Leaf) -and
            (Test-Path -LiteralPath $rootSel -PathType Leaf)) {
            $rootSelText = Get-Content -Raw -LiteralPath $rootSel
            $matchesBoard = $rootSelText -match ('RODAKOS_BOARD\s+"' + [regex]::Escape($Board) + '"')
            $hasProd = ($rootSelText -match 'RODAKOS_PRODUCT\s+"([^"]+)"' -and -not [string]::IsNullOrWhiteSpace($Matches[1]))
            if ($matchesBoard -and -not $hasProd) {
                return $rootBuild
            }
        }
        throw "未找到板型 '$Board' 的构建产物（已检查 $candIso 与根 build/）；请先执行 .\build_rodakos.ps1 -Board $Board -Isolated"
    }
    return [System.IO.Path]::GetFullPath((Join-Path $repoRoot "build"))
}

function Test-BinaryContainsAscii {
    param(
        [Parameter(Mandatory = $true)]
        [string]$FilePath,
        [Parameter(Mandatory = $true)]
        [string]$Text
    )
    $binaryText = [System.Text.Encoding]::ASCII.GetString([System.IO.File]::ReadAllBytes($FilePath))
    return $binaryText.IndexOf($Text, [StringComparison]::Ordinal) -ge 0
}

function Get-Sha256Hex {
    param(
        [Parameter(Mandatory = $true)]
        [string]$LiteralPath
    )
    $sha = [System.Security.Cryptography.SHA256]::Create()
    $stream = [System.IO.File]::OpenRead($LiteralPath)
    try {
        $hashBytes = $sha.ComputeHash($stream)
        return [System.BitConverter]::ToString($hashBytes).Replace("-", "").ToLowerInvariant()
    } finally {
        $stream.Dispose()
        $sha.Dispose()
    }
}

function Try-GetPartition {
    param(
        [Parameter(Mandatory = $true)]
        [string]$PartTool,
        [Parameter(Mandatory = $true)]
        [string]$PartitionTable,
        [string]$Name = "",
        [string]$Type = "",
        [string]$Subtype = ""
    )
    $argsList = @($PartTool, "--partition-table-file", $PartitionTable, "get_partition_info")
    if (-not [string]::IsNullOrWhiteSpace($Name)) {
        $argsList += @("--partition-name", $Name)
    } else {
        $argsList += @("--partition-type", $Type, "--partition-subtype", $Subtype)
    }
    $argsList += @("--info", "offset", "size")

    $prevEap = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        $rawOut = & python @argsList 2>$null
        $rc = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $prevEap
    }
    if ($rc -ne 0 -or $null -eq $rawOut) {
        return $null
    }
    $values = (($rawOut | Out-String).Trim() -split "\s+")
    if ($values.Count -ne 2 -or $values[0] -notmatch '^0x[0-9a-fA-F]+$' -or $values[1] -notmatch '^0x[0-9a-fA-F]+$') {
        return $null
    }
    return [pscustomobject]@{
        OffsetText = $values[0].ToLowerInvariant()
        SizeText   = $values[1].ToLowerInvariant()
        Offset     = [Convert]::ToInt64($values[0].Substring(2), 16)
        Size       = [Convert]::ToInt64($values[1].Substring(2), 16)
    }
}

function Invoke-VerifyFlashQuiet {
    param(
        [string]$Chip,
        [string]$SerialPort,
        [int]$SerialBaud,
        [string]$AfterReset,
        [string[]]$VerifyPairs
    )
    $cmdArgs = @(
        "-m", "esptool",
        "--chip", $Chip,
        "-p", $SerialPort,
        "-b", "$SerialBaud",
        "--before", "default-reset",
        "--after", $AfterReset,
        "verify-flash"
    ) + $VerifyPairs
    $prevEap = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        $out = & python @cmdArgs 2>&1
        $rc = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $prevEap
    }
    return [pscustomobject]@{
        Matched  = ($rc -eq 0)
        ExitCode = $rc
        Output   = ($out | Out-String)
    }
}

function Test-DeviceHasEspImageMagic {
    param(
        [string]$Chip,
        [string]$SerialPort,
        [int]$SerialBaud,
        [string]$OffsetText,
        [string]$BeforeMode = "default-reset"
    )
    $probeTmp = Join-Path ([System.IO.Path]::GetTempPath()) ("rodakos-probe-{0}-{1}.bin" -f $PID, [Guid]::NewGuid().ToString("N").Substring(0, 8))
    try {
        $prevEap = $ErrorActionPreference
        $ErrorActionPreference = "Continue"
        try {
            & python -m esptool --chip $Chip -p $SerialPort -b $SerialBaud `
                --before $BeforeMode --after no-reset read-flash $OffsetText 0x10 $probeTmp 2>&1 | Out-Null
            $rc = $LASTEXITCODE
        } finally {
            $ErrorActionPreference = $prevEap
        }
        if ($rc -ne 0 -or -not (Test-Path -LiteralPath $probeTmp -PathType Leaf)) {
            return $false
        }
        $bytes = [System.IO.File]::ReadAllBytes($probeTmp)
        return ($bytes.Length -ge 4 -and $bytes[0] -eq 0xE9)
    } finally {
        if (Test-Path -LiteralPath $probeTmp) {
            Remove-Item -LiteralPath $probeTmp -Force -ErrorAction SilentlyContinue
        }
    }
}

function Backup-DeviceNvs {
    param(
        [string]$Chip,
        [string]$SerialPort,
        [int]$SerialBaud,
        [string]$NvsOffsetText,
        [string]$NvsSizeText
    )
    $backupDir = Join-Path $repoRoot "build/device-backup"
    New-Item -ItemType Directory -Force -Path $backupDir | Out-Null
    $cleanPort = ($SerialPort -replace '[^a-zA-Z0-9_-]', '_').ToLowerInvariant()
    $stamp = Get-Date -Format "yyyyMMdd-HHmmss"
    $dest = Join-Path $backupDir ("{0}-{1}-nvs-{2}.bin" -f $cleanPort, $stamp, $NvsOffsetText)
    Write-Host "  [安全备份] 擦除前读取并备份板端 NVS ($NvsOffsetText, $NvsSizeText) -> $dest" -ForegroundColor Cyan
    & python -m esptool --chip $Chip -p $SerialPort -b $SerialBaud `
        --before default-reset --after no-reset read-flash $NvsOffsetText $NvsSizeText $dest
    if ($LASTEXITCODE -ne 0) {
        throw "擦除前备份 NVS 失败（如确认无需备份可传入 -SkipNvsBackup）"
    }
    return $dest
}

$resolvedBuildDir = Resolve-TargetBuildDir
if (-not (Test-Path -LiteralPath $resolvedBuildDir -PathType Container)) {
    throw "构建目录不存在：$resolvedBuildDir（请先完成编译）"
}

$appBin = Join-Path $resolvedBuildDir "rodakos.bin"
$bootloaderBin = Join-Path $resolvedBuildDir "bootloader/bootloader.bin"
$partitionBin = Join-Path $resolvedBuildDir "partition_table/partition-table.bin"
$otaDataBin = Join-Path $resolvedBuildDir "ota_data_initial.bin"
$flashArgsPath = Join-Path $resolvedBuildDir "flasher_args.json"
$projDescPath = Join-Path $resolvedBuildDir "project_description.json"
$partTool = Join-Path $env:IDF_PATH "components/partition_table/parttool.py"

foreach ($req in @($appBin, $bootloaderBin, $partitionBin, $otaDataBin, $flashArgsPath, $projDescPath, $partTool)) {
    if (-not (Test-Path -LiteralPath $req -PathType Leaf)) {
        throw "缺少刷写所需的构建产物：$req"
    }
}

if (Test-BinaryContainsAscii -FilePath $appBin -Text "RODAKOS_QEMU_SMOKE_METRICS") {
    throw "QEMU 冒烟固件不能刷入实机。请使用 RODAKOS_QEMU_SMOKE=OFF 重新构建。"
}
$isHomeTestPop = Test-BinaryContainsAscii -FilePath $appBin -Text "RODAKOS_HOME_HARDWARE_TEST_POPULATION_ACTIVE"
$isFaultInj = Test-BinaryContainsAscii -FilePath $appBin -Text "RODAKOS_RELEASE_FAULT_INJECTION_ACTIVE"
if ($isHomeTestPop -and -not $AllowHomeHardwareTestPopulation) {
    throw "检测到 Home 硬件测试固件；请显式传入 -AllowHomeHardwareTestPopulation 或关闭测试开关重编"
}
if ($isFaultInj -and -not $AllowReleaseFaultInjection) {
    throw "检测到故障注入测试固件；请显式传入 -AllowReleaseFaultInjection 或关闭测试开关重编"
}

$flashArgs = Get-Content -Raw -LiteralPath $flashArgsPath | ConvertFrom-Json
$projDesc = Get-Content -Raw -LiteralPath $projDescPath | ConvertFrom-Json
$chip = [string]$projDesc.target
$appVersion = [string]$projDesc.project_version
$flashMode = [string]$flashArgs.flash_settings.flash_mode
$flashSize = [string]$flashArgs.flash_settings.flash_size
$flashFreq = [string]$flashArgs.flash_settings.flash_freq
$bootloaderOffset = [string]$flashArgs.bootloader.offset
$partitionOffset = [string]$flashArgs.'partition-table'.offset

$recoveryPart = Try-GetPartition -PartTool $partTool -PartitionTable $partitionBin -Type "app" -Subtype "factory"
$ota0Part = Try-GetPartition -PartTool $partTool -PartitionTable $partitionBin -Type "app" -Subtype "ota_0"
$otaDataPart = Try-GetPartition -PartTool $partTool -PartitionTable $partitionBin -Name "otadata"
$nvsPart = Try-GetPartition -PartTool $partTool -PartitionTable $partitionBin -Name "nvs"

if ($null -eq $ota0Part -or $null -eq $otaDataPart) {
    throw "分区表缺少 ota_0 或 otadata 分区，无法执行安全刷写：$partitionBin"
}

$hasRecoverySlot = ($null -ne $recoveryPart)
$layoutKind = if ($hasRecoverySlot) { "immutable-recovery" } else { "direct-ab" }
$appSize = (Get-Item -LiteralPath $appBin).Length
$appSha256 = Get-Sha256Hex -LiteralPath $appBin
if ($appSize -gt $ota0Part.Size) {
    throw ("主应用 rodakos.bin ({0} B) 超过目标 ota_0 槽位上限 ({1} = {2} B)" -f $appSize, $ota0Part.SizeText, $ota0Part.Size)
}
$remainingBytes = $ota0Part.Size - $appSize

# 推断首次启动验证 profile
$selectedCmakePath = Join-Path $resolvedBuildDir "rodakos_selected_board.cmake"
$sdkconfigPath = if (Test-Path -LiteralPath (Join-Path $resolvedBuildDir "sdkconfig") -PathType Leaf) {
    Join-Path $resolvedBuildDir "sdkconfig"
} else {
    Join-Path $repoRoot "sdkconfig"
}
$bootProfile = "standard"
if (Test-Path -LiteralPath $selectedCmakePath -PathType Leaf) {
    $selText = Get-Content -Raw -LiteralPath $selectedCmakePath
    $hasProduct = ($selText -match 'RODAKOS_PRODUCT\s+"([^"]+)"' -and -not [string]::IsNullOrWhiteSpace($Matches[1]))
    $isBigSmartBoard = ($selText -match 'RODAKOS_BOARD\s+"rymcu_bigsmart"')
    if (-not $hasProduct -and $isBigSmartBoard) {
        $bootProfile = "phone-os"
    }
} elseif ($hasRecoverySlot) {
    $bootProfile = "phone-os"
}

Write-Host "========================================" -ForegroundColor Cyan
Write-Host "RodakOS 统一安全刷写器 (flash_rodakos.ps1)" -ForegroundColor Cyan
Write-Host "========================================" -ForegroundColor Cyan
Write-Host "  构建目录   : $resolvedBuildDir" -ForegroundColor White
Write-Host "  目标芯片   : $chip ($flashSize, $flashMode, $flashFreq)" -ForegroundColor White
Write-Host "  分区架构   : $layoutKind" -ForegroundColor White
if ($hasRecoverySlot) {
    Write-Host ("  Recovery槽 : {0} ({1}) [受保护，禁止主应用覆盖]" -f $recoveryPart.OffsetText, $recoveryPart.SizeText) -ForegroundColor Yellow
}
Write-Host ("  主应用槽   : {0} ({1}) <- rodakos.bin ({2} B, 余 {3} B)" -f $ota0Part.OffsetText, $ota0Part.SizeText, $appSize, $remainingBytes) -ForegroundColor Green
if ($null -ne $nvsPart) {
    Write-Host ("  NVS 分区   : {0} ({1})" -f $nvsPart.OffsetText, $nvsPart.SizeText) -ForegroundColor White
}
Write-Host "  刷写模式   : $Mode $(if ($DryRun) { '[DRY-RUN]' } else { "-> $Port" })" -ForegroundColor Cyan
Write-Host ""

if ($DryRun) {
    $plan = [ordered]@{
        dryRun            = $true
        buildDir          = $resolvedBuildDir
        chip              = $chip
        layout            = $layoutKind
        mode              = $Mode
        flashMode         = $flashMode
        flashSize         = $flashSize
        flashFreq         = $flashFreq
        bootloaderOffset  = $bootloaderOffset
        partitionOffset   = $partitionOffset
        nvsOffset         = $(if ($nvsPart) { $nvsPart.OffsetText } else { $null })
        nvsSize           = $(if ($nvsPart) { $nvsPart.SizeText } else { $null })
        otaDataOffset     = $otaDataPart.OffsetText
        recoveryOffset    = $(if ($recoveryPart) { $recoveryPart.OffsetText } else { $null })
        appOffset         = $ota0Part.OffsetText
        appCapacityBytes  = $ota0Part.Size
        imageBytes        = $appSize
        remainingBytes    = $remainingBytes
        imageSha256       = $appSha256
        bootProfile       = $bootProfile
    }
    Write-Output ($plan | ConvertTo-Json -Depth 4)
    exit 0
}

# 模式 1: BigSmart 签名 OTA 打包 + flash_and_test.ps1 守卫刷写
if ($Mode -eq "SignedBundle") {
    if (-not $hasRecoverySlot) {
        throw "SignedBundle 模式仅适用于带 immutable Recovery 分区的 16 MiB 布局；Direct A/B 目标请使用 PreserveNvs / AppOnly / EraseAll"
    }
    $devKeyDir = Join-Path $HOME ".rymcu/rodak/ota-dev-keys"
    if ([string]::IsNullOrWhiteSpace($SigningKeyPath) -and $DevelopmentPackage) {
        $candPriv = Join-Path $devKeyDir "ota-dev-private.pem"
        if (Test-Path -LiteralPath $candPriv -PathType Leaf) {
            $SigningKeyPath = $candPriv
        }
    }
    if ([string]::IsNullOrWhiteSpace($VerificationKeyPath)) {
        $candPub = Join-Path $devKeyDir "ota-dev-public.pem"
        if (Test-Path -LiteralPath $candPub -PathType Leaf) {
            $VerificationKeyPath = $candPub
        }
    }
    if ([string]::IsNullOrWhiteSpace($SigningKeyPath) -or [string]::IsNullOrWhiteSpace($VerificationKeyPath)) {
        throw "SignedBundle 模式需要提供 -SigningKeyPath 与 -VerificationKeyPath（或在 ~/.rymcu/rodak/ota-dev-keys/ 放置开发签名密钥并加 -DevelopmentPackage）"
    }
    if ([string]::IsNullOrWhiteSpace($SigningTaskNo)) {
        $SigningTaskNo = "ota-studio-" + (Get-Date -Format "yyyyMMdd-HHmmss")
    }
    if ([string]::IsNullOrWhiteSpace($SigningVersion)) {
        $SigningVersion = if (-not [string]::IsNullOrWhiteSpace($appVersion)) { $appVersion } else { "0.1.7" }
    }

    $otaSecPy = Join-Path $repoRoot "tools/ota_security.py"
    $keyIdOut = & python -c "import sys, pathlib; sys.path.insert(0, str(pathlib.Path(sys.argv[1]).parent)); import ota_security; print(ota_security.key_id(ota_security.public_key(sys.argv[2])))" $otaSecPy $VerificationKeyPath
    if ($LASTEXITCODE -ne 0 -or [string]::IsNullOrWhiteSpace(($keyIdOut | Out-String).Trim())) {
        throw "无法从公钥计算信任锚点指纹：$VerificationKeyPath"
    }
    $expectedTrustMarker = "RODAK_OTA_TRUST:" + (($keyIdOut | Out-String).Trim())
    $pubKeyPosix = ($VerificationKeyPath -replace '\\', '/')

    if (-not (Test-BinaryContainsAscii -FilePath $appBin -Text $expectedTrustMarker)) {
        Write-Host "[准备] 当前主应用尚未嵌入目标公钥锚点 ($expectedTrustMarker)，正在增量重链主应用..." -ForegroundColor Yellow
        $relinkArgs = @("-B", $resolvedBuildDir)
        $isoSdkFile = Join-Path $resolvedBuildDir "sdkconfig"
        $isoLockFile = Join-Path $resolvedBuildDir "dependencies.lock"
        if (Test-Path -LiteralPath $isoSdkFile -PathType Leaf) {
            $relinkArgs += ("-DSDKCONFIG=" + ($isoSdkFile -replace '\\', '/'))
        }
        if (Test-Path -LiteralPath $isoLockFile -PathType Leaf) {
            $relinkArgs += ("-DRODAKOS_DEPENDENCIES_LOCK=" + ($isoLockFile -replace '\\', '/'))
        }
        $relinkArgs += @("-DRODAK_OTA_PUBLIC_KEY=$pubKeyPosix", "build")
        & idf.py @relinkArgs
        if ($LASTEXITCODE -ne 0) {
            throw "主应用嵌入信任锚点增量构建失败"
        }
    }

    $recoveryElfBin = Join-Path $repoRoot "recovery/build/rodakos_recovery.bin"
    if ((-not (Test-Path -LiteralPath $recoveryElfBin -PathType Leaf)) -or
        (-not (Test-BinaryContainsAscii -FilePath $recoveryElfBin -Text $expectedTrustMarker))) {
        Write-Host "[准备] 构建匹配当前公钥锚点的签名 Recovery..." -ForegroundColor Yellow
        & idf.py -C (Join-Path $repoRoot "recovery") "-DRODAK_OTA_PUBLIC_KEY=$pubKeyPosix" build
        if ($LASTEXITCODE -ne 0) {
            throw "Recovery 构建失败"
        }
    }

    $bundleArgs = @{
        BuildDir            = $resolvedBuildDir
        SkipBuild           = $true
        SigningKeyPath      = $SigningKeyPath
        VerificationKeyPath = $VerificationKeyPath
        SigningTaskNo       = $SigningTaskNo
        SigningVersion      = $SigningVersion
    }
    if ($DevelopmentPackage) { $bundleArgs["DevelopmentPackage"] = $true }
    if ($AllowHomeHardwareTestPopulation) { $bundleArgs["AllowHomeHardwareTestPopulation"] = $true }
    if ($AllowReleaseFaultInjection) { $bundleArgs["AllowReleaseFaultInjection"] = $true }

    Write-Host "[1/2] 打包签名 OTA 与 Recovery 合并镜像..." -ForegroundColor Yellow
    & (Join-Path $repoRoot "build_ota_bundle.ps1") @bundleArgs
    if ($LASTEXITCODE -ne 0) {
        throw "build_ota_bundle.ps1 打包失败"
    }

    $latestMerged = Get-ChildItem (Join-Path $repoRoot "build/packages/ota") -Filter "rodakos_sd_recovery_merged.bin" -Recurse |
        Sort-Object LastWriteTime -Descending |
        Select-Object -First 1
    if ($null -eq $latestMerged) {
        throw "未找到刚刚生成的 rodakos_sd_recovery_merged.bin"
    }

    if ($Erase -and -not $SkipNvsBackup -and $null -ne $nvsPart) {
        Backup-DeviceNvs -Chip $chip -SerialPort $Port -SerialBaud $Baud `
            -NvsOffsetText $nvsPart.OffsetText -NvsSizeText $nvsPart.SizeText | Out-Null
    }

    $flashTestArgs = @{
        Port           = $Port
        BuildDir       = $resolvedBuildDir
        MergedImage    = $latestMerged.FullName
        CaptureSeconds = $CaptureSeconds
        NoMonitor      = $true
    }
    if ($Erase) { $flashTestArgs["Erase"] = $true }
    if ($VerifyOnly) { $flashTestArgs["VerifyOnly"] = $true }
    if ($DevelopmentPackage) { $flashTestArgs["AllowDevelopmentPackage"] = $true }
    if ($AllowHomeHardwareTestPopulation) { $flashTestArgs["AllowHomeHardwareTestPopulation"] = $true }
    if ($AllowReleaseFaultInjection) { $flashTestArgs["AllowReleaseFaultInjection"] = $true }

    Write-Host "[2/2] 调用 flash_and_test.ps1 执行守卫刷写与启动核验..." -ForegroundColor Yellow
    & (Join-Path $repoRoot "flash_and_test.ps1") @flashTestArgs
    exit $LASTEXITCODE
}

$afterFlashReset = if ($VerifyBoot) { "no-reset" } else { "hard-reset" }

if ($hasRecoverySlot) {
    # BigSmart 16 MiB Immutable Recovery 布局安全分支
    if ($Mode -eq "EraseAll") {
        throw "安全拦截：16 MiB Recovery 布局禁止无 Recovery 裸擦除！首次分区迁移请使用 -Mode SignedBundle -Erase -DevelopmentPackage，以同时写入不可变 Recovery 与主应用"
    }

    Write-Host "[1/2] 只读核验板端分区表 ($partitionOffset) 与不可变 Recovery ($($recoveryPart.OffsetText))..." -ForegroundColor Yellow
    $ptCheck = Invoke-VerifyFlashQuiet -Chip $chip -SerialPort $Port -SerialBaud $Baud `
        -AfterReset "no-reset" -VerifyPairs @($partitionOffset, $partitionBin)
    if (-not $ptCheck.Matched) {
        & python -m esptool --chip $chip -p $Port --before no-reset --after hard-reset flash-id | Out-Null
        throw "板端 0x8000 分区表与当前 16 MiB Recovery 布局不匹配；若为首次迁移请使用 -Mode SignedBundle -Erase -DevelopmentPackage"
    }
    $hasRecMagic = Test-DeviceHasEspImageMagic -Chip $chip -SerialPort $Port -SerialBaud $Baud `
        -OffsetText $recoveryPart.OffsetText -BeforeMode "default-reset"
    if (-not $hasRecMagic) {
        & python -m esptool --chip $chip -p $Port --before default-reset --after hard-reset flash-id | Out-Null
        throw "板端 $($recoveryPart.OffsetText) 未检测到有效的 Recovery 镜像头 (0xE9)；请先执行 -Mode SignedBundle -Erase 完成首次迁移"
    }

    if ($Mode -eq "VerifyOnly") {
        & python -m esptool --chip $chip -p $Port --before default-reset --after hard-reset flash-id | Out-Null
        Write-Host "✅ 只读校验通过：板端分区表匹配且 $($recoveryPart.OffsetText) Recovery 镜像存在（未写入 Flash）" -ForegroundColor Green
        exit 0
    }

    Write-Host ("[2/2] 保留 NVS 与 Recovery 增量刷写：仅写入 {0} (otadata) + {1} (app/ota_0)..." -f $otaDataPart.OffsetText, $ota0Part.OffsetText) -ForegroundColor Yellow
    & python -m esptool --chip $chip -p $Port -b $Baud `
        --before default-reset --after $afterFlashReset `
        write-flash --flash-mode $flashMode --flash-size $flashSize --flash-freq $flashFreq `
        $otaDataPart.OffsetText $otaDataBin `
        $ota0Part.OffsetText $appBin
    if ($LASTEXITCODE -ne 0) {
        throw "BigSmart 主应用槽增量刷写失败"
    }
    Write-Host "✅ BigSmart 增量刷写完成（0x9000 NVS、0x12000 ota_state 与 0x20000 Recovery 均原样保留）" -ForegroundColor Green
} else {
    # Direct A/B (4 MiB / 8 MiB / 16 MiB) 布局安全分支
    if ($Mode -eq "VerifyOnly") {
        Write-Host "[1/1] 只读核验板端 Bootloader ($bootloaderOffset) 与分区表 ($partitionOffset)..." -ForegroundColor Yellow
        $chk = Invoke-VerifyFlashQuiet -Chip $chip -SerialPort $Port -SerialBaud $Baud `
            -AfterReset "hard-reset" -VerifyPairs @($bootloaderOffset, $bootloaderBin, $partitionOffset, $partitionBin)
        if (-not $chk.Matched) {
            Write-Host $chk.Output
            throw "板端 Bootloader 或分区表与当前构建不一致"
        }
        Write-Host "✅ 只读校验通过：板端 Bootloader 与分区表均匹配（未写入 Flash）" -ForegroundColor Green
        exit 0
    }

    if ($Mode -eq "EraseAll") {
        if (-not $SkipNvsBackup -and $null -ne $nvsPart) {
            Backup-DeviceNvs -Chip $chip -SerialPort $Port -SerialBaud $Baud `
                -NvsOffsetText $nvsPart.OffsetText -NvsSizeText $nvsPart.SizeText | Out-Null
        }
        Write-Host "[1/2] 擦除整片 Flash ($Port)..." -ForegroundColor Yellow
        & python -m esptool --chip $chip -p $Port --before default-reset --after no-reset erase-flash
        if ($LASTEXITCODE -ne 0) {
            throw "整片擦除失败"
        }
        Write-Host ("[2/2] 写入 Bootloader ({0}) + 分区表 ({1}) + otadata ({2}) + ota_0 ({3})..." -f $bootloaderOffset, $partitionOffset, $otaDataPart.OffsetText, $ota0Part.OffsetText) -ForegroundColor Yellow
        & python -m esptool --chip $chip -p $Port -b $Baud `
            --before default-reset --after $afterFlashReset `
            write-flash --flash-mode $flashMode --flash-size $flashSize --flash-freq $flashFreq `
            $bootloaderOffset $bootloaderBin `
            $partitionOffset $partitionBin `
            $otaDataPart.OffsetText $otaDataBin `
            $ota0Part.OffsetText $appBin
        if ($LASTEXITCODE -ne 0) {
            throw "整片擦除后写入固件失败"
        }
        Write-Host "✅ Direct A/B 整片全新迁移刷写完成" -ForegroundColor Green
    } else {
        # PreserveNvs 或 AppOnly：先只读探针核对 Bootloader + Partition Table
        Write-Host "[1/2] 只读探针检查板端 Bootloader ($bootloaderOffset) 与分区表 ($partitionOffset)..." -ForegroundColor Yellow
        $probe = Invoke-VerifyFlashQuiet -Chip $chip -SerialPort $Port -SerialBaud $Baud `
            -AfterReset "no-reset" -VerifyPairs @($bootloaderOffset, $bootloaderBin, $partitionOffset, $partitionBin)

        if ($probe.Matched) {
            Write-Host ("  ✓ 板端 Bootloader 与分区表已一致 -> 执行快速应用槽增量刷写 ({0} + {1}，跳过引导/分区擦写，保留 {2} NVS)" -f $otaDataPart.OffsetText, $ota0Part.OffsetText, $(if ($nvsPart) { $nvsPart.OffsetText } else { "NVS" })) -ForegroundColor Green
            & python -m esptool --chip $chip -p $Port -b $Baud `
                --before default-reset --after $afterFlashReset `
                write-flash --flash-mode $flashMode --flash-size $flashSize --flash-freq $flashFreq `
                $otaDataPart.OffsetText $otaDataBin `
                $ota0Part.OffsetText $appBin
            if ($LASTEXITCODE -ne 0) {
                throw "Direct A/B 应用槽快速增量刷写失败"
            }
            Write-Host "✅ 快速增量刷写完成（NVS 完整保留）" -ForegroundColor Green
        } elseif ($Mode -eq "AppOnly") {
            & python -m esptool --chip $chip -p $Port --before default-reset --after hard-reset flash-id | Out-Null
            throw "AppOnly 模式要求板端 Bootloader 与分区表已匹配当前构建；请改用 -Mode PreserveNvs（将在保留 0x9000 NVS 的前提下同步更新引导与分区表）"
        } else {
            Write-Host ("  ↻ 板端引导或分区表需同步更新 -> 写入 Bootloader + 分区表 + otadata + ota_0（跳过并保留 {0} NVS）" -f $(if ($nvsPart) { "$($nvsPart.OffsetText) ($($nvsPart.SizeText))" } else { "NVS" })) -ForegroundColor Yellow
            & python -m esptool --chip $chip -p $Port -b $Baud `
                --before default-reset --after $afterFlashReset `
                write-flash --flash-mode $flashMode --flash-size $flashSize --flash-freq $flashFreq `
                $bootloaderOffset $bootloaderBin `
                $partitionOffset $partitionBin `
                $otaDataPart.OffsetText $otaDataBin `
                $ota0Part.OffsetText $appBin
            if ($LASTEXITCODE -ne 0) {
                throw "Direct A/B 保留 NVS 刷写失败"
            }
            Write-Host "✅ Direct A/B 保留 NVS 刷写完成（0x9000 NVS 完整保留）" -ForegroundColor Green
        }
    }
}

if ($VerifyBoot) {
    $captureScript = Join-Path $repoRoot "tools/capture_first_boot.py"
    $bootLogDir = Join-Path $repoRoot "build/logs"
    New-Item -ItemType Directory -Force -Path $bootLogDir | Out-Null
    $bootLog = Join-Path $bootLogDir ("flash-boot-{0}.log" -f (Get-Date -Format "yyyyMMdd-HHmmss"))
    Write-Host ""
    Write-Host "[启动核验] 正在采集并核验首次冷启动健康标记 (profile=$bootProfile, log=$bootLog)..." -ForegroundColor Yellow
    $capArgs = @(
        $captureScript,
        "--port", $Port,
        "--baud", "115200",
        "--timeout", "$CaptureSeconds",
        "--profile", $bootProfile,
        "--log", $bootLog
    )
    if ($hasRecoverySlot -and $bootProfile -ne "phone-os") {
        $capArgs += "--expect-recovery"
    }
    & python @capArgs
    if ($LASTEXITCODE -ne 0) {
        throw "首次启动健康核验未通过（详见 $bootLog）"
    }
    Write-Host "✅ 设备冷启动与本地 OTA 启动确认核验通过！" -ForegroundColor Green
}
