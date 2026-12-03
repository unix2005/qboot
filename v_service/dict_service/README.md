# dict-service

基于 qboot 的只读字典服务，直接查询 Oracle `DB_VMSADM.S_DICT`。

## 接口

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/health` | 存活检查 |
| GET | `/dict/types` | 字典类型去重列表 |
| GET | `/dict/search` | 分页检索；参数 `dictType`、`dictCode`、`label`、`status`、`offset`、`size` |
| GET | `/dict/:id` | 按 `ID_NO` 查询单条字典 |

响应统一为：

```json
{"code":0,"data":{}}
```

## 构建

服务构建脚本会优先使用已经安装好的 qboot；如果没有，则从同级 `qboot/` 源码构建并安装到本目录的 `.qboot/`。

```sh
cd v_service/dict_service
sh build.sh
```

可覆盖的变量：

- `QBOOT_DIR`：qboot 源码目录
- `QBOOT_PREFIX`：qboot 安装前缀，默认 `.qboot`
- `ODPI_ROOT`：ODPI-C 源码/安装目录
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

默认配置是 `conf/dict_service.ini`。所有配置项都可用 qboot 的环境变量规则 `Q_<SEC>_<KEY>` 覆盖，例如：

```sh
Q_DB_URL=oracle://db_vmsadm:123456@192.168.19.1:1521/vms3
Q_SERVER_PORT=8085
Q_MAPPER_DIR=/home/qiao/work/qboot/v_service/dict_service/mapper
Q_LOG_DIR=/home/qiao/work/qboot/v_service/dict_service/logs
Q_MAPPER_DEBUG=1
```

密码不要写进仓库；生产环境应通过环境变量或 secret 注入 `Q_DB_URL`。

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

## 排障

- 找不到 `qboot-config.cmake`：执行 `sh build.sh` 自动安装 qboot，或显式设置 `QBOOT_DIR`
- 运行时报找不到 `libodpic.so` / `libclntsh.so`：设置 `ORACLE_CLIENT_LIB_DIR` 或检查 `LD_LIBRARY_PATH`
- 查询参数不生效：打开 `Q_MAPPER_DEBUG=1`，查看 `logs/dict-service.sql.log`
