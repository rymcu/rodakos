---
name: rodakos-bilingual-docs
description: RodakOS 中英双语文档目录隔离、1:1 同步撰写、受控技术中文（ste-zh 文档规范 + 反直译词表）、受控技术英文（ASD-STE100）与公开仓协议边界规范。新增或修改 docs/、site/content/、README.md、TROUBLESHOOTING.md、components/*/README.md、tools/*/README.md、contracts/ 或撰写 GitHub Issue / PR 方案时加载。
---

# RodakOS 中英双语文档与受控语言规范

本技能规定 `rymcu/rodakos`（ESP-IDF 6.0.2、C++、LVGL 9.3、Board Manager、Stage A / Stage B 两级编译期裁剪、`PhoneApp` / `UserApp`、`rodak-aiot/v1`、`rodak-realtime-voice/v1`）仓库内所有工程文档、官网用户手册、协议契约及着陆页数据的**双语目录隔离**、**受控语言规则**与**公开仓源码边界**。完整禁用词表与双语固定术语见 [references/glossary-and-rules.md](references/glossary-and-rules.md)。

## 1. 双语目录隔离与路径规则

全仓（除上游第三方组件目录 `components/esp_board_manager/`、`components/cmake_utilities/`、`third_party/` 外）**不得**新增或保留任何 `*.en.md`、`*.zh.md`、`*_CN.md`、`*_EN.md` 语言后缀文件。中英文一律通过目录隔离：

| 文档分区 | 中文路径 | 英文路径 | 同步级别 |
| --- | --- | --- | --- |
| 仓库门面与排障指南 | `README.md`、`TROUBLESHOOTING.md` | `docs/en/README.md`、`docs/en/TROUBLESHOOTING.md` | **Tier 1 强制同步** |
| 官网与工具组件入口 | `site/README.md`、`components/rodakos_hal_boards/README.md`、`tools/configurator/README.md`、`tools/icon_preview/README.md` | `docs/en/site.md`、`docs/en/components/rodakos_hal_boards.md`、`docs/en/tools/configurator.md`、`docs/en/tools/icon_preview.md` | **Tier 1 强制同步** |
| 活跃固件架构、协议与子系统文档 | `docs/<name>.md`（全部 39 篇活跃文档） | `docs/en/<name>.md` | **Tier 1 强制同步**（清单见 `docs/bilingual-manifest.json`） |
| 官网用户手册与目录导航 | `site/content/zh/docs/<subpath>.md` + `.navigation.yml` | `site/content/en/docs/<subpath>.md` + `.navigation.yml` | **Tier 1 强制同步**（路由 `/docs/...` 与 `/en/docs/...`） |
| 官网着陆页数据 | `site/app/data/landing-zh.ts` | `site/app/data/landing-en.ts` | **Tier 1 强制同步** |
| 机器可读线级协议契约 | 无中文副本 | `contracts/README.md`、`contracts/rodak-aiot/v1/README.md`、`contracts/rodak-realtime-voice/v1/README.md` | **英文单语（`ASD-STE100` `en-strict`）** |
| 历史发版实测台账、归档、补丁与单测说明 | `docs/ota-release-readiness.md`、`docs/archive/**`、`patches/**`、`tests/**/README.md`、`.agents/**`、`.arch-gov/**`、`AGENTS.md`、`CLAUDE.md` | 无双语镜像 | **Tier 3 单语豁免** |

> **公开仓线级契约红线**：`rymcu/rodakos` 为公开仓库，桌面与自托管服务端 `rymcu/rodak` 为私有仓库。`contracts/**` 及全仓协议与工程文档只描述线级协议（Wire Behavior）与本仓固件实现，**不得**引用私有服务端源码路径（`*.ts`、`*.tsx`、`*.mts`、`*.vue`、`src/main/`、`src/shared/`、`src/renderer/`、`tests/main-integration/`）、私有仓库链接 `rymcu/rodak`（非 `rodakos` / `rodak-releases`）或私有编号 `rodak#<n>`。该红线由 `python -I tools/check_aiot_contract.py` 强制校验。

## 2. 同源事实、双语受控撰写流程

撰写或更新双语文档时，先核对当前固件源码事实，**不得逐句直译**：

1. **先定代码事实与章节骨架**：核对 `CMakeLists.txt`、`main/`、`components/`、`rodakos_modules/`、`products/`、`contracts/`、`tools/` 中的真实路径与符号。确定章节树（`# / ## / ###`）、代码块与表格结构。配对文档的 `h1Count`、`h2Count` 与围栏代码块数量（`codeFenceCount`）**必须**完全一致，并在 H1 下方提供互跳语言切换链接（如 `[English](en/<name>.md)` 与 `[简体中文](../<name>.md)`）。
2. **中文独立成文（`ste-zh` 文档模式 + 反直译硬门禁）**：
   - **零直译隐喻**：不得使用「产品北极星 / 核心验收北极星 / 北极星指标」「脉搏条」「逃生舱」「单一事实来源 / 唯一事实源」「护栏」「一等公民」「心智负担」「黄金路径 / 快乐路径」「赋能」「抓手」「颗粒度」「无缝切换 / 无缝衔接 / 无缝融合 / 无缝集成」「鲁棒」。
   - **零假「物理」修饰**：软件内存结构、状态槽位或代码层条件过滤，不得写「物理正交 / 物理槽位 / 物理屏蔽」（改写为「结构独立 / 独立槽位 / 代码层过滤」；「物理」仅用于真实硬件按键、I2C 总线、断电测试或 Flash 擦除）。
   - **零虚化动词（`zh-nominalized-verb` 基线为 `0`）**：不得写「对 X 进行修改 / 校验」「基于 X 进行 Y」「通过 X 的方式」，直接写「修改 / 校验 X」「按 X 校验」「用 X」。
   - **拆解长名词串与控制句长**：连续修饰名词不超过 3 个；步骤句 ≤ 30 字，描述句 ≤ 45 字；规范条款只用「**必须 / 不得 / 可以**」。
3. **英文独立成文（`ASD-STE100` 双模式）**：
   - **禁用分号 `;`（STE Rule 8.1）**：正文与列表项一律拆为以 `.` 结尾的独立短句，不得用 `;` 拼接分句。
   - **禁用口语短语动词（Rule 9.3）**：不得使用 `spin up / dive into / kick off / wire up / hook up / reach out / circle back / touch base`。
   - **禁用营销形容词**：不得使用 `seamless(ly) / robust(ly) / cutting-edge / effortless(ly) / blazing-fast / world-class / state-of-the-art / game-changing / out-of-the-box / first-class`。
   - **禁用冻结动作名词化（Rule 3.7）**：不得写 `perform an analysis / conduct a validation / carry out a check`，直接用行为动词 `analyze / validate / verify`。
   - **禁用列表尾悬垂连词**：列表项末尾不得残留 `, and` 或 `, or`。
   - **句长与同义词约束**：
     - `contracts/**/*.md`（`en-strict` 模式）：单句 **≤ 25 词**，且单篇文档内**禁止同义动词轮换**（如 `{check, verify, confirm, validate}` 只选一个动词贯彻全文）。
     - `docs/en/**`、`site/content/en/docs/**`、`site/app/data/landing-en.ts`（`en-flavored` 模式）：单句 **≤ 30 词**，优先主动语态。
   - **零未加引号的中文字符泄漏（`en-cjk-leak`）**：英文文档正文、标题与链接中严禁残留中文字符；仅在解释固件默认中文唤醒词或语音身份字面量时，允许使用引号或行内代码包裹的显式字面量（`"你好，小容"`、`"小容"`、`"你好达克"`、`"罗达克"`）。
   - **保留不确定性情态词**：原文中的 `may / might / could` 表达硬件时序或故障边界置信度，改写时不得擅自改为确定事实。
4. **链接同语种闭环与源码路径真实性**：
   - `docs/en/**` 内部相对链接必须留在 `docs/en/**` 并指向英文标题锚点；`site/content/en/docs/**` 内部路由必须指向 `/en/docs/...`（顶部语言切换链接除外）。
   - 任何 Markdown `[...](...)` 链接**不得**指向 `.gitignore` 忽略的生成目录（如 `build/`、`components/gen_bmgr_codes/`）；提及构建生成产物时只用行内代码反引号 `` `build/...` ``。
   - 正文与列表中的行内代码仓库路径必须真实存在于当前工作树；若提及 Architecture V2 已迁出的旧路径（如 `main/phone_os/...` 或禁止新增的 `main/board/`），同一行必须显式标明 `已退役 / 已移除 / 禁止新增 / 不存在` 或 `retired / removed / deleted / Do not add / no parallel`。

## 3. 提交前必跑自检命令

修改任何文档、官网手册、着陆页文案或协议契约后，必须执行以下命令并确认全部 `0` 违规通过：

```powershell
node scripts/check-doc-text.mjs <文件或目录路径...>
node --test site/tests/bilingual-docs-guard.test.mjs
python -I tools/check_aiot_contract.py
```
