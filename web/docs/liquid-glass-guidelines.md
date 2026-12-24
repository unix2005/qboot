# Liquid Glass 落地规范

依据 `@skill:liquid-glass-web`。核心认知：**Liquid Glass ≠ glassmorphism**。毛玻璃用 `blur()` 抹平背景；Liquid Glass 在边缘弯折背景、中心保持清晰可读。

## 档位选择

| 档位 | 实现 | 状态 |
|---|---|---|
| Tier 1（默认） | `assets/styles/glass-tokens.css` + `glass-core.css` 五层配方（染色 + `blur() saturate(160–180%)` + 镜面边 + 光泽 + 外阴影） | 已落地，全浏览器 |
| Tier 2（可选） | `src/composables/make_displacement_map.ts` + `useGlassRefraction`，仅 Chromium 经 UA 检测启用 `feDisplacementMap` | 已封装，默认关闭 |

组件通过 `GlassCard` 的 `refract` 属性按需开启 Tier 2；`GlassToolbar`、`GlassNav`、`GlassModal` 均为 Tier 1。

## 硬性规则

1. `saturate` 不可省，否则变成灰塑料板；保留 `-webkit-backdrop-filter` 兼容 Safari 9–17。
2. 折射只作用于边缘 bezel 带，**中心必须平坦**；滤镜必须 `color-interpolation-filters="sRGB"`。
3. 每个折射元素使用独立 filter id；位移图尺寸 = 元素尺寸，挂载/resize 时节流重算，禁止逐帧生成。
4. 禁止用 `@supports (backdrop-filter: url(#x))` 检测折射能力，必须运行时检测 Chromium。
5. 动画只动 `transform/opacity`，不动画 `backdrop-filter` 本身。
6. 玻璃只用于**浮于内容之上的功能层**（导航、工具栏、控件、弹层、信息卡）；表格/长文/表单主体使用 `.content-surface`，不叠玻璃、不玻璃叠玻璃。
7. 必须有丰富多色相背景（`base.css` 已提供多色径向渐变；地图页由高德地图充当背景）；对比度以最花背景校验。

## 无障碍降级

`glass-core.css` 已包含：`@supports not backdrop-filter`、`prefers-reduced-transparency`、`prefers-contrast: more`、`forced-colors: active`、`prefers-reduced-motion`。
