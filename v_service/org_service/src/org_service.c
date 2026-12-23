/*
 * org-service —— DB_VMSADM.S_ORG_INFO 组织机构信息读写服务。
 *
 * 表结构来自 v_service/vehicle_v4/vehicle_v4.sql：
 *   ORG_ID, ORG_NAME, ORG_SHORT_NAME, PARENT_ORG_ID, PHONE_NO, FAX_NO,
 *   WGS84_LON, WGS84_LAT, ADDRESS, DELETE_FLAG, CREATE_TIME, CREATE_BY,
 *   MODIFY_TIME, MODIFY_BY, NOTE_MSG, CNPC_ORG_ID
 * ORG_ID 取自序列 SEQ_ORG_ID；DELETE_FLAG=1 表示软删除。
 *
 * 服务骨架与 dict_service 一致：
 *   INI 配置 + 环境变量覆盖 -> 日志 -> 信号 -> Oracle 驱动 -> 连接池 ->
 *   XML mapper + 启动期 statement 自检 -> HTTP 路由 ->
 *   可选 Consul 注册 -> q_http_run() -> 逆序释放。
 *
 * 数据库密码不落明文：优先 Q_DB_PASSWORD / Q_DB_PASSWORD_FILE /
 * [db] password_file（可为 enc:v1: 密文），密钥从 Q_DB_PASSWORD_KEY /
 * Q_DB_PASSWORD_KEY_FILE 注入。
 */

#include <q_conf.h>
#include <q_db.h>
#include <q_http.h>
#include <q_httpc.h>
#include <q_log.h>
#include <q_mapper.h>
#include <q_reg.h>
#include <q_crypto.h>
#include <q_core_daemon.h>

#include <jansson.h>

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* NUMBER(18) 正整数上限；strtoll/JSON 整数均在 int64 范围内。 */
#define ORG_ID_MAX 999999999999999999LL

static volatile sig_atomic_t g_stop = 0;
static q_http_t *g_srv = NULL;
static q_mapper_t *g_mapper = NULL;
static q_dbp_t *g_pool = NULL;
static q_reg_t *g_reg = NULL;

static void on_signal(int sig)
{
    if (sig == SIGINT || sig == SIGTERM)
    {
        g_stop = 1;
        if (g_srv != NULL)
            q_http_stop(g_srv);
    }
}

/* 一线程一 ctx：q_ctx_t 持有参数缓冲/结果集/事务连接，不能跨线程共享。 */
static q_ctx_t *ctx_for(void)
{
    static __thread q_ctx_t *t_ctx = NULL;
    if (t_ctx == NULL)
    {
        t_ctx = q_ctx_new(g_mapper, g_pool);
        if (getenv("Q_MAPPER_DEBUG") != NULL && strcmp(getenv("Q_MAPPER_DEBUG"), "1") == 0)
            q_ctx_debug(t_ctx, 1);
    }
    return t_ctx;
}

/* ---------------- 统一响应 ---------------- */

static int send_json(q_resp_t *resp, int http_code, int code, json_t *data, const char *msg)
{
    json_t *root = json_object();
    char *s;

    if (root == NULL)
        return q_resp_json(resp, 500, "{\"code\":500,\"msg\":\"oom\"}");
    json_object_set_new(root, "code", json_integer(code));
    if (msg != NULL && *msg != '\0')
        json_object_set_new(root, "msg", json_string(msg));
    json_object_set_new(root, "data", data != NULL ? data : json_null());

    s = json_dumps(root, JSON_COMPACT | JSON_ENSURE_ASCII);
    int rc = q_resp_json(resp, http_code, s != NULL ? s : "{\"code\":500}");
    free(s);
    json_decref(root);
    return rc;
}

static int json_err(q_resp_t *resp, int http_code, int code, const char *msg)
{
    return send_json(resp, http_code, code, NULL, msg);
}

/* ---------------- 参数校验 ---------------- */

static int parse_i64(const char *s, int64_t min, int64_t max, int64_t *out)
{
    char *end = NULL;
    long long v;

    if (s == NULL || *s == '\0')
        return 0;
    errno = 0;
    v = strtoll(s, &end, 10);
    if (errno != 0 || end == NULL || *end != '\0')
        return 0;
    if (v < min || v > max)
        return 0;
    *out = (int64_t)v;
    return 1;
}

static int parse_id(const char *s, int64_t *out)
{
    return parse_i64(s, 1, ORG_ID_MAX, out);
}

static int parse_range(const char *s, int def, int min, int max, int *out)
{
    char *end = NULL;
    long long v;

    if (s == NULL || *s == '\0')
    {
        *out = def;
        return 1;
    }
    errno = 0;
    v = strtoll(s, &end, 10);
    if (errno != 0 || end == NULL || *end != '\0')
        return 0;
    if (v < min || v > max)
        return 0;
    *out = (int)v;
    return 1;
}

static int hex_val(unsigned char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/*
 * 通过 q_req_query_len() 取原始值并复制到栈缓冲。
 * qboot 的 query 是未解码的原始字节，这里做 percent-decoding（加号转空格），
 * 否则机构名这类中文条件（%E7%B2%BE...）无法命中数据库。
 * 解码后长度不会超过原始长度，所以按原始 len 判断缓冲区上限即可。
 */
static const char *copy_query(q_req_t *req, const char *key, char *buf, size_t cap, int *overlong)
{
    size_t len = 0;
    const char *v = q_req_query_len(req, key, &len);
    size_t i, j = 0;

    if (v == NULL)
        return NULL;
    if (len >= cap)
    {
        *overlong = 1;
        return NULL;
    }

    for (i = 0; i < len; i++)
    {
        if (v[i] == '%' && i + 2 < len)
        {
            int hi = hex_val((unsigned char)v[i + 1]);
            int lo = hex_val((unsigned char)v[i + 2]);
            if (hi >= 0 && lo >= 0)
            {
                buf[j++] = (char)((hi << 4) | lo);
                i += 2;
                continue;
            }
        }
        buf[j++] = v[i] == '+' ? ' ' : v[i];
    }
    buf[j] = '\0';
    return buf;
}

static const char *body_str(json_t *o, const char *key, size_t max, int required, int *bad)
{
    json_t *v = json_object_get(o, key);
    const char *s;

    if (v == NULL || json_is_null(v))
    {
        if (required) *bad = 1;
        return NULL;
    }
    if (!json_is_string(v))
    {
        *bad = 1;
        return NULL;
    }
    s = json_string_value(v);
    if (max > 0 && strlen(s) > max)
    {
        *bad = 1;
        return NULL;
    }
    return s;
}

static int64_t body_i64(json_t *o, const char *key, int64_t def, int required,
                        int64_t min, int64_t max, int *bad)
{
    json_t *v = json_object_get(o, key);
    json_int_t n;

    if (v == NULL || json_is_null(v))
    {
        if (required) *bad = 1;
        return def;
    }
    if (!json_is_integer(v))
    {
        *bad = 1;
        return def;
    }
    n = json_integer_value(v);
    if (n < min || n > max)
    {
        *bad = 1;
        return def;
    }
    return (int64_t)n;
}

/* 判断可选字段是否真的提供了非 null 值，用于经纬度绑定 NULL 与 0 的区分。 */
static int body_has(json_t *o, const char *key)
{
    json_t *v = json_object_get(o, key);
    return v != NULL && !json_is_null(v);
}

static double body_real(json_t *o, const char *key, double def, int required,
                        double min, double max, int *bad)
{
    json_t *v = json_object_get(o, key);
    double d;

    if (v == NULL || json_is_null(v))
    {
        if (required) *bad = 1;
        return def;
    }
    if (!json_is_number(v))
    {
        *bad = 1;
        return def;
    }
    d = json_real_value(v);
    if (d < min || d > max)
    {
        *bad = 1;
        return def;
    }
    return d;
}

static json_t *parse_body(q_req_t *req, q_resp_t *resp)
{
    json_error_t jerr;
    json_t *body = json_loadb(q_req_body(req), q_req_body_len(req), 0, &jerr);

    if (body == NULL || !json_is_object(body))
    {
        if (body != NULL) json_decref(body);
        json_err(resp, 400, 400, "invalid json body");
        return NULL;
    }
    return body;
}

/* ---------------- 结果处理 ---------------- */

/* Oracle 默认返回大写列名，统一转成小写，便于 API 使用。 */
static void normalize_rows(json_t *rows)
{
    size_t n, i;

    if (!json_is_array(rows))
        return;
    n = json_array_size(rows);
    for (i = 0; i < n; i++)
    {
        json_t *row = json_array_get(rows, i);
        json_t *lower;
        const char *key;
        json_t *val;

        if (!json_is_object(row))
            continue;
        lower = json_object();
        if (lower == NULL)
            continue;
        json_object_foreach(row, key, val)
        {
            char buf[128];
            size_t j = 0;
            for (; key[j] != '\0' && j + 1 < sizeof(buf); j++)
                buf[j] = (char)tolower((unsigned char)key[j]);
            buf[j] = '\0';
            json_object_set(lower, buf, val);
        }
        json_array_set_new(rows, i, lower);
    }
}

static json_int_t json_count(const json_t *rows)
{
    json_t *one;
    json_t *v;

    if (!json_is_array(rows) || json_array_size(rows) == 0)
        return 0;
    one = json_array_get(rows, 0);
    if (!json_is_object(one))
        return 0;
    v = json_object_get(one, "total");
    if (v == NULL)
        v = json_object_get(one, "TOTAL");
    return json_is_number(v) ? json_integer_value(v) : 0;
}

/* 从 SELECT SEQ_ORG_ID.NEXTVAL 结果中取新 ID。 */
static int id_from_rows(json_t *rows, int64_t *id)
{
    json_t *row;
    json_t *v;

    if (!json_is_array(rows) || json_array_size(rows) == 0)
        return 0;
    row = json_array_get(rows, 0);
    if (!json_is_object(row))
        return 0;
    v = json_object_get(row, "id");
    if (v == NULL)
        v = json_object_get(row, "ID");
    if (!json_is_number(v))
        return 0;
    *id = (int64_t)json_integer_value(v);
    return *id > 0 && *id <= ORG_ID_MAX;
}

/* ---------------- 接口 ---------------- */

static int h_get_by_id(q_req_t *req, q_resp_t *resp, void *ud)
{
    (void)ud;
    int64_t id = 0;
    char err[256] = "";
    json_t *params = NULL;
    json_t *rows = NULL;
    json_t *one;
    int rc;

    if (!parse_id(q_req_param(req, "id"), &id))
        return json_err(resp, 400, 400, "invalid id");

    params = json_pack("{s:I}", "id", (json_int_t)id);
    if (q_ctx_query(ctx_for(), "org.getById", params, &rows, err, sizeof(err)) != Q_OK)
    {
        json_decref(params);
        return json_err(resp, 500, 500, err);
    }
    json_decref(params);

    normalize_rows(rows);
    if (json_array_size(rows) == 0)
    {
        json_decref(rows);
        return json_err(resp, 404, 404, "org not found");
    }

    one = json_incref(json_array_get(rows, 0));
    json_decref(rows);
    rc = send_json(resp, 200, 0, one, NULL);
    json_decref(one);
    return rc;
}

static int h_children(q_req_t *req, q_resp_t *resp, void *ud)
{
    (void)ud;
    char buf[32];
    int overlong = 0;
    int64_t parent_id = 0;
    char err[256] = "";
    const char *s;
    json_t *params = NULL;
    json_t *rows = NULL;

    s = copy_query(req, "parentId", buf, sizeof(buf), &overlong);
    if (overlong || !parse_i64(s, 0, ORG_ID_MAX, &parent_id))
        return json_err(resp, 400, 400, "invalid parentId");

    params = json_pack("{s:I}", "parentId", (json_int_t)parent_id);
    if (q_ctx_query(ctx_for(), "org.children", params, &rows, err, sizeof(err)) != Q_OK)
    {
        json_decref(params);
        return json_err(resp, 500, 500, err);
    }
    json_decref(params);

    normalize_rows(rows);
    return send_json(resp, 200, 0, rows, NULL);
}

static int h_search(q_req_t *req, q_resp_t *resp, void *ud)
{
    (void)ud;
    char name[257], short_name[129], pid[32], df[8], off[32], sz[32];
    int overlong = 0;
    int offset = 0, size = 20, delete_flag = 0;
    int64_t parent_id = 0;
    const char *org_name, *org_short_name, *parent_s, *delete_s;
    char err[256] = "";
    json_t *params = NULL, *count_rows = NULL, *rows = NULL, *data = NULL;

    org_name = copy_query(req, "orgName", name, sizeof(name), &overlong);
    org_short_name = copy_query(req, "orgShortName", short_name, sizeof(short_name), &overlong);
    parent_s = copy_query(req, "parentOrgId", pid, sizeof(pid), &overlong);
    delete_s = copy_query(req, "deleteFlag", df, sizeof(df), &overlong);
    if (overlong)
        return json_err(resp, 400, 400, "filter too long");

    const char *offset_s = copy_query(req, "offset", off, sizeof(off), &overlong);
    const char *size_s = copy_query(req, "size", sz, sizeof(sz), &overlong);
    if (overlong || !parse_range(offset_s, 0, 0, INT_MAX, &offset) ||
        !parse_range(size_s, 20, 1, 200, &size))
        return json_err(resp, 400, 400, "invalid offset or size");

    if (delete_s != NULL && *delete_s != '\0' && !parse_range(delete_s, 0, 0, 1, &delete_flag))
        return json_err(resp, 400, 400, "invalid deleteFlag");
    if (parent_s != NULL && *parent_s != '\0' && !parse_i64(parent_s, 0, ORG_ID_MAX, &parent_id))
        return json_err(resp, 400, 400, "invalid parentOrgId");

    params = json_object();
    json_object_set_new(params, "orgName", org_name != NULL ? json_string(org_name) : json_null());
    json_object_set_new(params, "orgShortName", org_short_name != NULL ? json_string(org_short_name) : json_null());
    json_object_set_new(params, "parentOrgId", (parent_s != NULL && *parent_s != '\0')
                        ? json_integer((json_int_t)parent_id) : json_null());
    json_object_set_new(params, "deleteFlag", json_integer(delete_flag));
    json_object_set_new(params, "offset", json_integer(offset));
    json_object_set_new(params, "size", json_integer(size));

    if (q_ctx_query(ctx_for(), "org.count", params, &count_rows, err, sizeof(err)) != Q_OK)
    {
        json_decref(params);
        return json_err(resp, 500, 500, err);
    }
    if (q_ctx_query(ctx_for(), "org.search", params, &rows, err, sizeof(err)) != Q_OK)
    {
        json_decref(params);
        json_decref(count_rows);
        return json_err(resp, 500, 500, err);
    }
    json_decref(params);

    normalize_rows(rows);
    data = json_pack("{s:I,s:i,s:i,s:o}", "total", (json_int_t)json_count(count_rows),
                     "offset", offset, "size", size, "items", rows);
    json_decref(count_rows);
    if (data == NULL)
    {
        json_decref(rows);
        return json_err(resp, 500, 500, "build response failed");
    }
    return send_json(resp, 200, 0, data, NULL);
}

/* POST /org 的字段校验与参数组装，create/update 共用。 */
static int build_write_params(json_t *body, int is_update, int64_t id,
                              const char *actor, json_t **out, int *bad)
{
    const char *org_name, *org_short_name;
    const char *phone_no, *fax_no, *address, *note_msg, *cnpc_org_id;
    int64_t parent_id;
    double lon, lat;
    json_t *p = json_object();

    if (p == NULL)
        return 0;

    org_name = body_str(body, "orgName", 256, 1, bad);
    org_short_name = body_str(body, "orgShortName", 128, 1, bad);
    parent_id = body_i64(body, "parentOrgId", 0, 1, 0, ORG_ID_MAX, bad);

    phone_no = body_str(body, "phoneNo", 32, 0, bad);
    fax_no = body_str(body, "faxNo", 32, 0, bad);
    address = body_str(body, "address", 256, 0, bad);
    note_msg = body_str(body, "noteMsg", 512, 0, bad);
    cnpc_org_id = body_str(body, "cnpcOrgId", 32, 0, bad);
    lon = body_real(body, "wgs84Lon", 0, 0, -180, 180, bad);
    lat = body_real(body, "wgs84Lat", 0, 0, -90, 90, bad);

    if (*bad)
    {
        json_decref(p);
        return 0;
    }

    json_object_set_new(p, "id", json_integer((json_int_t)id));
    json_object_set_new(p, "orgName", json_string(org_name));
    json_object_set_new(p, "orgShortName", json_string(org_short_name));
    json_object_set_new(p, "parentOrgId", json_integer((json_int_t)parent_id));
    json_object_set_new(p, is_update ? "modifyBy" : "createBy", json_string(actor));
    json_object_set_new(p, "phoneNo", phone_no != NULL ? json_string(phone_no) : json_null());
    json_object_set_new(p, "faxNo", fax_no != NULL ? json_string(fax_no) : json_null());
    json_object_set_new(p, "address", address != NULL ? json_string(address) : json_null());
    json_object_set_new(p, "noteMsg", note_msg != NULL ? json_string(note_msg) : json_null());
    json_object_set_new(p, "cnpcOrgId", cnpc_org_id != NULL ? json_string(cnpc_org_id) : json_null());
    json_object_set_new(p, "wgs84Lon", body_has(body, "wgs84Lon") ? json_real(lon) : json_null());
    json_object_set_new(p, "wgs84Lat", body_has(body, "wgs84Lat") ? json_real(lat) : json_null());

    *out = p;
    return 1;
}

static int h_create(q_req_t *req, q_resp_t *resp, void *ud)
{
    (void)ud;
    char err[256] = "";
    json_t *body = NULL, *empty = NULL, *id_rows = NULL, *params = NULL, *data = NULL;
    q_conn_t *tx = NULL;
    const char *create_by;
    int64_t id = 0;
    uint64_t affected = 0;
    int bad = 0;
    int http_code = 500, code = 500;
    const char *msg = "internal error";
    int rc;

    body = parse_body(req, resp);
    if (body == NULL) return 400;

    create_by = body_str(body, "createBy", 32, 1, &bad);
    if (bad)
    {
        json_decref(body);
        return json_err(resp, 400, 400, "invalid payload");
    }

    tx = q_ctx_tx(ctx_for(), err, sizeof(err));
    if (tx == NULL)
    {
        msg = err[0] != '\0' ? err : "begin transaction failed";
        goto fail;
    }

    empty = json_object();
    if (q_ctx_query(ctx_for(), "org.nextId", empty, &id_rows, err, sizeof(err)) != Q_OK)
    {
        msg = err;
        goto fail;
    }
    if (!id_from_rows(id_rows, &id))
    {
        msg = "cannot allocate org id from SEQ_ORG_ID";
        goto fail;
    }

    /* build_write_params 内部重复校验必填字段；createBy 已在这里取过。 */
    if (!build_write_params(body, 0, id, create_by, &params, &bad))
    {
        msg = "invalid payload";
        http_code = 400;
        code = 400;
        goto fail;
    }

    if (q_ctx_exec(ctx_for(), "org.insert", params, &affected, NULL, err, sizeof(err)) != Q_OK)
    {
        msg = err;
        goto fail;
    }
    if (affected != 1)
    {
        msg = "insert affected unexpected rows";
        goto fail;
    }
    if (q_tx_commit(tx) != Q_OK)
    {
        tx = NULL;
        msg = "commit failed";
        goto fail;
    }
    tx = NULL;

    data = json_pack("{s:I,s:I}", "id", (json_int_t)id, "affected", (json_int_t)affected);
    rc = send_json(resp, 201, 0, data, NULL);
    goto done;

fail:
    if (tx != NULL) q_tx_rollback(tx);
    rc = json_err(resp, http_code, code, msg);
done:
    if (data != NULL) json_decref(data);
    if (params != NULL) json_decref(params);
    if (id_rows != NULL) json_decref(id_rows);
    if (empty != NULL) json_decref(empty);
    if (body != NULL) json_decref(body);
    return rc;
}

static int h_update(q_req_t *req, q_resp_t *resp, void *ud)
{
    (void)ud;
    int64_t id = 0;
    char err[256] = "";
    json_t *body = NULL, *params = NULL, *data = NULL;
    q_conn_t *tx = NULL;
    const char *modify_by;
    uint64_t affected = 0;
    int bad = 0;
    int http_code = 500, code = 500;
    const char *msg = "internal error";
    int rc;

    if (!parse_id(q_req_param(req, "id"), &id))
        return json_err(resp, 400, 400, "invalid id");

    body = parse_body(req, resp);
    if (body == NULL) return 400;

    modify_by = body_str(body, "modifyBy", 32, 1, &bad);
    if (bad)
    {
        json_decref(body);
        return json_err(resp, 400, 400, "invalid payload");
    }

    tx = q_ctx_tx(ctx_for(), err, sizeof(err));
    if (tx == NULL)
    {
        msg = err[0] != '\0' ? err : "begin transaction failed";
        goto fail;
    }

    if (!build_write_params(body, 1, id, modify_by, &params, &bad))
    {
        msg = "invalid payload";
        http_code = 400;
        code = 400;
        goto fail;
    }

    if (q_ctx_exec(ctx_for(), "org.update", params, &affected, NULL, err, sizeof(err)) != Q_OK)
    {
        msg = err;
        goto fail;
    }
    if (affected == 0)
    {
        http_code = 404;
        code = 404;
        msg = "org not found";
        goto fail;
    }
    if (q_tx_commit(tx) != Q_OK)
    {
        tx = NULL;
        msg = "commit failed";
        goto fail;
    }
    tx = NULL;

    data = json_pack("{s:I,s:I}", "id", (json_int_t)id, "affected", (json_int_t)affected);
    rc = send_json(resp, 200, 0, data, NULL);
    goto done;

fail:
    if (tx != NULL) q_tx_rollback(tx);
    rc = json_err(resp, http_code, code, msg);
done:
    if (data != NULL) json_decref(data);
    if (params != NULL) json_decref(params);
    if (body != NULL) json_decref(body);
    return rc;
}

/* DELETE /org/:id?modifyBy=xxx —— 软删除，操作人必填。 */
static int h_delete(q_req_t *req, q_resp_t *resp, void *ud)
{
    (void)ud;
    int64_t id = 0;
    char actor[33];
    int overlong = 0;
    char err[256] = "";
    json_t *params = NULL, *data = NULL;
    q_conn_t *tx = NULL;
    uint64_t affected = 0;
    const char *modify_by;
    int http_code = 500, code = 500;
    const char *msg = "internal error";
    int rc;

    if (!parse_id(q_req_param(req, "id"), &id))
        return json_err(resp, 400, 400, "invalid id");

    modify_by = copy_query(req, "modifyBy", actor, sizeof(actor), &overlong);
    if (overlong || modify_by == NULL || *modify_by == '\0')
        return json_err(resp, 400, 400, "modifyBy is required");

    tx = q_ctx_tx(ctx_for(), err, sizeof(err));
    if (tx == NULL)
    {
        msg = err[0] != '\0' ? err : "begin transaction failed";
        goto fail;
    }

    params = json_pack("{s:I,s:s}", "id", (json_int_t)id, "modifyBy", modify_by);
    if (q_ctx_exec(ctx_for(), "org.delete", params, &affected, NULL, err, sizeof(err)) != Q_OK)
    {
        msg = err;
        goto fail;
    }
    if (affected == 0)
    {
        http_code = 404;
        code = 404;
        msg = "org not found";
        goto fail;
    }
    if (q_tx_commit(tx) != Q_OK)
    {
        tx = NULL;
        msg = "commit failed";
        goto fail;
    }
    tx = NULL;

    data = json_pack("{s:I,s:I}", "id", (json_int_t)id, "affected", (json_int_t)affected);
    rc = send_json(resp, 200, 0, data, NULL);
    goto done;

fail:
    if (tx != NULL) q_tx_rollback(tx);
    rc = json_err(resp, http_code, code, msg);
done:
    if (data != NULL) json_decref(data);
    if (params != NULL) json_decref(params);
    return rc;
}

/* ---------------- 启动期自检与配置 ---------------- */

static int require_statements(void)
{
    static const char *ids[] = {
        "org.getById", "org.children", "org.count", "org.search",
        "org.nextId", "org.insert", "org.update", "org.delete"
    };
    for (size_t i = 0; i < sizeof(ids) / sizeof(ids[0]); i++)
    {
        if (!q_mapper_has(g_mapper, ids[i]))
        {
            fprintf(stderr, "mapper statement missing: %s\n", ids[i]);
            return 0;
        }
    }
    return 1;
}

static const char *db_decrypt_password(q_conf_t *cf, const char *value,
                                       char *buf, size_t cap)
{
    const char *key_hex = getenv("Q_DB_PASSWORD_KEY");
    const char *key_file = q_conf_get(cf, "db", "password_key_file", NULL);

    if (q_crypto_password_decrypt(value, key_hex, key_file, buf, cap) != 0)
    {
        fprintf(stderr, "cannot decrypt db password\n");
        return NULL;
    }
    return buf;
}

static const char *db_secret_password(q_conf_t *cf, char *buf, size_t cap)
{
    const char *pw = getenv("Q_DB_PASSWORD");
    const char *path;
    const char *cfgpw;

    if (pw != NULL && *pw != '\0')
    {
        snprintf(buf, cap, "%s", pw);
        return buf;
    }

    path = q_conf_get(cf, "db", "password_file", NULL);
    if (path != NULL && *path != '\0')
    {
        char raw[512];
        FILE *fp = fopen(path, "rb");
        size_t n;

        if (fp == NULL)
        {
            fprintf(stderr, "cannot read db password file: %s\n", path);
            return NULL;
        }
        if (fgets(raw, sizeof(raw), fp) == NULL)
        {
            fclose(fp);
            return NULL;
        }
        fclose(fp);

        n = strlen(raw);
        while (n > 0 && (raw[n - 1] == '\n' || raw[n - 1] == '\r')) raw[--n] = '\0';
        if (n == 0) return NULL;

        if (q_crypto_password_is_encrypted(raw))
            return db_decrypt_password(cf, raw, buf, cap);
        snprintf(buf, cap, "%s", raw);
        return buf;
    }

    cfgpw = q_conf_get(cf, "db", "password", NULL);
    if (cfgpw != NULL && *cfgpw != '\0')
    {
        if (!q_crypto_password_is_encrypted(cfgpw))
        {
            fprintf(stderr, "db.password must be encrypted with %s prefix\n",
                    Q_CRYPTO_PASSWORD_PREFIX);
            return NULL;
        }
        return db_decrypt_password(cf, cfgpw, buf, cap);
    }
    return NULL;
}

static void db_uri_encode(const char *s, char *out, size_t cap)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t i, j = 0;

    if (s == NULL || cap == 0) return;
    for (i = 0; s[i] != '\0' && j + 4 < cap; i++)
    {
        unsigned char c = (unsigned char)s[i];
        int unreserved = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                         (c >= '0' && c <= '9') ||
                         c == '-' || c == '_' || c == '.' || c == '~';
        if (unreserved)
            out[j++] = (char)c;
        else
        {
            out[j++] = '%';
            out[j++] = hex[(c >> 4) & 0xF];
            out[j++] = hex[c & 0xF];
        }
    }
    out[j] = '\0';
}

static int db_url_inject_password(const char *url, const char *pw,
                                  const char *default_user,
                                  char *out, size_t cap)
{
    const char *scheme = strstr(url, "://");
    const char *authority, *tail, *at;
    char enc[512];
    int n;

    if (scheme == NULL || cap == 0) return -1;
    authority = scheme + 3;
    tail = authority + strcspn(authority, "/?#");
    at = memchr(authority, '@', (size_t)(tail - authority));
    db_uri_encode(pw, enc, sizeof(enc));

    if (at != NULL)
    {
        const char *colon = memchr(authority, ':', (size_t)(at - authority));
        size_t userlen = colon != NULL ? (size_t)(colon - authority)
                                       : (size_t)(at - authority);
        if (userlen == 0 && default_user != NULL && *default_user != '\0')
        {
            char uenc[128];
            db_uri_encode(default_user, uenc, sizeof(uenc));
            n = snprintf(out, cap, "%.*s%s:%s%s",
                         (int)(authority - url), url, uenc, enc, at);
        }
        else
        {
            n = snprintf(out, cap, "%.*s%.*s:%s%s",
                         (int)(authority - url), url, (int)userlen,
                         authority, enc, at);
        }
    }
    else
    {
        char uenc[128];
        db_uri_encode(default_user != NULL ? default_user : "", uenc, sizeof(uenc));
        n = snprintf(out, cap, "%.*s%s:%s@%s",
                     (int)(authority - url), url, uenc, enc, authority);
    }
    return (n >= 0 && (size_t)n < cap) ? 0 : -1;
}

static const char *db_url_build(q_conf_t *cf, char *buf, size_t cap)
{
    const char *url = q_conf_get(cf, "db", "url", NULL);
    const char *password_file = q_conf_get(cf, "db", "password_file", NULL);
    const char *password_cfg = q_conf_get(cf, "db", "password", NULL);
    char base[1024];
    char pwbuf[128];
    const char *pw;

    if (url != NULL && *url != '\0')
        snprintf(base, sizeof(base), "%s", url);
    else
    {
        const char *driver = q_conf_get(cf, "db", "driver", "oracle");
        const char *host = q_conf_get(cf, "db", "host", "127.0.0.1");
        int port = q_conf_get_int(cf, "db", "port", 1521);
        const char *service = q_conf_get(cf, "db", "service", "vms3");
        const char *user = q_conf_get(cf, "db", "user", "db_vmsadm");
        snprintf(base, sizeof(base), "%s://%s@%s:%d/%s",
                 driver, user, host, port, service);
    }

    pw = db_secret_password(cf, pwbuf, sizeof(pwbuf));
    if (pw == NULL &&
        ((password_file != NULL && *password_file != '\0') ||
         (password_cfg != NULL && *password_cfg != '\0')))
    {
        fprintf(stderr, "db password configured but cannot be resolved\n");
        return NULL;
    }
    if (pw == NULL)
    {
        snprintf(buf, cap, "%s", base);
        return buf;
    }

    if (db_url_inject_password(base, pw,
                               q_conf_get(cf, "db", "user", NULL), buf, cap) != 0)
    {
        fprintf(stderr, "cannot build database url with secret password\n");
        return NULL;
    }
    return buf;
}

static const char *db_url_with_charset(q_conf_t *cf, const char *url,
                                       char *buf, size_t cap)
{
    const char *charset = q_conf_get(cf, "db", "charset", NULL);

    if (url == NULL || charset == NULL || *charset == '\0') return url;
    snprintf(buf, cap, "%s%ccharset=%s", url,
             strchr(url, '?') != NULL ? '&' : '?', charset);
    return buf;
}

int main(int argc, char **argv)
{
    const char *cfgpath = (argc > 1) ? argv[1] : "conf/org_service.ini";
    q_conf_t *cf;
    const char *name;
    const char *dburl;
    const char *charset;
    char dburl_buf[1024];
    char dburl_charset_buf[1200];
    const char *mpdir;
    char err[256] = "";
    int port, io_threads, npool, idle;
    int httpc_inited = 0;
    int rc;

    cf = q_conf_load(cfgpath);
    if (cf == NULL)
    {
        fprintf(stderr, "cannot load config: %s\n", cfgpath);
        return 1;
    }

    if (daemon_background() != 0)
        return 1;
    name = q_conf_get(cf, "server", "name", "org-service");
    port = q_conf_get_int(cf, "server", "port", 8086);
    io_threads = q_conf_get_int(cf, "server", "io_threads", 4);

    q_log_init(q_conf_get(cf, "log", "dir", "logs"), name,
               q_log_level_from_str(q_conf_get(cf, "log", "level", "info")));
    q_log_add_cat("sql", 64 * 1024 * 1024, 7);
    q_log_add_cat("org", 64 * 1024 * 1024, 7);

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGPIPE, SIG_IGN);

    rc = q_db_register_oracle();
    if (rc != Q_OK && rc != Q_ERR_EXIST)
    {
        fprintf(stderr, "register oracle driver failed: %d\n", rc);
        return 1;
    }

    dburl = db_url_build(cf, dburl_buf, sizeof(dburl_buf));
    if (dburl == NULL) return 1;
    dburl = db_url_with_charset(cf, dburl, dburl_charset_buf, sizeof(dburl_charset_buf));
    charset = q_conf_get(cf, "db", "charset", "AL32UTF8");
    npool = q_conf_get_int(cf, "db", "pool", 8);
    idle = q_conf_get_int(cf, "db", "idle_secs", 60);

    g_pool = q_dbp_new(dburl, npool, idle, io_threads);
    if (g_pool == NULL)
    {
        fprintf(stderr, "cannot create oracle connection pool\n");
        return 1;
    }
    q_info("oracle connection pool ready, charset=%s", charset);

    mpdir = q_conf_get(cf, "mapper", "dir", "mapper");
    g_mapper = q_mapper_load(mpdir);
    if (g_mapper == NULL || !require_statements())
    {
        fprintf(stderr, "cannot load mapper from %s\n", mpdir);
        return 1;
    }
    q_info("mapper ready: %d statement(s)", q_mapper_size(g_mapper));

    g_srv = q_http_new(port, io_threads);
    if (g_srv == NULL)
    {
        fprintf(stderr, "cannot create http server\n");
        return 1;
    }

    q_http_route_health(g_srv);
    /* 静态路由在前，:id 路径参数路由在后。 */
    q_http_route(g_srv, "GET", "/org/search", h_search, NULL);
    q_http_route(g_srv, "GET", "/org/children", h_children, NULL);
    q_http_route(g_srv, "GET", "/org/:id", h_get_by_id, NULL);
    q_http_route(g_srv, "POST", "/org", h_create, NULL);
    q_http_route(g_srv, "PUT", "/org/:id", h_update, NULL);
    q_http_route(g_srv, "DELETE", "/org/:id", h_delete, NULL);

    if (q_conf_get_bool(cf, "consul", "enable", 0))
    {
        const char *const tags[] = { "v1", "org" };
        const char *reg_service = q_conf_get(cf, "consul", "service", "org-service");
        q_reg_cfg_t rcfg = {
            .consul_addr = q_conf_get(cf, "consul", "addr", "127.0.0.1:8500"),
            .service     = reg_service,
            .host        = q_conf_get(cf, "consul", "host", "127.0.0.1"),
            .port        = port,
            .tags        = tags,
            .ntags       = 2,
            .ttl_secs    = q_conf_get_int(cf, "consul", "ttl", 10)
        };

        q_httpc_global_init();
        httpc_inited = 1;

        g_reg = q_reg_new(&rcfg);
        if (g_reg == NULL || q_reg_start(g_reg, err, sizeof(err)) != Q_OK)
        {
            if (err[0] == '\0') snprintf(err, sizeof(err), "q_reg_new failed");
            q_error("consul register failed: %s (service continues without gateway)", err);
            if (g_reg != NULL)
            {
                q_reg_free(g_reg);
                g_reg = NULL;
            }
        }
        else
        {
            q_info("registered to consul: %s -> %s:%d", reg_service, rcfg.host, port);
        }
    }

    q_info("%s listening on %d (io_threads=%d)", name, port, io_threads);
    printf("%s listening on %d\n", name, port);

    q_http_run(g_srv);

    q_info("shutting down");
    if (g_reg != NULL)
    {
        q_reg_stop(g_reg);
        q_reg_free(g_reg);
        g_reg = NULL;
    }
    if (httpc_inited) q_httpc_global_cleanup();
    q_http_free(g_srv);
    q_mapper_free(g_mapper);
    q_dbp_free(g_pool);
    q_conf_free(cf);
    q_log_close();
    (void)g_stop;
    return 0;
}
