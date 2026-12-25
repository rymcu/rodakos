# 生产环境 OTA 离线签名

> [English](en/production-signing.md)

本流程将生产环境私钥严格保存在离线签名主机上。构建主机、代码仓库、固件镜像、OTA 升级包与 Rodak 服务端仅接收公钥。`build/test-keys/` 下的开发测试密钥不得用于正式发布验收。

## 角色分工

| 主机或系统 | 持有材料 | 职责 |
| --- | --- | --- |
| 离线签名主机 | RSA-2048 私钥 | 生成一次密钥对，并按每个 Rodak 任务签署单份负载 |
| 构建主机 | 公钥 PEM | 构建主应用与 Recovery、打包、生成待签请求并合入签名 |
| Rodak 服务端 | 无任何私钥 | 按任务接收经 `server:attachOtaTaskSignature` 附着的已签名清单 |

## 1. 生成密钥对（离线签名机，仅执行一次）

```sh
openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:2048 -aes-256-cbc -out rodak-ota-release-private.pem
openssl pkey -in rodak-ota-release-private.pem -pubout -out rodak-ota-release-public.pem
openssl pkey -pubin -in rodak-ota-release-public.pem -outform DER | openssl dgst -sha256
```

`-aes-256-cbc` 使用口令加密私钥文件。OpenSSL 在生成密钥及每次执行签名时都会提示输入该口令。请将口令与私钥文件分开保管。

最后一行输出公钥指纹。固件将该指纹嵌入为 `RODAK_OTA_TRUST:<fingerprint>`，已签名清单则将其记录在 `signingKeyId` 字段中。请随版本发布记录该指纹，并仅将 `rodak-ota-release-public.pem` 拷贝至构建主机。私钥至少保留两份密封离线备份。一旦丢失私钥，所有已部署设备上的不可变 Recovery 都必须重新执行有线迁移。

## 2. 使用公钥构建与打包（构建主机）

使用生产公钥配置 BigSmart 主工程与 Recovery 工程，在不接触私钥的前提下生成待签包：

```powershell
.\build_ota_bundle.ps1 `
  -VerificationKeyPath C:\secure\rodak-ota-release-public.pem `
  -SigningTaskNo <rodak-taskNo> `
  -SigningVersion <compiled-version> `
  -OfflineSigning
```

`-OfflineSigning` 拒绝同时传入 `-SigningKeyPath`。脚本会在固件包目录内写入 `signing-request.json`，并在执行 `verify-package` 之前停止，防止误刷或误上传未签名包。该请求文件包含设备端校验所需的精确 UTF-8 `payload` 文本：

```text
rodakos-ota-v2
rymcu-bigsmart
ota_0
rsa2048-sha256
<taskNo>
<version>
<fileSize>
<lowercase SHA-256>
```

对于 4/8/16 MiB 直刷双槽（Direct A/B）开发板与声明式产品，调用 `tools/ota_security.py`（`signing-request`、`attach-signature`、`sign`、`verify` 与 `verify-package`）时需传入 `--product-key <productKey>` 与 `--target-slot ota_ab`。这两个参数会替换待签负载中的 `rymcu-bigsmart` 与 `ota_0`。

更换生产密钥会改变 Recovery 内的信任锚点。常规无线 OTA 不会改写不可变 Recovery，因此首次切换到生产密钥时必须执行有线 Recovery 迁移。请先完整备份整片 Flash，刷写合并镜像后再从 Flash 回读两个分区并比对字节（见第 5 步）。

## 3. 签署单次任务负载（离线签名机）

仅将 `signing-request.json` 拷贝至离线签名主机。按原字节写出其中的 `payload` 字段（禁止做换行符转换）并生成签名：

```sh
python3 -c "import json;open('payload.txt','w',newline='').write(json.load(open('signing-request.json'))['payload'])"
openssl dgst -sha256 -sign rodak-ota-release-private.pem -out signature.bin payload.txt
python3 -c "print(open('signature.bin','rb').read().hex(), end='')" > signature.hex
```

签署前请核对请求文件中的 `taskNo`、`version`、`fileSize` 与 `checksumValue` 是否与目标发布完全一致。完成后仅将 `signature.hex` 拷回构建主机。

## 4. 合入签名并校验固件包（构建主机）

```powershell
python tools/ota_security.py attach-signature --manifest <pkg>\manifest.json `
  --public-key C:\secure\rodak-ota-release-public.pem --image <pkg>\rodakos.bin `
  --task <rodak-taskNo> --version <compiled-version> --signature signature.hex
python tools/ota_security.py verify-package --directory <pkg>
```

`attach-signature` 在写回清单前会先用公钥验签。若签名对应的任务号、版本号、镜像摘要或密钥不匹配，命令会直接失败。下发 Rodak OTA 时，用 `server:attachOtaTaskSignature` 附着同一份已签名清单并传入公钥，供服务端同步验签。Rodak 重试任务会生成新的 `taskNo`，必须重新签名。

## 5. 有线刷写后的回读比对

完成首次有线迁移后，从设备 Flash 回读已写入分区并与包内产物比对：

```powershell
python -m esptool --chip esp32s3 -p COM3 read-flash 0x20000 0x280000 recovery-readback.bin
python -m esptool --chip esp32s3 -p COM3 read-flash 0x2a0000 0xd50000 app-readback.bin
```

`recovery-readback.bin` 的前 `rodakos_recovery.bin` 字节必须与包内 `rodakos_recovery.bin` 完全一致。`app-readback.bin` 的前 `rodakos.bin` 字节必须与包内 `rodakos.bin` 完全一致。两份镜像均必须包含 `RODAK_OTA_TRUST:<production fingerprint>` 标记，且随后执行 `flash_and_test.ps1 -VerifyOnly` 必须通过。

## 当前状态

离线签名工具与操作规程已就绪，但尚未生成或上板部署正式生产密钥。[OTA 发布就绪记录](ota-release-readiness.md)中的生产信任根门禁保持开放，直至实机运行生产签名 Recovery 与主应用、通过回读校验，并完成一次离线主机签署的 Rodak OTA 升级。
