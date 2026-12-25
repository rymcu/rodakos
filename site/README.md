# RodakOS 官网落地页、双语手册与协议实验室（`site/`）

> [English](../docs/en/site.md)

站点使用 Nuxt 4、Nuxt UI 4、Nuxt Content v3 和 Tailwind CSS 4 生成纯静态页面。首页提供中英文固件配置对比与 BigSmart 触控交互演示。中文开发手册位于 `/docs/`，英文开发手册位于 `/en/docs/`，协议交互实验室位于 `/protocols/`。

## 目录隔离说明

`site/` 拥有独立的 `pnpm-workspace.yaml` 与 `pnpm-lock.yaml`，与根目录 ESP-IDF 固件工程隔离。站点使用 Node.js 原生 `node:sqlite` 驱动 `@nuxt/content` 双语集合（`docsZh` 与 `docsEn`），并关闭外部字体 CDN 以支持离线构建。

## 常用命令

使用 Node.js 24 和 pnpm 12。在仓库根目录运行 `python -I tools/build_site_data.py` 可按 `contracts/` 更新协议夹具数据。

```powershell
cd site
pnpm install           # 安装站点依赖
pnpm dev               # 启动本地开发服务器
pnpm typecheck         # TypeScript 类型检查
pnpm test:protocols    # 运行协议实验室逻辑单元测试
node --test tests/flowchart.test.mjs tests/bilingual-docs-guard.test.mjs
pnpm generate          # 生成纯静态站点（输出至 site/.output/public）
pnpm preview           # 本地预览静态构建产物（http://127.0.0.1:4174）
```

如需构建到 GitHub Pages 仓库子路径（例如 `/rodakos/`），先设置环境变量再执行生成：

```powershell
$env:NUXT_APP_BASE_URL="/rodakos/"
pnpm generate
```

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
