# qboot 网关与服务启动说明

本文说明 Consul、consul-template、nginx 以及 `v_service` 下各服务的启动顺序与操作，所有路径与端口均取自当前环境实际配置。

## 1. 组件与路径一览

| 组件 | 二进制 / 脚本 | 配置 | 日志 / PID |
| --- | --- | --- | --- |
| Consul agent | `/home/qiao/web_dir/consul/bin/start-consul.sh`（脚本内二进制为 `/usr/local/bin/consul`，dev 模式） | 无（命令行 `-dev -client=0.0.0.0`） | `consul/logs/consul.log`、`consul/consul.pid` |
| consul-template | `/home/qiao/web_dir/consul/bin/start-consul-template.sh`（二进制 `/home/qiao/web_dir/nginx/sbin/consul-template`） | `nginx/conf/consul-template/consul-template.hcl` | `consul/logs/consul-template.log`、`consul/consul-template.pid` |
| nginx | `/home/qiao/web_dir/nginx/sbin/nginx`、`sbin/nginxctl` | `nginx/conf/nginx.conf` | `nginx/logs/` |
| dict-service | `v_service/dict_service/scripts/run.sh` | `conf/dict_service.ini` | 服务目录 `logs/` |

注意：你提到"consul 在 `/home/qiao/web_dir/consul/bin` 下"——该目录实际只有两个启动脚本（start-consul.sh / start-consul-template.sh），consul 二进制由脚本硬编码引用 `/usr/local/bin/consul`。若二进制实际不在那里，需修改 start-consul.sh 的 `CONSUL_BIN`。

## 2. 启动顺序

推荐顺序：**Consul → 后端服务 → consul-template → nginx**。consul-template 依赖 Consul 读取健康实例；若后端服务未注册就启动它，会渲染出 `server 127.0.0.1:1 down;` 占位并 reload nginx，导致网关 502。

一键启动（按需执行命令）：

```sh
# 1) Consul
sh /home/qiao/web_dir/consul/bin/start-consul.sh

# 2) 后端服务（示例 dict-service；其余见第 5 节）
cd /home/qiao/work/qboot/v_service/dict_service
ORACLE_CLIENT_LIB_DIR=/opt/oracle/instantclient_21_11 sh scripts/run.sh &

# 3) consul-template（生成 upstream 并 reload nginx）
sh /home/qiao/web_dir/consul/bin/start-consul-template.sh

# 4) nginx
/home/qiao/web_dir/nginx/sbin/nginxctl start
```

停止按逆序：nginx（`nginxctl stop`）→ consul-template（kill，PID 见 `consul-template.pid`）→ 后端服务（SIGTERM）→ Consul（kill，PID 见 `consul.pid`）。

## 3. Consul

```sh
sh /home/qiao/web_dir/consul/bin/start-consul.sh
```

脚本行为：`agent -dev -client=0.0.0.0`，已运行则直接退出；启动后 `sleep 1` 并请求 `http://127.0.0.1:8500/v1/status/leader` 验证。日志在 `consul/logs/consul.log`。

验证：

```sh
curl -fsS http://127.0.0.1:8500/v1/status/leader
curl -fsS http://127.0.0.1:8500/v1/health/service/dict-service?passing
```

dev 模式数据不持久化，重启后注册信息清空，需重启后端服务重新注册。

## 4. consul-template 与 nginx

consul-template 配置 `consul-template.hcl`：

- 监听 `127.0.0.1:8500`；
- 模板 `dict-service.ctmpl` → 生成 `dict-service.upstream.conf`；
- 生成后执行 `/home/qiao/web_dir/nginx/sbin/nginx -s reload`（超时 5s）。

模板按 `service "dict-service"` 的健康实例生成 upstream，无实例时写入 `server 127.0.0.1:1 down;` 保证配置合法。

```sh
sh /home/qiao/web_dir/consul/bin/start-consul-template.sh
```

nginx 监听 **8080**，已启用 modsecurity，并 include 两个动态文件：

- `consul-template/dict-service.upstream.conf`（upstream 定义）
- `consul-template/dict-service.router.conf`（路由）

网关路由只有一条：`location /api/dict/ { proxy_pass http://dict-service/dict/; }`，即 `/api/dict/search` → 后端 `/dict/search`。

```sh
/home/qiao/web_dir/nginx/sbin/nginxctl test     # 等价于 nginx -t
/home/qiao/web_dir/nginx/sbin/nginxctl start
/home/qiao/web_dir/nginx/sbin/nginxctl reload   # -t 通过后 reload
/home/qiao/web_dir/nginx/sbin/nginxctl status
```

验证网关：`curl 'http://127.0.0.1:8080/api/dict/search?size=5'`，应返回 `{"code":0,...}`。

## 5. 后端服务构建与启动

四个服务共用同一套骨架，端口/Consul 开关如下：

| 服务 | 目录 | 端口 | Consul 注册 | 服务名 / tags |
| --- | --- | --- | --- | --- |
| dict-service | `dict_service` | 8085 | 开（enable=1） | `dict-service` / v1, dict |
| org-service | `org_service` | 8086 | 开（enable=1） | `org-service` / v1, org |
| auth-service | `auth_service` | 8087 | 开（enable=1） | `auth-service` / v1, auth |
| org-tree-service | `org_tree_service` | 8088 | **关（enable=0）** | `org-tree-service` / v1, org |

构建（以 dict-service 为例，其余把目录名替换即可）：

```sh
cd /home/qiao/work/qboot/v_service/dict_service
QBOOT_LIB=/home/qiao/work/qboot/qboot/.install sh scripts/build.sh
```

运行：

```sh
cd /home/qiao/work/qboot/v_service/dict_service
ORACLE_CLIENT_LIB_DIR=/opt/oracle/instantclient_21_11 sh scripts/run.sh
```

覆盖端口可用 `Q_SERVER_PORT=xxxx`。数据库密码来自 `dict_service/conf/db_pass`（enc:v1 密文）与 `db_pass.key`，其余服务复用同一对文件；run.sh 自动把 `ORACLE_CLIENT_LIB_DIR` 加入 `LD_LIBRARY_PATH`。

健康检查：

```sh
curl http://127.0.0.1:8085/health   # dict-service
curl http://127.0.0.1:8086/health   # org-service
curl http://127.0.0.1:8087/health   # auth-service
curl http://127.0.0.1:8088/health   # org-tree-service
```

dict-service 自带冒烟脚本：

```sh
DICT_SERVICE_URL=http://127.0.0.1:8085 sh /home/qiao/work/qboot/v_service/dict_service/scripts/smoke.sh
```

systemd 单元在各服务的 `deploy/<name>.service`，依赖 `conf/<name>.env`（由 `.env.example` 复制、chmod 600），密码/密钥应由 secret manager 注入，不写进仓库。

## 6. 当前网关覆盖范围的现状

- **只有 dict-service 接入了 nginx + consul-template**：有 `dict-service.ctmpl`、`dict-service.upstream.conf`、`dict-service.router.conf`，服务也开启了 Consul 注册，全链路可用。
- **org-service / auth-service** 虽已开启 Consul 注册（`enable=1`），但 nginx 中没有对应 `location`，consul-template 也没有对应模板，因此目前只能直连 8086/8087，不能通过 8080 网关访问。
- **org-tree-service** 默认未注册 Consul（`enable=0`），也未接网关，只能直连 8088。

如需把后三个服务接入网关，需要：在各服务 ini 打开/确认 `enable=1`，在 `nginx/conf/consul-template/` 增加对应的 `.ctmpl` 和 router 片段，并在 `consul-template.hcl` 增加 template 块。

## 7. 常见问题

- `start-consul.sh` 报 "consul not found"：检查 `/usr/local/bin/consul` 是否存在，或修改脚本的 `CONSUL_BIN`。
- nginx `nginxctl test` 失败：确认 `consul-template/dict-service.upstream.conf` 存在（当前已有静态内容），且 modsecurity 模块可用。
- 网关返回 502：多半是 dict-service 未启动/未注册，consul-template 渲染出 `down` 占位；先起服务再重启 consul-template。
- 服务日志出现 "consul register failed"：Consul 未启动或地址不通；注册失败不影响服务本地访问，服务会继续运行。
