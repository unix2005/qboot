# qboot 网关与服务启动说明

本文说明 Consul、consul-template、nginx 以及 `v_service` 下各服务的启动顺序与操作，所有路径与端口均取自当前环境实际配置。

## 1. 组件与路径一览

| 组件 | 二进制 / 脚本 | 配置 | 日志 / PID |
| --- | --- | --- | --- |
| Consul agent | `/home/qiao/web_dir/consul/bin/start-consul.sh`（脚本内二进制为 `/usr/local/bin/consul`，dev 模式） | 无（命令行 `-dev -client=0.0.0.0`） | `consul/logs/consul.log`、`consul/consul.pid` |
| consul-template | `/home/qiao/web_dir/consul/bin/start-consul-template.sh`（二进制 `/home/qiao/web_dir/nginx/sbin/consul-template`） | `nginx/conf/consul-template/consul-template.hcl` | `consul/logs/consul-template.log`、`consul/consul-template.pid` |
| nginx | `/home/qiao/web_dir/nginx/sbin/nginx` | `nginx/conf/nginx.conf` | `nginx/logs/` |
| dict-service | `v_service/dict_service/scripts/run.sh` | `conf/dict_service.ini` | 服务目录 `logs/` |
| org_tree_service | `v_service/org_tree_service/scripts/run.sh` | `conf/org_tree_service.ini` | 服务目录 `logs/` |

注意：`/home/qiao/web_dir/consul/bin` 下只有两个启动脚本，consul 二进制由 `start-consul.sh` 硬编码引用 `/usr/local/bin/consul`；若二进制实际不在那里，需修改脚本的 `CONSUL_BIN`。`nginx/sbin/nginxctl` 当前不存在，nginx 操作请直接使用 `sbin/nginx` 的 `-t` / `-s reload` 等参数。

## 2. 启动顺序

推荐顺序：**Consul → 后端服务 → consul-template → nginx**。consul-template 依赖 Consul 读取健康实例；若后端服务未注册就启动它，会渲染出 `server 127.0.0.1:1 down;` 占位并 reload nginx，导致网关 502。

```sh
# 1) Consul
sh /home/qiao/web_dir/consul/bin/start-consul.sh

# 2) 后端服务（示例 org_tree_service；其余见第 5 节）
cd /home/qiao/work/qboot/v_service/org_tree_service
ORACLE_CLIENT_LIB_DIR=/opt/oracle/instantclient_21_11 sh scripts/run.sh &

# 3) consul-template（根据 Consul 健康实例生成 upstream 并 reload nginx）
sh /home/qiao/web_dir/consul/bin/start-consul-template.sh

# 4) nginx
/home/qiao/web_dir/nginx/sbin/nginx
```

停止按逆序：nginx（`nginx -s stop`）→ consul-template（kill，PID 见 `consul-template.pid`）→ 后端服务（SIGTERM）→ Consul（kill，PID 见 `consul.pid`）。

## 3. Consul

```sh
sh /home/qiao/web_dir/consul/bin/start-consul.sh
```

脚本行为：`agent -dev -client=0.0.0.0`，已运行则直接退出；启动后 `sleep 1` 并请求 `http://127.0.0.1:8500/v1/status/leader` 验证。日志在 `consul/logs/consul.log`。

验证：

```sh
curl -fsS http://127.0.0.1:8500/v1/status/leader
curl -fsS http://127.0.0.1:8500/v1/catalog/services
curl -fsS 'http://127.0.0.1:8500/v1/health/service/org_tree_service?passing'
```

dev 模式数据不持久化，重启后注册信息清空，需重启后端服务重新注册。

## 4. consul-template 与 nginx

`consul-template.hcl` 监听 `127.0.0.1:8500`，包含两个 template 块：

| 模板 | 生成文件 | 监听的 Consul 服务 |
| --- | --- | --- |
| `dict-service.ctmpl` | `dict-service.upstream.conf` | `dict-service` |
| `org_tree_service.ctmpl` | `org_tree_service.upstream.conf` | `org_tree_service` |

产物变化时执行 `/home/qiao/web_dir/nginx/sbin/nginx -s reload`（超时 5s）。无健康实例时模板写入 `server 127.0.0.1:1 down;` 保证 nginx 配置合法。

```sh
sh /home/qiao/web_dir/consul/bin/start-consul-template.sh
```

nginx 监听 **8080**，已启用 modsecurity。`nginx.conf`：
- `http` 层：`include /home/qiao/web_dir/nginx/conf/consul-template/*.upstream.conf;`
- `server` 层：`include /home/qiao/web_dir/nginx/conf/consul-template/*.router.conf;`

当前网关路由：

| 对外路径 | 转发到后端 | 路由器文件 |
| --- | --- | --- |
| `/api/dict/` | `http://dict-service/dict/` | `dict-service.router.conf` |
| `/api/orgTree/` | rewrite 为 `/org-tree` / `/org-tree/xxx` → `http://org_tree_service` | `org_tree_service.router.conf` |

nginx 命令：

```sh
/home/qiao/web_dir/nginx/sbin/nginx -t          # 校验配置
/home/qiao/web_dir/nginx/sbin/nginx             # 启动
/home/qiao/web_dir/nginx/sbin/nginx -s reload   # 优雅重载
/home/qiao/web_dir/nginx/sbin/nginx -s stop     # 停止
```

验证网关：

```sh
curl 'http://192.168.19.22:8080/api/dict/search?size=5'
curl 'http://192.168.19.22:8080/api/orgTree/'
```

## 5. 后端服务构建与启动

四个服务共用同一套骨架，端口/Consul 开关如下：

| 服务 | 目录 | 端口 | Consul 注册 | 服务名 / tags |
| --- | --- | --- | --- | --- |
| dict-service | `dict_service` | 8085 | 开（enable=1） | `dict-service` / v1, dict |
| org-service | `org_service` | 8086 | 开（enable=1） | `org-service` / v1, org |
| auth-service | `auth_service` | 8087 | 开（enable=1） | `auth-service` / v1, auth |
| org_tree_service | `org_tree_service` | 8088 | 开（enable=1） | `org_tree_service` / v1, org |

> 命名约定：`org_tree_service` 的目录、二进制、ini、Consul 服务名、nginx upstream 均使用下划线；`dict_service` / `org_service` / `auth_service` 的目录与二进制用下划线，而 Consul 服务名用连字符（`dict-service` 等）。

构建（以 org_tree_service 为例，其余把目录名替换即可）：

```sh
cd /home/qiao/work/qboot/v_service/org_tree_service
QBOOT_LIB=/home/qiao/work/qboot/qboot/.install sh scripts/build.sh
```

运行：

```sh
cd /home/qiao/work/qboot/v_service/org_tree_service
ORACLE_CLIENT_LIB_DIR=/opt/oracle/instantclient_21_11 sh scripts/run.sh
```

覆盖端口可用 `Q_SERVER_PORT=xxxx`。数据库密码来自 `dict_service/conf/db_pass`（enc:v1 密文）与 `db_pass.key`，其余服务复用同一对文件；run.sh 自动把 `ORACLE_CLIENT_LIB_DIR` 加入 `LD_LIBRARY_PATH`。

健康检查：

```sh
curl http://127.0.0.1:8085/health   # dict-service
curl http://127.0.0.1:8086/health   # org-service
curl http://127.0.0.1:8087/health   # auth-service
curl http://127.0.0.1:8088/health   # org_tree_service
```

dict-service 自带冒烟脚本：

```sh
DICT_SERVICE_URL=http://127.0.0.1:8085 sh /home/qiao/work/qboot/v_service/dict_service/scripts/smoke.sh
```

systemd 单元在各服务的 `deploy/<name>.service`，依赖 `conf/<name>.env`（由 `.env.example` 复制、chmod 600），密码/密钥应由 secret manager 注入，不写进仓库。

## 6. 当前网关覆盖范围的现状

- **dict-service** 与 **org_tree_service** 已接入 nginx + consul-template：各自有 `.ctmpl`、`.upstream.conf`、`.router.conf`，Consul 注册开启，全链路可用。
- **org-service / auth-service** 虽已开启 Consul 注册（`enable=1`），但 nginx 中没有对应 `location`，consul-template 也没有对应模板，因此目前只能直连 8086/8087，不能通过 8080 网关访问。

如需把这两个服务接入网关，需要：在 `nginx/conf/consul-template/` 增加对应的 `.ctmpl` 和 router 片段，并在 `consul-template.hcl` 增加 template 块。

## 7. 常见问题

- `start-consul.sh` 报 "consul not found"：检查 `/usr/local/bin/consul` 是否存在，或修改脚本的 `CONSUL_BIN`。
- `nginx -t` 失败：确认 `*.upstream.conf` 存在（当前已有静态内容）、`upstream` 名不重复，且 modsecurity 模块可用。
- 网关返回 502：多半是后端服务未启动/未注册，consul-template 渲染出 `down` 占位；先起服务再重启 consul-template。
- 网关返回 `{"error":"not found"}`（21 字节）：nginx 转发的后端路径没对上服务路由。例如 `org_tree_service` 的路由是 `/org-tree`，`org_tree_service.router.conf` 必须用 rewrite 把 `/api/orgTree/` 映射为 `/org-tree`，改完执行 `nginx -t && nginx -s reload`。
- 服务日志出现 "consul register failed"：Consul 未启动或地址不通；注册失败不影响服务本地访问，服务会继续运行。
