/*
 * dict-service：只读暴露 DB_VMSADM.S_DICT 字典表。
 *
 * 启动：
 *   ./dict_service conf/dict_service.ini
 *
 * 环境变量优先级高于 ini（qboot/q_conf 自带）：
 *   Q_DB_URL / Q_SERVER_PORT / Q_MAPPER_DIR / Q_LOG_DIR / Q_LOG_LEVEL
 *
 * 接口：
 *   GET /health
 *   GET /dict/types
 *   GET /dict/search?dictType=&dictCode=&label=&status=&offset=&size=
 *   GET /dict/:id
 */

#include <q/conf.h>
#include <q/db.h>
#include <q/http.h>
#include <q/log.h>
#include <q/mapper.h>

#include <jansson.h>

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DICT_ID_MAX 99999999LL

static volatile sig_atomic_t g_stop = 0;
static q_http_t    *g_srv = NULL;
static q_mapper_t  *g_mapper = NULL;
static q_dbp_t     *g_pool = NULL;

static void on_signal(int sig)
{
    if (sig == SIGINT || sig == SIGTERM) {
        g_stop = 1;
        if (g_srv != NULL) q_http_stop(g_srv);
    }
}

static q_ctx_t *ctx_for(void)
{
    static __thread q_ctx_t *t_ctx = NULL;
    if (t_ctx == NULL) {
        t_ctx = q_ctx_new(g_mapper, g_pool);
        if (getenv("Q_MAPPER_DEBUG") != NULL &&
            strcmp(getenv("Q_MAPPER_DEBUG"), "1") == 0) {
            q_ctx_debug(t_ctx, 1);
        }
    }
    return t_ctx;
}

/* ---------------- 响应 ---------------- */

static int send_json(q_resp_t *resp, int http_code, int code,
                     json_t *data, const char *msg)
{
    json_t *root = json_object();
    char   *s;

    if (root == NULL) return q_resp_json(resp, 500, "{\"code\":500,\"msg\":\"oom\"}");
    json_object_set_new(root, "code", json_integer(code));
    if (msg != NULL && *msg != '\0') {
        json_object_set_new(root, "msg", json_string(msg));
    }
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

static int parse_id(const char *s, int64_t *out)
{
    char   *end = NULL;
    long long v;

    if (s == NULL || *s == '\0') return 0;
    errno = 0;
    v = strtoll(s, &end, 10);
    if (errno != 0 || end == NULL || *end != '\0') return 0;
    if (v <= 0 || v > DICT_ID_MAX) return 0;
    *out = (int64_t)v;
    return 1;
}

static int parse_range(const char *s, int def, int min, int max, int *out)
{
    char   *end = NULL;
    long long v;

    if (s == NULL || *s == '\0') {
        *out = def;
        return 1;
    }
    errno = 0;
    v = strtoll(s, &end, 10);
    if (errno != 0 || end == NULL || *end != '\0') return 0;
    if (v < min || v > max) return 0;
    *out = (int)v;
    return 1;
}

/*
 * q_req_query 返回线程内共享缓冲，下一次调用会覆盖；必须立即复制到本地。
 */
static const char *copy_query(q_req_t *req, const char *key,
                              char *buf, size_t cap, int *overlong)
{
    const char *v = q_req_query(req, key);
    if (v == NULL) return NULL;
    if (strlen(v) >= cap) {
        *overlong = 1;
        return NULL;
    }
    snprintf(buf, cap, "%s", v);
    return buf;
}

/* ---------------- 结果处理 ---------------- */

static void normalize_rows(json_t *rows)
{
    size_t n, i;

    if (!json_is_array(rows)) return;
    n = json_array_size(rows);
    for (i = 0; i < n; i++) {
        json_t *row = json_array_get(rows, i);
        json_t *lower;
        const char *key;
        json_t *val;

        if (!json_is_object(row)) continue;
        lower = json_object();
        if (lower == NULL) continue;
        json_object_foreach(row, key, val) {
            char buf[128];
            size_t j = 0;
            for (; key[j] != '\0' && j + 1 < sizeof(buf); j++) {
                buf[j] = (char)tolower((unsigned char)key[j]);
            }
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

    if (!json_is_array(rows) || json_array_size(rows) == 0) return 0;
    one = json_array_get(rows, 0);
    if (!json_is_object(one)) return 0;
    v = json_object_get(one, "total");
    if (v == NULL) v = json_object_get(one, "TOTAL");
    return json_is_number(v) ? json_integer_value(v) : 0;
}

/* ---------------- 接口 ---------------- */

static int h_get_by_id(q_req_t *req, q_resp_t *resp, void *ud)
{
    (void)ud;
    int64_t id = 0;
    char    err[256] = "";
    json_t *params = NULL;
    json_t *rows = NULL;

    if (!parse_id(q_req_param(req, "id"), &id)) {
        return json_err(resp, 400, 400, "invalid id");
    }

    params = json_pack("{s:I}", "id", (json_int_t)id);
    if (q_ctx_query(ctx_for(), "dict.getById", params, &rows, err, sizeof(err)) != Q_OK) {
        json_decref(params);
        return json_err(resp, 500, 500, err);
    }
    json_decref(params);

    normalize_rows(rows);
    if (json_array_size(rows) == 0) {
        json_decref(rows);
        return json_err(resp, 404, 404, "dict not found");
    }

    json_t *one = json_incref(json_array_get(rows, 0));
    json_decref(rows);
    int rc = send_json(resp, 200, 0, one, NULL);
    json_decref(one);
    return rc;
}

static int h_search(q_req_t *req, q_resp_t *resp, void *ud)
{
    (void)ud;
    char        dt[65], dc[65], lb[129], st[32], off[32], sz[32];
    const char *dict_type, *dict_code, *label, *status_s;
    int         offset = 0, size = 20, status = 0;
    int         overlong = 0;
    char        err[256] = "";
    json_t     *params = NULL;
    json_t     *count_rows = NULL;
    json_t     *rows = NULL;
    json_t     *data = NULL;

    dict_type = copy_query(req, "dictType", dt, sizeof(dt), &overlong);
    dict_code = copy_query(req, "dictCode", dc, sizeof(dc), &overlong);
    label     = copy_query(req, "label", lb, sizeof(lb), &overlong);
    status_s  = copy_query(req, "status", st, sizeof(st), &overlong);
    if (overlong) return json_err(resp, 400, 400, "filter too long");

    const char *offset_s = copy_query(req, "offset", off, sizeof(off), &overlong);
    const char *size_s   = copy_query(req, "size", sz, sizeof(sz), &overlong);
    if (overlong || !parse_range(offset_s, 0, 0, INT_MAX, &offset) ||
        !parse_range(size_s, 20, 1, 200, &size)) {
        return json_err(resp, 400, 400, "invalid offset or size");
    }
    if (status_s != NULL && *status_s != '\0' &&
        !parse_range(status_s, 1, 0, 99, &status)) {
        return json_err(resp, 400, 400, "invalid status");
    }

    params = json_object();
    json_object_set_new(params, "dictType", dict_type ? json_string(dict_type) : json_null());
    json_object_set_new(params, "dictCode", dict_code ? json_string(dict_code) : json_null());
    json_object_set_new(params, "label", label ? json_string(label) : json_null());
    json_object_set_new(params, "status",
                        (status_s != NULL && *status_s != '\0') ? json_integer(status)
                                                                : json_null());
    json_object_set_new(params, "offset", json_integer(offset));
    json_object_set_new(params, "size", json_integer(size));

    if (q_ctx_query(ctx_for(), "dict.count", params, &count_rows, err, sizeof(err)) != Q_OK) {
        json_decref(params);
        return json_err(resp, 500, 500, err);
    }
    if (q_ctx_query(ctx_for(), "dict.search", params, &rows, err, sizeof(err)) != Q_OK) {
        json_decref(params);
        json_decref(count_rows);
        return json_err(resp, 500, 500, err);
    }
    json_decref(params);

    normalize_rows(rows);
    data = json_pack("{s:I,s:i,s:i,s:o}",
                     "total", (json_int_t)json_count(count_rows),
                     "offset", offset,
                     "size", size,
                     "items", rows);
    json_decref(count_rows);
    if (data == NULL) {
        json_decref(rows);
        return json_err(resp, 500, 500, "build response failed");
    }
    return send_json(resp, 200, 0, data, NULL);
}

static int h_types(q_req_t *req, q_resp_t *resp, void *ud)
{
    (void)ud; (void)req;
    char    err[256] = "";
    json_t *params = json_object();
    json_t *rows = NULL;
    json_t *types = json_array();
    size_t  i, n;

    if (q_ctx_query(ctx_for(), "dict.types", params, &rows, err, sizeof(err)) != Q_OK) {
        json_decref(params);
        json_decref(types);
        return json_err(resp, 500, 500, err);
    }
    json_decref(params);

    normalize_rows(rows);
    n = json_array_size(rows);
    for (i = 0; i < n; i++) {
        json_t *v = json_object_get(json_array_get(rows, i), "dict_type");
        if (json_is_string(v)) json_array_append(types, v);
    }
    json_decref(rows);
    return send_json(resp, 200, 0, types, NULL);
}

/* ---------------- 启动 ---------------- */

static int require_statements(void)
{
    static const char *ids[] = {
        "dict.getById", "dict.search", "dict.count", "dict.types"
    };
    for (size_t i = 0; i < sizeof(ids) / sizeof(ids[0]); i++) {
        if (!q_mapper_has(g_mapper, ids[i])) {
            fprintf(stderr, "mapper statement missing: %s\n", ids[i]);
            return 0;
        }
    }
    return 1;
}

int main(int argc, char **argv)
{
    const char *cfgpath = (argc > 1) ? argv[1] : "conf/dict_service.ini";
    q_conf_t   *cf;
    const char *name;
    const char *dburl;
    const char *mpdir;
    int         port, io_threads, npool, idle;
    int         rc;

    cf = q_conf_load(cfgpath);
    if (cf == NULL) {
        fprintf(stderr, "cannot load config: %s\n", cfgpath);
        return 1;
    }

    name       = q_conf_get(cf, "server", "name", "dict-service");
    port       = q_conf_get_int(cf, "server", "port", 8085);
    io_threads = q_conf_get_int(cf, "server", "io_threads", 4);

    q_log_init(q_conf_get(cf, "log", "dir", "logs"), name,
               q_log_level_from_str(q_conf_get(cf, "log", "level", "info")));
    q_log_add_cat("sql", 64 * 1024 * 1024, 7);

    signal(SIGINT,  on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGPIPE, SIG_IGN);

    rc = q_db_register_oracle();
    if (rc != Q_OK && rc != Q_ERR_EXIST) {
        fprintf(stderr, "register oracle driver failed: %d\n", rc);
        return 1;
    }

    dburl = q_conf_get(cf, "db", "url",
                       "oracle://db_vmsadm:123456@192.168.19.1:1521/vms3");
    npool = q_conf_get_int(cf, "db", "pool", 8);
    idle  = q_conf_get_int(cf, "db", "idle_secs", 60);

    g_pool = q_dbp_new(dburl, npool, idle, io_threads);
    if (g_pool == NULL) {
        fprintf(stderr, "cannot create oracle connection pool\n");
        return 1;
    }
    q_info("oracle connection pool ready");

    mpdir = q_conf_get(cf, "mapper", "dir", "mapper");
    g_mapper = q_mapper_load(mpdir);
    if (g_mapper == NULL || !require_statements()) {
        fprintf(stderr, "cannot load mapper from %s\n", mpdir);
        return 1;
    }
    q_info("mapper ready: %d statement(s)", q_mapper_size(g_mapper));

    g_srv = q_http_new(port, io_threads);
    if (g_srv == NULL) {
        fprintf(stderr, "cannot create http server\n");
        return 1;
    }

    q_http_route_health(g_srv);
    q_http_route(g_srv, "GET", "/dict/types",  h_types,     NULL);
    q_http_route(g_srv, "GET", "/dict/search", h_search,    NULL);
    q_http_route(g_srv, "GET", "/dict/:id",    h_get_by_id, NULL);

    q_info("%s listening on %d (io_threads=%d)", name, port, io_threads);
    printf("%s listening on %d\n", name, port);

    q_http_run(g_srv);

    q_info("shutting down");
    q_http_free(g_srv);
    q_mapper_free(g_mapper);
    q_dbp_free(g_pool);
    q_conf_free(cf);
    q_log_close();
    (void)g_stop;
    return 0;
}
