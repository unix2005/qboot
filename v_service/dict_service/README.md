# dict-service

基于 qboot 的字典服务，直接读写 Oracle `DB_VMSADM.S_DICT`。

## 接口

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/health` | 存活检查 |
| GET | `/dict/types` | 字典类型去重列表 |
| GET | `/dict/search` | 分页检索；参数 `dictType`、`dictCode`、`label`、`status`、`offset`、`size` |
| GET | `/dict/:id` | 按 `ID_NO` 查询单条字典 |
| POST | `/dict` | 新建字典，`ID_NO` 取自 `SEQ_DICT_ID.NEXTVAL` |
| PUT | `/dict/:id` | 更新字典 |
| DELETE | `/dict/:id` | 删除字典 |
| POST | `/dict/array/fetch` | 单条件大结果集查询，支持 `offset/size` 分页，演示 Oracle 数组提取（5000 行/批） |
| POST | `/dict/batch/query` | 按 ID 数组批量查询 |
| POST | `/dict/batch/insert` | 数组绑定批量插入，ID 从 `SEQ_DICT_ID` 一次预取 |
| PUT | `/dict/batch` | 数组绑定批量更新 |
| DELETE | `/dict/batch` | 数组绑定批量删除 |

批量接口单次最多 5000 行。Oracle/达梦的 DML 批量操作走真实数组绑定；`SELECT` 不支持数组绑定执行，批量查询通过 `<foreach>` 展开成 `IN (?,?,...)`。

响应统一为：

```json
{"code":0,"data":{}}
```

创建请求体：

```json
{
  "dictType": "GENDER",
  "dictCode": "QBOOT_TEST",
  "dictLabel": "测试字典",
  "dictSort": 100,
  "parentId": 0,
  "isDefault": 0,
  "isStatus": 1,
  "createBy": "qboot",
  "noteMsg": "smoke",
  "extJson": "{}"
}
```

更新请求体字段与创建相同，但操作人字段改为 `modifyBy`。`noteMsg`、`extJson` 可省略或传 `null`。

创建成功返回：

```json
{"code":0,"data":{"id":1020,"affected":1}}
```

## 批量接口示例

数组提取查询（支持分页，每页最多 5000 行）：

```sh
# 第一页
curl -X POST -H 'Content-Type: application/json' \
  -d '{"dictType":"GENDER","status":1,"offset":0,"size":5000}' \
  http://127.0.0.1:8085/dict/array/fetch

# 第二页：超过第一页 5000 行时继续取
curl -X POST -H 'Content-Type: application/json' \
  -d '{"dictType":"GENDER","status":1,"offset":5000,"size":5000}' \
  http://127.0.0.1:8085/dict/array/fetch
```

返回字段包括 `total`、`offset`、`size`、`hasMore` 和 `items`。  
这个接口走 Oracle 驱动层 `ORA_FETCH_ARRAY=5000`，一次从数据库拉取多行，减少 SELECT 的网络往返次数。它是“数组提取”，不是 DML 数组绑定。

批量查询：

```sh
curl -X POST -H 'Content-Type: application/json' \
  -d '[101,102,103]' \
  http://127.0.0.1:8085/dict/batch/query
```

批量插入（请求体是对象数组）：

```sh
curl -X POST -H 'Content-Type: application/json' \
  -d '[
    {"dictType":"GENDER","dictCode":"B1","dictLabel":"批量1","dictSort":1,"parentId":0,"isStatus":1,"createBy":"qboot"},
    {"dictType":"GENDER","dictCode":"B2","dictLabel":"批量2","dictSort":2,"parentId":0,"isStatus":1,"createBy":"qboot"}
  ]' \
  http://127.0.0.1:8085/dict/batch/insert
```

返回：

```json
{"code":0,"data":{"ids":[1019,1020],"affected":2}}
```

批量更新：每个对象必须带 `id`，操作人字段是 `modifyBy`。

```sh
curl -X PUT -H 'Content-Type: application/json' \
  -d '[{"id":1019,"dictType":"GENDER","dictCode":"B1","dictLabel":"已更新","dictSort":1,"parentId":0,"isStatus":1,"modifyBy":"qboot"}]' \
  http://127.0.0.1:8085/dict/batch
```

批量删除：

```sh
curl -X DELETE -H 'Content-Type: application/json' \
  -d '[1019,1020]' \
  http://127.0.0.1:8085/dict/batch
```

## 构建

构建脚本不再编译 qboot，直接使用环境变量 `QBOOT_LIB` 指向已经安装好的 qboot 库。

```sh
export QBOOT_LIB=/home/qiao/q_c_boot/lib

cd v_service/dict_service
sh build.sh
```

`QBOOT_LIB` 可以是：

- qboot 安装目录下的 `lib` 目录，例如 `/home/qiao/q_c_boot/lib`
- qboot 安装前缀，例如 `/home/qiao/q_c_boot`
- 某个 `libq_*.a` / `libq_*.so` 文件
- `qboot-config.cmake` 文件本身

可覆盖的变量：

- `SERVICE_BUILD_DIR`：服务构建目录，默认 `build`
- `JOBS`：并行编译数

## 运行

```sh
cd scripts
sh run.sh
```

或指定端口：

```sh
Q_SERVER_PORT=18105 sh run.sh
```

生产环境建议复制 `conf/dict_service.env.example` 为 `conf/dict_service.env`，限制权限后通过 systemd 加载：

```sh
sudo cp deploy/dict_service.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now dict_service
```

## 配置

默认配置是 `conf/dict_service.ini`。连接信息只写非敏感字段，所有配置项都可用 qboot 的环境变量规则 `Q_<SEC>_<KEY>` 覆盖，例如：

```sh
Q_DB_DRIVER=oracle
Q_DB_HOST=192.168.19.1
Q_DB_PORT=1521
Q_DB_SERVICE=vms3
Q_DB_USER=db_vmsadm
Q_DB_CHARSET=AL32UTF8
Q_SERVER_PORT=8085
Q_MAPPER_DIR=/home/qiao/work/qboot/v_service/dict_service/mapper
Q_LOG_DIR=/home/qiao/work/qboot/v_service/dict_service/logs
Q_MAPPER_DEBUG=1
```

数据库密码不能明文写进 ini、env 文件、源码默认值或任何仓库文件。生产环境有三种来源：

```sh
# 方式一：由 secret manager / systemd Credentials 直接注入明文
Q_DB_PASSWORD=<由 secret manager 注入>

# 方式二：指向 0600 权限的 secret 文件，内容可为明文或 enc:v1: 密文
Q_DB_PASSWORD_FILE=/run/secrets/dict_service_db_password

# 方式三：ini 中存 AES-256-GCM 密文（见下文）
```

**在 ini 中存加密密码**

密钥不写进 ini，只从 `Q_DB_PASSWORD_KEY`（64 位 hex）或 `Q_DB_PASSWORD_KEY_FILE`（32 字节原始密钥或 64 位 hex 文本）注入。先生成密文：

```sh
# q_crypto_tool 由 qboot 的 tools 构建，安装后位于 PATH；未安装时用 qboot/build/bin/q_crypto_tool
# -p 传明文；-k 把加密结果打印到屏幕；自动生成密钥打印到 stderr
q_crypto_tool encrypt -p 123456 -k

# 也可以把加密结果写入文件
q_crypto_tool encrypt -p 123456 -f /tmp/dict_db_password.enc
```

已有密钥时用长选项：

```sh
printf '%s' '<真实密码>' | q_crypto_tool encrypt --key "$Q_DB_PASSWORD_KEY"
printf '%s' '<真实密码>' | q_crypto_tool encrypt --key-file /run/secrets/dict_service_db_key
```

把输出的 `enc:v1:...` 写入配置：

```ini
[db]
password = enc:v1:BASE64_IV_TAG_CIPHERTEXT
```

服务启动时解密并注入 DSN。若 ini 中 `password` 不是 `enc:v1:` 开头，启动会直接失败，避免误把明文写进文件。密码里的 `@ : ? &` 等特殊字符会被自动百分号编码；日志和 DSN 解析错误都不会回显密码或密钥。兼容场景下仍可注入完整 `Q_DB_URL`，但不要把带密码的 URL 写入任何文件。

数据库字符集由 `[db] charset` 或 `Q_DB_CHARSET` 控制，Oracle 默认 `AL32UTF8`。不含密码的 DSN 示例：

```text
oracle://user@host:1521/service?charset=AL32UTF8
```

qboot 的 DSN 默认字符集规则：MySQL=`utf8mb4`，Oracle=`AL32UTF8`，达梦=`UTF-8`。

### 注册到网关（Consul）

服务注册默认关闭。开启后使用 qboot 的 `q_reg_start()` 注册到 Consul，并启动 TTL 心跳；进程退出时自动注销。注册失败只写错误日志，服务仍可本地访问。

```ini
[consul]
enable     = 1
addr       = 127.0.0.1:8500
host       = 192.168.19.20
service    = dict-service
ttl        = 10
```

也可用环境变量覆盖：

```sh
Q_CONSUL_ENABLE=1
Q_CONSUL_ADDR=127.0.0.1:8500
Q_CONSUL_HOST=192.168.19.20
Q_CONSUL_SERVICE=dict-service
Q_CONSUL_TTL=10
```

注册 tags 固定为 `v1` / `dict`；网关按 `service` 名发现实例。

结果加工示例：设置 `Q_DICT_LABEL_PREFIX` 后，`/dict/search` 会在返回前给 `dict_label` 加前缀，把修改前后写入 `logs/dict-service.dict.log`，再把加工后的结果返回前端：

```sh
Q_DICT_LABEL_PREFIX='[API] ' sh scripts/run.sh
```

## Oracle 与 LOB

- DSN 格式：`oracle://user:pass@host:1521/SERVICE`
- 当前环境连接库位于 `/opt/oracle/instantclient_21_11`，`run.sh` 会自动把它加入 `LD_LIBRARY_PATH`
- `EXT_JSON` 是 `CLOB`，驱动使用 LOB locator 加 `dpiLob_readBytes()` 分块读取，不依赖 `DBMS_LOB.SUBSTR`
- `BLOB` 列在 mapper JSON 输出中编码为 base64 字符串

## 冒烟

服务启动后执行：

```sh
cd scripts
sh smoke.sh
```

冒烟检查 `/health`、`/dict/types`、`/dict/search` 和带 `status` 过滤的检索。

需要同时验证写接口时：

```sh
SMOKE_WRITE=1 sh smoke.sh
```

它会创建一条测试字典、更新、再删除，并用 `trap` 保证异常时也清理测试数据。

## 排障

- 找不到 `qboot-config.cmake`：检查 `QBOOT_LIB` 是否指向已安装的 qboot `lib` 目录
- 运行时报找不到 `libodpic.so` / `libclntsh.so`：设置 `ORACLE_CLIENT_LIB_DIR` 或检查 `LD_LIBRARY_PATH`
- 查询参数不生效：打开 `Q_MAPPER_DEBUG=1`，查看 `logs/dict-service.sql.log`
