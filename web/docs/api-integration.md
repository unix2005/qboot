# 网关与权限接入

## 网关路径

开发环境由 `vite.config.ts` 将 `/api` 代理到 `VITE_DEV_PROXY_TARGET`（默认 `http://192.168.19.22:8080`）；生产与开发同源。

| 模块 | 后端服务 | 网关前缀 | 说明 |
|---|---|---|---|
| 权限 | auth_service (8087) | `/api/auth/` | 角色、权限点、用户权限聚合 |
| 字典 | dict_service (8085) | `/api/dict/` | 字典查询与批量操作 |
| 机构 | org_service (8086) | `/api/org/` | 机构 CRUD |
| 组织机构树 | org_tree_service (8088) | `/api/orgTree/` | nginx rewrite 到 `/org-tree` |

返回格式：qboot 服务统一 `{ "code": 0, "data": ... }`，`src/services/http.ts` 统一解包并在非 0 时抛错。

## 按钮权限码

登录后调用 `GET /auth/user-permission?userCode=<userCode>`，返回 `roles`、`permissions`、`funcs`、`dataPermissions`；`usePermissionStore` 加载后通过 `v-perm` 指令控制按钮显隐：

```vue
<n-button v-perm="'AUTH_DATA_PERM_DELETE'">删除数据权限</n-button>
<n-button v-perm="['AUTH_ROLE_ADD', 'AUTH_PERM_ADD']">新增</n-button>
```

五类按钮后缀：`*_SEARCH`（查询）、`*_ADD`（新增）、`*_UPDATE`（修改）、`*_DELETE`（软删除）、`*_PURGE`（后续模块硬删除）。当前系统管理员 `qiaoshui` 已入库 61 条权限码（`S_FUNC` / `S_PERMISSION` 各 61 条）。

## 安全边界

- 前端 `v-perm` 与路由守卫**只做体验层控制**，不能防止绕过前端直接调接口。
- **上线前必须在后端对每个接口做服务端鉴权**，尤其是 `_PURGE` 硬删除，并写 `W_OPER_LOG` 审计日志。目前 `auth_service` 尚无强制鉴权。
- 凭证走 `HttpOnly; Secure; SameSite=Strict` Cookie；`http.ts` 采用 `withCredentials: true` + `X-XSRF-TOKEN` 双重提交，不在 `localStorage` 存 Token。
- Nginx 需配置 CSP（禁止 `unsafe-inline` 脚本）、`X-Content-Type-Options: nosniff`、`X-Frame-Options: DENY`、`Referrer-Policy`、HSTS。
