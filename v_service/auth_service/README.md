# auth-service

系统权限模块 HTTP 服务，基于 qboot 实现 RBAC：角色、权限点、角色-功能、角色-权限、数据权限、用户-角色、用户-数据权限。

表结构来自 `v_service/vehicle_v4/vehicle_v4.sql`，涉及 7 张表：

| 表 | 说明 | 主键 |
|---|---|---|
| `S_ROLE_INFO` | 角色 | ROLE_ID（UUID） |
| `S_PERMISSION` | 权限点（菜单/按钮/接口/操作） | PERM_ID（UUID） |
| `S_ROLE_FUNC` | 角色-功能关联 | ROLE_ID + FUNC_ID |
| `S_ROLE_PERMISSION` | 角色-权限关联 | ID_NO（UUID） |
| `S_DATA_PERMISSION` | 角色数据权限 | ID_NO（UUID） |
| `S_USER_ROLE` | 用户-角色关联 | ID_NO（UUID） |
| `S_USER_DATA_PERMISSION` | 用户数据权限 | ID_NO（UUID） |

约定：

- 全部表用 `DELETE_FLAG` 软删除（0 正常 / 1 删除），所有查询只认 `DELETE_FLAG = 0`；
- `VARCHAR2(36)` 主键由服务端调用 qboot 的 `q_uuid_v4()` 生成（见 `qboot/uuid/`），客户端不传 ID；
- `S_ROLE_FUNC.FUNC_ID` 为 `NUMBER(12)`，关联 `S_FUNC.FUNC_ID`。

## 目录结构

```
auth_service/
├── CMakeLists.txt
├── conf/
│   ├── auth_service.ini
│   └── auth_service.env.example
├── deploy/auth_service.service
├── mapper/Auth.xml
├── scripts/{build.sh,run.sh}
└── src/auth_service.c
```

## 编译与启动

```sh
export QBOOT_LIB=/home/qiao/work/qboot/qboot/.install
sh scripts/build.sh
sh scripts/run.sh
```

默认监听 `8087`，健康检查 `GET /health`。

数据库密码安全策略与 dict_service / org_service 一致：优先 `Q_DB_PASSWORD` / `Q_DB_PASSWORD_FILE` / `[db] password_file`（可 `enc:v1:` 密文），密钥从 `Q_DB_PASSWORD_KEY` / `Q_DB_PASSWORD_KEY_FILE` 注入。本地开发复用 dict_service 的加密密码与密钥文件；生产必须换成本服务专属 0600 secret。

## API

统一响应：

```json
{ "code": 0, "data": { ... }, "msg": "" }
```

`code=0` 成功；失败时 `code` 与 HTTP 状态码一致（400/404/500），`data=null`，`msg` 说明原因。

### 角色

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/auth/roles?roleCode=&roleName=&offset=&size=` | 分页查询角色 |
| GET | `/auth/role/:id` | 单条角色 |
| POST | `/auth/role` | 新建角色 |
| PUT | `/auth/role/:id` | 更新角色 |
| DELETE | `/auth/role/:id?modifyBy=` | 软删除角色 |

新建/更新字段：

| 字段 | 类型 | 必填 | 上限 |
|---|---|---|---|
| roleCode | string | 是 | 32 |
| roleName | string | 是 | 128 |
| roleDesc | string | 否 | 512 |
| roleSortNo | int | 否 | 0..99999999 |
| createBy / modifyBy | string | 是 | 32 |
| noteMsg | string | 否 | 512 |

```sh
curl -X POST http://127.0.0.1:8087/auth/role \
  -H 'Content-Type: application/json' \
  -d '{"roleCode":"admin","roleName":"系统管理员","createBy":"smoke"}'
# 201 {"code":0,"data":{"roleId":"<uuid>","affected":1}}
```

### 权限点

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/auth/perms?permType=&permCode=&permName=&parentId=&offset=&size=` | 分页查询，permType 1菜单/2按钮/3接口/4操作 |
| GET | `/auth/perm/children?parentId=` | 子节点；不传 parentId 取根节点 |
| GET | `/auth/perm/:id` | 单条权限 |
| POST | `/auth/perm` | 新建权限 |
| PUT | `/auth/perm/:id` | 更新权限 |
| DELETE | `/auth/perm/:id?modifyBy=` | 软删除权限 |

新建/更新字段：`permCode`(128,必填)、`permName`(128,必填)、`permType`(1..4,必填)、`parentId`(36,选)、`menuPath`/`compPath`/`iconPath`(256,选)、`sortOrder`(选)、`createBy`/`modifyBy`(32,必填)、`noteMsg`(选)。

### 角色-功能

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/auth/role-funcs?roleId=` | 角色的功能 ID 列表 |
| POST | `/auth/role-func` | 分配功能 `{roleId, funcId, createBy}` |
| DELETE | `/auth/role-func?roleId=&funcId=&modifyBy=` | 移除功能（软删除） |

### 关联表通用 CRUD

四张关联表形态一致，按归属字段查询、按 UUID 主键删除：

| 资源 | 列表 | 创建 | 单条 | 软删除 |
|---|---|---|---|---|
| 角色-权限 | GET `/auth/role-perms?roleId=` | POST `/auth/role-perm` | GET `/auth/role-perm/:id` | DELETE `/auth/role-perm/:id?modifyBy=` |
| 角色数据权限 | GET `/auth/data-perms?roleId=` | POST `/auth/data-perm` | GET `/auth/data-perm/:id` | DELETE `/auth/data-perm/:id?modifyBy=` |
| 用户-角色 | GET `/auth/user-roles?userCode=` | POST `/auth/user-role` | GET `/auth/user-role/:id` | DELETE `/auth/user-role/:id?modifyBy=` |
| 用户数据权限 | GET `/auth/user-data-perms?userCode=` | POST `/auth/user-data-perm` | GET `/auth/user-data-perm/:id` | DELETE `/auth/user-data-perm/:id?modifyBy=` |

创建字段：

- 角色-权限：`roleId`、`permId`、`createBy`、`noteMsg`
- 角色数据权限：`roleId`、`dataType`、`dataId`、`createBy`、`noteMsg`
- 用户-角色：`userCode`、`roleId`、`createBy`、`noteMsg`
- 用户数据权限：`userCode`、`dataType`、`dataId`、`createBy`、`noteMsg`

### 用户全量权限（核心聚合接口）

```
GET /auth/user-permission?userCode=U001
```

一次返回该用户的角色、权限点、功能 ID、数据权限（用户直接授予 + 角色继承，按 `DATA_TYPE+DATA_ID` 去重）：

```json
{
  "code": 0,
  "data": {
    "roles": [ { "role_id": "...", "role_code": "admin", "role_name": "系统管理员" } ],
    "permissions": [ { "perm_id": "...", "perm_code": "...", "perm_type": 1 } ],
    "funcs": [ { "func_id": 1001 } ],
    "dataPermissions": [ { "data_type": "ORG", "data_id": "1", "source": "ROLE" } ]
  }
}
```

## Consul 网关

`[consul] enable=1` 时注册到 `127.0.0.1:8500`，服务名 `auth-service`，tags `v1`/`auth`。注册失败只告警，本地访问不受影响。

网关映射示例（consul-template + nginx）：

```
location /api/auth/ {
    proxy_pass http://auth-service/auth/;
    proxy_set_header Host $host;
    proxy_set_header X-Real-IP $remote_addr;
}
```
