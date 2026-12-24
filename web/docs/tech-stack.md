# 技术选型与版本基线

目标：企业应用中后台，性能高、视觉精致、安全风险低。

## 核心栈（2026-12 核实）

| 层次 | 选型 | 版本 | 说明 |
|---|---|---|---|
| 运行时 | Vue | 3.5.48 | 3.6 Vapor 仍为 RC，生产留在 3.5.x |
| 语言 | TypeScript | ~7.1.2 | `strict: true`，`vue-tsc` 3.4.4 做 SFC 类型检查 |
| 构建 | Vite + @vitejs/plugin-vue | 8.4.6 / 6.1.2 | Rolldown 统一打包；`sourcemap: false` |
| 路由 | Vue Router | 5.7.6 | 全部页面动态 `import()`；全局前置守卫 |
| 客户端状态 | Pinia | 4.1.1 | ESM-only；仅存非敏感 UI/会话展示态 |
| 服务端状态 | @tanstack/vue-query | 5.108.9 | 请求缓存、去重、失效，替代手写请求 composable |
| UI 组件库 | Naive UI | 2.45.3 | 全 TS、主题可配、OSV 无已知安全公告；`unplugin-vue-components` 按需引入 |
| HTTP | axios | 1.23.0 | `withCredentials: true` + CSRF 双重提交 |
| 富文本清洗 | DOMPurify | 3.5.2 | 禁止直接 `v-html`；ESLint `vue/no-v-html: error` |
| 工具集 | @vueuse/core | 15.1.0 | 常用组合式函数 |
| 地图 | @amap/amap-jsapi-loader | 1.0.1 | 动态加载高德 JS API 2.0 |
| 测试 | Vitest + @vue/test-utils + Playwright | 5.1.2 / 2.6.0 | 单元与 E2E |
| 包管理 | pnpm | >= 12.10.0 | 锁定 lockfile，CI 使用 `--ignore-scripts` |

## 环境要求

- Node.js `>=24.12.0`（`.nvmrc` = `24`；22.19.0 可运行但 22 安全维护仅到 2027-04）
- `packageManager: pnpm@12.30.1`（避免 12.10.0 之前的 CVE-2026-145650）

## 依赖审计

`pnpm audit` 当前为 0 高危 / 0 严重，3 条中危均来自开发依赖 `@vue/test-utils > js-beautify` 的 `glob` / `minimatch` 传递依赖，不进入生产产物；后续升级 `js-beautify` 或加 `pnpm.overrides` 收敛。生产依赖无已知漏洞。

## 常用命令

```bash
pnpm install
pnpm dev
pnpm typecheck
pnpm lint
pnpm build
pnpm analyze     # 生成 dist/stats.html 包体分析
```

## 性能约束

- 组件按需导入，禁止全量 `app.use(NaiveUI)`。
- 页面级路由懒加载，大组件 `defineAsyncComponent`。
- 大表格走后端分页 + 虚拟滚动；`v-for` 不用 `index` 作 `key`。
- `vite.config.ts` 仅对 vue / query 做基础分包，Naive UI 交给 Rolldown 按组件自动拆包（按需引入后无超大 chunk 告警），生产关闭 sourcemap。
- 玻璃折射（Tier 2）默认关闭，仅对少量浮层显式开启 `refract`。
