# RodakOS 官网落地页、双语手册与协议实验室（`site/`）

> [English](../docs/en/site.md)

站点使用 Nuxt 4、Nuxt UI 4、Nuxt Content v3 和 Tailwind CSS 4 生成纯静态页面。首页提供中英文固件配置对比与 BigSmart 触控交互演示。中文开发手册位于 `/docs/`，英文开发手册位于 `/en/docs/`，协议交互实验室位于 `/protocols/`。

## 目录隔离说明

`site/` 拥有独立的 `pnpm-workspace.yaml` 与 `pnpm-lock.yaml`，通过 Node.js 原生 `node:sqlite` 驱动 `@nuxt/content` 双语集合（`docsZh` 与 `docsEn`）。站点直接引用仓库内 `tools/simulator/web/` 的播放器和示例，需保留完整仓库目录结构。预览与静态构建直接使用随仓库提供的 WASM、GLB 和本地字体，无需安装 ESP-IDF 或 Blender。

## 常用命令

使用 Node.js 24 和 pnpm 12。在仓库根目录运行 `python -I tools/build_site_data.py` 可按 `contracts/` 更新协议夹具数据。

```powershell
cd site
pnpm install           # 安装站点依赖
pnpm dev               # 启动本地开发服务器
pnpm typecheck         # TypeScript 类型检查
pnpm test:protocols    # 运行协议实验室逻辑单元测试
pnpm test:simulator    # 运行 16 个应用、录制回放和 3D 装配检查
pnpm pack:simulator    # 导出单文件 HTML，可直接双击离线运行
node --test tests/flowchart.test.mjs tests/bilingual-docs-guard.test.mjs
pnpm generate          # 生成纯静态站点（输出至 site/.output/public）
pnpm preview           # 本地预览静态构建产物（http://127.0.0.1:4174）
```

如需构建到 GitHub Pages 仓库子路径（例如 `/rodakos/`），先设置环境变量再执行生成：

```powershell
$env:NUXT_APP_BASE_URL="/rodakos/"
pnpm generate
```

## 更新 BigSmart 模拟器

首页 `/#bigsmart` 和独立页 `/simulator/` 共用 `site/app/components/landing/Enclosure3DViewer.vue`。直接触控屏幕即可操作 LVGL，点击「开盖」可查看内部硬件。进入「录制与重放」后，选择「拍照示例」可重放完整操作并导出 Blender ZIP。

改动应用或 LVGL 后，在仓库根目录运行 `.\tools\simulator\build.ps1 -Watch` 监听重建，或运行 `python tools/simulator/build.py --check` 校验当前快照。发布检查会核对源码、WASM 和装配文件。构建工具链、模型导出和宣传片重放步骤见[模拟器文档](../tools/simulator/README.md)。

## 内容与结构

- `site/content.config.ts`：声明 `docsZh`（`content/zh/docs/**` → `/docs`）与 `docsEn`（`content/en/docs/**` → `/en/docs`）两个页面集合
- `site/app/config/links.ts`：集中管理 GitHub 仓库、Rodak 发布页、BigSmart-Open 硬件仓与按语言切换的站内手册路由
- `site/app/pages/index.vue`：组合 `site/app/components/landing/` 落地页区块，文案存于 `site/app/data/landing-zh.ts` 与 `site/app/data/landing-en.ts`
- `site/app/components/docs/DocsArticleView.vue`：双语文档渲染视图，供 `/docs/[...slug]` 与 `/en/docs/[...slug]` 共用侧栏导航、全文检索与目录
- `site/content/zh/docs/` 与 `site/content/en/docs/`：1:1 配对的中英文开发手册（快速开始、系统架构、硬件与自定义外设、开放协议与进阶指南）
- `site/public/screenshots/`：由 LVGL 9.3 主机显存导出的 320×240 界面渲染图（3× 整数放大 WebP）
- `site/public/protocols/data/`：协议实验室（`site/app/pages/protocols/`）使用的静态夹具与测试公钥，由 `tools/build_site_data.py` 从 `contracts/` 生成

## 更新裁剪示例

首页的固件大小对比位于 `site/app/components/landing/HighlightsSection.vue`，双语文案位于 `site/app/data/landing-zh.ts` 与 `site/app/data/landing-en.ts`。占用率按单个应用分区计算，七个目标的镜像大小来自[同一次固件构建](https://github.com/rymcu/rodakos/actions/runs/49473463180/job/152299277843)。更新数据时请同步修改中文[功能裁剪与选板](content/zh/docs/2.architecture/3.feature-selection.md)、对应英文页面以及 `site/app/config/links.ts` 中的构建记录链接。
