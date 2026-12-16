# org-tree-service（组织机构树服务）

只读组织机构树 HTTP 服务。数据源为 `v_service/vehicle_v4/vehicle_v4.sql` 的 `S_ORG_INFO`，**只取三列**：

| 列 | 类型 | 说明 |
| --- | --- | --- |
| `ORG_ID` | NUMBER(18) | 机构 ID（JSON 中为 int64） |
| `ORG_SHORT_NAME` | VARCHAR2(128) | 机构短名 |
| `PARENT_ORG_ID` | NUMBER(18) | 父机构 ID，`0` 表示根节点 |

行为约定：
- 仅查询 `DELETE_FLAG = 0` 的有效记录，无任何写接口；
- 全量读入后在内存组装森林：父不存在 / 父为 0 / 自引用均视为根；
- 组装前按父指针切断环，避免脏数据导致树成环；
- 中文名称按 UTF-8 原样输出，不做 `\uXXXX` 转义。

## 接口

统一响应包裹：`{"code":0,"data":...}`（`code != 0` 时附带 `msg`）。

| 方法 | 路径 | 说明 |
| --- | --- | --- |
| GET | `/health` | 健康检查，`{"status":"up"}` |
| GET | `/org-tree` | 完整森林。每项 `{orgId,orgShortName,parentOrgId,children:[...]}` |
| GET | `/org-tree/:id` | 以 `id` 为根的子树；不存在返回 404 |
| GET | `/org-tree/:id/ancestors` | 祖先链（根 → 父，不含自身），数组顺序根在前 |
| GET | `/org-tree/flat?offset=0&size=200` | 三列扁平分页列表；`size` 范围 1..2000，含 `total/offset/size/items` |

示例：

```sh
curl 'http://127.0.0.1:8088/org-tree'
curl 'http://127.0.0.1:8088/org-tree/7'                 # id=7 的子树
curl 'http://127.0.0.1:8088/org-tree/70/ancestors'      # 70 的祖先链
curl 'http://127.0.0.1:8088/org-tree/flat?offset=0&size=20'
```

## 构建与运行

```sh
export QBOOT_LIB=/home/qiao/work/qboot/qboot/.install
sh scripts/build.sh

Q_SERVER_PORT=8088 \
ORACLE_CLIENT_LIB_DIR=/opt/oracle/instantclient_21_11 \
sh scripts/run.sh
```

`scripts/build.sh` 通过 `find_package(qboot)` 链接 `qboot::q_mapper`、`qboot::q_db_oracle`、`qboot::q_crypto`、`qboot::q_http` 等，无需 UUID 模块（只读服务不生成主键）。

## 配置与安全

- 配置文件 `conf/org_tree_service.ini`，所有项可用 `Q_<SEC>_<KEY>` 环境变量覆盖（如 `Q_SERVER_PORT`）。
- 数据库密码**禁止明文写入文件**。支持三种来源：
  1. `Q_DB_PASSWORD` / `Q_DB_PASSWORD_FILE` 注入明文；
  2. `[db] password_file` 指向的 secret 文件中放明文或 `enc:v1:` 密文；
  3. `[db] password` 直接放 `enc:v1:` 密文（用 `q_crypto_tool` 生成）。
- 解密密钥用 `Q_DB_PASSWORD_KEY` / `Q_DB_PASSWORD_KEY_FILE` 或 `[db] password_key_file` 注入。
- 本地开发复用 `dict_service/conf/db_pass`（同一 Oracle 账号），生产必须改为本服务专属、权限 0600 的 secret。
- `deploy/org_tree_service.service` 为 systemd 单元示例，密码/密钥应由 secret manager 注入，端口默认 8088。

## 网关注册

`[consul] enable` 默认 `0`。设为 `1` 时注册到 Consul（tags 固定为 `v1` / `org`）；注册失败仅记录告警，服务继续本地运行。生产环境的 `Q_CONSUL_HOST` 应设为对外可达地址，而非 `127.0.0.1`。

> 说明：本仓库未在 nginx / consul-template 中新增本服务的路由映射；网关接入需按实际部署环境自行配置。
