# 高德地图接入

组件：`src/components/amap/AmapView.vue`，使用 `@amap/amap-jsapi-loader` 动态加载 JS API 2.0，避免硬编码 `<script>`。

## 配置步骤

1. 在高德开放平台创建 **Web 端（JS API）** 应用，获取 Key；务必配置**域名白名单**（开发 `127.0.0.1`、生产实际域名）。
2. 复制 `.env.example` 为 `.env.local`，填写：

```env
VITE_AMAP_KEY=你的Web端Key
VITE_AMAP_SECURITY_CODE=你的安全密钥
```

3. 组件在加载前设置 `window._AMapSecurityConfig = { securityJsCode }`，按需加载 `AMap.Scale`、`AMap.ToolBar`、`AMap.InfoWindow`；`onBeforeUnmount` 调用 `map.destroy()` 释放资源。

## 安全注意

- **绝不能把服务端 Key 或 Private Key 放进 `VITE_*`**：所有 `VITE_*` 变量会被打进前端产物。
- Web 端 Key 与安全密钥都会出现在网络请求/前端代码中，唯一有效防护是高德控制台的**域名白名单 + Key 类型隔离 + 配额限制**。
- 未配置 Key 时组件展示友好提示，不阻塞其他页面。

## 与 Liquid Glass 配合

地图页把高德地图作为色彩丰富的背景，`GlassToolbar` 作悬浮工具栏；避免在地图 canvas 上叠多层 `backdrop-filter`，以保证帧率。需要边缘折射时仅对单个悬浮信息卡开启 `refract`。
