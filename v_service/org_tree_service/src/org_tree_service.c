/*
 * org_tree_service —— 组织机构树只读服务。
 *
 * 数据源：v_service/vehicle_v4/vehicle_v4.sql 的 S_ORG_INFO，只取三列：
 *   ORG_ID, ORG_SHORT_NAME, PARENT_ORG_ID
 *
 * 关键约定：
 *   1. 只做只读查询，DELETE_FLAG = 0 过滤软删除记录；
 *   2. ORG_ID / PARENT_ORG_ID 为 NUMBER(18)，统一按 int64_t 处理；
 *   3. 全量读入后在内存组装森林：PARENT_ORG_ID = 0 或父不存在/自引用视为根；
 *   4. 组装前先按父指针切断环，避免 jansson 对象互相引用导致序列化死循环。
 *
 * 骨架与 dict_service / org_service / auth_service 一致（配置、日志、连接池、
 * mapper、Consul 注册、优雅退出），但本服务无写操作，不需要事务封装。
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
#include <stdint.h>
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
    int rc;

    if (root == NULL)
        return q_resp_json(resp, 500, "{\"code\":500,\"msg\":\"oom\"}");
    json_object_set_new(root, "code", json_integer(code));
    if (msg != NULL && *msg != '\0')
        json_object_set_new(root, "msg", json_string(msg));
    json_object_set_new(root, "data", data != NULL ? data : json_null());

    s = json_dumps(root, JSON_COMPACT); /* 保留 org_short_name 的 UTF-8 原文 */
    rc = q_resp_json(resp, http_code, s != NULL ? s : "{\"code\":500}");
    free(s);
    json_decref(root);
    return rc;
}

static int json_err(q_resp_t *resp, int http_code, int code, const char *msg)
{
    return send_json(resp, http_code, code, NULL, msg);
}

/* ---------------- 参数与数值读取 ---------------- */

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

    if (v == NULL) return NULL;
    if (len >= cap) { *overlong = 1; return NULL; }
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

/* 驱动可能把 NUMBER 返回为 integer / real / 字符串，统一读到 int64。 */
static int json_i64(const json_t *v, int64_t *out)
{
    if (v == NULL) return 0;
    if (json_is_integer(v)) { *out = (int64_t)json_integer_value(v); return 1; }
    if (json_is_real(v))
    {
        double d = json_real_value(v);
        if (d > 9.0e18 || d < -9.0e18) return 0;
        *out = (int64_t)d;
        return 1;
    }
    if (json_is_string(v))
        return parse_i64(json_string_value(v), INT64_MIN, INT64_MAX, out);
    return 0;
}

/* 把结果集每行的列名归一化为小写。 */
static void normalize_rows(json_t *rows)
{
    size_t n, i;

    if (!json_is_array(rows)) return;
    n = json_array_size(rows);
    for (i = 0; i < n; i++)
    {
        json_t *row = json_array_get(rows, i);
        json_t *lower;
        const char *key;
        json_t *val;

        if (!json_is_object(row)) continue;
        lower = json_object();
        if (lower == NULL) continue;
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

/* ---------------- 内存组织树 ---------------- */

typedef struct {
    int64_t id;
    int64_t parent_id;
    int     parent_idx;   /* 父节点下标；-1 表示根 */
    json_t *obj;          /* 节点 JSON（含 children），构造期持有一次引用 */
} org_node_t;

typedef struct {
    int64_t id;
    int     idx;
} id_index_t;

typedef struct {
    org_node_t *nodes;
    size_t      n;
    id_index_t *order;    /* 按 id 排序，用于二分查找父节点 */
    json_t     *forest;   /* 组装好的森林（顶层数组） */
} tree_t;

static int cmp_id_index(const void *a, const void *b)
{
    const id_index_t *x = (const id_index_t *)a;
    const id_index_t *y = (const id_index_t *)b;
    if (x->id < y->id) return -1;
    if (x->id > y->id) return 1;
    return 0;
}

static int tree_find(const tree_t *t, int64_t id)
{
    size_t lo = 0, hi = t->n;
    while (lo < hi)
    {
        size_t mid = lo + (hi - lo) / 2;
        int64_t v = t->order[mid].id;
        if (v < id) lo = mid + 1;
        else if (v > id) hi = mid;
        else return t->order[mid].idx;
    }
    return -1;
}

static void tree_free(tree_t *t)
{
    size_t i;
    if (t == NULL) return;
    if (t->forest != NULL) json_decref(t->forest);
    if (t->nodes != NULL)
    {
        for (i = 0; i < t->n; i++)
            if (t->nodes[i].obj != NULL) json_decref(t->nodes[i].obj);
        free(t->nodes);
    }
    free(t->order);
    memset(t, 0, sizeof(*t));
}

/*
 * 从结果集组装森林：
 *   1. 解析三列；父不存在 / 父为 0 / 自引用 -> 根（parent_idx = -1）；
 *   2. 沿父指针切断所有环（把环上最深的节点提升为根），保证结构是无环森林；
 *   3. 为每个节点建立 {orgId,orgShortName,parentOrgId,children} 对象，
 *      根入 forest，非根挂到父的 children。
 * 返回 0 成功，-1 失败（OOM / 数据列缺失）。
 */
static int tree_build(tree_t *t, json_t *rows)
{
    size_t n, i;
    int *state = NULL;

    memset(t, 0, sizeof(*t));
    if (!json_is_array(rows)) return -1;
    n = json_array_size(rows);
    if (n == 0)
    {
        t->forest = json_array();
        return t->forest != NULL ? 0 : -1;
    }

    t->nodes = (org_node_t *)calloc(n, sizeof(org_node_t));
    t->order = (id_index_t *)calloc(n, sizeof(id_index_t));
    state = (int *)calloc(n, sizeof(int));
    if (t->nodes == NULL || t->order == NULL || state == NULL) goto fail;
    t->n = n;

    for (i = 0; i < n; i++)
    {
        json_t *row = json_array_get(rows, i);
        int64_t id = 0, parent = 0;
        json_t *vname;
        const char *name;

        if (!json_is_object(row)) goto fail;
        if (!json_i64(json_object_get(row, "org_id"), &id)) goto fail;
        if (!json_i64(json_object_get(row, "parent_org_id"), &parent)) goto fail;
        vname = json_object_get(row, "org_short_name");
        name = (vname != NULL && json_is_string(vname)) ? json_string_value(vname) : "";

        t->nodes[i].id = id;
        t->nodes[i].parent_id = parent;
        t->nodes[i].parent_idx = -1;
        t->nodes[i].obj = json_pack("{s:I,s:s,s:I,s:[]}",
                                   "orgId", (json_int_t)id,
                                   "orgShortName", name,
                                   "parentOrgId", (json_int_t)parent,
                                   "children");
        if (t->nodes[i].obj == NULL) goto fail;
        t->order[i].id = id;
        t->order[i].idx = (int)i;
    }
    qsort(t->order, n, sizeof(id_index_t), cmp_id_index);

    /* 解析父下标；0 / 不存在 / 自引用都当作根。 */
    for (i = 0; i < n; i++)
    {
        int64_t pid = t->nodes[i].parent_id;
        int pi;
        if (pid <= 0 || pid == t->nodes[i].id) continue;
        pi = tree_find(t, pid);
        if (pi >= 0 && pi != (int)i) t->nodes[i].parent_idx = pi;
    }

    /*
     * 环检测：沿父指针向上走，遇到仍在当前链上的节点即成环，
     * 把链尾（离环最近的后代）的 parent_idx 置 -1，断开回边。
     */
    for (i = 0; i < n; i++)
    {
        int stack_top = -1;
        int j;

        if (state[i] != 0) continue;
        j = (int)i;
        while (j >= 0 && state[j] == 0)
        {
            state[j] = 1;
            stack_top = j;
            j = t->nodes[j].parent_idx;
        }
        if (j >= 0 && state[j] == 1 && stack_top >= 0)
            t->nodes[stack_top].parent_idx = -1; /* 断环 */
        /* 再把本次走过的节点标记为已完成 */
        j = (int)i;
        while (j >= 0 && state[j] == 1)
        {
            state[j] = 2;
            j = t->nodes[j].parent_idx;
        }
    }
    free(state);
    state = NULL;

    /* 挂树：根入 forest，非根挂到父的 children（append 会 incref）。 */
    t->forest = json_array();
    if (t->forest == NULL) goto fail;
    for (i = 0; i < n; i++)
    {
        if (t->nodes[i].parent_idx < 0)
            json_array_append(t->forest, t->nodes[i].obj);
        else
        {
            /* 把「当前节点」挂进「父节点」的 children，方向不可颠倒。 */
            json_t *parent_kids =
                json_object_get(t->nodes[t->nodes[i].parent_idx].obj, "children");
            json_array_append(parent_kids, t->nodes[i].obj);
        }
    }
    return 0;

fail:
    free(state);
    tree_free(t);
    return -1;
}

static int tree_load_all(tree_t *t, char *err, size_t errlen)
{
    json_t *rows = NULL;
    int rc;

    if (q_ctx_query(ctx_for(), "orgTree.all", json_object(), &rows, err, errlen) != Q_OK)
        return -1;
    normalize_rows(rows);
    rc = tree_build(t, rows);
    json_decref(rows);
    if (rc != 0 && err[0] == '\0')
        snprintf(err, errlen, "build org tree failed");
    return rc;
}

/* ---------------- 接口 ---------------- */

/* GET /org-tree —— 完整森林。 */
static int h_tree(q_req_t *req, q_resp_t *resp, void *ud)
{
    (void)req; (void)ud;
    char err[256] = "";
    tree_t tree;
    int rc;

    if (tree_load_all(&tree, err, sizeof(err)) != 0)
        return json_err(resp, 500, 500, err);
    json_incref(tree.forest);
    rc = send_json(resp, 200, 0, tree.forest, NULL);
    tree_free(&tree);
    return rc;
}

/* GET /org-tree/:id —— 以指定机构为根的子树。 */
static int h_subtree(q_req_t *req, q_resp_t *resp, void *ud)
{
    (void)ud;
    const char *id_s = q_req_param(req, "id");
    int64_t id = 0;
    char err[256] = "";
    tree_t tree;
    int idx, rc;

    if (!parse_i64(id_s, 1, INT64_MAX, &id))
        return json_err(resp, 400, 400, "invalid org id");
    if (tree_load_all(&tree, err, sizeof(err)) != 0)
        return json_err(resp, 500, 500, err);
    idx = tree_find(&tree, id);
    if (idx < 0)
    {
        tree_free(&tree);
        return json_err(resp, 404, 404, "org not found");
    }
    json_incref(tree.nodes[idx].obj);
    rc = send_json(resp, 200, 0, tree.nodes[idx].obj, NULL);
    tree_free(&tree);
    return rc;
}

/* GET /org-tree/:id/ancestors —— 祖先链（根 -> 父，不含自身）。 */
static int h_ancestors(q_req_t *req, q_resp_t *resp, void *ud)
{
    (void)ud;
    const char *id_s = q_req_param(req, "id");
    int64_t id = 0;
    char err[256] = "";
    tree_t tree;
    json_t *chain, *one;
    int idx, i, guard;
    int rc;

    if (!parse_i64(id_s, 1, INT64_MAX, &id))
        return json_err(resp, 400, 400, "invalid org id");
    if (tree_load_all(&tree, err, sizeof(err)) != 0)
        return json_err(resp, 500, 500, err);
    idx = tree_find(&tree, id);
    if (idx < 0)
    {
        tree_free(&tree);
        return json_err(resp, 404, 404, "org not found");
    }

    chain = json_array();
    if (chain == NULL) { tree_free(&tree); return json_err(resp, 500, 500, "oom"); }
    i = tree.nodes[idx].parent_idx;
    guard = 0;
    while (i >= 0 && guard++ <= (int)tree.n)
    {
        json_t *src = tree.nodes[i].obj;
        one = json_pack("{s:I,s:s,s:I}",
                        "orgId", (json_int_t)tree.nodes[i].id,
                        "orgShortName", json_string_value(json_object_get(src, "orgShortName")),
                        "parentOrgId", (json_int_t)tree.nodes[i].parent_id);
        if (one == NULL) break;
        json_array_insert(chain, 0, one); /* 根在前 */
        json_decref(one);
        i = tree.nodes[i].parent_idx;
    }
    tree_free(&tree);
    rc = send_json(resp, 200, 0, chain, NULL);
    return rc;
}

/* GET /org-tree/flat —— 三列扁平列表（分页）。 */
static int h_flat(q_req_t *req, q_resp_t *resp, void *ud)
{
    (void)ud;
    char off[32], sz[32];
    int overlong = 0, offset = 0, size = 200;
    char err[256] = "";
    tree_t tree;
    json_t *items, *one;
    size_t i;
    int rc;

    if (!parse_range(copy_query(req, "offset", off, sizeof(off), &overlong), 0, 0, INT_MAX, &offset) ||
        !parse_range(copy_query(req, "size", sz, sizeof(sz), &overlong), 200, 1, 2000, &size) ||
        overlong)
        return json_err(resp, 400, 400, "invalid offset or size");
    if (tree_load_all(&tree, err, sizeof(err)) != 0)
        return json_err(resp, 500, 500, err);

    items = json_array();
    if (items == NULL) { tree_free(&tree); return json_err(resp, 500, 500, "oom"); }
    for (i = (size_t)offset; i < tree.n && (int)json_array_size(items) < size; i++)
    {
        json_t *src = tree.nodes[i].obj;
        one = json_pack("{s:I,s:s,s:I}",
                        "orgId", (json_int_t)tree.nodes[i].id,
                        "orgShortName", json_string_value(json_object_get(src, "orgShortName")),
                        "parentOrgId", (json_int_t)tree.nodes[i].parent_id);
        if (one == NULL) break;
        json_array_append_new(items, one);
    }
    {
        json_t *data = json_pack("{s:i,s:i,s:i,s:o}",
                                 "total", (int)tree.n,
                                 "offset", offset,
                                 "size", size,
                                 "items", items);
        tree_free(&tree);
        if (data == NULL) return json_err(resp, 500, 500, "build response failed");
        rc = send_json(resp, 200, 0, data, NULL);
        return rc;
    }
}

/* ---------------- 启动自检与配置 ---------------- */

static int require_statements(void)
{
    static const char *ids[] = { "orgTree.all", "orgTree.byId" };
    size_t i;
    for (i = 0; i < sizeof(ids) / sizeof(ids[0]); i++)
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
    const char *cfgpath = (argc > 1) ? argv[1] : "conf/org_tree_service.ini";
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

    if (daemon_background() != 0)
        return 1;

    name = q_conf_get(cf, "server", "name", "org_tree_service");
    port = q_conf_get_int(cf, "server", "port", 8088);
    io_threads = q_conf_get_int(cf, "server", "io_threads", 4);

    q_log_init(q_conf_get(cf, "log", "dir", "logs"), name,
               q_log_level_from_str(q_conf_get(cf, "log", "level", "info")));
    q_log_add_cat("sql", 64 * 1024 * 1024, 7);
    q_log_add_cat("orgtree", 64 * 1024 * 1024, 7);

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
    q_http_route(g_srv, "GET", "/org-tree", h_tree, NULL);
    q_http_route(g_srv, "GET", "/org-tree/flat", h_flat, NULL);
    q_http_route(g_srv, "GET", "/org-tree/:id/ancestors", h_ancestors, NULL);
    q_http_route(g_srv, "GET", "/org-tree/:id", h_subtree, NULL);

    if (q_conf_get_bool(cf, "consul", "enable", 0))
    {
        const char *const tags[] = { "v1", "org" };
        const char *reg_service = q_conf_get(cf, "consul", "service", "org_tree_service");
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
