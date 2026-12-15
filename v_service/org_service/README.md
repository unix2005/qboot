# org-service

基于 qboot 的组织机构信息 HTTP 服务，读写 Oracle 表 `DB_VMSADM.S_ORG_INFO`。
表结构来自 `v_service/vehicle_v4/vehicle_v4.sql`，主键 `ORG_ID` 取自序列 `SEQ_ORG_ID`。
删除为软删除（`DELETE_FLAG=1`），不做物理删除。

## 目录结构

```
org_service/
├── CMakeLists.txt
├── conf/
│   ├── org_service.ini            # 主配置（无明文密码）
│   └── org_service.env.example    # 环境变量模板
├── deploy/org_service.service     # systemd 单元模板
├── mapper/Org.xml                 # SQL mapper
├── scripts/
│   ├── build.sh                   # 编译
│   └── run.sh                     # 本地启动
└── src/org_service.c              # 服务源码
```

## 编译与启动

需要 qboot 已安装（含 `q_http`/`q_mapper`/`q_db_oracle`/`q_crypto`/`q_reg` 等 target），并设置 `QBOOT_LIB` 指向安装前缀：

```sh
export QBOOT_LIB=/home/qiao/work/qboot/qboot/.install
sh scripts/build.sh
sh scripts/run.sh
```

默认监听 `8086`，健康检查 `GET /health`。

## 数据库密码安全

配置与源码中均不保存明文密码。按优先级支持三种来源：

1. `Q_DB_PASSWORD`：由 secret manager / systemd Credentials 直接注入明文；
2. `Q_DB_PASSWORD_FILE` 或 `[db] password_file`：secret 文件，内容可为明文或 `enc:v1:` 密文；
3. `[db] password`：只允许 `enc:v1:` 开头的密文。

解密密钥从 `Q_DB_PASSWORD_KEY`（64 位 hex）或 `Q_DB_PASSWORD_KEY_FILE` 注入。
密文可用 qboot 的 `q_crypto_tool encrypt -p 明文 -k` 生成。
本地开发环境的 ini 复用了 `dict_service/conf/db_pass` 和 `db_pass.key`（同一 Oracle 账号）；生产环境必须改为本服务专属、权限 `0600` 的 secret 文件。

## API

统一响应格式：

```json
{ "code": 0, "data": { ... }, "msg": "" }
```

`code=0` 成功；失败时 `code` 与 HTTP 状态码一致（400/404/500），`data=null`，`msg` 说明原因。

### GET /org/search —— 分页查询

| 参数 | 类型 | 默认 | 说明 |
| --- | --- | --- | --- |
| orgName | string | - | 机构全名模糊匹配，长度 ≤ 256 |
| orgShortName | string | - | 机构短名模糊匹配，长度 ≤ 128 |
| parentOrgId | int64 | - | 父机构 ID 精确匹配，0 表示根节点 |
| deleteFlag | 0/1 | 0 | 默认只返回未删除记录；1 查已删除 |
| offset | int | 0 | 起始行 |
| size | int | 20 | 每页条数，1..200 |

```sh
curl 'http://127.0.0.1:8086/org/search?orgName=油田&offset=0&size=10'
```

响应 `data`：

```json
{
  "total": 12,
  "offset": 0,
  "size": 10,
  "items": [
    {
      "org_id": 1,
      "org_name": "某油田分公司",
      "org_short_name": "油田",
      "parent_org_id": 0,
      "phone_no": null,
      "fax_no": null,
      "wgs84_lon": null,
      "wgs84_lat": null,
      "address": null,
      "delete_flag": 0,
      "create_time": "2026-01-01 10:00:00",
      "create_by": "admin",
      "modify_time": null,
      "modify_by": null,
      "note_msg": null,
      "cnpc_org_id": null
    }
  ]
}
```

### GET /org/children?parentId=0 —— 直接子机构

返回指定父机构下所有未删除的子机构数组（按 `ORG_ID` 升序），不分页。

### GET /org/:id —— 单条查询

返回一条未删除的机构记录；不存在返回 404。

```sh
curl http://127.0.0.1:8086/org/1
```

### POST /org —— 新建机构

`org_id` 由服务端从 `SEQ_ORG_ID` 分配，请求体中不需要也不能指定。

| 字段 | 类型 | 必填 | 最大长度/范围 | 说明 |
| --- | --- | --- | --- | --- |
| orgName | string | 是 | 256 | 机构全名 |
| orgShortName | string | 是 | 128 | 机构短名 |
| parentOrgId | int64 | 是 | 0..NUMBER(18) | 父机构 ID，0 表示根节点 |
| createBy | string | 是 | 32 | 创建人 |
| phoneNo | string | 否 | 32 | 联系电话 |
| faxNo | string | 否 | 32 | 传真号 |
| wgs84Lon | number | 否 | -180..180 | WGS84 经度 |
| wgs84Lat | number | 否 | -90..90 | WGS84 纬度 |
| address | string | 否 | 256 | 地址 |
| noteMsg | string | 否 | 512 | 备注 |
| cnpcOrgId | string | 否 | 32 | 中石油机构 ID |

```sh
curl -X POST http://127.0.0.1:8086/org \
  -H 'Content-Type: application/json' \
  -d '{"orgName":"某某分公司","orgShortName":"分公司","parentOrgId":0,"createBy":"admin"}'
```

成功返回 HTTP 201：

```json
{ "code": 0, "data": { "id": 1, "affected": 1 } }
```

### PUT /org/:id —— 整行更新

必填字段同上，操作人字段改为 `modifyBy`。只更新未删除的记录；记录不存在或已删除返回 404。

```sh
curl -X PUT http://127.0.0.1:8086/org/1 \
  -H 'Content-Type: application/json' \
  -d '{"orgName":"新名称","orgShortName":"简称","parentOrgId":0,"modifyBy":"admin"}'
```

### DELETE /org/:id?modifyBy=admin —— 软删除

必须提供 `modifyBy` 查询参数（长度 ≤ 32）。执行 `DELETE_FLAG=1`、`MODIFY_TIME=SYSDATE`、写入 `MODIFY_BY`，不物理删除。已删除记录再次删除返回 404。

## Consul 网关

`[consul] enable=1` 时服务注册到 `127.0.0.1:8500`，服务名 `org-service`，tags `v1`/`org`。
注册失败只告警，不影响本地访问。

如需通过 nginx 网关对外暴露，可在 `consul-template` 中增加：

```
upstream org-service {
{{ range service "org-service" }}    server {{ .Address }}:{{ .Port }} max_fails=3 fail_timeout=5s;
{{ end }}}
```

路由配置：

```
location /api/org/ {
    proxy_pass http://org-service/org/;
    proxy_set_header Host $host;
    proxy_set_header X-Real-IP $remote_addr;
}
```

注意 `proxy_pass` 末尾的 `/org/`：网关路径 `/api/org/search` 映射为后端 `/org/search`，与 dict-service 的 404 排查结论一致。
