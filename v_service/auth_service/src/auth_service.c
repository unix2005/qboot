/*
 * auth-service —— 系统权限模块 HTTP 服务。
 *
 * 表结构来自 v_service/vehicle_v4/vehicle_v4.sql：
 *   S_ROLE_INFO / S_PERMISSION / S_ROLE_FUNC / S_ROLE_PERMISSION /
 *   S_DATA_PERMISSION / S_USER_ROLE / S_USER_DATA_PERMISSION
 *
 * 关键约定：
 *   1. 全部表用 DELETE_FLAG 做软删除，查询只认 DELETE_FLAG = 0；
 *   2. VARCHAR2(36) 主键（角色/权限/关联表）由服务端生成 UUID v4，
 *      S_ROLE_FUNC 没有独立主键，用 ROLE_ID + FUNC_ID 定位；
 *   3. 数据库密码按 qboot 安全注入：Q_DB_PASSWORD / Q_DB_PASSWORD_FILE /
 *      [db] password_file（可 enc:v1: 密文），密钥从环境变量注入。
 *
 * 骨架与 dict_service / org_service 一致。
 */

#include <q_conf.h>
#include <q_db.h>
#include <q_http.h>
#include <q_httpc.h>
#include <q_log.h>
#include <q_mapper.h>
#include <q_reg.h>
#include <q_crypto.h>
#include <q_uuid.h>

#include <jansson.h>

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

static int valid_id(const char *s, size_t max)
{
    return s != NULL && *s != '\0' && strlen(s) <= max;
}

static int parse_i64(const char *s, int64_t min, int64_t max, int64_t *out)
{
    char *end = NULL;
    long long v;

    if (s == NULL || *s == '\0') return 0;
    errno = 0;
    v = strtoll(s, &end, 10);
    if (errno != 0 || end == NULL || *end != '\0' || v < min || v > max)
        return 0;
    *out = (int64_t)v;
    return 1;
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
    if (errno != 0 || end == NULL || *end != '\0' || v < min || v > max)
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

/* qboot 的 query 未做 URL 解码，这里补 percent-decoding（加号转空格）。 */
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

static int body_int(json_t *o, const char *key, int def, int required,
                    int min, int max, int *bad)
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
    return (int)n;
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
    if (v == NULL) v = json_object_get(one, "TOTAL");
    return json_is_number(v) ? json_integer_value(v) : 0;
}

/* 单条查询公共处理：校验 -> q_ctx_query -> 404/200。 */
static int query_one(q_resp_t *resp, const char *stmt, json_t *params,
                     const char *not_found_msg)
{
    char err[256] = "";
    json_t *rows = NULL;
    json_t *one;
    int rc;

    if (q_ctx_query(ctx_for(), stmt, params, &rows, err, sizeof(err)) != Q_OK)
    {
        json_decref(params);
        return json_err(resp, 500, 500, err);
    }
    json_decref(params);

    normalize_rows(rows);
    if (json_array_size(rows) == 0)
    {
        json_decref(rows);
        return json_err(resp, 404, 404, not_found_msg);
    }
    one = json_incref(json_array_get(rows, 0));
    json_decref(rows);
    rc = send_json(resp, 200, 0, one, NULL);
    json_decref(one);
    return rc;
}

/* ---------------- DML 事务封装 ---------------- */

/*
 * q_ctx_exec() 只执行语句，不会提交；未提交的写入仅当前会话可见，进程重启即回滚。
 * 参照 dict_service/org_service 的写法：写操作统一开启事务 -> 执行 -> 提交，
 * 任一步失败则回滚（commit 内部已归还连接，失败时不能再 rollback）。
 */
static int exec_commit(const char *id, json_t *params, uint64_t *affected,
                       uint64_t *insert_id, char *err, size_t errlen)
{
    q_conn_t *tx = q_ctx_tx(ctx_for(), err, errlen);
    int rc;

    if (tx == NULL) return Q_ERR_INVAL; /* q_ctx_tx 已写入 err */
    rc = q_ctx_exec(ctx_for(), id, params, affected, insert_id, err, errlen);
    if (rc != Q_OK)
    {
        q_tx_rollback(tx);
        return rc;
    }
    if (q_tx_commit(tx) != Q_OK)
    {
        snprintf(err, errlen, "%s: commit failed", id);
        return Q_ERR_INVAL;
    }
    return Q_OK;
}

/* ---------------- 角色 s_role_info ---------------- */

static int h_role_search(q_req_t *req, q_resp_t *resp, void *ud)
{
    (void)ud;
    char code[33], name[129], off[32], sz[32];
    int overlong = 0, offset = 0, size = 20;
    const char *role_code, *role_name;
    char err[256] = "";
    json_t *params = NULL, *count_rows = NULL, *rows = NULL, *data = NULL;

    role_code = copy_query(req, "roleCode", code, sizeof(code), &overlong);
    role_name = copy_query(req, "roleName", name, sizeof(name), &overlong);
    if (overlong) return json_err(resp, 400, 400, "filter too long");
    if (!parse_range(copy_query(req, "offset", off, sizeof(off), &overlong), 0, 0, INT_MAX, &offset) ||
        !parse_range(copy_query(req, "size", sz, sizeof(sz), &overlong), 20, 1, 200, &size) || overlong)
        return json_err(resp, 400, 400, "invalid offset or size");

    params = json_object();
    json_object_set_new(params, "roleCode", role_code != NULL ? json_string(role_code) : json_null());
    json_object_set_new(params, "roleName", role_name != NULL ? json_string(role_name) : json_null());
    json_object_set_new(params, "offset", json_integer(offset));
    json_object_set_new(params, "size", json_integer(size));

    if (q_ctx_query(ctx_for(), "auth.role.count", params, &count_rows, err, sizeof(err)) != Q_OK ||
        q_ctx_query(ctx_for(), "auth.role.search", params, &rows, err, sizeof(err)) != Q_OK)
    {
        json_decref(params);
        if (count_rows != NULL) json_decref(count_rows);
        return json_err(resp, 500, 500, err);
    }
    json_decref(params);
    normalize_rows(rows);
    data = json_pack("{s:I,s:i,s:i,s:o}", "total", (json_int_t)json_count(count_rows),
                     "offset", offset, "size", size, "items", rows);
    json_decref(count_rows);
    if (data == NULL) { json_decref(rows); return json_err(resp, 500, 500, "build response failed"); }
    return send_json(resp, 200, 0, data, NULL);
}

static int h_role_get(q_req_t *req, q_resp_t *resp, void *ud)
{
    (void)ud;
    const char *id = q_req_param(req, "id");
    if (!valid_id(id, 36)) return json_err(resp, 400, 400, "invalid id");
    return query_one(resp, "auth.role.getById", json_pack("{s:s}", "id", id), "role not found");
}

static int h_role_create(q_req_t *req, q_resp_t *resp, void *ud)
{
    (void)ud;
    char err[256] = "", uuid[Q_UUID_BUF_LEN];
    json_t *body = NULL, *params = NULL, *data = NULL;
    const char *code, *name, *desc, *create_by, *note;
    int sort_no, bad = 0;
    uint64_t affected = 0;
    int rc;

    body = parse_body(req, resp);
    if (body == NULL) return 400;
    code = body_str(body, "roleCode", 32, 1, &bad);
    name = body_str(body, "roleName", 128, 1, &bad);
    desc = body_str(body, "roleDesc", 512, 0, &bad);
    create_by = body_str(body, "createBy", 32, 1, &bad);
    note = body_str(body, "noteMsg", 512, 0, &bad);
    sort_no = body_int(body, "roleSortNo", 0, 0, 0, 99999999, &bad);
    if (bad) { json_decref(body); return json_err(resp, 400, 400, "invalid payload"); }
    if (q_uuid_v4(uuid) != 0) { json_decref(body); return json_err(resp, 500, 500, "uuid generation failed"); }

    params = json_pack("{s:s,s:s,s:s,s:s,s:i,s:s,s:s}",
                       "roleId", uuid, "roleCode", code, "roleName", name,
                       "roleDesc", desc ? desc : "", "roleSortNo", sort_no,
                       "createBy", create_by, "noteMsg", note ? note : "");
    if (exec_commit("auth.role.insert", params, &affected, NULL, err, sizeof(err)) != Q_OK ||
        affected != 1)
    {
        json_decref(params); json_decref(body);
        return json_err(resp, 500, 500, err[0] != '\0' ? err : "insert affected unexpected rows");
    }
    json_decref(params); json_decref(body);
    data = json_pack("{s:s,s:I}", "roleId", uuid, "affected", (json_int_t)affected);
    rc = send_json(resp, 201, 0, data, NULL);
    json_decref(data);
    return rc;
}

static int h_role_update(q_req_t *req, q_resp_t *resp, void *ud)
{
    (void)ud;
    const char *id = q_req_param(req, "id");
    char err[256] = "";
    json_t *body = NULL, *params = NULL, *data = NULL;
    const char *code, *name, *desc, *modify_by, *note;
    int sort_no, bad = 0;
    uint64_t affected = 0;
    int rc;

    if (!valid_id(id, 36)) return json_err(resp, 400, 400, "invalid id");
    body = parse_body(req, resp);
    if (body == NULL) return 400;
    code = body_str(body, "roleCode", 32, 1, &bad);
    name = body_str(body, "roleName", 128, 1, &bad);
    desc = body_str(body, "roleDesc", 512, 0, &bad);
    modify_by = body_str(body, "modifyBy", 32, 1, &bad);
    note = body_str(body, "noteMsg", 512, 0, &bad);
    sort_no = body_int(body, "roleSortNo", 0, 0, 0, 99999999, &bad);
    if (bad) { json_decref(body); return json_err(resp, 400, 400, "invalid payload"); }

    params = json_object();
    json_object_set_new(params, "id", json_string(id));
    json_object_set_new(params, "roleCode", json_string(code));
    json_object_set_new(params, "roleName", json_string(name));
    json_object_set_new(params, "roleDesc", json_string(desc != NULL ? desc : ""));
    json_object_set_new(params, "roleSortNo", json_integer(sort_no));
    json_object_set_new(params, "noteMsg", json_string(note != NULL ? note : ""));
    json_object_set_new(params, "modifyBy", json_string(modify_by));
    if (exec_commit("auth.role.update", params, &affected, NULL, err, sizeof(err)) != Q_OK)
    {
        json_decref(params); json_decref(body);
        return json_err(resp, 500, 500, err);
    }
    json_decref(params); json_decref(body);
    if (affected == 0) return json_err(resp, 404, 404, "role not found");
    data = json_pack("{s:s,s:I}", "roleId", id, "affected", (json_int_t)affected);
    rc = send_json(resp, 200, 0, data, NULL);
    json_decref(data);
    return rc;
}

/* ---------------- 权限点 s_permission ---------------- */

static int h_perm_search(q_req_t *req, q_resp_t *resp, void *ud)
{
    (void)ud;
    char code[129], name[129], parent[37], off[32], sz[32], tp[8];
    int overlong = 0, offset = 0, size = 20, perm_type = 0;
    const char *perm_code, *perm_name, *parent_id, *type_s;
    char err[256] = "";
    json_t *params = NULL, *count_rows = NULL, *rows = NULL, *data = NULL;

    perm_code = copy_query(req, "permCode", code, sizeof(code), &overlong);
    perm_name = copy_query(req, "permName", name, sizeof(name), &overlong);
    parent_id = copy_query(req, "parentId", parent, sizeof(parent), &overlong);
    type_s = copy_query(req, "permType", tp, sizeof(tp), &overlong);
    if (overlong) return json_err(resp, 400, 400, "filter too long");
    if (type_s != NULL && *type_s != '\0' && !parse_range(type_s, 1, 1, 4, &perm_type))
        return json_err(resp, 400, 400, "invalid permType");
    if (!parse_range(copy_query(req, "offset", off, sizeof(off), &overlong), 0, 0, INT_MAX, &offset) ||
        !parse_range(copy_query(req, "size", sz, sizeof(sz), &overlong), 20, 1, 200, &size) || overlong)
        return json_err(resp, 400, 400, "invalid offset or size");

    params = json_object();
    json_object_set_new(params, "permCode", perm_code != NULL ? json_string(perm_code) : json_null());
    json_object_set_new(params, "permName", perm_name != NULL ? json_string(perm_name) : json_null());
    json_object_set_new(params, "parentId", parent_id != NULL ? json_string(parent_id) : json_null());
    json_object_set_new(params, "permType", (type_s != NULL && *type_s != '\0') ? json_integer(perm_type) : json_null());
    json_object_set_new(params, "offset", json_integer(offset));
    json_object_set_new(params, "size", json_integer(size));

    if (q_ctx_query(ctx_for(), "auth.perm.count", params, &count_rows, err, sizeof(err)) != Q_OK ||
        q_ctx_query(ctx_for(), "auth.perm.search", params, &rows, err, sizeof(err)) != Q_OK)
    {
        json_decref(params);
        if (count_rows != NULL) json_decref(count_rows);
        return json_err(resp, 500, 500, err);
    }
    json_decref(params);
    normalize_rows(rows);
    data = json_pack("{s:I,s:i,s:i,s:o}", "total", (json_int_t)json_count(count_rows),
                     "offset", offset, "size", size, "items", rows);
    json_decref(count_rows);
    if (data == NULL) { json_decref(rows); return json_err(resp, 500, 500, "build response failed"); }
    return send_json(resp, 200, 0, data, NULL);
}

static int h_perm_children(q_req_t *req, q_resp_t *resp, void *ud)
{
    (void)ud;
    char parent[37];
    int overlong = 0;
    const char *parent_id = copy_query(req, "parentId", parent, sizeof(parent), &overlong);
    char err[256] = "";
    json_t *params, *rows = NULL;

    if (overlong || (parent_id != NULL && !valid_id(parent_id, 36)))
        return json_err(resp, 400, 400, "invalid parentId");
    params = json_pack("{s:s}", "parentId", parent_id != NULL ? parent_id : "");
    if (q_ctx_query(ctx_for(), "auth.perm.children", params, &rows, err, sizeof(err)) != Q_OK)
    {
        json_decref(params);
        return json_err(resp, 500, 500, err);
    }
    json_decref(params);
    normalize_rows(rows);
    return send_json(resp, 200, 0, rows, NULL);
}

static int h_perm_get(q_req_t *req, q_resp_t *resp, void *ud)
{
    (void)ud;
    const char *id = q_req_param(req, "id");
    if (!valid_id(id, 36)) return json_err(resp, 400, 400, "invalid id");
    return query_one(resp, "auth.perm.getById", json_pack("{s:s}", "id", id), "permission not found");
}

static int h_perm_create(q_req_t *req, q_resp_t *resp, void *ud)
{
    (void)ud;
    char err[256] = "", uuid[Q_UUID_BUF_LEN];
    json_t *body = NULL, *params = NULL, *data = NULL;
    const char *code, *name, *parent, *menu, *comp, *icon, *create_by, *note;
    int perm_type, sort_order, bad = 0;
    uint64_t affected = 0;
    int rc;

    body = parse_body(req, resp);
    if (body == NULL) return 400;
    code = body_str(body, "permCode", 128, 1, &bad);
    name = body_str(body, "permName", 128, 1, &bad);
    perm_type = body_int(body, "permType", 0, 1, 1, 4, &bad);
    parent = body_str(body, "parentId", 36, 0, &bad);
    menu = body_str(body, "menuPath", 256, 0, &bad);
    comp = body_str(body, "compPath", 256, 0, &bad);
    icon = body_str(body, "iconPath", 256, 0, &bad);
    sort_order = body_int(body, "sortOrder", 0, 0, 0, 99999999, &bad);
    create_by = body_str(body, "createBy", 32, 1, &bad);
    note = body_str(body, "noteMsg", 512, 0, &bad);
    if (bad) { json_decref(body); return json_err(resp, 400, 400, "invalid payload"); }
    if (q_uuid_v4(uuid) != 0) { json_decref(body); return json_err(resp, 500, 500, "generate uuid failed"); }

    params = json_object();
    json_object_set_new(params, "permId", json_string(uuid));
    json_object_set_new(params, "parentId", parent != NULL ? json_string(parent) : json_null());
    json_object_set_new(params, "permCode", json_string(code));
    json_object_set_new(params, "permName", json_string(name));
    json_object_set_new(params, "permType", json_integer(perm_type));
    json_object_set_new(params, "menuPath", menu != NULL ? json_string(menu) : json_null());
    json_object_set_new(params, "compPath", comp != NULL ? json_string(comp) : json_null());
    json_object_set_new(params, "iconPath", icon != NULL ? json_string(icon) : json_null());
    json_object_set_new(params, "sortOrder", json_integer(sort_order));
    json_object_set_new(params, "createBy", json_string(create_by));
    json_object_set_new(params, "noteMsg", note != NULL ? json_string(note) : json_null());

    if (exec_commit("auth.perm.insert", params, &affected, NULL, err, sizeof(err)) != Q_OK)
    {
        json_decref(params); json_decref(body);
        return json_err(resp, 500, 500, err);
    }
    json_decref(params);
    json_decref(body);
    data = json_pack("{s:s,s:I}", "id", uuid, "affected", (json_int_t)affected);
    rc = send_json(resp, 201, 0, data, NULL);
    json_decref(data);
    return rc;
}

static int h_perm_update(q_req_t *req, q_resp_t *resp, void *ud)
{
    (void)ud;
    const char *id = q_req_param(req, "id");
    char err[256] = "";
    json_t *body = NULL, *params = NULL, *data = NULL;
    const char *code, *name, *parent, *menu, *comp, *icon, *modify_by, *note;
    int perm_type, sort_order, bad = 0;
    uint64_t affected = 0;
    int rc;

    if (!valid_id(id, 36)) return json_err(resp, 400, 400, "invalid id");
    body = parse_body(req, resp);
    if (body == NULL) return 400;
    code = body_str(body, "permCode", 128, 1, &bad);
    name = body_str(body, "permName", 128, 1, &bad);
    perm_type = body_int(body, "permType", 0, 1, 1, 4, &bad);
    parent = body_str(body, "parentId", 36, 0, &bad);
    menu = body_str(body, "menuPath", 256, 0, &bad);
    comp = body_str(body, "compPath", 256, 0, &bad);
    icon = body_str(body, "iconPath", 256, 0, &bad);
    sort_order = body_int(body, "sortOrder", 0, 0, 0, 99999999, &bad);
    modify_by = body_str(body, "modifyBy", 32, 1, &bad);
    note = body_str(body, "noteMsg", 512, 0, &bad);
    if (bad) { json_decref(body); return json_err(resp, 400, 400, "invalid payload"); }

    params = json_pack("{s:s,s:s,s:s,s:i,s:s,s:s,s:s,s:i,s:s,s:s}",
                       "id", id, "permCode", code, "permName", name,
                       "permType", perm_type, "parentId", parent ? parent : "",
                       "menuPath", menu ? menu : "", "compPath", comp ? comp : "",
                       "iconPath", icon ? icon : "", "sortOrder", sort_order,
                       "noteMsg", note ? note : "", "modifyBy", modify_by);
    if (exec_commit("auth.perm.update", params, &affected, NULL, err, sizeof(err)) != Q_OK)
    {
        json_decref(params); json_decref(body);
        return json_err(resp, 500, 500, err);
    }
    json_decref(params);
    json_decref(body);
    if (affected == 0) return json_err(resp, 404, 404, "permission not found");
    data = json_pack("{s:s,s:I}", "id", id, "affected", (json_int_t)affected);
    rc = send_json(resp, 200, 0, data, NULL);
    json_decref(data);
    return rc;
}

/* ---------------- 通用关联表 handler ---------------- */

typedef struct {
    const char *prefix;       /* mapper 前缀，如 "auth.rolePerm" */
    const char *owner_key;    /* 归属字段："roleId" 或 "userCode" */
    size_t owner_max;         /* 归属字段最大长度 */
    const char *ref_key;      /* 第二引用字段："permId"/"roleId"，NULL 表示无 */
    int has_data;             /* 是否包含 dataType / dataId */
    const char *owner_label;  /* query 参数名（同 owner_key） */
} entity_t;

static const entity_t ENT_ROLE_PERM =
    { "auth.rolePerm", "roleId", 36, "permId", 0, "roleId" };
static const entity_t ENT_DATA_PERM =
    { "auth.dataPerm", "roleId", 36, NULL, 1, "roleId" };
static const entity_t ENT_USER_ROLE =
    { "auth.userRole", "userCode", 32, "roleId", 0, "userCode" };
static const entity_t ENT_USER_DATA_PERM =
    { "auth.userDataPerm", "userCode", 32, NULL, 1, "userCode" };

static void entity_stmt(char *buf, size_t cap, const entity_t *e, const char *op)
{
    snprintf(buf, cap, "%s.%s", e->prefix, op);
}

/* GET /auth/xxx?s=... —— 按归属查询有效关联列表。 */
static int h_entity_list(q_req_t *req, q_resp_t *resp, void *ud)
{
    const entity_t *e = (const entity_t *)ud;
    char buf[64];
    int overlong = 0;
    const char *v;
    char stmt[96], err[256] = "";
    json_t *params, *rows = NULL;

    v = copy_query(req, e->owner_label, buf, sizeof(buf), &overlong);
    if (overlong || !valid_id(v, e->owner_max))
        return json_err(resp, 400, 400, "invalid owner");
    params = json_pack("{s:s}", e->owner_key, v);
    entity_stmt(stmt, sizeof(stmt), e, "list");
    if (q_ctx_query(ctx_for(), stmt, params, &rows, err, sizeof(err)) != Q_OK)
    {
        json_decref(params);
        return json_err(resp, 500, 500, err);
    }
    json_decref(params);
    normalize_rows(rows);
    return send_json(resp, 200, 0, rows, NULL);
}

/* GET /auth/xxx/:id —— 单条关联。 */
static int h_entity_get(q_req_t *req, q_resp_t *resp, void *ud)
{
    const entity_t *e = (const entity_t *)ud;
    const char *id = q_req_param(req, "id");
    char stmt[96];
    json_t *params;

    if (!valid_id(id, 36)) return json_err(resp, 400, 400, "invalid id");
    entity_stmt(stmt, sizeof(stmt), e, "getById");
    params = json_pack("{s:s}", "id", id);
    return query_one(resp, stmt, params, "record not found");
}

/* POST /auth/xxx —— 创建关联（UUID 主键）。 */
static int h_entity_create(q_req_t *req, q_resp_t *resp, void *ud)
{
    const entity_t *e = (const entity_t *)ud;
    char err[256] = "", uuid[Q_UUID_BUF_LEN];
    json_t *body = NULL, *params = NULL, *data = NULL;
    const char *owner, *ref = NULL, *data_type = NULL, *data_id = NULL;
    const char *create_by, *note;
    int bad = 0;
    uint64_t affected = 0;
    char stmt[96];
    int rc;

    body = parse_body(req, resp);
    if (body == NULL) return 400;
    owner = body_str(body, e->owner_key, e->owner_max, 1, &bad);
    if (e->ref_key != NULL)
        ref = body_str(body, e->ref_key, 36, 1, &bad);
    if (e->has_data)
    {
        data_type = body_str(body, "dataType", 64, 1, &bad);
        data_id = body_str(body, "dataId", 36, 1, &bad);
    }
    create_by = body_str(body, "createBy", 32, 1, &bad);
    note = body_str(body, "noteMsg", 512, 0, &bad);
    if (bad) { json_decref(body); return json_err(resp, 400, 400, "invalid payload"); }
    if (q_uuid_v4(uuid) != 0) { json_decref(body); return json_err(resp, 500, 500, "generate uuid failed"); }

    params = json_object();
    json_object_set_new(params, "id", json_string(uuid));
    json_object_set_new(params, e->owner_key, json_string(owner));
    if (e->ref_key != NULL)
        json_object_set_new(params, e->ref_key, json_string(ref));
    if (e->has_data)
    {
        json_object_set_new(params, "dataType", json_string(data_type));
        json_object_set_new(params, "dataId", json_string(data_id));
    }
    json_object_set_new(params, "createBy", json_string(create_by));
    json_object_set_new(params, "noteMsg", note != NULL ? json_string(note) : json_null());

    entity_stmt(stmt, sizeof(stmt), e, "insert");
    if (exec_commit(stmt, params, &affected, NULL, err, sizeof(err)) != Q_OK)
    {
        json_decref(params); json_decref(body);
        return json_err(resp, 500, 500, err);
    }
    json_decref(params);
    json_decref(body);
    data = json_pack("{s:s,s:I}", "id", uuid, "affected", (json_int_t)affected);
    rc = send_json(resp, 201, 0, data, NULL);
    json_decref(data);
    return rc;
}

/* DELETE /auth/xxx/:id?modifyBy= —— 软删除。 */
static int h_entity_delete(q_req_t *req, q_resp_t *resp, void *ud)
{
    const entity_t *e = (const entity_t *)ud;
    const char *id = q_req_param(req, "id");
    char actor[33];
    int overlong = 0;
    const char *modify_by;
    char stmt[96], err[256] = "";
    json_t *params;
    uint64_t affected = 0;

    if (!valid_id(id, 36)) return json_err(resp, 400, 400, "invalid id");
    modify_by = copy_query(req, "modifyBy", actor, sizeof(actor), &overlong);
    if (overlong || modify_by == NULL || *modify_by == '\0')
        return json_err(resp, 400, 400, "modifyBy is required");

    params = json_pack("{s:s,s:s}", "id", id, "modifyBy", modify_by);
    entity_stmt(stmt, sizeof(stmt), e, "delete");
    if (exec_commit(stmt, params, &affected, NULL, err, sizeof(err)) != Q_OK)
    {
        json_decref(params);
        return json_err(resp, 500, 500, err);
    }
    json_decref(params);
    if (affected == 0) return json_err(resp, 404, 404, "record not found");
    return send_json(resp, 200, 0, json_pack("{s:s,s:I}", "id", id, "affected", (json_int_t)affected), NULL);
}

/* 角色与权限点共用上面的“软删除”形态，仅 statement 不同，单独实现。 */
/* 角色/权限共用软删除形态，ud 为 "role" 或 "perm"，仅 statement 不同。 */
static int h_role_perm_delete(q_req_t *req, q_resp_t *resp, void *ud)
{
    const char *id = q_req_param(req, "id");
    char actor[33];
    int overlong = 0;
    const char *modify_by;
    char err[256] = "", stmt[96];
    json_t *params;
    uint64_t affected = 0;

    if (!valid_id(id, 36)) return json_err(resp, 400, 400, "invalid id");
    modify_by = copy_query(req, "modifyBy", actor, sizeof(actor), &overlong);
    if (overlong || modify_by == NULL || *modify_by == '\0')
        return json_err(resp, 400, 400, "modifyBy is required");

    snprintf(stmt, sizeof(stmt), "auth.%s.delete", (const char *)ud);
    params = json_pack("{s:s,s:s}", "id", id, "modifyBy", modify_by);
    if (exec_commit(stmt, params, &affected, NULL, err, sizeof(err)) != Q_OK)
    {
        json_decref(params);
        return json_err(resp, 500, 500, err);
    }
    json_decref(params);
    if (affected == 0) return json_err(resp, 404, 404, "record not found");
    return send_json(resp, 200, 0, json_pack("{s:s,s:I}", "id", id, "affected", (json_int_t)affected), NULL);
}

/* ---------------- 角色-功能 s_role_func ---------------- */

static int h_rolefunc_list(q_req_t *req, q_resp_t *resp, void *ud)
{
    (void)ud;
    char buf[37];
    int overlong = 0;
    const char *role_id = copy_query(req, "roleId", buf, sizeof(buf), &overlong);
    char err[256] = "";
    json_t *params, *rows = NULL;

    if (overlong || !valid_id(role_id, 36)) return json_err(resp, 400, 400, "invalid roleId");
    params = json_pack("{s:s}", "roleId", role_id);
    if (q_ctx_query(ctx_for(), "auth.roleFunc.list", params, &rows, err, sizeof(err)) != Q_OK)
    {
        json_decref(params);
        return json_err(resp, 500, 500, err);
    }
    json_decref(params);
    normalize_rows(rows);
    return send_json(resp, 200, 0, rows, NULL);
}

static int h_rolefunc_create(q_req_t *req, q_resp_t *resp, void *ud)
{
    (void)ud;
    char err[256] = "";
    json_t *body = NULL, *params = NULL, *data = NULL;
    const char *role_id, *create_by, *note;
    int64_t func_id;
    int bad = 0;
    uint64_t affected = 0;
    int rc;

    body = parse_body(req, resp);
    if (body == NULL) return 400;
    role_id = body_str(body, "roleId", 36, 1, &bad);
    func_id = body_i64(body, "funcId", 0, 1, 1, 999999999999LL, &bad);
    create_by = body_str(body, "createBy", 32, 1, &bad);
    note = body_str(body, "noteMsg", 512, 0, &bad);
    if (bad) { json_decref(body); return json_err(resp, 400, 400, "invalid payload"); }

    params = json_pack("{s:s,s:I,s:s,s:s}",
                       "roleId", role_id, "funcId", (json_int_t)func_id,
                       "createBy", create_by, "noteMsg", note ? note : "");
    if (exec_commit("auth.roleFunc.insert", params, &affected, NULL, err, sizeof(err)) != Q_OK)
    {
        json_decref(params); json_decref(body);
        return json_err(resp, 500, 500, err);
    }
    json_decref(params);
    /* role_id 指向 body 内部字符串，必须在 body 释放前组装响应。 */
    data = json_pack("{s:s,s:I,s:I}", "roleId", role_id, "funcId", (json_int_t)func_id,
                     "affected", (json_int_t)affected);
    json_decref(body);
    rc = send_json(resp, 201, 0, data, NULL);
    json_decref(data);
    return rc;
}

static int h_rolefunc_delete(q_req_t *req, q_resp_t *resp, void *ud)
{
    (void)ud;
    char role[37], func[32];
    int overlong = 0;
    int64_t func_id = 0;
    const char *role_id = copy_query(req, "roleId", role, sizeof(role), &overlong);
    const char *func_s = copy_query(req, "funcId", func, sizeof(func), &overlong);
    char actor[33];
    const char *modify_by;
    char err[256] = "";
    json_t *params;
    uint64_t affected = 0;

    if (overlong || !valid_id(role_id, 36) || func_s == NULL || *func_s == '\0' ||
        !parse_i64(func_s, 1, 999999999999LL, &func_id))
        return json_err(resp, 400, 400, "invalid roleId or funcId");
    modify_by = copy_query(req, "modifyBy", actor, sizeof(actor), &overlong);
    if (overlong || modify_by == NULL || *modify_by == '\0')
        return json_err(resp, 400, 400, "modifyBy is required");

    params = json_pack("{s:s,s:I,s:s}", "roleId", role_id,
                       "funcId", (json_int_t)func_id, "modifyBy", modify_by);
    if (exec_commit("auth.roleFunc.delete", params, &affected, NULL, err, sizeof(err)) != Q_OK)
    {
        json_decref(params);
        return json_err(resp, 500, 500, err);
    }
    json_decref(params);
    if (affected == 0) return json_err(resp, 404, 404, "record not found");
    return send_json(resp, 200, 0, json_pack("{s:I}", "affected", (json_int_t)affected), NULL);
}

/* ---------------- 用户全量权限聚合 ---------------- */

static int h_user_permission(q_req_t *req, q_resp_t *resp, void *ud)
{
    (void)ud;
    char buf[33];
    int overlong = 0;
    const char *user_code = copy_query(req, "userCode", buf, sizeof(buf), &overlong);
    char err[256] = "";
    json_t *params = NULL, *roles = NULL, *perms = NULL, *funcs = NULL, *data = NULL, *result = NULL;

    if (overlong || !valid_id(user_code, 32)) return json_err(resp, 400, 400, "invalid userCode");
    params = json_pack("{s:s}", "userCode", user_code);

    if (q_ctx_query(ctx_for(), "auth.role.byUser", params, &roles, err, sizeof(err)) != Q_OK ||
        q_ctx_query(ctx_for(), "auth.perm.byUser", params, &perms, err, sizeof(err)) != Q_OK ||
        q_ctx_query(ctx_for(), "auth.roleFunc.byUser", params, &funcs, err, sizeof(err)) != Q_OK ||
        q_ctx_query(ctx_for(), "auth.userDataPerm.byUser", params, &data, err, sizeof(err)) != Q_OK)
    {
        json_decref(params);
        if (roles) json_decref(roles);
        if (perms) json_decref(perms);
        if (funcs) json_decref(funcs);
        if (data) json_decref(data);
        return json_err(resp, 500, 500, err);
    }
    json_decref(params);
    normalize_rows(roles);
    normalize_rows(perms);
    normalize_rows(funcs);
    normalize_rows(data);

    result = json_pack("{s:o,s:o,s:o,s:o}",
                       "roles", roles, "permissions", perms, "funcs", funcs, "dataPermissions", data);
    if (result == NULL)
    {
        json_decref(roles); json_decref(perms); json_decref(funcs); json_decref(data);
        return json_err(resp, 500, 500, "build response failed");
    }
    return send_json(resp, 200, 0, result, NULL);
}

/* ---------------- 启动自检与配置 ---------------- */

static int require_statements(void)
{
    static const char *ids[] = {
        "auth.role.getById", "auth.role.count", "auth.role.search", "auth.role.byUser",
        "auth.role.insert", "auth.role.update", "auth.role.delete",
        "auth.perm.getById", "auth.perm.count", "auth.perm.search", "auth.perm.children",
        "auth.perm.byUser", "auth.perm.insert", "auth.perm.update", "auth.perm.delete",
        "auth.roleFunc.list", "auth.roleFunc.byUser", "auth.roleFunc.insert", "auth.roleFunc.delete",
        "auth.rolePerm.getById", "auth.rolePerm.list", "auth.rolePerm.insert", "auth.rolePerm.delete",
        "auth.dataPerm.getById", "auth.dataPerm.list", "auth.dataPerm.insert", "auth.dataPerm.delete",
        "auth.userRole.getById", "auth.userRole.list", "auth.userRole.insert", "auth.userRole.delete",
        "auth.userDataPerm.getById", "auth.userDataPerm.list", "auth.userDataPerm.insert",
        "auth.userDataPerm.delete", "auth.userDataPerm.byUser"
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

static const char *db_decrypt_password(q_conf_t *cf, const char *value, char *buf, size_t cap)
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

    if (pw != NULL && *pw != '\0') { snprintf(buf, cap, "%s", pw); return buf; }

    path = q_conf_get(cf, "db", "password_file", NULL);
    if (path != NULL && *path != '\0')
    {
        char raw[512];
        FILE *fp = fopen(path, "rb");
        size_t n;
        if (fp == NULL) { fprintf(stderr, "cannot read db password file: %s\n", path); return NULL; }
        if (fgets(raw, sizeof(raw), fp) == NULL) { fclose(fp); return NULL; }
        fclose(fp);
        n = strlen(raw);
        while (n > 0 && (raw[n - 1] == '\n' || raw[n - 1] == '\r')) raw[--n] = '\0';
        if (n == 0) return NULL;
        if (q_crypto_password_is_encrypted(raw)) return db_decrypt_password(cf, raw, buf, cap);
        snprintf(buf, cap, "%s", raw);
        return buf;
    }

    cfgpw = q_conf_get(cf, "db", "password", NULL);
    if (cfgpw != NULL && *cfgpw != '\0')
    {
        if (!q_crypto_password_is_encrypted(cfgpw))
        {
            fprintf(stderr, "db.password must be encrypted with %s prefix\n", Q_CRYPTO_PASSWORD_PREFIX);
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
        if (unreserved) out[j++] = (char)c;
        else { out[j++] = '%'; out[j++] = hex[(c >> 4) & 0xF]; out[j++] = hex[c & 0xF]; }
    }
    out[j] = '\0';
}

static int db_url_inject_password(const char *url, const char *pw,
                                  const char *default_user, char *out, size_t cap)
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
        size_t userlen = colon != NULL ? (size_t)(colon - authority) : (size_t)(at - authority);
        if (userlen == 0 && default_user != NULL && *default_user != '\0')
        {
            char uenc[128];
            db_uri_encode(default_user, uenc, sizeof(uenc));
            n = snprintf(out, cap, "%.*s%s:%s%s", (int)(authority - url), url, uenc, enc, at);
        }
        else
        {
            n = snprintf(out, cap, "%.*s%.*s:%s%s", (int)(authority - url), url,
                         (int)userlen, authority, enc, at);
        }
    }
    else
    {
        char uenc[128];
        db_uri_encode(default_user != NULL ? default_user : "", uenc, sizeof(uenc));
        n = snprintf(out, cap, "%.*s%s:%s@%s", (int)(authority - url), url, uenc, enc, authority);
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

    if (url != NULL && *url != '\0') snprintf(base, sizeof(base), "%s", url);
    else
    {
        const char *driver = q_conf_get(cf, "db", "driver", "oracle");
        const char *host = q_conf_get(cf, "db", "host", "127.0.0.1");
        int port = q_conf_get_int(cf, "db", "port", 1521);
        const char *service = q_conf_get(cf, "db", "service", "vms3");
        const char *user = q_conf_get(cf, "db", "user", "db_vmsadm");
        snprintf(base, sizeof(base), "%s://%s@%s:%d/%s", driver, user, host, port, service);
    }

    pw = db_secret_password(cf, pwbuf, sizeof(pwbuf));
    if (pw == NULL &&
        ((password_file != NULL && *password_file != '\0') ||
         (password_cfg != NULL && *password_cfg != '\0')))
    {
        fprintf(stderr, "db password configured but cannot be resolved\n");
        return NULL;
    }
    if (pw == NULL) { snprintf(buf, cap, "%s", base); return buf; }
    if (db_url_inject_password(base, pw, q_conf_get(cf, "db", "user", NULL), buf, cap) != 0)
    {
        fprintf(stderr, "cannot build database url with secret password\n");
        return NULL;
    }
    return buf;
}

static const char *db_url_with_charset(q_conf_t *cf, const char *url, char *buf, size_t cap)
{
    const char *charset = q_conf_get(cf, "db", "charset", NULL);
    if (url == NULL || charset == NULL || *charset == '\0') return url;
    snprintf(buf, cap, "%s%ccharset=%s", url, strchr(url, '?') != NULL ? '&' : '?', charset);
    return buf;
}

int main(int argc, char **argv)
{
    const char *cfgpath = (argc > 1) ? argv[1] : "conf/auth_service.ini";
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
    if (cf == NULL) { fprintf(stderr, "cannot load config: %s\n", cfgpath); return 1; }
    
    /*  
    ** 后台启动
    */
    if (daemon_background() != 0)
        return 1;

    name = q_conf_get(cf, "server", "name", "auth-service");
    port = q_conf_get_int(cf, "server", "port", 8087);
    io_threads = q_conf_get_int(cf, "server", "io_threads", 4);

    q_log_init(q_conf_get(cf, "log", "dir", "logs"), name,
               q_log_level_from_str(q_conf_get(cf, "log", "level", "info")));
    q_log_add_cat("sql", 64 * 1024 * 1024, 7);
    q_log_add_cat("auth", 64 * 1024 * 1024, 7);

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
    if (g_pool == NULL) { fprintf(stderr, "cannot create oracle connection pool\n"); return 1; }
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
    if (g_srv == NULL) { fprintf(stderr, "cannot create http server\n"); return 1; }

    q_http_route_health(g_srv);
    /* 静态路由先于 :id 路由注册。 */
    q_http_route(g_srv, "GET", "/auth/roles", h_role_search, NULL);
    q_http_route(g_srv, "GET", "/auth/perms", h_perm_search, NULL);
    q_http_route(g_srv, "GET", "/auth/perm/children", h_perm_children, NULL);
    q_http_route(g_srv, "GET", "/auth/user-permission", h_user_permission, NULL);
    q_http_route(g_srv, "GET", "/auth/role-funcs", h_rolefunc_list, NULL);
    q_http_route(g_srv, "POST", "/auth/role-func", h_rolefunc_create, NULL);
    q_http_route(g_srv, "DELETE", "/auth/role-func", h_rolefunc_delete, NULL);

    q_http_route(g_srv, "GET", "/auth/role-perms", h_entity_list, (void *)&ENT_ROLE_PERM);
    q_http_route(g_srv, "POST", "/auth/role-perm", h_entity_create, (void *)&ENT_ROLE_PERM);
    q_http_route(g_srv, "GET", "/auth/data-perms", h_entity_list, (void *)&ENT_DATA_PERM);
    q_http_route(g_srv, "POST", "/auth/data-perm", h_entity_create, (void *)&ENT_DATA_PERM);
    q_http_route(g_srv, "GET", "/auth/user-roles", h_entity_list, (void *)&ENT_USER_ROLE);
    q_http_route(g_srv, "POST", "/auth/user-role", h_entity_create, (void *)&ENT_USER_ROLE);
    q_http_route(g_srv, "GET", "/auth/user-data-perms", h_entity_list, (void *)&ENT_USER_DATA_PERM);
    q_http_route(g_srv, "POST", "/auth/user-data-perm", h_entity_create, (void *)&ENT_USER_DATA_PERM);

    q_http_route(g_srv, "GET", "/auth/role/:id", h_role_get, NULL);
    q_http_route(g_srv, "POST", "/auth/role", h_role_create, NULL);
    q_http_route(g_srv, "PUT", "/auth/role/:id", h_role_update, NULL);
    q_http_route(g_srv, "DELETE", "/auth/role/:id", h_role_perm_delete, (void *)"role");
    q_http_route(g_srv, "GET", "/auth/perm/:id", h_perm_get, NULL);
    q_http_route(g_srv, "POST", "/auth/perm", h_perm_create, NULL);
    q_http_route(g_srv, "PUT", "/auth/perm/:id", h_perm_update, NULL);
    q_http_route(g_srv, "DELETE", "/auth/perm/:id", h_role_perm_delete, (void *)"perm");
    q_http_route(g_srv, "GET", "/auth/role-perm/:id", h_entity_get, (void *)&ENT_ROLE_PERM);
    q_http_route(g_srv, "DELETE", "/auth/role-perm/:id", h_entity_delete, (void *)&ENT_ROLE_PERM);
    q_http_route(g_srv, "GET", "/auth/data-perm/:id", h_entity_get, (void *)&ENT_DATA_PERM);
    q_http_route(g_srv, "DELETE", "/auth/data-perm/:id", h_entity_delete, (void *)&ENT_DATA_PERM);
    q_http_route(g_srv, "GET", "/auth/user-role/:id", h_entity_get, (void *)&ENT_USER_ROLE);
    q_http_route(g_srv, "DELETE", "/auth/user-role/:id", h_entity_delete, (void *)&ENT_USER_ROLE);
    q_http_route(g_srv, "GET", "/auth/user-data-perm/:id", h_entity_get, (void *)&ENT_USER_DATA_PERM);
    q_http_route(g_srv, "DELETE", "/auth/user-data-perm/:id", h_entity_delete, (void *)&ENT_USER_DATA_PERM);

    if (q_conf_get_bool(cf, "consul", "enable", 0))
    {
        const char *const tags[] = { "v1", "auth" };
        const char *reg_service = q_conf_get(cf, "consul", "service", "auth-service");
        q_reg_cfg_t rcfg = {
            .consul_addr = q_conf_get(cf, "consul", "addr", "127.0.0.1:8500"),
            .service = reg_service,
            .host = q_conf_get(cf, "consul", "host", "127.0.0.1"),
            .port = port,
            .tags = tags,
            .ntags = 2,
            .ttl_secs = q_conf_get_int(cf, "consul", "ttl", 10)
        };
        q_httpc_global_init();
        httpc_inited = 1;
        g_reg = q_reg_new(&rcfg);
        if (g_reg == NULL || q_reg_start(g_reg, err, sizeof(err)) != Q_OK)
        {
            if (err[0] == '\0') snprintf(err, sizeof(err), "q_reg_new failed");
            q_error("consul register failed: %s (service continues without gateway)", err);
            if (g_reg != NULL) { q_reg_free(g_reg); g_reg = NULL; }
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
    if (g_reg != NULL) { q_reg_stop(g_reg); q_reg_free(g_reg); g_reg = NULL; }
    if (httpc_inited) q_httpc_global_cleanup();
    q_http_free(g_srv);
    q_mapper_free(g_mapper);
    q_dbp_free(g_pool);
    q_conf_free(cf);
    q_log_close();
    (void)g_stop;
    return 0;
}
