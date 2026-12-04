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

默认配置是 `conf/dict_service.ini`。所有配置项都可用 qboot 的环境变量规则 `Q_<SEC>_<KEY>` 覆盖，例如：

```sh
Q_DB_URL=oracle://db_vmsadm:123456@192.168.19.1:1521/vms3
Q_SERVER_PORT=8085
Q_MAPPER_DIR=/home/qiao/work/qboot/v_service/dict_service/mapper
Q_LOG_DIR=/home/qiao/work/qboot/v_service/dict_service/logs
Q_MAPPER_DEBUG=1
```

密码不要写进仓库；生产环境应通过环境变量或 secret 注入 `Q_DB_URL`。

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
