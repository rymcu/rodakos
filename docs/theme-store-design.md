# 主题商店设计

> 语言：**简体中文** | [English](en/theme-store-design.md)

状态：Phase 1 已在源码实现并通过宿主测试；Phase 2 与 Phase 3 为架构提案。本设计建立在 [设备外观资源定制](appearance-customization.md) 的签名外观包流水线之上，阅读本文前请先参阅该文档。

目标：提供独立的 **主题（Themes）** 应用，用于查看当前外观状态、切换本地配色预设，并在后续阶段浏览与安装服务端托管商店中的主题。所有从商店安装的主题仍走既有按设备签名的外观部署流水线——商店仅补充目录发现与设备端发起的安装请求入口，不引入第二套信任根或独立下载通道。

## 非目标

- 第三方发布者生态：设备仅固定单把发布端公钥，商店内全部条目均由该密钥签名。
- 付费购买、用户账号、评分或下载量统计。
- 离线历史主题自由切换：切回另一套外观包仍须由服务端签发一次新的单设备部署。
- 在外观包内携带字体、脚本或可执行代码：设备端不解析外部字体，也不运行脚本引擎。
- 放宽实体触控信任确认门禁：发布端公钥信任页迁入主题应用后保留完全一致的实体触摸硬校验。

## 现状基线

| 领域 | 当前状态（`main` 分支 Phase 1） | 源码与位置 |
| --- | --- | --- |
| 设置页入口 | 设置主页提供 **主题** 入口行（由 `RODAKOS_SETTINGS_THEMES` 门控），点击打开主题应用 | `rodakos_modules/rodakos_apps/apps/settings/settings_main_page.cc` |
| 预设主色表 | 统一收敛于 `rodakos_theme_preset_primary()` 与 `SelectLocalThemePreset()` | `rodakos_modules/rodakos_ui/phone_ui/theme_presets.h`、`rodakos_modules/rodakos_ui/phone_ui/theme_presets.cc`、`rodakos_modules/rodakos_ui/phone_ui/rodakos_theme.cc` |
| 外观包主题 | `rodak-appearance-v1` 携带一个预设名加一个主色，设备仅接受四套内置预设名 | `rodakos_modules/rodak_appearance/rodak_appearance.cc`（`IsAppearancePreset`） |
| 壁纸加载 | 仅从已验签外观包读取，在开机启动阶段应用 | `main/main.cc`（`SetWallpaper`） |
| 状态快照 | `AppearanceService` 向影子上报状态与进度，并向主题应用暴露无阻塞 `GetStatusSnapshot()` | `rodakos_modules/rodakos_ui/phone_os/appearance_service.cc`、`components/rodakos_cloud/phone_os/appearance_status.h` |
| 发布端信任 | 由设置应用迁入主题应用二级页面，维持仅限实体触摸授权规则 | `rodakos_modules/rodakos_apps/apps/themes/themes_app.cc` |
| Stage A 裁剪 | `appearance` 在 `rodakos_ui` 中与轻量 `ui` 解耦；仅当 `RODAKOS_APP_HAS_APPEARANCE=1` 时编译主题应用与设置入口 | `rodakos_modules/rodakos_ui/CMakeLists.txt`、`rodakos_modules/rodakos_apps/apps/app_features.h` |
| 服务端数据分层 | `appearance_releases` 独立于具体设备；`appearance_deployments` 按单设备签名并分配递增修订号 | 服务端外观目录与单设备部署表 |
| SD 卡槽位布局 | `/rodakos/appearance/` 下维护 `a` / `b` 双槽位（分别承载当前生效与待重启/上一版） | `/rodakos/appearance/` |

服务端将“发布版本（release）”与“单设备部署（deployment）”解耦，使商店直接复用既有 `createDeployment` 通路：上架条目指向某个不可变发布版本，设备请求安装时由服务端为其签发单设备部署，签名校验、修订号递增、旧任务取代以及设备端下载/试运行/开机确认流程均零改动复用。

## 核心决策

1. **独立内置应用（ID `themes`）**：集中管理本地配色预设、外观包状态与发布端信任页；设置应用移除原有的四色块卡片与“外观定制与信任”二级页，改为一行跳转入口；桌面通过注册表对账自动将新应用追加至布局末尾，无需迁移脚本。
2. **单一官方发布源**：商店列表仅展示已上架的服务端外观版本；未上架版本仍可由桌面管理端定向推送，但设备无法从商店自助安装。
3. **设备请求安装、服务端分配部署**：设备绝不自行指定修订号；安装接口直接返回与 MQTT 期望影子完全同构的五字段对象并送入 `ApplyDesiredJson`；随后到达的同修订号 MQTT 推送因 `revision == latest_revision_` 自动幂等跳过。
4. **商店强制要求固定证书 HTTPS 传输**：商品目录 JSON 与缩略图本身不单独签名，依靠固定证书的受信 HTTPS 源认证，因此未固定证书的旧版明文 HTTP 模式下隐藏商店标签页。
5. **安装动作不等同于信任授予**：发布端公钥已预先固定且每个外观包仍逐包验签，因此允许在远程控制会话中浏览与点击安装；唯独“确认信任发布端公钥”严格维持实体手指触摸门禁。
6. **配色遵循后操作优先**：选择本地预设立即覆盖外观包配色；采纳更新一代外观部署则自动清除该本地覆盖。
7. **正式采纳仍锚定在开机阶段**：Phase 3 的“立即预览”仅在 RAM 中临时生效，不绕过开机试运行与启动确认。

## 演进阶段

| 阶段 | 范围 | 涉及侧 | 持久化格式变更 | 前置依赖 |
| --- | --- | --- | --- | --- |
| 1. 主题应用 | 当前外观摘要、四色预设切换、包状态轮询、发布端信任页 | RodakOS | 无 | — |
| 2. 商店最小闭环 | 商品目录、缩略图缓存、发起安装、恢复内置外观 | RodakOS + 服务端 | SD 卡可丢弃缩略图缓存 | 受信 HTTPS 路由；默认开启前补齐 [#29](https://github.com/rymcu/rodakos/issues/29) 外观掉电矩阵行 |
| 3. Theme v2 | 全量色彩令牌、RAM 实时预览、按内容寻址外观包复用库 | RodakOS + 服务端 | `rodak-appearance-v2`、SD 包复用库 | Phase 2 真机验收闭环 |

### 优先级覆盖关系

| 用户操作 | 界面配色 | 壁纸与开机动画 | 持久化落点 |
| --- | --- | --- | --- |
| 在主题应用中点选预设 | 立即切换 | 保持不变 | 写入 NVS `appearance/state` 本地覆盖位 |
| 从商店安装主题 | 下次开机生效（Phase 3 支持实时预览） | 下次开机生效 | 生成新部署；正式采纳后清除本地覆盖位 |
| 恢复内置默认外观 | 下次开机切回内置深色 | 下次开机移除自定义资源 | 签发内置模式部署并清除本地覆盖位 |
| 从桌面管理端推送外观 | 同商店安装 | 同商店安装 | 同商店安装 |

## Phase 1：主题应用

状态：已于 2026-10-16 在源码实现并通过宿主全量验证（见 [Phase 1 验证](#phase-1-验证)）。

### 固件侧改动

- `rodakos_modules/rodakos_apps/apps/themes/` 实现 `ThemesApp`，由 `RegisterThemesApp` 注册（在 `rodakos_modules/rodakos_apps/apps/built_in_apps.cc` 中受 `RODAKOS_APP_THEMES` 门控），ID 为 `themes`、类别 `kSystem`、色调 `kWarm`，支持别名 `theme`、`appearance`、`wallpaper`、`主题`、`外观`、`壁纸`。
- `tools/generate_icon_fonts.py` 生成的 20 px 与 30 px 图标字库均内置 `ICON_PALETTE`（`ion:color-palette-outline`，见[图标字形体系](icon-visual-refresh.md#图标字形体系)）。
- `AppearanceService::GetStatusSnapshot()` 在服务互斥锁内纯内存拷贝返回 `AppearanceStatusSnapshot`（`components/rodakos_cloud/phone_os/appearance_status.h`：状态、进度、错误码、回退原因、当前与待生效修订号、是否启用本地配色覆盖、是否已固定发布端公钥），零 NVS 与 SD I/O。
- `rodakos_modules/rodakos_ui/phone_ui/theme_presets.h` 与 `rodakos_modules/rodakos_ui/phone_ui/theme_presets.cc` 统一管理四套预设主色与 `SelectLocalThemePreset()`（先持久化 `SetLocalTheme`，成功后再更新运行期主题并异步触发 `RefreshTheme`；保存失败不污染当前运行期主题）。
- 设置主页改为单行 **主题** 入口（受 `RODAKOS_SETTINGS_THEMES` 门控）；发布端公钥信任确认迁为 `ThemesApp` 内部二级页：按下时仅当 `PhoneUi::IsPhysicalInput()` 为真才记录当前展示的 `keyId`，抬起点击时仅当该 `keyId` 仍未变化才批准信任，彻底拦截远程指针、串口命令或合成事件。

### 界面布局（320 × 240）

```text
┌──────────────────────────────────────┐
│ ←            主题                 ⌂ │  顶栏
├──────────────────────────────────────┤
│ ┌─────────┐ 配色：本地 / 外观包      │  112 × 84 缩略预览窗
│ │ preview │ 外观包 r4 → r5 / 内置外观 │  修订号状态
│ └─────────┘ 重启后生效                │  状态提示（最多两行）
│ 🎨 配色         [L] [D] [B] [G]      │  四套预设色块
│ 🔒 发布端：已信任                  > │  进入发布端信任二级页
└──────────────────────────────────────┘
```

缩略预览窗通过 `LV_IMAGE_ALIGN_STRETCH` 直接缩放复用 `PhoneUi` 共享壁纸描述符，零额外像素分配，并在上方叠加绘制当前主题配色的迷你状态栏、三枚语义图标色块、主按钮与示例文字。启用本地预设时对应色块外圈绘制 `text_primary` 选中环；使用外观包配色时不显示选中环。

信任二级页展示引导说明、分两组四段排布的 32 位十六进制公钥指纹、信任状态、错误提示以及“读取/刷新”与“指纹一致，确认信任”按钮；顶栏返回与系统返回均先退回主题主页，再次返回才回到桌面（或从设置进入时退回设置），主题重建期间保持当前所在子页不跳变。

### 状态文案映射

| `status` | 界面显示文案 |
| --- | --- |
| `idle`、`applied` | 已生效 |
| `awaiting_trust` | 需要确认发布端 |
| `waiting_device` | 等待下载（待重试时显示“等待重试：`error`”） |
| `deferred_busy` | 设备忙，稍后下载 |
| `downloading` | 下载中 N% |
| `pending_reboot` | 重启后生效（主色高亮） |
| `failed` | 失败：`error`（告警色） |
| `fallback` | 已回退：`fallbackReason`（告警色） |
| `superseded` | 已被新版本取代 |

页面可见期间每 750 ms 轮询一次内存快照；`OnPause` 暂停定时器并隐藏根节点，`OnResume` 立即刷新。

### Phase 1 验证

宿主套件 `tests/themes_ui` 链接真实生产 `ThemesApp`、`theme_presets`、`PhoneUi`、主题组件与三套生产字库（Montserrat、Ionicons、普惠体）在 LVGL 9.3 上执行 20 项用例，完整覆盖全部状态文案、预设切换、保存失败回滚、浅色主题重建、选中环渲染、最长错误码不越界、暂停/恢复轮询，以及信任二级页对远程指针、合成点击与按下期间密钥突变的硬拦截。真机桌面排布、GT911 实体触摸授权与真实下载进度展示留待真机联调核验。

## Phase 2：商店最小闭环

### 服务端目录表结构

通过独立上架元数据表将商店展示信息与不可变外观发布包解耦：

```sql
CREATE TABLE appearance_store_listings (
  id TEXT PRIMARY KEY,              -- lst_<uuid>
  release_id TEXT NOT NULL UNIQUE,
  title TEXT NOT NULL,
  author TEXT NOT NULL,
  summary TEXT NOT NULL,
  product_key TEXT NOT NULL,        -- rymcu-bigsmart
  schema_version INTEGER NOT NULL,
  thumbnail_sha256 TEXT NOT NULL,
  sort_order INTEGER NOT NULL,
  listed INTEGER NOT NULL,
  created_at TEXT NOT NULL,
  updated_at TEXT NOT NULL,
  FOREIGN KEY (release_id) REFERENCES appearance_releases(id)
);
```

管理端上架版本时，由服务端画布编译器将壁纸与配色条合成为 `192 × 144` 基线（Baseline）JPEG 缩略图（校验体积上限与非渐进式编码），并校验 `title`、`author`、`summary` 字符均落在设备已发布字库子集内。

### 设备端 HTTP 接口

所有接口复用既有设备令牌鉴权、`{ code, message, data }` 响应信封与固定证书 HTTPS 源，禁止重定向：

**`GET /api/v1/aiot/appearance/store/listings?cursor=<opaque>&limit=<1..8>`**

按设备产品标识与上报能力（`schemaVersion`、`maxPackageBytes`、`maxUnits`、`maxDurationMs`）过滤已上架条目，整页响应严格控制在设备 8 KiB JSON 预算以内：

```json
{
  "items": [
    {
      "listingId": "lst_…",
      "releaseId": "…",
      "title": "Ocean",
      "author": "RYMCU",
      "summary": "深海蓝配色与波纹开机动画",
      "packageSize": 312345,
      "schemaVersion": 1,
      "thumbnailSha256": "…",
      "updatedAt": "2026-10-16T08:00:00Z"
    }
  ],
  "nextCursor": "…"
}
```

设备端限制 `title` 与 `author` 各不超过 32 个码点、`summary` 不超过 120 个码点，并拒绝非法 UTF-8 与未知字段。

**`GET /api/v1/aiot/appearance/store/listings/:listingId/thumbnail`**

返回不超过 24 KiB 的 `192 × 144` 基线 JPEG（`esp_new_jpeg` 不支持渐进式 JPEG）；设备流式写入 SD 缓存并在解码前校验 `thumbnailSha256`，哈希不匹配立即删除。

**`POST /api/v1/aiot/appearance/store/installs`**

```json
{ "releaseId": "…" }
```

或传入 `{ "mode": "builtin" }` 恢复内置默认外观。服务端校验该版本已对当前产品上架、满足设备能力约束，若最新非终态部署已指向同一版本则直接幂等返回原部署（不消耗修订号），否则调用 `createDeployment` 签名并写入期望影子（单设备每 10 秒限流 1 次新部署，超限返回 `429`）。响应 `data` 直接返回五字段期望对象供设备送入 `AppearanceService::ApplyDesiredJson`。

### 设备端客户端与布局

- `ThemeStoreService` 位于 `rodakos_modules/rodakos_ui/phone_os/`（受 Stage A `appearance` 特性门控），经 `PhoneServices`（`rodakos_modules/rodakos_ui/phone_os/phone_services.h`）暴露，持有单个有界工作线程，在 `AppearanceService::IsBusy()` 或 OTA、语音、录音、屏幕/相机推流活跃期间主动避让。
- 缩略图缓存位于 `/rodakos/appearance/store-cache/<listingId>.jpg`（上限 64 个文件且不超过 1 MiB，按最旧修改时间淘汰），纯属可丢弃显示缓存，不充当信任凭据。
- 商店网格采用 `3 列 × 2 行` 的 `96 × 72` 缩略图卡片，仅当前可见页驻留解码图像；详情页展示 `192 × 144` 大图、作者、简介、包体积与单状态操作键（安装 / 下载中 N% / 重启后生效 / 使用中）。

## Phase 3：Theme v2 与外观包复用

### `rodak-appearance-v2` Schema

将 `theme` 对象从单一“预设名 + 主色”扩展为完整色彩令牌集：`base`（`dark` 或 `light`）加 `rodakos_theme_t` 全部 24 位 RGB 字段与 `iconPalette[8]`。服务端在编译期强制校验 `textPrimary` 相对 `bgPrimary` 与 `bgSecondary` 对比度 `>= 4.5:1`，设备端仅做边界校验并经 `rodakos_theme_set_custom` 应用。支持 v2 的固件上报 `capabilities.schemaVersion: 2` 并向下兼容 v1；若 OTA 回滚至旧版 v1 固件，槽位中的 v2 包因版本号校验失败自动走既有回退路径切回上一可用包或内置主题。

### 实时预览

v2 外观包到达 `pending_reboot` 后，主题应用提供“立即预览”按钮：按开机同等标准重验 SD 卡待生效包的 SHA-256，先释放当前壁纸再解码新壁纸（153,600 B，峰值始终不超过单张壁纸），随后应用新色彩令牌并触发 `RefreshTheme`。预览仅修改 RAM，持久化状态保持 `pending_reboot`，正式采纳仍经下次开机试运行确认，开机动画亦在下次开机时展示。

### 按内容寻址包复用

在 `/rodakos/appearance/library/<packageSha256>.rap` 维护最多 8 个包（上限 4 MiB）的内容寻址库：切换历史主题仍由服务端签发新部署，但当本地库中已有匹配签名 `packageSha256` 与字节长度的包文件时直接跳过网络下载，`a` / `b` 槽位改为引用库文件（需在默认启用前单独补齐 SD 掉电测试行）。

## 资源预算

| 资源项 | 预算上限 |
| --- | --- |
| 商品列表单页 JSON | 每页 `<= 8 KiB`、`<= 8` 条，复用既有私有 JSON 限额 |
| 缩略图单文件传输 | `<= 24 KiB` 基线 JPEG，经 4 KiB 缓冲流式写卡 |
| 网格页常驻解码缩略图 | `6 × 96 × 72 × 2 = 82,944 B` PSRAM（仅限当前可见页） |
| 详情页预览图 | `192 × 144 × 2 = 55,296 B` PSRAM（打开详情前先释放网格缩略图） |
| SD 卡缩略图缓存 | `<= 64` 个文件且总计 `<= 1 MiB` |
| Phase 3 实时壁纸预览 | 单张壁纸 `153,600 B`（先释放旧图再解码新图） |
| Phase 3 外观包复用库 | `<= 8` 个包且总计 `<= 4 MiB` |

上述指标为应用层有界配额，并发安全通过忙碌避让门禁（相机或语音活跃时暂停商店请求）保障。

## 安全约束

- 外观包、清单与修订号防回滚完全沿用既有 RSA-2048 / SHA-256 验签体系，不新增密钥或签名格式。
- 商品目录与缩略图仅从固定证书的受信 HTTPS 源拉取，解码前强制校验 SHA-256、字节上限与基线 JPEG 头。
- 安装接口仅受理已上架版本并按单设备 10 秒限流；即使单台设备凭据泄露，攻击面也仅限于给该台设备安装官方已上架主题。
- 远程控制可浏览与安装主题，但绝不能批准发布端公钥信任。

## 验证方案

宿主侧：

- `tests/appearance`：覆盖全状态快照字段、安装返回与重复 MQTT 期望幂等衔接、目录 JSON 边界（非法 UTF-8、未知键、超限页）、缩略图哈希不匹配清理与缓存淘汰。
- `tests/themes_ui`：覆盖状态文案、预设刷新、请求在途切页离开以及网格缩略图驻留释放。
- 服务端单测与集成测试：覆盖按产品与能力过滤、未上架拦截、幂等重试、10 秒限流、旧部署取代与恢复内置外观。

真机侧：

- 有卡与无卡状态下的浏览、安装与重启生效全流程。
- 摄像头推流期间发起安装（进入 `deferred_busy`，停流后自动续传）。
- 远程控制下浏览与安装，并核验信任页继续拒绝远控点击。
- 下载、槽位重命名与 NVS 提交期间的随机掉电测试（并入 [#29](https://github.com/rymcu/rodakos/issues/29) 矩阵）。

## 开放问题

- 是否在 `pending_reboot` 状态下提供“立即重启”快捷按钮（若提供，必须复用与 OTA 相同的忙碌门禁，防止打断正在进行的录音、语音对话或 OTA 写盘）。
- 是否需要向管理端统计各主题当前激活设备数（若需要，设备上报影子需新增 `activeReleaseId` 字段）。
