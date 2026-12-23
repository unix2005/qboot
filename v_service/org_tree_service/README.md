# org_tree_service（组织机构树服务）

只读组织机构树 HTTP 服务。数据源为 `v_service/vehicle_v4/vehicle_v4.sql` 的 `S_ORG_INFO`，**只取三列**：

| 列 | 类型 | 说明 |
| --- | --- | --- |
| `ORG_ID` | NUMBER(18) | 机构 ID（JSON 中为 int64） |
| `ORG_SHORT_NAME` | VARCHAR2(128) | 机构短名 |
| `PARENT_ORG_ID` | NUMBER(18) | 父机构 ID，`0` 表示根节点 |

命名约定：服务名、二进制、配置环境文件、Consul 注册名、nginx upstream 统一用下划线 `org_tree_service`；HTTP 路由保留连字符 `/org-tree`，网关对外路径为 `/api/orgTree/`。

行为约定：
- 仅查询 `DELETE_FLAG = 0` 的有效记录，无任何写接口；
- 全量读入后在内存组装森林：父不存在 / 父为 0 / 自引用均视为根；
- 组装前按父指针切断环，避免脏数据导致树成环；
- 中文名称按 UTF-8 原样输出，不做 `\uXXXX` 转义。

## 接口

统一响应包裹：`{"code":0,"data":...}`（`code != 0` 时附带 `msg`）。

| 方法 | 路径 | 网关路径（8080） | 说明 |
| --- | --- | --- | --- |
| GET | `/health` | — | 健康检查，`{"status":"up"}` |
| GET | `/org-tree` | `/api/orgTree/` | 完整森林。每项 `{orgId,orgShortName,parentOrgId,children:[...]}` |
| GET | `/org-tree/:id` | `/api/orgTree/:id` | 以 `id` 为根的子树；不存在返回 404 |
| GET | `/org-tree/:id/ancestors` | `/api/orgTree/:id/ancestors` | 祖先链（根 → 父，不含自身），数组顺序根在前 |
| GET | `/org-tree/flat?offset=0&size=200` | `/api/orgTree/flat?offset=0&size=200` | 三列扁平分页列表；`size` 范围 1..2000，含 `total/offset/size/items` |

示例：

```sh
curl 'http://127.0.0.1:8088/org-tree'
curl 'http://127.0.0.1:8088/org-tree/7'                 # id=7 的子树
curl 'http://127.0.0.1:8088/org-tree/70/ancestors'      # 70 的祖先链
curl 'http://127.0.0.1:8088/org-tree/flat?offset=0&size=20'

# 经 nginx 网关（ consul-template 动态维护 upstream）
curl 'http://192.168.19.22:8080/api/orgTree/'
```

## 完整链路

```
org_tree_service(8088)
  │  [consul] enable=1, service=org_tree_service, tags=v1/org
  ▼
Consul agent(127.0.0.1:8500, dev)
  │  consul-template.hcl 监听 service "org_tree_service"
  ▼
nginx/conf/consul-template/org_tree_service.upstream.conf  (自动生成)
  │  nginx -s reload
  ▼
nginx(8080): include *.upstream.conf + *.router.conf
  │  location /api/orgTree/ → rewrite → /org-tree
  ▼
客户端 http://192.168.19.22:8080/api/orgTree/
```

关键文件（均在 `/home/qiao/web_dir/nginx/conf/consul-template/`）：

- `org_tree_service.ctmpl`：按 `service "org_tree_service"` 的健康实例生成 upstream；无实例时写 `server 127.0.0.1:1 down;` 保证 nginx 配置合法。
- `org_tree_service.upstream.conf`：consul-template 生成产物，当前为 `server 127.0.0.1:8088`。
- `org_tree_service.router.conf`：`location /api/orgTree/` 用两条 rewrite 把 `/api/orgTree/` 映射为 `/org-tree`、`/api/orgTree/xxx` 映射为 `/org-tree/xxx`，再 `proxy_pass http://org_tree_service;`。
- `consul-template.hcl`：包含 `dict-service` 与 `org_tree_service` 两个 template 块，产物变化时执行 `nginx -s reload`。
- `nginx.conf`：`http` 中 include `/home/qiao/web_dir/nginx/conf/consul-template/*.upstream.conf`，`server` 中 include `.../*.router.conf`。

启动顺序：**Consul → org_tree_service → consul-template → nginx**（详见 `docs/service-startup-guide.md`）。consul-template 依赖 Consul 读取健康实例；若服务未注册就启动它，会生成 `down` 占位，网关返回 502。

## 构建与运行

```sh
export QBOOT_LIB=/home/qiao/work/qboot/qboot/.install
sh /home/qiao/work/qboot/v_service/org_tree_service/scripts/build.sh

Q_SERVER_PORT=8088 \
ORACLE_CLIENT_LIB_DIR=/opt/oracle/instantclient_21_11 \
sh /home/qiao/work/qboot/v_service/org_tree_service/scripts/run.sh
```

`scripts/build.sh` 通过 `find_package(qboot)` 链接 `qboot::q_mapper`、`qboot::q_db_oracle`、`qboot::q_crypto`、`qboot::q_http` 等，无需 UUID 模块（只读服务不生成主键）。

## 配置与安全

- 配置文件 `conf/org_tree_service.ini`，`[server] name = org_tree_service`、`[consul] service = org_tree_service`、`enable = 1`；所有项可用 `Q_<SEC>_<KEY>` 环境变量覆盖（如 `Q_SERVER_PORT`）。
- 数据库密码**禁止明文写入文件**。支持三种来源：
  1. `Q_DB_PASSWORD` / `Q_DB_PASSWORD_FILE` 注入明文；
  2. `[db] password_file` 指向的 secret 文件中放明文或 `enc:v1:` 密文；
  3. `[db] password` 直接放 `enc:v1:` 密文（用 `q_crypto_tool` 生成）。
- 解密密钥用 `Q_DB_PASSWORD_KEY` / `Q_DB_PASSWORD_KEY_FILE` 或 `[db] password_key_file` 注入。
- 本地开发复用 `dict_service/conf/db_pass`（同一 Oracle 账号），生产必须改为本服务专属、权限 0600 的 secret。
- `deploy/org_tree_service.service` 为 systemd 单元示例，密码/密钥应由 secret manager 注入，端口默认 8088。

## 常见问题

- 网关 `/api/orgTree/` 返回 `{"error":"not found"}`（21 字节）：nginx 转发的后端路径与 `/org-tree` 不一致。检查 `org_tree_service.router.conf` 是否做了 rewrite 映射到 `/org-tree`，改完执行 `nginx -t && nginx -s reload`。
- 网关返回 502：服务未启动或未注册到 Consul，导致 upstream 为 `127.0.0.1:1 down`。先确认 `curl http://127.0.0.1:8500/v1/health/service/org_tree_service?passing` 有实例，再重启 consul-template。
- 服务日志出现 "consul register failed"：Consul 未启动或地址不通；注册失败不影响服务本地访问，服务继续运行。
