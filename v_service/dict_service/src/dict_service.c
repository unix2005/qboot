/*
 * dict-service —— DB_VMSADM.S_DICT 字典表读写服务。
 *
 * ============================================================================
 * 一、这个文件想演示什么
 * ============================================================================
 * 这是一个“生产结构完整”的 qboot HTTP 服务样例。它不是只演示怎么返回 JSON，
 * 而是把写同类服务时一定会遇到的几件事都串起来了：
 *
 *   1.INI 配置 + 环境变量覆盖；
 *   2.日志初始化 + 优雅退出信号；
 *   3.注册数据库驱动 + 创建连接池；
 *   4.加载 XML mapper + 启动期校验 statement，避免运行到一半才发现 SQL 缺失；
 *   5.HTTP 路由注册、路径参数、查询参数、JSON 请求体解析；
 *   6.分页查询、条件查询、单条查询；
 *   7.事务里的 insert / update / delete；
 *   8.统一响应结构和错误码；
 *   9.退出时按相反顺序释放资源。
 *
 * 以后要写“用户服务 / 订单服务 / 配置服务”，可以先复制这个文件，然后只改：
 *   - mapper namespace 和 statement id；
 *   - 请求字段和校验规则；
 *   - 表名与 SQL（在 XML 里改）；
 *   - 路由路径。
 *
 * ============================================================================
 * 二、复制开发同类服务时的固定骨架（对应 main 函数）
 * ============================================================================
 *   step 1  解析配置文件路径；
 *   step 2  q_conf_load() 读取配置；
 *   step 3  q_log_init() 初始化日志，注册 sql 分类日志；
 *   step 4  signal(SIGINT/SIGTERM) 注册优雅退出；
 *   step 5  q_db_register_xxx() 注册需要的数据库驱动；
 *   step 6  q_dbp_new() 创建连接池；
 *   step 7  q_mapper_load() 加载 XML，并校验所有 statement 都存在；
 *   step 8  q_http_new() 创建 HTTP server 并注册路由；
 *   step 9  可选 q_reg_start() 注册到 Consul 网关并启动 TTL 心跳；
 *   step 10 q_http_run() 阻塞运行；
 *   step 11 退出后 q_reg_stop / q_http_free / q_mapper_free / q_dbp_free /
 *            q_conf_free / q_log_close 按相反顺序释放。
 *
 * ============================================================================
 * 三、接口约定
 * ============================================================================
 *   GET    /health
 *          qboot 内置健康检查，返回 {"status":"up"}。
 *   GET    /dict/types
 *          返回所有 DICT_TYPE 去重列表。
 *   GET    /dict/search?dictType=&dictCode=&label=&status=&offset=&size=
 *          分页查询；total/offset/size/items 四段结构。
 *   GET    /dict/:id
 *          按 ID_NO 查询单条字典；不存在返回 404。
 *   POST   /dict
 *          新建字典；ID_NO 从 SEQ_DICT_ID.NEXTVAL 获取，不信任客户端传 id。
 *   PUT    /dict/:id
 *          更新整行字典；id 来自路径，其余字段来自 JSON body。
 *   DELETE /dict/:id
 *          删除字典；affected=0 时返回 404。
 *
 * 批量数组接口（单次最多 5000 行）：
 *   POST   /dict/batch/query
 *          请求体是 ID 数组，用 XML <foreach> 展开 IN (?,?,...)，返回匹配行。
 *   POST   /dict/array/fetch
 *          按一个查询条件返回几千行，支持 offset/size 分页；
 *          Oracle 驱动用 ORA_FETCH_ARRAY=5000 做数组提取，
 *          显著减少 SELECT 的网络往返次数。
 *   POST   /dict/batch/insert
 *          请求体是字典对象数组，ID_NO 一次性从 SEQ_DICT_ID 预取后数组绑定插入。
 *   PUT    /dict/batch
 *          请求体是字典对象数组，每项必须带 id，数组绑定更新。
 *   DELETE /dict/batch
 *          请求体是 ID 数组，数组绑定删除。
 *
 * 注意：Oracle/达梦的底层数组绑定只适用于 DML；批量查询使用 IN 列表展开，
 * 因为 dpiStmt_executeMany() 不支持 SELECT。
 *
 * ============================================================================
 * 四、统一响应格式
 * ============================================================================
 * 所有业务接口都通过 send_json() 输出：
 *
 *   {"code":0,"data":...}                 成功
 *   {"code":400,"msg":"...","data":null}  参数错误
 *   {"code":500,"msg":"...","data":null}  服务端错误
 *
 * 注意：HTTP 状态码（例如 201 / 404）与业务 code 分开设置。
 *
 * ============================================================================
 * 五、运行方式
 * ============================================================================
 *   ./dict_service conf/dict_service.ini
 *
 * 环境变量优先级高于 ini（qboot/q_conf 自带）：
 *   Q_DB_CHARSET / Q_SERVER_PORT / Q_MAPPER_DIR / Q_LOG_DIR / Q_LOG_LEVEL
 *   Q_MAPPER_DEBUG=1 时把生成 SQL 写入 sql 分类日志，便于排障。
 *
 * 数据库密码不允许明文写进 ini、源码默认值或仓库文件。密码来源有三处：
 *   Q_DB_PASSWORD       由 systemd Credentials / secret manager 直接注入明文；
 *   Q_DB_PASSWORD_FILE  指向 0600 权限的 secret 文件，内容可为明文或密文；
 *   [db] password       只能存 AES-256-GCM 密文，格式为 enc:v1:<base64>。
 * 解密密钥不写进 ini，只从 Q_DB_PASSWORD_KEY（64 位 hex）或
 * Q_DB_PASSWORD_KEY_FILE（32 字节原始密钥或 64 位 hex）注入。
 * 可用 qboot 的 q_crypto_tool encrypt 生成密文。
 * Q_DB_URL 仍可兼容使用，但只能由 secret 注入完整 DSN，不要在文件里落密码。
 *
 * Oracle 字符集默认 AL32UTF8，可通过 [db] charset 或 Q_DB_CHARSET 覆盖。
 */

/*
 * qboot 公共头统一命名为 q_xxx.h，安装后平铺在 <prefix>/include 下。
 * 这里按能力分层引入：配置、数据库、HTTP、日志、XML mapper。
 */
#include <q_conf.h>
#include <q_db.h>
#include <q_http.h>
#include <q_httpc.h>
#include <q_log.h>
#include <q_mapper.h>
#include <q_reg.h>

/* jansson 负责解析 JSON 请求体、构造 JSON 响应体。 */
#include <jansson.h>

/* qboot crypto：配置里的加密密码统一走这里解密。 */
#include <q_crypto.h>

/* 标准 C 库：ctype 做小写转换，errno 校验 strtoll，signal 注册退出信号。 */
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * ID_NO 对应 Oracle 的 NUMBER(8)。这里用 99999999 做上限，
 * 既能覆盖序列范围，也能防止路径参数 / JSON 数字溢出后写入数据库。
 */
#define DICT_ID_MAX 99999999LL

/* 与 mapper 层 Q_BATCH_MAX_ROWS 对齐：单次批量操作最多 5000 行。 */
#define DICT_BATCH_MAX 5000

/*
 * 进程级全局对象，全部在 main() 中初始化一次，之后所有 worker 线程共享：
 *   g_srv    : HTTP server，信号回调需要它来主动停止 epoll 循环；
 *   g_mapper : 加载后的 XML mapper，线程安全，只读共享；
 *   g_pool   : 数据库连接池，线程安全；
 *   g_reg    : Consul 注册句柄，NULL 表示未启用；退出时负责注销；
 *   g_stop   : 信号标记，仅用于退出日志，真正退出由 q_http_stop() 触发。
 */
static volatile sig_atomic_t g_stop = 0;
static q_http_t *g_srv = NULL;
static q_mapper_t *g_mapper = NULL;
static q_dbp_t *g_pool = NULL;
static q_reg_t *g_reg = NULL;

/*
 * 优雅退出处理函数。
 *
 * 注意：信号处理函数里只能做 async-signal-safe 的极少量操作。
 * 这里只置标志位并调用 q_http_stop()，不分配内存、不打日志、不关闭数据库。
 * 真正的资源回收放在 main() 的 q_http_run() 返回之后。
 */
static void on_signal(int sig)
{
    if (sig == SIGINT || sig == SIGTERM)
    {
        g_stop = 1;
        if (g_srv != NULL)
            q_http_stop(g_srv);
    }
}

/*
 * 每个 HTTP worker 线程拿到的 mapper 上下文。
 *
 * 为什么用 __thread：
 *   - q_ctx_t 内部持有 SQL 参数缓冲、结果集数组和可选的事务连接；
 *   - 它不是线程安全的，不能跨线程共享；
 *   - 用线程局部变量可以做到“一线程一 ctx”，零锁竞争。
 *
 * Q_MAPPER_DEBUG=1 时打开 SQL 调试，mapper 会把带参数的 SQL 写到 sql 分类日志。
 * 这是排查“参数没生效 / SQL 条件不对”的第一手段。
 */
static q_ctx_t *ctx_for(void)
{
    static __thread q_ctx_t *t_ctx = NULL;
    if (t_ctx == NULL)
    {
        t_ctx = q_ctx_new(g_mapper, g_pool);
        if (getenv("Q_MAPPER_DEBUG") != NULL && strcmp(getenv("Q_MAPPER_DEBUG"), "1") == 0)
        {
            q_ctx_debug(t_ctx, 1);
        }
    }
    return t_ctx;
}

/* ---------------- 统一响应 ---------------- */

/*
 * 所有接口唯一的输出出口。
 *
 * 参数含义：
 *   resp      : qboot 的响应对象，由路由回调传入；
 *   http_code : HTTP 状态码，例如 200 / 201 / 400 / 404 / 500；
 *   code      : 业务码，成功固定为 0，失败与 http_code 对齐；
 *   data      : 业务数据。注意 json_object_set_new 会“接管”引用，
 *               所以调用方传进来后不要再 json_decref(data)；
 *   msg       : 错误信息，为空时响应里不会出现 msg 字段。
 *
 * JSON_ENSURE_ASCII 保证中文 msg 被转义为 \uXXXX，避免某些客户端乱码。
 */
static int send_json(q_resp_t *resp, int http_code, int code, json_t *data, const char *msg)
{
    json_t *root = json_object();
    char *s;

    /* 极端情况下内存不足，直接写一个硬编码错误串，不再依赖 jansson。 */
    if (root == NULL)
        return q_resp_json(resp, 500, "{\"code\":500,\"msg\":\"oom\"}");
    json_object_set_new(root, "code", json_integer(code));
    if (msg != NULL && *msg != '\0')
    {
        json_object_set_new(root, "msg", json_string(msg));
    }
    json_object_set_new(root, "data", data != NULL ? data : json_null());

    s = json_dumps(root, JSON_COMPACT | JSON_ENSURE_ASCII);
    int rc = q_resp_json(resp, http_code, s != NULL ? s : "{\"code\":500}");
    free(s);                 /* json_dumps 返回的字符串要用 free() 释放。 */
    json_decref(root);       /* root 持有 data 的引用，decref root 会连带释放 data。 */
    return rc;
}

/* 错误响应的语法糖：统一 data=null，只带 msg。 */
static int json_err(q_resp_t *resp, int http_code, int code, const char *msg)
{
    return send_json(resp, http_code, code, NULL, msg);
}

/* ---------------- 参数校验 ---------------- */

/*
 * 校验路径参数里的 ID_NO。
 *
 * strtoll 的三重检查缺一不可：
 *   errno != 0       -> 数字溢出；
 *   *end != '\0'     -> 尾部有垃圾字符，例如 "12abc"；
 *   v <= 0            -> ID 必须从 1 开始；
 *   v > DICT_ID_MAX   -> 超过 NUMBER(8) 范围。
 *
 * 返回 1 表示合法并写入 *out；返回 0 表示非法，调用方统一回 400。
 */
static int parse_id(const char *s, int64_t *out)
{
    char *end = NULL;
    long long v;

    if (s == NULL || *s == '\0')
        return 0;
    errno = 0;
    v = strtoll(s, &end, 10);
    if (errno != 0 || end == NULL || *end != '\0')
        return 0;
    if (v <= 0 || v > DICT_ID_MAX)
        return 0;
    *out = (int64_t)v;
    return 1;
}

/*
 * 解析带默认值的整数型查询参数，用于 offset / size / status。
 *
 * 参数为空时返回 def，不报错；非空时必须完整匹配整数且落在 [min, max] 内。
 * 这样 ?size= 和 ?size=20 等价，但 ?size=abc 会被拒绝。
 */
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

/*
 * 从 JSON body 里取一个字符串字段。
 *
 * max == 0 表示不限制长度（例如 extJson）；
 * required == 1 时缺失或 null 都算错误；
 * 只要有一个字段非法，就把 *bad 置 1，调用方最后统一返回 400，
 * 避免在每个字段后面重复写错误处理。
 *
 * 返回的指针指向 jansson 内部字符串，body 释放前一直有效，不要 free。
 */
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

/*
 * 从 JSON body 里取一个整数字段。
 *
 * 与 body_str() 共用 *bad 汇总错误。
 * def 只在“字段缺失且非必填”时生效；字段类型错误时虽然返回 def，
 * 但 *bad 已置 1，调用方不会真正使用这个默认值。
 */
static int body_int(json_t *o, const char *key, int def, int required, int min, int max, int *bad)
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

/*
 * 把请求体解析成 JSON 对象。
 *
 * json_loadb() 按 q_req_body_len() 读取二进制安全长度，
 * 不依赖 NUL 结尾；解析失败或顶层不是 object 都直接回 400。
 * 成功后返回新增引用，调用方负责 json_decref(body)。
 */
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

/*
 * 批量接口请求体必须是 JSON 数组。
 * 数组顶层直接代表多行数据，例如 [1,2,3] 或 [{...},{...}]。
 */
static json_t *parse_body_array(q_req_t *req, q_resp_t *resp)
{
    json_error_t jerr;
    json_t *body = json_loadb(q_req_body(req), q_req_body_len(req), 0, &jerr);

    if (body == NULL || !json_is_array(body))
    {
        if (body != NULL) json_decref(body);
        json_err(resp, 400, 400, "json array required");
        return NULL;
    }
    if (json_array_size(body) == 0 || json_array_size(body) > DICT_BATCH_MAX)
    {
        json_decref(body);
        json_err(resp, 400, 400, "batch rows must be between 1 and 5000");
        return NULL;
    }
    return body;
}

/*
 * JSON 数字形式的 ID 校验。
 * 只接受正整数，且不超过 NUMBER(8) 上限。
 */
static int parse_json_id(json_t *v, int64_t *out)
{
    json_int_t n;

    if (!json_is_integer(v)) return 0;
    n = json_integer_value(v);
    if (n <= 0 || n > DICT_ID_MAX) return 0;
    *out = (int64_t)n;
    return 1;
}

/*
 * 从 nextIds 查询结果中按行取序列值。
 * Oracle 列名是大写 ID，mapper 中也可能写成小写 id，所以两个都兼容。
 */
static int id_from_row_at(json_t *rows, size_t idx, int64_t *id)
{
    json_t *row;
    json_t *v;

    if (!json_is_array(rows) || idx >= json_array_size(rows)) return 0;
    row = json_array_get(rows, idx);
    if (!json_is_object(row)) return 0;
    v = json_object_get(row, "id");
    if (v == NULL) v = json_object_get(row, "ID");
    if (!json_is_integer(v)) return 0;
    return parse_json_id(v, id);
}

/*
 * 把 ID 数组转成 q_ctx_exec_batch() 需要的 params 行数组。
 *
 * 输入： [1,2,3]
 * 输出： [{"id":1},{"id":2},{"id":3}]
 */
static json_t *ids_to_rows(json_t *ids, int *bad)
{
    json_t *rows = json_array();
    size_t i, n;

    if (rows == NULL) return NULL;
    n = json_array_size(ids);
    for (i = 0; i < n; i++)
    {
        int64_t id = 0;
        if (!parse_json_id(json_array_get(ids, i), &id))
        {
            *bad = 1;
            json_decref(rows);
            return NULL;
        }
        json_array_append_new(rows, json_pack("{s:I}", "id", (json_int_t)id));
    }
    return rows;
}

/*
 * 构造一行完整的字典写入参数。
 *
 * is_update=0：用于批量插入，id 由序列预分配后传入；
 * is_update=1：用于批量更新，id 必须从输入对象的 "id" 字段读取。
 *
 * 失败时通过 *bad 汇总，调用方统一返回 400。
 */
static json_t *build_batch_row(json_t *in, int64_t gen_id, int is_update, int *bad)
{
    const char *dict_type;
    const char *dict_code;
    const char *dict_label;
    const char *actor;
    const char *note_msg;
    const char *ext_json;
    int dict_sort;
    int parent_id;
    int is_default;
    int is_status;
    int64_t id = gen_id;
    json_t *row;

    if (!json_is_object(in))
    {
        *bad = 1;
        return NULL;
    }

    dict_type = body_str(in, "dictType", 64, 1, bad);
    dict_code = body_str(in, "dictCode", 64, 1, bad);
    dict_label = body_str(in, "dictLabel", 128, 1, bad);
    actor = body_str(in, is_update ? "modifyBy" : "createBy", 32, 1, bad);
    note_msg = body_str(in, "noteMsg", 512, 0, bad);
    ext_json = body_str(in, "extJson", 0, 0, bad);
    dict_sort = body_int(in, "dictSort", 0, 0, 0, 99999999, bad);
    parent_id = body_int(in, "parentId", 0, 1, 0, DICT_ID_MAX, bad);
    is_default = body_int(in, "isDefault", 0, 0, 0, 1, bad);
    is_status = body_int(in, "isStatus", 1, 0, 0, 99, bad);

    if (is_update)
    {
        int v = body_int(in, "id", 0, 1, 1, DICT_ID_MAX, bad);
        id = (int64_t)v;
    }

    if (*bad) return NULL;

    row = json_object();
    if (row == NULL) return NULL;

    json_object_set_new(row, "id", json_integer((json_int_t)id));
    json_object_set_new(row, "dictType", json_string(dict_type));
    json_object_set_new(row, "dictCode", json_string(dict_code));
    json_object_set_new(row, "dictLabel", json_string(dict_label));
    json_object_set_new(row, "dictSort", json_integer(dict_sort));
    json_object_set_new(row, "parentId", json_integer(parent_id));
    json_object_set_new(row, "isDefault", json_integer(is_default));
    json_object_set_new(row, "isStatus", json_integer(is_status));
    json_object_set_new(row, is_update ? "modifyBy" : "createBy", json_string(actor));
    json_object_set_new(row, "noteMsg", note_msg != NULL ? json_string(note_msg) : json_null());
    json_object_set_new(row, "extJson", ext_json != NULL ? json_string(ext_json) : json_null());
    return row;
}

/*
 * 从 SELECT SEQ_DICT_ID.NEXTVAL 的结果集中取出新 ID。
 *
 * q_ctx_query() 统一把结果集转成 JSON 数组，Oracle 列名默认大写，
 * 但 mapper 有时会被写成小写别名，所以这里两个键都兼容。
 * ID 必须大于 0，否则视为序列读取失败。
 */
static int id_from_rows(json_t *rows, int64_t *id)
{
    json_t *v;

    if (!json_is_array(rows) || json_array_size(rows) == 0) return 0;
    v = json_object_get(json_array_get(rows, 0), "id");
    if (v == NULL) v = json_object_get(json_array_get(rows, 0), "ID");
    if (!json_is_number(v)) return 0;
    *id = (int64_t)json_integer_value(v);
    return *id > 0;
}

/*
 * 通过 q_req_query_len() 拿到 query 值在请求对象里的原始指针和真实长度，
 * 再立刻复制到调用方提供的栈缓冲。
 *
 * 这样做有两个好处：
 *   1.不依赖 q_req_query() 的线程内静态缓冲，避免多次取值互相覆盖；
 *   2.即使原始值超过 q_req_query() 的 4096 静态缓冲，也能拿到真实长度，
 *     并按本接口自己的字段上限（如 64/128）准确拒绝，而不是被静默截断。
 *
 * 注意：q_req_query_len() 返回的地址遇到 '&' 不会以 '\0' 结尾，
 * 所以必须按 len 用 memcpy 复制，不能 strlen()。
 */
static const char *copy_query(q_req_t *req, const char *key, char *buf, size_t cap, int *overlong)
{
    size_t len = 0;
    const char *v = q_req_query_len(req, key, &len);
    if (v == NULL)
        return NULL;
    if (len >= cap)
    {
        *overlong = 1;
        return NULL;
    }
    memcpy(buf, v, len);
    buf[len] = '\0';
    return buf;
}

/* ---------------- 结果处理 ---------------- */

/*
 * 把 Oracle 返回的大写列名统一转成小写。
 *
 * mapper 输出 JSON 时保留数据库列名，Oracle 默认是大写（DICT_TYPE）；
 * 但对外 API 用小写（dict_type）更符合 JSON 习惯。
 * 这里在每一行上新建一个 lower 对象，只改键名，value 直接复用引用，
 * 然后用 json_array_set_new() 替换原行。
 */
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
            {
                buf[j] = (char)tolower((unsigned char)key[j]);
            }
            buf[j] = '\0';
            json_object_set(lower, buf, val);
        }
        json_array_set_new(rows, i, lower);
    }
}

/*
 * 从 COUNT(*) 查询结果里取总数。
 *
 * 与 id_from_rows() 一样兼容 total / TOTAL 两种列名。
 * 查询失败时返回 0，比让整个接口 500 更稳妥——分页数据仍能返回。
 */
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

/*
 * 查询结果加工示例：修改字段 -> 写日志 -> 再返回前端。
 *
 * 这是写“结果二次处理”时的标准模板：
 *   1. rows 是 q_ctx_query() 返回的 JSON 数组，每个元素是一行；
 *   2. normalize_rows() 已经把列名转成小写，所以这里取 "dict_label"；
 *   3. json_object_set_new() 会替换同名 key，并释放旧值；
 *   4. 新字符串用 json_string() 包装，jansson 会自己复制并管理内存；
 *   5. 日志只打关键字段，避免 ext_json 这类大字段把 Q_LOG_LINE_MAX 撑爆。
 *
 * 本函数默认不启用；在 h_search() 中通过 Q_DICT_LABEL_PREFIX 环境变量触发，
 * 这样既保留示例，又不改变默认生产行为。
 */
static void decorate_rows(json_t *rows, const char *prefix)
{
    size_t i, n;

    if (!json_is_array(rows) || prefix == NULL || *prefix == '\0') return;

    /*
     * 遍历 rows 数组，对每一行做修改。
     * 注意：
     *   1. 遍历时不能修改数组，否则会破坏后续遍历；
     *   2. 遍历时不能插入新元素，否则会跳过后续元素；
     *   3. 遍历时不能删除元素，否则会跳过后续元素。
     */
    n = json_array_size(rows);
    for (i = 0; i < n; i++)
    {
        /*
         * 取出当前行，判断是否是 object 类型，
         * 如果不是 object 类型，则跳过当前行。
         */
        json_t *row = json_array_get(rows, i);
        json_t *v;
        const char *old;
        char new_label[256];
        
        /*
         * 如果当前行不是 object 类型，则跳过当前行。
         */
        if (!json_is_object(row)) continue;
        /*
         * 取出当前行中的 dict_label 字段，
         * 如果 dict_label 字段不是 string 类型，则跳过当前行。
         */
        v = json_object_get(row, "dict_label");
        
        /*
         * 如果 dict_label 字段不是 string 类型，则跳过当前行。
         */
        if (!json_is_string(v)) continue;

        /*
         * 只是读取旧值，不修改原对象；
         */
        old = json_string_value(v);
        snprintf(new_label, sizeof(new_label), "%s%s", prefix, old);

        q_info_cat("dict", "row[%zu] dict_label: %s -> %s", i, old, new_label);

        /*
         * 把新值设置到当前行中，并释放旧值。
         */
        json_object_set_new(row, "dict_label", json_string(new_label));
    }
}

/* ---------------- 接口 ---------------- */

/*
 * GET /dict/:id —— 单条查询模板。
 *
 * 标准四步：
 *   1.解析并校验路径参数；
 *   2.把参数装进 mapper params；
 *   3.调用 q_ctx_query(statement id)；
 *   4.处理空结果并统一响应。
 *
 * 注意 json_incref：rows 是一个数组，数组析构会释放里面的行对象。
 * 我们只返回第一行，所以先 incref 把它的引用计数 +1，
 * 再 decref(rows) 释放数组，最后 send_json 接管这个引用。
 */
static int h_get_by_id(q_req_t *req, q_resp_t *resp, void *ud)
{
    (void)ud;
    int64_t id = 0;
    char err[256] = "";
    json_t *params = NULL;
    json_t *rows = NULL;

    if (!parse_id(q_req_param(req, "id"), &id))
    {
        return json_err(resp, 400, 400, "invalid id");
    }

    params = json_pack("{s:I}", "id", (json_int_t)id);
    if (q_ctx_query(ctx_for(), "dict.getById", params, &rows, err, sizeof(err)) != Q_OK)
    {
        json_decref(params);
        return json_err(resp, 500, 500, err);
    }
    json_decref(params);

    normalize_rows(rows);
    if (json_array_size(rows) == 0)
    {
        json_decref(rows);
        return json_err(resp, 404, 404, "dict not found");
    }

    json_t *one = json_incref(json_array_get(rows, 0));
    json_decref(rows);
    int rc = send_json(resp, 200, 0, one, NULL);
    json_decref(one);
    return rc;
}

/*
 * GET /dict/search —— 分页条件查询模板。
 *
 * 这里演示了三个很重要的写法：
 *
 *   1.所有查询参数先通过 q_req_query_len() 取真实长度，再复制到栈缓冲，
 *      避免共享缓冲被覆盖，也避免超过 4096 时被静默截断；
 *   2.同一组 params 同时给 count 和 search 两个 statement 使用，
 *      mapper 里的 <if> 只会在字段非 null 时生成条件；
 *   3.size 限制在 1..200，防止客户端一次拉走整张表。
 *
 * json_pack 的 "s:o" 表示“把 rows 的所有权交给 data”，
 * 所以后面不能再单独 json_decref(rows)，否则会重复释放。
 */
static int h_search(q_req_t *req, q_resp_t *resp, void *ud)
{
    (void)ud;
    char dt[65], dc[65], lb[129], st[32], off[32], sz[32];
    const char *dict_type, *dict_code, *label, *status_s;
    int offset = 0, size = 20, status = 0;
    int overlong = 0;
    char err[256] = "";
    json_t *params = NULL;
    json_t *count_rows = NULL;
    json_t *rows = NULL;
    json_t *data = NULL;

    dict_type = copy_query(req, "dictType", dt, sizeof(dt), &overlong);
    dict_code = copy_query(req, "dictCode", dc, sizeof(dc), &overlong);
    label = copy_query(req, "label", lb, sizeof(lb), &overlong);
    status_s = copy_query(req, "status", st, sizeof(st), &overlong);
    if (overlong)
        return json_err(resp, 400, 400, "filter too long");

    const char *offset_s = copy_query(req, "offset", off, sizeof(off), &overlong);
    const char *size_s = copy_query(req, "size", sz, sizeof(sz), &overlong);
    if (overlong || !parse_range(offset_s, 0, 0, INT_MAX, &offset) || !parse_range(size_s, 20, 1, 200, &size))
    {
        return json_err(resp, 400, 400, "invalid offset or size");
    }
    if (status_s != NULL && *status_s != '\0' && !parse_range(status_s, 1, 0, 99, &status))
    {
        return json_err(resp, 400, 400, "invalid status");
    }

    params = json_object();
    json_object_set_new(params, "dictType", dict_type ? json_string(dict_type) : json_null());
    json_object_set_new(params, "dictCode", dict_code ? json_string(dict_code) : json_null());
    json_object_set_new(params, "label", label ? json_string(label) : json_null());
    json_object_set_new(params, "status", (status_s != NULL && *status_s != '\0') ? json_integer(status) : json_null());
    json_object_set_new(params, "offset", json_integer(offset));
    json_object_set_new(params, "size", json_integer(size));

    if (q_ctx_query(ctx_for(), "dict.count", params, &count_rows, err, sizeof(err)) != Q_OK)
    {
        json_decref(params);
        return json_err(resp, 500, 500, err);
    }
    if (q_ctx_query(ctx_for(), "dict.search", params, &rows, err, sizeof(err)) != Q_OK)
    {
        json_decref(params);
        json_decref(count_rows);
        return json_err(resp, 500, 500, err);
    }
    json_decref(params);

    normalize_rows(rows);

    /* 示例：修改查询出来的值，设置 Q_DICT_LABEL_PREFIX 后，先加工并记日志，再组装响应。 */
    decorate_rows(rows, getenv("Q_DICT_LABEL_PREFIX"));

    /* 组装响应数据*/
    data = json_pack("{s:I,s:i,s:i,s:o}", "total", (json_int_t)json_count(count_rows), "offset", offset, "size", size,
                     "items", rows);

    /* 释放资源 */
    json_decref(count_rows);
    if (data == NULL)
    {
        json_decref(rows);
        return json_err(resp, 500, 500, "build response failed");
    }
    /* 发送查询结果 */
    return send_json(resp, 200, 0, data, NULL);
}

/*
 * GET /dict/types —— 无参数查询模板。
 *
 * 虽然这个接口不需要入参，仍然传一个空 json_object() 给 mapper，
 * 保证所有 statement 的调用方式一致：q_ctx_query(ctx, id, params, &rows, err, errlen)。
 *
 * json_array_append(types, v) 会增加 v 的引用计数，
 * 所以 rows 释放后 types 里的字符串仍然有效。
 */
static int h_types(q_req_t *req, q_resp_t *resp, void *ud)
{
    (void)ud;
    (void)req;
    char err[256] = "";
    json_t *params = json_object();
    json_t *rows = NULL;
    json_t *types = json_array();
    size_t i, n;

    if (q_ctx_query(ctx_for(), "dict.types", params, &rows, err, sizeof(err)) != Q_OK)
    {
        json_decref(params);
        json_decref(types);
        return json_err(resp, 500, 500, err);
    }
    json_decref(params);

    normalize_rows(rows);
    n = json_array_size(rows);
    for (i = 0; i < n; i++)
    {
        json_t *v = json_object_get(json_array_get(rows, i), "dict_type");
        if (json_is_string(v))
            json_array_append(types, v);
    }
    json_decref(rows);
    return send_json(resp, 200, 0, types, NULL);
}

/*
 * POST /dict —— 创建记录模板（写事务的标准写法）。
 *
 * 事务生命周期：
 *   q_ctx_tx()  -> 从连接池拿一条专属连接并开启事务；
 *   q_ctx_query / q_ctx_exec -> 自动复用这条事务连接；
 *   q_tx_commit() 或 q_tx_rollback() -> 提交/回滚并把连接归还池。
 *
 * 为什么先查序列再 INSERT：
 *   Oracle 驱动的 affected result 里 insert_id 恒为 0，拿不到序列值；
 *   先 SELECT SEQ_DICT_ID.NEXTVAL，再把 id 当普通参数写入，
 *   既能在响应里返回 id，也不依赖数据库自增特性。
 *
 * 错误处理统一用 goto fail：
 *   所有失败路径只负责设置 http_code/code/msg，
 *   fail 标签统一 rollback，done 标签统一释放 JSON 引用。
 */
static int h_create(q_req_t *req, q_resp_t *resp, void *ud)
{
    (void)ud;
    char err[256] = "";
    json_t *body = NULL, *empty = NULL, *params = NULL, *id_rows = NULL, *data = NULL;
    q_conn_t *tx = NULL;
    const char *dict_type, *dict_code, *dict_label, *create_by, *note_msg, *ext_json;
    int dict_sort, parent_id, is_default, is_status, bad = 0;
    int64_t id = 0;
    uint64_t affected = 0;
    int http_code = 500, code = 500;
    const char *msg = "internal error";
    int rc;

    body = parse_body(req, resp);
    if (body == NULL) return 400;

    /* 必填：字典类型/编码/名称/创建人；parentId 也必填，但允许为 0 表示根节点。 */
    dict_type = body_str(body, "dictType", 64, 1, &bad);
    dict_code = body_str(body, "dictCode", 64, 1, &bad);
    dict_label = body_str(body, "dictLabel", 128, 1, &bad);
    create_by = body_str(body, "createBy", 32, 1, &bad);
    note_msg  = body_str(body, "noteMsg", 512, 0, &bad);
    ext_json  = body_str(body, "extJson", 0, 0, &bad);
    dict_sort = body_int(body, "dictSort", 0, 0, 0, 99999999, &bad);
    parent_id = body_int(body, "parentId", 0, 1, 0, DICT_ID_MAX, &bad);
    is_default = body_int(body, "isDefault", 0, 0, 0, 1, &bad);
    is_status  = body_int(body, "isStatus", 1, 0, 0, 99, &bad);
    if (bad)
    {
        json_decref(body);
        return json_err(resp, 400, 400, "invalid payload");
    }

    /* 开启事务；之后所有 mapper 调用都在同一条连接上执行。 */
    tx = q_ctx_tx(ctx_for(), err, sizeof(err));
    if (tx == NULL)
    {
        msg = err[0] != '\0' ? err : "begin transaction failed";
        goto fail;
    }

    /* 取序列值。nextId 不需要入参，但仍传空对象保持调用形式一致。 */
    empty = json_object();
    if (q_ctx_query(ctx_for(), "dict.nextId", empty, &id_rows, err, sizeof(err)) != Q_OK)
    {
        msg = err;
        goto fail;
    }
    if (!id_from_rows(id_rows, &id))
    {
        msg = "cannot allocate dict id from SEQ_DICT_ID";
        goto fail;
    }

    /* 组装 mapper 参数。可选字段用 json_null()，mapper 会绑定成 SQL NULL。 */
    params = json_object();
    json_object_set_new(params, "id", json_integer((json_int_t)id));
    json_object_set_new(params, "dictType", json_string(dict_type));
    json_object_set_new(params, "dictCode", json_string(dict_code));
    json_object_set_new(params, "dictLabel", json_string(dict_label));
    json_object_set_new(params, "dictSort", json_integer(dict_sort));
    json_object_set_new(params, "parentId", json_integer(parent_id));
    json_object_set_new(params, "isDefault", json_integer(is_default));
    json_object_set_new(params, "isStatus", json_integer(is_status));
    json_object_set_new(params, "createBy", json_string(create_by));
    json_object_set_new(params, "noteMsg", note_msg != NULL ? json_string(note_msg) : json_null());
    json_object_set_new(params, "extJson", ext_json != NULL ? json_string(ext_json) : json_null());

    /* 执行 INSERT；affected 必须是 1，否则视为异常并回滚。 */
    if (q_ctx_exec(ctx_for(), "dict.insert", params, &affected, NULL, err, sizeof(err)) != Q_OK)
    {
        msg = err;
        goto fail;
    }
    if (affected != 1)
    {
        msg = "insert affected unexpected rows";
        goto fail;
    }

    /*
     * commit 成功后连接已被 q_tx_commit() 归还，必须把 tx 置 NULL，
     * 否则 fail 标签会对同一连接重复 rollback / put。
     */
    if (q_tx_commit(tx) != Q_OK)
    {
        tx = NULL;
        msg = "commit failed";
        goto fail;
    }
    tx = NULL;

    /* 创建成功返回 201，并把数据库生成的 id 告诉调用方。 */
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

/*
 * PUT /dict/:id —— 整行更新模板。
 *
 * 与创建接口的差别只有两点：
 *   1.id 来自路径参数，不来自序列；
 *   2.操作人字段是 modifyBy，SQL 里会写 MODIFY_TIME = SYSDATE。
 *
 * 这里采用“整行覆盖”而不是 PATCH：
 *   客户端必须给出所有可更新字段，未提供的可选字段按 NULL 处理。
 *   好处是 SQL 稳定、没有复杂的动态 update 分支；
 *   如果要做 PATCH，可以在 XML 里用 <if> 拼 SET 子句。
 *
 * affected == 0 表示记录不存在，此时回滚事务并返回 404。
 */
static int h_update(q_req_t *req, q_resp_t *resp, void *ud)
{
    (void)ud;
    int64_t id = 0;
    char err[256] = "";
    json_t *body = NULL, *params = NULL, *data = NULL;
    q_conn_t *tx = NULL;
    const char *dict_type, *dict_code, *dict_label, *modify_by, *note_msg, *ext_json;
    int dict_sort, parent_id, is_default, is_status, bad = 0;
    uint64_t affected = 0;
    int http_code = 500, code = 500;
    const char *msg = "internal error";
    int rc;

    /* id 从 URL 路径取，body 里的任何 id 字段都会被忽略，防止越权改其他行。 */
    if (!parse_id(q_req_param(req, "id"), &id))
        return json_err(resp, 400, 400, "invalid id");

    body = parse_body(req, resp);
    if (body == NULL) return 400;

    dict_type = body_str(body, "dictType", 64, 1, &bad);
    dict_code = body_str(body, "dictCode", 64, 1, &bad);
    dict_label = body_str(body, "dictLabel", 128, 1, &bad);
    modify_by = body_str(body, "modifyBy", 32, 1, &bad);
    note_msg  = body_str(body, "noteMsg", 512, 0, &bad);
    ext_json  = body_str(body, "extJson", 0, 0, &bad);
    dict_sort = body_int(body, "dictSort", 0, 0, 0, 99999999, &bad);
    parent_id = body_int(body, "parentId", 0, 1, 0, DICT_ID_MAX, &bad);
    is_default = body_int(body, "isDefault", 0, 0, 0, 1, &bad);
    is_status  = body_int(body, "isStatus", 1, 0, 0, 99, &bad);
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

    /* UPDATE 的 WHERE 只认 id；其余字段全部来自校验后的 body。 */
    params = json_object();
    json_object_set_new(params, "id", json_integer((json_int_t)id));
    json_object_set_new(params, "dictType", json_string(dict_type));
    json_object_set_new(params, "dictCode", json_string(dict_code));
    json_object_set_new(params, "dictLabel", json_string(dict_label));
    json_object_set_new(params, "dictSort", json_integer(dict_sort));
    json_object_set_new(params, "parentId", json_integer(parent_id));
    json_object_set_new(params, "isDefault", json_integer(is_default));
    json_object_set_new(params, "isStatus", json_integer(is_status));
    json_object_set_new(params, "modifyBy", json_string(modify_by));
    json_object_set_new(params, "noteMsg", note_msg != NULL ? json_string(note_msg) : json_null());
    json_object_set_new(params, "extJson", ext_json != NULL ? json_string(ext_json) : json_null());

    if (q_ctx_exec(ctx_for(), "dict.update", params, &affected, NULL, err, sizeof(err)) != Q_OK)
    {
        msg = err;
        goto fail;
    }
    if (affected == 0)
    {
        http_code = 404;
        code = 404;
        msg = "dict not found";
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

/*
 * DELETE /dict/:id —— 删除模板。
 *
 * 这是最简单的写事务：
 *   校验 id -> 开事务 -> 执行 DELETE -> 判断 affected -> 提交/回滚。
 *
 * 仍然使用事务而不是裸 q_ctx_exec()，是为了让“删除 + 后续扩展的审计日志”
 * 能在将来放进同一个事务里；现在即使只有一条 SQL，也保持统一写法。
 *
 * json_pack("{s:I}") 是单字段 params 的快捷写法，
 * 等价于 json_object() 后再 json_object_set_new("id", ...)。
 */
static int h_delete(q_req_t *req, q_resp_t *resp, void *ud)
{
    (void)ud;
    int64_t id = 0;
    char err[256] = "";
    json_t *params = NULL, *data = NULL;
    q_conn_t *tx = NULL;
    uint64_t affected = 0;
    int http_code = 500, code = 500;
    const char *msg = "internal error";
    int rc;

    if (!parse_id(q_req_param(req, "id"), &id))
        return json_err(resp, 400, 400, "invalid id");

    tx = q_ctx_tx(ctx_for(), err, sizeof(err));
    if (tx == NULL)
    {
        msg = err[0] != '\0' ? err : "begin transaction failed";
        goto fail;
    }

    params = json_pack("{s:I}", "id", (json_int_t)id);
    if (q_ctx_exec(ctx_for(), "dict.delete", params, &affected, NULL, err, sizeof(err)) != Q_OK)
    {
        msg = err;
        goto fail;
    }
    if (affected == 0)
    {
        http_code = 404;
        code = 404;
        msg = "dict not found";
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

/*
 * POST /dict/batch/query —— 按 ID 数组批量查询。
 *
 * 注意：这不是 DML 数组绑定。Oracle/达梦的数组绑定接口不支持 SELECT，
 * 所以这里通过 mapper 的 <foreach> 把 ID 数组展开成 IN (?,?,?)。
 * 这是跨数据库最稳妥的批量查询方式。
 */
static int h_batch_query(q_req_t *req, q_resp_t *resp, void *ud)
{
    (void)ud;
    char err[256] = "";
    json_t *ids = NULL, *params = NULL, *rows = NULL, *data = NULL;
    int rc;

    ids = parse_body_array(req, resp);
    if (ids == NULL) return 400;

    params = json_object();
    json_object_set(params, "ids", ids);

    if (q_ctx_query(ctx_for(), "dict.batchQuery", params, &rows, err, sizeof(err)) != Q_OK)
    {
        json_decref(params);
        json_decref(ids);
        return json_err(resp, 500, 500, err);
    }
    json_decref(params);
    json_decref(ids);
    params = NULL;
    ids = NULL;

    normalize_rows(rows);
    data = json_object();
    json_object_set_new(data, "total", json_integer((json_int_t)json_array_size(rows)));
    json_object_set_new(data, "items", rows);
    rows = NULL;

    rc = send_json(resp, 200, 0, data, NULL);
    json_decref(data);
    return rc;
}

/*
 * 数组提取查询函数。
 *
 * 这里只是一层很薄的封装，意义是把“批量提取”业务语义固定下来：
 *   - statement id 固定为 dict.arrayFetch；
 *   - 支持 offset/size 分页，每页最多 5000 行；
 *   - 由 Oracle 驱动的 ORA_FETCH_ARRAY=5000 负责一次拉取多行。
 *
 * q_ctx_query() 内部仍然逐行把结果转成 JSON，但 ODPI-C 已经在驱动层
 * 按 5000 行一批从 Oracle 取数，网络往返次数大幅减少。
 */
static int dict_array_fetch(q_ctx_t *ctx, json_t *params,
                            json_t **out_rows, char *err, size_t errlen)
{
    return q_ctx_query(ctx, "dict.arrayFetch", params, out_rows, err, errlen);
}

/* 数组提取查询的总数统计，使用与 arrayFetch 完全相同的查询条件。 */
static int dict_array_fetch_count(q_ctx_t *ctx, json_t *params,
                                  json_t **out_rows, char *err, size_t errlen)
{
    return q_ctx_query(ctx, "dict.arrayFetchCount", params, out_rows, err, errlen);
}

/*
 * POST /dict/array/fetch —— 单条件大结果集数组提取查询，支持分页。
 *
 * 请求体：
 *   {"dictType":"GENDER","status":1,"offset":0,"size":5000}
 *
 * 所有条件都是可选的：
 *   offset 默认 0；
 *   size 默认 5000，最大 5000。
 *
 * 超过 5000 行时，调用方用 offset 多次请求，底层仍按数组提取方式取数。
 */
static int h_array_fetch(q_req_t *req, q_resp_t *resp, void *ud)
{
    (void)ud;
    char err[256] = "";
    json_t *body = NULL, *params = NULL, *rows = NULL, *count_rows = NULL, *data = NULL;
    json_t *status_v;
    const char *dict_type;
    const char *dict_code;
    const char *label;
    int status = 0;
    int offset = 0;
    int size = DICT_BATCH_MAX;
    json_int_t total = 0;
    int bad = 0;
    int rc;

    body = parse_body(req, resp);
    if (body == NULL) return 400;

    dict_type = body_str(body, "dictType", 64, 0, &bad);
    dict_code = body_str(body, "dictCode", 64, 0, &bad);
    label = body_str(body, "label", 128, 0, &bad);
    status_v = json_object_get(body, "status");
    status = body_int(body, "status", 0, 0, 0, 99, &bad);
    offset = body_int(body, "offset", 0, 0, 0, INT_MAX, &bad);
    size = body_int(body, "size", DICT_BATCH_MAX, 0, 1, DICT_BATCH_MAX, &bad);
    if (bad)
    {
        json_decref(body);
        return json_err(resp, 400, 400, "invalid fetch condition");
    }

    params = json_object();
    json_object_set_new(params, "dictType", dict_type != NULL ? json_string(dict_type) : json_null());
    json_object_set_new(params, "dictCode", dict_code != NULL ? json_string(dict_code) : json_null());
    json_object_set_new(params, "label", label != NULL ? json_string(label) : json_null());
    json_object_set_new(params, "status",
                        status_v != NULL && !json_is_null(status_v)
                            ? json_integer(status)
                            : json_null());
    json_object_set_new(params, "offset", json_integer(offset));
    json_object_set_new(params, "size", json_integer(size));
    json_decref(body);
    body = NULL;

    if (dict_array_fetch_count(ctx_for(), params, &count_rows, err, sizeof(err)) != Q_OK)
    {
        json_decref(params);
        return json_err(resp, 500, 500, err);
    }
    if (dict_array_fetch(ctx_for(), params, &rows, err, sizeof(err)) != Q_OK)
    {
        json_decref(count_rows);
        json_decref(params);
        return json_err(resp, 500, 500, err);
    }
    json_decref(params);
    params = NULL;

    normalize_rows(rows);
    total = json_count(count_rows);
    q_info_cat("sql", "array fetch rows=%zu offset=%d size=%d total=%lld",
               json_array_size(rows), offset, size, (long long)total);

    data = json_object();
    json_object_set_new(data, "total", json_integer(total));
    json_object_set_new(data, "offset", json_integer(offset));
    json_object_set_new(data, "size", json_integer(size));
    json_object_set_new(data, "limit", json_integer(size));
    json_object_set_new(data, "hasMore",
                        json_boolean((json_int_t)offset + (json_int_t)json_array_size(rows) < total));
    json_object_set_new(data, "items", rows);
    rows = NULL;
    json_decref(count_rows);
    count_rows = NULL;

    rc = send_json(resp, 200, 0, data, NULL);
    json_decref(data);
    return rc;
}

/*
 * POST /dict/batch/insert —— 数组绑定批量插入。
 *
 * 先从 SEQ_DICT_ID 一次性取 n 个 ID，再构造 n 行 params，
 * 最后调用 q_ctx_exec_batch() 数组绑定插入。
 * Oracle 下底层是 dpiStmt_executeMany()，网络往返从 n 次降为 1 次。
 */
static int h_batch_insert(q_req_t *req, q_resp_t *resp, void *ud)
{
    (void)ud;
    char err[256] = "";
    char msgbuf[128] = "";
    json_t *input = NULL, *id_params = NULL, *id_rows = NULL;
    json_t *rows = NULL, *ids_out = NULL, *data = NULL;
    q_conn_t *tx = NULL;
    uint64_t affected = 0;
    size_t n, i;
    int bad = 0;
    int http_code = 500, code = 500;
    const char *msg = "internal error";
    int rc;

    input = parse_body_array(req, resp);
    if (input == NULL) return 400;
    n = json_array_size(input);

    tx = q_ctx_tx(ctx_for(), err, sizeof(err));
    if (tx == NULL)
    {
        msg = err[0] != '\0' ? err : "begin transaction failed";
        goto fail;
    }

    id_params = json_pack("{s:i}", "count", (int)n);
    if (q_ctx_query(ctx_for(), "dict.nextIds", id_params, &id_rows, err, sizeof(err)) != Q_OK)
    {
        msg = err;
        goto fail;
    }
    if (json_array_size(id_rows) != n)
    {
        msg = "sequence did not allocate enough ids";
        goto fail;
    }

    rows = json_array();
    ids_out = json_array();
    if (rows == NULL || ids_out == NULL)
    {
        msg = "out of memory";
        goto fail;
    }

    for (i = 0; i < n; i++)
    {
        int64_t id = 0;
        json_t *row;

        if (!id_from_row_at(id_rows, i, &id))
        {
            msg = "invalid sequence id";
            goto fail;
        }
        row = build_batch_row(json_array_get(input, i), id, 0, &bad);
        if (row == NULL)
        {
            snprintf(msgbuf, sizeof(msgbuf), "invalid payload at row %zu", i);
            http_code = 400;
            code = 400;
            msg = msgbuf;
            goto fail;
        }
        json_array_append_new(rows, row);
        json_array_append_new(ids_out, json_integer((json_int_t)id));
    }

    if (q_ctx_exec_batch(ctx_for(), "dict.batchInsert", rows, &affected, err, sizeof(err)) != Q_OK)
    {
        msg = err;
        goto fail;
    }
    if (affected != (uint64_t)n)
    {
        msg = "batch insert affected unexpected rows";
        goto fail;
    }
    if (q_tx_commit(tx) != Q_OK)
    {
        tx = NULL;
        msg = "commit failed";
        goto fail;
    }
    tx = NULL;

    data = json_object();
    json_object_set_new(data, "ids", ids_out);
    ids_out = NULL;
    json_object_set_new(data, "affected", json_integer((json_int_t)affected));
    rc = send_json(resp, 201, 0, data, NULL);
    goto done;

fail:
    if (tx != NULL) q_tx_rollback(tx);
    rc = json_err(resp, http_code, code, msg);
done:
    if (data != NULL) json_decref(data);
    if (ids_out != NULL) json_decref(ids_out);
    if (rows != NULL) json_decref(rows);
    if (id_rows != NULL) json_decref(id_rows);
    if (id_params != NULL) json_decref(id_params);
    if (input != NULL) json_decref(input);
    return rc;
}

/*
 * PUT /dict/batch —— 数组绑定批量更新。
 *
 * 请求体每个对象都必须带 id。所有行生成同一条 UPDATE SQL，
 * 才能使用 q_ctx_exec_batch() 的数组绑定语义。
 */
static int h_batch_update(q_req_t *req, q_resp_t *resp, void *ud)
{
    (void)ud;
    char err[256] = "";
    char msgbuf[128] = "";
    json_t *input = NULL, *rows = NULL, *data = NULL;
    q_conn_t *tx = NULL;
    uint64_t affected = 0;
    size_t n, i;
    int bad = 0;
    int http_code = 500, code = 500;
    const char *msg = "internal error";
    int rc;

    input = parse_body_array(req, resp);
    if (input == NULL) return 400;
    n = json_array_size(input);

    rows = json_array();
    if (rows == NULL) return json_err(resp, 500, 500, "out of memory");

    for (i = 0; i < n; i++)
    {
        json_t *row = build_batch_row(json_array_get(input, i), 0, 1, &bad);
        if (row == NULL)
        {
            snprintf(msgbuf, sizeof(msgbuf), "invalid payload at row %zu", i);
            json_decref(rows);
            json_decref(input);
            return json_err(resp, 400, 400, msgbuf);
        }
        json_array_append_new(rows, row);
    }

    tx = q_ctx_tx(ctx_for(), err, sizeof(err));
    if (tx == NULL)
    {
        msg = err[0] != '\0' ? err : "begin transaction failed";
        goto fail;
    }
    if (q_ctx_exec_batch(ctx_for(), "dict.batchUpdate", rows, &affected, err, sizeof(err)) != Q_OK)
    {
        msg = err;
        goto fail;
    }
    if (affected != (uint64_t)n)
    {
        http_code = 404;
        code = 404;
        msg = "some dict rows not found";
        goto fail;
    }
    if (q_tx_commit(tx) != Q_OK)
    {
        tx = NULL;
        msg = "commit failed";
        goto fail;
    }
    tx = NULL;

    data = json_pack("{s:I}", "affected", (json_int_t)affected);
    rc = send_json(resp, 200, 0, data, NULL);
    goto done;

fail:
    if (tx != NULL) q_tx_rollback(tx);
    rc = json_err(resp, http_code, code, msg);
done:
    if (data != NULL) json_decref(data);
    if (rows != NULL) json_decref(rows);
    if (input != NULL) json_decref(input);
    return rc;
}

/*
 * DELETE /dict/batch —— 数组绑定批量删除。
 *
 * 请求体是 ID 数组，例如 [101,102,103]。
 * 先转成 [{"id":101},...]，再调用 q_ctx_exec_batch()。
 */
static int h_batch_delete(q_req_t *req, q_resp_t *resp, void *ud)
{
    (void)ud;
    char err[256] = "";
    json_t *ids = NULL, *rows = NULL, *data = NULL;
    q_conn_t *tx = NULL;
    uint64_t affected = 0;
    int bad = 0;
    int http_code = 500, code = 500;
    const char *msg = "internal error";
    int rc;

    ids = parse_body_array(req, resp);
    if (ids == NULL) return 400;

    rows = ids_to_rows(ids, &bad);
    if (rows == NULL || bad)
    {
        json_decref(ids);
        return json_err(resp, 400, 400, "invalid id array");
    }

    tx = q_ctx_tx(ctx_for(), err, sizeof(err));
    if (tx == NULL)
    {
        msg = err[0] != '\0' ? err : "begin transaction failed";
        goto fail;
    }
    if (q_ctx_exec_batch(ctx_for(), "dict.batchDelete", rows, &affected, err, sizeof(err)) != Q_OK)
    {
        msg = err;
        goto fail;
    }
    if (affected != (uint64_t)json_array_size(ids))
    {
        http_code = 404;
        code = 404;
        msg = "some dict rows not found";
        goto fail;
    }
    if (q_tx_commit(tx) != Q_OK)
    {
        tx = NULL;
        msg = "commit failed";
        goto fail;
    }
    tx = NULL;

    data = json_pack("{s:I}", "affected", (json_int_t)affected);
    rc = send_json(resp, 200, 0, data, NULL);
    goto done;

fail:
    if (tx != NULL) q_tx_rollback(tx);
    rc = json_err(resp, http_code, code, msg);
done:
    if (data != NULL) json_decref(data);
    if (rows != NULL) json_decref(rows);
    if (ids != NULL) json_decref(ids);
    return rc;
}

/* ---------------- 启动与资源回收 ---------------- */

/*
 * 启动期自检：确认 XML mapper 中本服务会用到的 statement 全部存在。
 *
 * 为什么不在第一次请求时再报错：
 *   缺 SQL 是部署配置问题，必须在进程启动时就失败（fail-fast），
 *   否则线上可能直到某个冷门接口被调用才发现 500。
 *
 * 复制开发时，只要新增了 q_ctx_query/q_ctx_exec 的 statement id，
 * 就要同步加进这个数组。
 */
static int require_statements(void)
{
    static const char *ids[] = {
        "dict.getById", "dict.search", "dict.count", "dict.types",
        "dict.nextId", "dict.insert", "dict.update", "dict.delete",
        "dict.arrayFetch", "dict.arrayFetchCount",
        "dict.batchQuery", "dict.nextIds", "dict.batchInsert",
        "dict.batchUpdate", "dict.batchDelete"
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

/*
 * 数据库密码安全注入。
 *
 * 生产环境禁止把密码明文写进 ini、源码默认值或任何仓库文件。密码来源：
 *   1) Q_DB_PASSWORD：由 systemd Credentials / secret manager 注入明文；
 *   2) Q_DB_PASSWORD_FILE / [db] password_file：secret 文件，可明文可密文；
 *   3) [db] password：只允许 enc:v1: 开头的密文，用 q_crypto_tool 生成。
 *
 * 加解密细节全部在 qboot::q_crypto 中；这里只负责把密钥来源传给模块。
 * 注意这里刻意用 getenv() 读 Q_DB_PASSWORD，而不是 q_conf_get()：
 * 这样即使有人在 ini 里误写 password=明文，也不会被当成密码来源。
 */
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
        raw[n] = '\0';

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

/* DSN 的 userinfo 部分按 URI 规则编码，避免密码里的 @ : ? & 破坏 DSN 结构。 */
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
        {
            out[j++] = (char)c;
        }
        else
        {
            out[j++] = '%';
            out[j++] = hex[(c >> 4) & 0xF];
            out[j++] = hex[c & 0xF];
        }
    }
    out[j] = '\0';
}

/*
 * 把 secret 密码注入 DSN 的 userinfo 部分。
 * - URL 已带 user:pass@：替换冒号后的旧密码；
 * - URL 只带 user@：补成 user:pass@；
 * - URL 不带 @：用配置里的 user 拼出 user:pass@。
 */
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

/*
 * 构造不含明文密码的 DSN。
 * 配置里没有 url 时，用 driver/host/port/service/user 这些非敏感字段拼一个。
 */
static const char *db_url_build(q_conf_t *cf, char *buf, size_t cap)
{
    const char *url = q_conf_get(cf, "db", "url", NULL);
    const char *password_file = q_conf_get(cf, "db", "password_file", NULL);
    const char *password_cfg = q_conf_get(cf, "db", "password", NULL);
    char base[1024];
    char pwbuf[128];
    const char *pw;

    if (url != NULL && *url != '\0')
    {
        snprintf(base, sizeof(base), "%s", url);
    }
    else
    {
        const char *driver = q_conf_get(cf, "db", "driver", "oracle");
        const char *host = q_conf_get(cf, "db", "host", "127.0.0.1");
        int port = q_conf_get_int(cf, "db", "port", 1521);
        const char *service = q_conf_get(cf, "db", "service",
                                         q_conf_get(cf, "db", "name", "vms3"));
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
        /* 允许 Oracle external auth；普通账号连接会在连接池创建时失败。 */
        snprintf(buf, cap, "%s", base);
        return buf;
    }

    if (db_url_inject_password(base, pw,
                               q_conf_get(cf, "db", "user", NULL),
                               buf, cap) != 0)
    {
        fprintf(stderr, "cannot build database url with secret password\n");
        return NULL;
    }
    return buf;
}

/*
 * 把 [db] charset 配置追加到 DSN 的 query 部分。
 *
 * qboot 的 DSN 解析支持 ?charset=xxx；这样服务层只需要一个 dburl 字符串，
 * 不需要给 q_dbp_new() 增加额外参数。若 url 已经带 query，则用 & 追加。
 */
static const char *db_url_with_charset(q_conf_t *cf, const char *url,
                                       char *buf, size_t cap)
{
    const char *charset = q_conf_get(cf, "db", "charset", NULL);

    if (url == NULL || charset == NULL || *charset == '\0') return url;
    snprintf(buf, cap, "%s%ccharset=%s", url,
             strchr(url, '?') != NULL ? '&' : '?', charset);
    return buf;
}

/*
 * 程序主流程：严格按“配置 -> 日志 -> 信号 -> 驱动 -> 连接池 ->
 * mapper -> HTTP -> 运行 -> 逆序释放”的顺序组织。
 *
 * 这个顺序不是随意的：
 *   - q_log_init 要尽早，否则后面的 q_info/q_error 无处输出；
 *   - q_db_register_oracle 必须在 q_dbp_new 之前；
 *   - q_mapper_load 依赖 g_pool 吗？不依赖，但启动自检要能在 HTTP 开端口前完成；
 *   - 回收顺序与初始化相反，保证 q_http_run 期间不会提前释放连接池。
 */
int main(int argc, char **argv)
{
    /* step 1：配置文件路径，命令行优先，默认 conf/dict_service.ini。 */
    const char *cfgpath = (argc > 1) ? argv[1] : "conf/dict_service.ini";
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

    /* step 2：读取 server 段。环境变量 Q_SERVER_NAME / Q_SERVER_PORT 等会覆盖 ini。 */
    name = q_conf_get(cf, "server", "name", "dict-service");
    port = q_conf_get_int(cf, "server", "port", 8085);
    io_threads = q_conf_get_int(cf, "server", "io_threads", 4);

    /* step 3：日志系统。sql 分类单独 64MB、保留 7 份，方便排查 mapper 参数。 */
    q_log_init(q_conf_get(cf, "log", "dir", "logs"), name,
               q_log_level_from_str(q_conf_get(cf, "log", "level", "info")));
    q_log_add_cat("sql", 64 * 1024 * 1024, 7);
    q_log_add_cat("dict", 64 * 1024 * 1024, 7);

    /* step 4：SIGPIPE 必须忽略，否则客户端断开连接会直接杀掉服务进程。 */
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGPIPE, SIG_IGN);

    /* step 5：注册 Oracle 驱动。重复注册返回 Q_ERR_EXIST 也视为成功。 */
    rc = q_db_register_oracle();
    if (rc != Q_OK && rc != Q_ERR_EXIST)
    {
        fprintf(stderr, "register oracle driver failed: %d\n", rc);
        return 1;
    }

    /* step 6：建连接池。密码由 secret 注入，配置与源码里都没有明文。 */
    dburl = db_url_build(cf, dburl_buf, sizeof(dburl_buf));
    if (dburl == NULL) return 1;
    dburl = db_url_with_charset(cf, dburl, dburl_charset_buf,
                                sizeof(dburl_charset_buf));
    charset = q_conf_get(cf, "db", "charset", "AL32UTF8");
    npool = q_conf_get_int(cf, "db", "pool", 8);
    idle = q_conf_get_int(cf, "db", "idle_secs", 60);

    /*
     * 连接池创建失败时，q_dbp_new 会自动重试，直到成功。
     * 若连接池创建成功，则后续的 q_dbp_acquire 也会自动重试，直到成功。
     */
    g_pool = q_dbp_new(dburl, npool, idle, io_threads);
    if (g_pool == NULL)
    {
        fprintf(stderr, "cannot create oracle connection pool\n");
        return 1;
    }
    q_info("oracle connection pool ready, charset=%s", charset);

    /* step 7：加载 XML mapper，并做启动期 statement 自检。 */
    mpdir = q_conf_get(cf, "mapper", "dir", "mapper");
    g_mapper = q_mapper_load(mpdir);
    if (g_mapper == NULL || !require_statements())
    {
        fprintf(stderr, "cannot load mapper from %s\n", mpdir);
        return 1;
    }
    q_info("mapper ready: %d statement(s)", q_mapper_size(g_mapper));

    /* step 8：创建 HTTP server 并注册路由。静态路由在前，:id 路径参数在后。 */
    g_srv = q_http_new(port, io_threads);
    if (g_srv == NULL)
    {
        fprintf(stderr, "cannot create http server\n");
        return 1;
    }

    q_http_route_health(g_srv);
    q_http_route(g_srv, "GET", "/dict/types", h_types, NULL);
    q_http_route(g_srv, "GET", "/dict/search", h_search, NULL);

    /*
     * 静态批量路由必须先于 /dict/:id 注册。
     * qboot 的路由按注册顺序匹配；如果先注册 PUT /dict/:id，
     * 那么 PUT /dict/batch 会被当成 id="batch" 并返回 400。
     */
    q_http_route(g_srv, "POST", "/dict/array/fetch", h_array_fetch, NULL);
    q_http_route(g_srv, "POST", "/dict/batch/query", h_batch_query, NULL);
    q_http_route(g_srv, "POST", "/dict/batch/insert", h_batch_insert, NULL);
    q_http_route(g_srv, "PUT", "/dict/batch", h_batch_update, NULL);
    q_http_route(g_srv, "DELETE", "/dict/batch", h_batch_delete, NULL);

    q_http_route(g_srv, "GET", "/dict/:id", h_get_by_id, NULL);
    q_http_route(g_srv, "POST", "/dict", h_create, NULL);
    q_http_route(g_srv, "PUT", "/dict/:id", h_update, NULL);
    q_http_route(g_srv, "DELETE", "/dict/:id", h_delete, NULL);

    /* step 9：可选注册到 Consul。注册失败只告警，服务仍可本地访问。 */
    if (q_conf_get_bool(cf, "consul", "enable", 0))
    {
        const char *const tags[] = { "v1", "dict" };
        const char *reg_service = q_conf_get(cf, "consul", "service", name);
        q_reg_cfg_t rcfg = {
            .consul_addr = q_conf_get(cf, "consul", "addr", "127.0.0.1:8500"),
            .service     = reg_service,
            .host        = q_conf_get(cf, "consul", "host", "127.0.0.1"),
            .port        = port,
            .tags        = tags,
            .ntags       = 2,
            .service     = q_conf_get(cf, "consul", "service", "dict-service"),
            .ttl_secs    = q_conf_get_int(cf, "consul", "ttl", 10)
        };

        /*
         * 如果需要注册到 Consul，则必须先初始化 httpc 模块。
         * 如果注册失败，则不影响服务正常运行，只打印告警日志。
         */
        q_httpc_global_init();
        httpc_inited = 1;

        /*
         * 如果注册失败，则不影响服务正常运行，只打印告警日志。
         * 如果注册成功，则会在服务退出时自动反注册。
         */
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

    /* step 10：阻塞运行。收到 SIGINT/SIGTERM 后 on_signal 会调用 q_http_stop。 */
    q_info("%s listening on %d (io_threads=%d)", name, port, io_threads);
    printf("%s listening on %d\n", name, port);

    q_http_run(g_srv);

    /* step 11：逆序释放。注意 cf 最后释放，因为前面的日志初始化借用了里面的配置值。 */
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
    (void)g_stop;   /* 只用于消除编译告警，不影响退出流程。 */
    return 0;
}
