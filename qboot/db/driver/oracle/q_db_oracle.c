/*
 * Oracle 驱动：基于 ODPI-C（Oracle 官方 C 封装）。
 *
 * 抽象层统一使用 ? 位置占位符；本驱动在 prepare/exec 前改写为 :1、:2。
 * 结果集保持流式 fetch，绑定参数按 q_value_t 类型分别建立 dpiVar。
 */

#include <q_db.h>
#include <q_core_types.h>

#include <dpi.h>

#include "q_db_oracle_int.h"

#include <ctype.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ORA_ERRBUF           256
#define ORA_MAX_COL_BYTES    32767
#define ORA_FETCH_ARRAY      5000
#define ORA_FETCH_ARRAY_SAFE 128
#define ORA_FETCH_MEM_LIMIT  (256ULL * 1024 * 1024)

/* ---------------- 进程级 dpiContext ---------------- */

static dpiContext *g_ora_ctx;
static pthread_mutex_t g_ora_ctx_mu = PTHREAD_MUTEX_INITIALIZER;

static void ora_set_err(char *err, size_t errlen, const char *msg)
{
    if (err != NULL && errlen > 0) {
        snprintf(err, errlen, "%s", msg != NULL ? msg : "unknown error");
    }
}

static void ora_copy_dpi_err(char *err, size_t errlen, const dpiContext *ctx,
                             const dpiErrorInfo *provided)
{
    dpiErrorInfo info;
    uint32_t     n;

    if (err == NULL || errlen == 0) return;
    err[0] = '\0';

    if (provided != NULL) {
        info = *provided;
    } else if (ctx != NULL) {
        dpiContext_getError(ctx, &info);
    } else {
        ora_set_err(err, errlen, "ODPI-C error (context unavailable)");
        return;
    }

    n = info.messageLength;
    if (n > 512) n = 512;
    if (info.message != NULL && n > 0) {
        snprintf(err, errlen, "ORA-%d: %.*s", (int)info.code, (int)n, info.message);
    } else {
        snprintf(err, errlen, "ORA-%d", (int)info.code);
    }
}

static dpiContext *ora_context(char *err, size_t errlen)
{
    dpiContext *ctx = NULL;

    pthread_mutex_lock(&g_ora_ctx_mu);
    if (g_ora_ctx == NULL) {
        dpiErrorInfo info;
        memset(&info, 0, sizeof(info));
        if (dpiContext_createWithParams(DPI_MAJOR_VERSION, DPI_MINOR_VERSION,
                                        NULL, &g_ora_ctx, &info) < 0) {
            ora_copy_dpi_err(err, errlen, NULL, &info);
            pthread_mutex_unlock(&g_ora_ctx_mu);
            return NULL;
        }
    }
    ctx = g_ora_ctx;
    pthread_mutex_unlock(&g_ora_ctx_mu);
    return ctx;
}

/* ---------------- SQL 方言纯逻辑 ---------------- */

enum ora_scan_state {
    ORA_SCAN_NORMAL = 0,
    ORA_SCAN_SQ,
    ORA_SCAN_DQ,
    ORA_SCAN_LINE,
    ORA_SCAN_BLOCK
};

static void ora_append_char(char *buf, size_t cap, size_t *len, char c)
{
    if (*len + 1 < cap) buf[(*len)++] = c;
}

static void ora_append_uint(char *buf, size_t cap, size_t *len, unsigned int v)
{
    char num[32];
    int  n = snprintf(num, sizeof(num), "%u", v);
    if (n <= 0) return;
    if ((size_t)n > cap - *len - 1) n = (int)(cap - *len - 1);
    if (n > 0) {
        memcpy(buf + *len, num, (size_t)n);
        *len += (size_t)n;
    }
}

int q_db_oracle_rewrite_sql(const char *sql, size_t len, char **out,
                            int *nparams, char *err, size_t errlen)
{
    char  *buf;
    size_t cap, olen = 0, i = 0;
    int    qmarks = 0, positional = 0, named = 0;
    enum ora_scan_state state = ORA_SCAN_NORMAL;

    if (out == NULL || nparams == NULL || sql == NULL) return Q_ERR_INVAL;
    *out = NULL;
    *nparams = 0;
    if (len == 0) {
        *out = calloc(1, 1);
        return *out != NULL ? Q_OK : Q_ERR_NOMEM;
    }
    if (len > (SIZE_MAX - 32) / 12) return Q_ERR_NOMEM;

    cap = len * 12 + 32;
    buf = malloc(cap);
    if (buf == NULL) return Q_ERR_NOMEM;

    while (i < len) {
        unsigned char c  = (unsigned char)sql[i];
        unsigned char nc = (i + 1 < len) ? (unsigned char)sql[i + 1] : 0;

        switch (state) {
        case ORA_SCAN_NORMAL:
            if (c == '\'') {
                state = ORA_SCAN_SQ;
                ora_append_char(buf, cap, &olen, (char)c);
            } else if (c == '"') {
                state = ORA_SCAN_DQ;
                ora_append_char(buf, cap, &olen, (char)c);
            } else if (c == '-' && nc == '-') {
                state = ORA_SCAN_LINE;
                ora_append_char(buf, cap, &olen, '-');
                ora_append_char(buf, cap, &olen, '-');
                i++;
            } else if (c == '/' && nc == '*') {
                state = ORA_SCAN_BLOCK;
                ora_append_char(buf, cap, &olen, '/');
                ora_append_char(buf, cap, &olen, '*');
                i++;
            } else if (c == '?') {
                if (qmarks >= INT_MAX) {
                    free(buf);
                    ora_set_err(err, errlen, "too many bind placeholders");
                    return Q_ERR_INVAL;
                }
                qmarks++;
                ora_append_char(buf, cap, &olen, ':');
                ora_append_uint(buf, cap, &olen, (unsigned int)qmarks);
            } else if (c == ':' && (isalnum(nc) || nc == '_')) {
                size_t j = i + 1;
                ora_append_char(buf, cap, &olen, (char)c);
                if (isdigit(nc)) {
                    unsigned long v = 0;
                    while (j < len && isdigit((unsigned char)sql[j])) {
                        v = v * 10 + (unsigned long)(sql[j] - '0');
                        if (v > INT_MAX) {
                            free(buf);
                            ora_set_err(err, errlen, "bind position out of range");
                            return Q_ERR_INVAL;
                        }
                        ora_append_char(buf, cap, &olen, sql[j]);
                        j++;
                    }
                    if ((int)v > positional) positional = (int)v;
                } else {
                    if (named >= INT_MAX) {
                        free(buf);
                        ora_set_err(err, errlen, "too many bind placeholders");
                        return Q_ERR_INVAL;
                    }
                    named++;
                }
                i = j - 1;
            } else {
                ora_append_char(buf, cap, &olen, (char)c);
            }
            break;

        case ORA_SCAN_SQ:
            ora_append_char(buf, cap, &olen, (char)c);
            if (c == '\'') {
                if (nc == '\'') {
                    ora_append_char(buf, cap, &olen, '\'');
                    i++;
                } else {
                    state = ORA_SCAN_NORMAL;
                }
            }
            break;

        case ORA_SCAN_DQ:
            ora_append_char(buf, cap, &olen, (char)c);
            if (c == '"') {
                if (nc == '"') {
                    ora_append_char(buf, cap, &olen, '"');
                    i++;
                } else {
                    state = ORA_SCAN_NORMAL;
                }
            }
            break;

        case ORA_SCAN_LINE:
            ora_append_char(buf, cap, &olen, (char)c);
            if (c == '\n') state = ORA_SCAN_NORMAL;
            break;

        case ORA_SCAN_BLOCK:
            ora_append_char(buf, cap, &olen, (char)c);
            if (c == '*' && nc == '/') {
                ora_append_char(buf, cap, &olen, '/');
                i++;
                state = ORA_SCAN_NORMAL;
            }
            break;
        }
        i++;
    }

    if (state == ORA_SCAN_SQ || state == ORA_SCAN_DQ || state == ORA_SCAN_BLOCK) {
        free(buf);
        ora_set_err(err, errlen, state == ORA_SCAN_BLOCK
                    ? "unterminated block comment"
                    : (state == ORA_SCAN_SQ
                       ? "unterminated string literal"
                       : "unterminated quoted identifier"));
        return Q_ERR_INVAL;
    }
    if (qmarks > 0 && (positional > 0 || named > 0)) {
        free(buf);
        ora_set_err(err, errlen, "cannot mix ? with Oracle :name/:n placeholders");
        return Q_ERR_INVAL;
    }

    buf[olen] = '\0';
    *out = buf;
    *nparams = qmarks > 0 ? qmarks : (positional > 0 ? positional : 0);
    if (*nparams == 0) *nparams = named;
    return Q_OK;
}

void q_db_oracle_paginate(char *buf, size_t cap, long long offset, long long limit)
{
    if (buf == NULL || cap == 0) return;
    buf[0] = '\0';
    if (limit <= 0) return;
    if (offset < 0) offset = 0;
    snprintf(buf, cap, " OFFSET %lld ROWS FETCH NEXT %lld ROWS ONLY", offset, limit);
}

/* ---------------- 驱动内部对象 ---------------- */

typedef struct {
    dpiContext *ctx;
    dpiConn    *conn;
} ora_conn_t;

typedef struct {
    dpiContext *ctx;
    dpiConn    *conn;
    dpiStmt    *stmt;
    dpiVar    **vars;
    int         nvars;
    int         nparams;
    char       *sql;
} ora_stmt_t;

typedef struct {
    dpiContext    *ctx;
    dpiConn       *conn;
    dpiStmt       *stmt;
    dpiVar       **defs;
    char         **names;
    unsigned char *binary;
    char         **lobbufs;
    int            ncols;
    int            owns_stmt;
    uint64_t       affected;
} ora_res_t;

static const char *ora_charset(const char *cs)
{
    if (cs == NULL || cs[0] == '\0') return "UTF-8";
    if (strcmp(cs, "utf8mb4") == 0 || strcmp(cs, "UTF8MB4") == 0 ||
        strcmp(cs, "utf8") == 0 || strcmp(cs, "UTF8") == 0) {
        return "UTF-8";
    }
    return cs;
}

/* ---------------- 连接 ---------------- */

static int ora_connect(void **out, const q_dsn_t *dsn, char *err, size_t errlen)
{
    dpiContext          *ctx;
    dpiCommonCreateParams common;
    dpiConnCreateParams  params;
    dpiConn             *conn = NULL;
    ora_conn_t          *oc;
    char                 cs[512];

    if (out == NULL || dsn == NULL) return Q_ERR_INVAL;
    *out = NULL;

    ctx = ora_context(err, errlen);
    if (ctx == NULL) return Q_ERR;

    memset(&common, 0, sizeof(common));
    memset(&params, 0, sizeof(params));
    if (dpiContext_initCommonCreateParams(ctx, &common) < 0 ||
        dpiContext_initConnCreateParams(ctx, &params) < 0) {
        ora_copy_dpi_err(err, errlen, ctx, NULL);
        return Q_ERR;
    }

    common.encoding    = ora_charset(dsn->charset);
    common.nencoding   = ora_charset(dsn->charset);
    common.driverName  = "qboot";
    common.driverNameLength = (uint32_t)strlen(common.driverName);
    if (!dsn->user[0] && !dsn->pass[0]) params.externalAuth = 1;

    if (dsn->name[0] == '(') {
        snprintf(cs, sizeof(cs), "%s", dsn->name);
    } else if (dsn->host[0] && dsn->name[0]) {
        snprintf(cs, sizeof(cs), "//%s:%d/%s", dsn->host, dsn->port, dsn->name);
    } else if (dsn->host[0]) {
        snprintf(cs, sizeof(cs), "//%s:%d", dsn->host, dsn->port);
    } else {
        snprintf(cs, sizeof(cs), "%s", dsn->name);
    }

    if (dpiConn_create(ctx,
                       dsn->user[0] ? dsn->user : NULL,
                       dsn->user[0] ? (uint32_t)strlen(dsn->user) : 0,
                       dsn->pass[0] ? dsn->pass : NULL,
                       dsn->pass[0] ? (uint32_t)strlen(dsn->pass) : 0,
                       cs, (uint32_t)strlen(cs),
                       &common, &params, &conn) < 0) {
        ora_copy_dpi_err(err, errlen, ctx, NULL);
        if (conn != NULL) dpiConn_release(conn);
        return Q_ERR;
    }

    oc = calloc(1, sizeof(*oc));
    if (oc == NULL) {
        dpiConn_close(conn, DPI_MODE_CONN_CLOSE_DEFAULT, NULL, 0);
        dpiConn_release(conn);
        ora_set_err(err, errlen, "out of memory");
        return Q_ERR_NOMEM;
    }
    oc->ctx  = ctx;
    oc->conn = conn;
    *out = oc;
    return Q_OK;
}

static void ora_close(void *h)
{
    ora_conn_t *oc = h;
    if (oc == NULL) return;
    if (oc->conn != NULL) {
        dpiConn_close(oc->conn, DPI_MODE_CONN_CLOSE_DEFAULT, NULL, 0);
        dpiConn_release(oc->conn);
    }
    free(oc);
}

static int ora_ping(void *h, char *err, size_t errlen)
{
    ora_conn_t *oc = h;
    if (oc == NULL || oc->conn == NULL) return Q_ERR_INVAL;
    if (dpiConn_ping(oc->conn) < 0) {
        ora_copy_dpi_err(err, errlen, oc->ctx, NULL);
        return Q_ERR;
    }
    return Q_OK;
}

static int ora_tx_begin(void *h, char *err, size_t errlen)
{
    (void)h;
    if (err != NULL && errlen > 0) err[0] = '\0';
    /* Oracle 默认不开自动提交，连接建立后即处于隐式事务中。 */
    return Q_OK;
}

/* ---------------- 结果列定义 ---------------- */

static uint32_t ora_col_size(const dpiQueryInfo *qi, uint32_t floor_size)
{
    uint32_t hint = qi->typeInfo.dbSizeInBytes;
    if (qi->typeInfo.clientSizeInBytes > hint) hint = qi->typeInfo.clientSizeInBytes;
    if (hint < floor_size) hint = floor_size;
    if (hint > ORA_MAX_COL_BYTES) hint = ORA_MAX_COL_BYTES;
    return hint;
}

static int ora_define_columns(ora_res_t *r, char *err, size_t errlen)
{
    /*
     * ORA_FETCH_ARRAY=5000 会显著减少网络往返，但 ODPI-C 会按
     * “每行宽度 × fetch array size”申请列缓冲。若结果集里包含 LONG RAW /
     * LONG VARCHAR / XMLTYPE 这类最大 32767 字节的列，单列就可能接近 164MB。
     * 这里先估算一行缓冲，超过 ORA_FETCH_MEM_LIMIT 时把该查询降为
     * ORA_FETCH_ARRAY_SAFE，避免宽列查询把内存打爆。
     */
    uint64_t row_bytes = 0;
    for (int i = 0; i < r->ncols; i++) {
        dpiQueryInfo qi;
        memset(&qi, 0, sizeof(qi));
        if (dpiStmt_getQueryInfo(r->stmt, (uint32_t)i + 1, &qi) < 0) {
            ora_copy_dpi_err(err, errlen, r->ctx, NULL);
            return Q_ERR;
        }
        switch (qi.typeInfo.oracleTypeNum) {
        case DPI_ORACLE_TYPE_BLOB:
        case DPI_ORACLE_TYPE_CLOB:
        case DPI_ORACLE_TYPE_NCLOB:
        case DPI_ORACLE_TYPE_BFILE:
            row_bytes += 2 * sizeof(void *); /* LOB locator */
            break;
        case DPI_ORACLE_TYPE_LONG_VARCHAR:
        case DPI_ORACLE_TYPE_LONG_NVARCHAR:
        case DPI_ORACLE_TYPE_XMLTYPE:
            row_bytes += ORA_MAX_COL_BYTES;
            break;
        case DPI_ORACLE_TYPE_RAW:
        case DPI_ORACLE_TYPE_LONG_RAW:
            row_bytes += ora_col_size(&qi, 64);
            break;
        default:
            row_bytes += ora_col_size(&qi, 64);
            break;
        }
    }
    if (row_bytes > ORA_FETCH_MEM_LIMIT / ORA_FETCH_ARRAY) {
        if (dpiStmt_setFetchArraySize(r->stmt, ORA_FETCH_ARRAY_SAFE) < 0) {
            ora_copy_dpi_err(err, errlen, r->ctx, NULL);
            return Q_ERR;
        }
    }

    r->names  = calloc((size_t)(r->ncols > 0 ? r->ncols : 1), sizeof(char *));
    r->defs   = calloc((size_t)(r->ncols > 0 ? r->ncols : 1), sizeof(dpiVar *));
    r->binary  = calloc((size_t)(r->ncols > 0 ? r->ncols : 1), sizeof(unsigned char));
    r->lobbufs = calloc((size_t)(r->ncols > 0 ? r->ncols : 1), sizeof(char *));
    if (r->names == NULL || r->defs == NULL || r->binary == NULL || r->lobbufs == NULL) {
        ora_set_err(err, errlen, "out of memory");
        return Q_ERR_NOMEM;
    }

    for (int i = 0; i < r->ncols; i++) {
        dpiQueryInfo     qi;
        dpiOracleTypeNum oracle_type;
        dpiNativeTypeNum native_type;
        uint32_t         size = 0;
        int              size_is_bytes = 1;

        memset(&qi, 0, sizeof(qi));
        if (dpiStmt_getQueryInfo(r->stmt, (uint32_t)i + 1, &qi) < 0) {
            ora_copy_dpi_err(err, errlen, r->ctx, NULL);
            return Q_ERR;
        }

        size_t name_len = qi.nameLength;
        if (name_len > 255) name_len = 255;
        r->names[i] = malloc(name_len + 1);
        if (r->names[i] == NULL) {
            ora_set_err(err, errlen, "out of memory");
            return Q_ERR_NOMEM;
        }
        memcpy(r->names[i], qi.name, name_len);
        r->names[i][name_len] = '\0';

        switch (qi.typeInfo.oracleTypeNum) {
        case DPI_ORACLE_TYPE_NUMBER:
            if (qi.typeInfo.scale <= 0) {
                oracle_type = DPI_ORACLE_TYPE_NUMBER;
                native_type = DPI_NATIVE_TYPE_INT64;
            } else {
                oracle_type = DPI_ORACLE_TYPE_NUMBER;
                native_type = DPI_NATIVE_TYPE_DOUBLE;
            }
            size_is_bytes = 0;
            break;
        case DPI_ORACLE_TYPE_NATIVE_FLOAT:
        case DPI_ORACLE_TYPE_NATIVE_DOUBLE:
        case DPI_ORACLE_TYPE_NATIVE_UINT:
            oracle_type = DPI_ORACLE_TYPE_NUMBER;
            native_type = DPI_NATIVE_TYPE_DOUBLE;
            size_is_bytes = 0;
            break;
        case DPI_ORACLE_TYPE_RAW:
        case DPI_ORACLE_TYPE_LONG_RAW:
            oracle_type  = DPI_ORACLE_TYPE_LONG_RAW;
            native_type  = DPI_NATIVE_TYPE_BYTES;
            r->binary[i] = 1;
            size = ora_col_size(&qi, 64);
            break;
        case DPI_ORACLE_TYPE_BLOB:
        case DPI_ORACLE_TYPE_BFILE:
            oracle_type  = qi.typeInfo.oracleTypeNum;
            native_type  = DPI_NATIVE_TYPE_LOB;
            r->binary[i] = 1;
            size_is_bytes = 0;
            break;
        case DPI_ORACLE_TYPE_CLOB:
        case DPI_ORACLE_TYPE_NCLOB:
            oracle_type  = qi.typeInfo.oracleTypeNum;
            native_type  = DPI_NATIVE_TYPE_LOB;
            size_is_bytes = 0;
            break;
        case DPI_ORACLE_TYPE_LONG_VARCHAR:
        case DPI_ORACLE_TYPE_LONG_NVARCHAR:
        case DPI_ORACLE_TYPE_XMLTYPE:
            oracle_type = DPI_ORACLE_TYPE_LONG_VARCHAR;
            native_type = DPI_NATIVE_TYPE_BYTES;
            size = ORA_MAX_COL_BYTES;
            break;
        default:
            oracle_type = DPI_ORACLE_TYPE_VARCHAR;
            native_type = DPI_NATIVE_TYPE_BYTES;
            size = ora_col_size(&qi, 64);
            break;
        }

        if (dpiStmt_defineValue(r->stmt, (uint32_t)i + 1, oracle_type,
                                native_type, size, size_is_bytes, NULL) < 0) {
            ora_copy_dpi_err(err, errlen, r->ctx, NULL);
            return Q_ERR;
        }
    }
    return Q_OK;
}

/* ---------------- 结果集 ---------------- */

static void ora_res_free(void *res)
{
    ora_res_t *r = res;
    if (r == NULL) return;

    if (r->defs != NULL) {
        for (int i = 0; i < r->ncols; i++) {
            if (r->defs[i] != NULL) dpiVar_release(r->defs[i]);
        }
        free(r->defs);
    }
    if (r->owns_stmt && r->stmt != NULL) dpiStmt_release(r->stmt);
    if (r->names != NULL) {
        for (int i = 0; i < r->ncols; i++) free(r->names[i]);
        free(r->names);
    }
    if (r->lobbufs != NULL) {
        for (int i = 0; i < r->ncols; i++) free(r->lobbufs[i]);
        free(r->lobbufs);
    }
    free(r->binary);
    free(r);
}

static int ora_res_cols(void *res, const char ***names, int *ncols)
{
    ora_res_t *r = res;
    if (r == NULL || names == NULL || ncols == NULL) return Q_ERR_INVAL;
    *names = (const char **)r->names;
    *ncols = r->ncols;
    return Q_OK;
}

static int ora_read_lob(ora_res_t *r, int col, dpiLob *lob,
                        char **out, uint32_t *outlen, char *err, size_t errlen)
{
    uint64_t size = 0, pos = 0, bytes = 0, amt = 0, got = 0, cap = 0;
    int      binary = r->binary[col] != 0;
    char    *buf = NULL;

    if (lob == NULL) {
        ora_set_err(err, errlen, "null LOB locator");
        return Q_ERR;
    }
    if (dpiLob_getSize(lob, &size) < 0) {
        ora_copy_dpi_err(err, errlen, r->ctx, NULL);
        return Q_ERR;
    }

    /* 字符 LOB 的 size 是字符数，UTF-8 最多 4 字节/字符。 */
    cap = binary ? size + 1 : size * 4 + 1;
    if (cap > UINT32_MAX) {
        ora_set_err(err, errlen, "LOB too large");
        return Q_ERR;
    }

    buf = malloc((size_t)cap);
    if (buf == NULL) {
        ora_set_err(err, errlen, "out of memory");
        return Q_ERR_NOMEM;
    }
    r->lobbufs[col] = buf;

    while (pos < size) {
        amt = size - pos;
        if (amt > 32767) amt = 32767;
        got = cap - bytes;
        if (dpiLob_readBytes(lob, pos + 1, amt,
                             buf + (size_t)bytes, &got) < 0) {
            ora_copy_dpi_err(err, errlen, r->ctx, NULL);
            return Q_ERR;
        }
        if (got == 0 || got > cap - bytes) break;
        bytes += got;
        pos += binary ? got : amt;
    }
    buf[bytes] = '\0';
    *out = buf;
    *outlen = (uint32_t)bytes;
    return Q_OK;
}

static int ora_res_row(void *res, q_value_t *vals, int ncols, char *err, size_t errlen)
{
    ora_res_t *r = res;
    int        found = 0;
    uint32_t   buffer_row = 0;
    int        n;

    if (r == NULL || vals == NULL) return Q_ERR_INVAL;

    if (r->lobbufs != NULL) {
        for (int i = 0; i < r->ncols; i++) {
            free(r->lobbufs[i]);
            r->lobbufs[i] = NULL;
        }
    }

    if (dpiStmt_fetch(r->stmt, &found, &buffer_row) < 0) {
        ora_copy_dpi_err(err, errlen, r->ctx, NULL);
        return Q_ERR;
    }
    if (!found) return 0;

    n = ncols < r->ncols ? ncols : r->ncols;
    for (int i = 0; i < n; i++) {
        dpiNativeTypeNum native_type = DPI_NATIVE_TYPE_NULL;
        dpiData         *data = NULL;

        memset(&vals[i], 0, sizeof(vals[i]));
        if (dpiStmt_getQueryValue(r->stmt, (uint32_t)i + 1, &native_type, &data) < 0) {
            ora_copy_dpi_err(err, errlen, r->ctx, NULL);
            return Q_ERR;
        }
        if (data == NULL || data->isNull) {
            vals[i].type = Q_VAL_NULL;
            continue;
        }

        switch (native_type) {
        case DPI_NATIVE_TYPE_INT64:
            vals[i].type = Q_VAL_INT;
            vals[i].i64  = data->value.asInt64;
            break;
        case DPI_NATIVE_TYPE_UINT64: {
            uint64_t u = data->value.asUint64;
            vals[i].type = Q_VAL_INT;
            vals[i].i64  = u > (uint64_t)INT64_MAX ? INT64_MAX : (int64_t)u;
            break;
        }
        case DPI_NATIVE_TYPE_BOOLEAN:
            vals[i].type = Q_VAL_INT;
            vals[i].i64  = data->value.asBoolean ? 1 : 0;
            break;
        case DPI_NATIVE_TYPE_FLOAT:
            vals[i].type = Q_VAL_DOUBLE;
            vals[i].dbl  = (double)data->value.asFloat;
            break;
        case DPI_NATIVE_TYPE_DOUBLE:
            vals[i].type = Q_VAL_DOUBLE;
            vals[i].dbl  = data->value.asDouble;
            break;
        case DPI_NATIVE_TYPE_LOB: {
            char     *buf = NULL;
            uint32_t  len = 0;
            if (ora_read_lob(r, i, data->value.asLOB,
                             &buf, &len, err, errlen) != Q_OK) {
                return Q_ERR;
            }
            vals[i].type = r->binary[i] ? Q_VAL_BLOB : Q_VAL_STRING;
            vals[i].str  = buf;
            vals[i].len  = len;
            break;
        }
        case DPI_NATIVE_TYPE_BYTES:
            vals[i].type = r->binary[i] ? Q_VAL_BLOB : Q_VAL_STRING;
            vals[i].str  = data->value.asBytes.ptr != NULL
                           ? data->value.asBytes.ptr : "";
            vals[i].len  = data->value.asBytes.length;
            break;
        default:
            vals[i].type = Q_VAL_NULL;
            break;
        }
    }
    return 1;
}

/* ---------------- 文本执行 ---------------- */

static int ora_exec(void *h, const char *sql, size_t len, void **res,
                    uint64_t *affected, uint64_t *insert_id, char *err, size_t errlen)
{
    ora_conn_t *oc = h;
    dpiStmt    *st = NULL;
    dpiContext *ctx;
    uint32_t    numcols = 0;
    uint64_t    count = 0;
    char       *rewritten = NULL;
    int         nparams = 0;
    int         rc;

    if (oc == NULL || oc->conn == NULL || sql == NULL) return Q_ERR_INVAL;
    ctx = oc->ctx;
    if (affected != NULL)  *affected = 0;
    if (insert_id != NULL) *insert_id = 0;

    rc = q_db_oracle_rewrite_sql(sql, len, &rewritten, &nparams, err, errlen);
    if (rc != Q_OK) return rc;
    if (nparams > 0) {
        free(rewritten);
        ora_set_err(err, errlen, "parameters require prepared statement");
        return Q_ERR_INVAL;
    }

    if (dpiConn_prepareStmt(oc->conn, 0, rewritten, (uint32_t)strlen(rewritten),
                            NULL, 0, &st) < 0) {
        ora_copy_dpi_err(err, errlen, ctx, NULL);
        free(rewritten);
        return Q_ERR;
    }
    free(rewritten);

    if (dpiStmt_setFetchArraySize(st, ORA_FETCH_ARRAY) < 0) {
        ora_copy_dpi_err(err, errlen, ctx, NULL);
        dpiStmt_release(st);
        return Q_ERR;
    }
    if (dpiStmt_execute(st, DPI_MODE_EXEC_DEFAULT, &numcols) < 0) {
        ora_copy_dpi_err(err, errlen, ctx, NULL);
        dpiStmt_release(st);
        return Q_ERR;
    }
    dpiStmt_getRowCount(st, &count);
    if (affected != NULL) *affected = count;

    if (res == NULL) {
        dpiStmt_release(st);
        return Q_OK;
    }
    *res = NULL;
    if (numcols == 0) {
        dpiStmt_release(st);
        return Q_OK;
    }

    ora_res_t *r = calloc(1, sizeof(*r));
    if (r == NULL) {
        dpiStmt_release(st);
        ora_set_err(err, errlen, "out of memory");
        return Q_ERR_NOMEM;
    }
    r->ctx       = ctx;
    r->conn      = oc->conn;
    r->stmt      = st;
    r->ncols     = (int)numcols;
    r->owns_stmt = 1;
    r->affected  = count;

    if (ora_define_columns(r, err, errlen) != Q_OK) {
        ora_res_free(r);
        return Q_ERR;
    }
    *res = r;
    return Q_OK;
}

/* ---------------- 预处理语句 ---------------- */

static int ora_prepare(void *h, void **stmt, const char *sql, size_t len,
                       int *nparams, char *err, size_t errlen)
{
    ora_conn_t *oc = h;
    dpiStmt    *st = NULL;
    char       *rewritten = NULL;
    int         n = 0;
    int         rc;

    if (oc == NULL || oc->conn == NULL || stmt == NULL || sql == NULL) return Q_ERR_INVAL;
    *stmt = NULL;

    rc = q_db_oracle_rewrite_sql(sql, len, &rewritten, &n, err, errlen);
    if (rc != Q_OK) return rc;

    if (dpiConn_prepareStmt(oc->conn, 0, rewritten, (uint32_t)strlen(rewritten),
                            NULL, 0, &st) < 0) {
        ora_copy_dpi_err(err, errlen, oc->ctx, NULL);
        free(rewritten);
        return Q_ERR;
    }

    ora_stmt_t *os = calloc(1, sizeof(*os));
    if (os == NULL) {
        dpiStmt_release(st);
        free(rewritten);
        ora_set_err(err, errlen, "out of memory");
        return Q_ERR_NOMEM;
    }
    os->ctx     = oc->ctx;
    os->conn    = oc->conn;
    os->stmt    = st;
    os->sql     = rewritten;
    os->nparams = n;
    *stmt = os;
    if (nparams != NULL) *nparams = n;
    return Q_OK;
}

static void ora_vars_release(ora_stmt_t *os)
{
    if (os == NULL || os->vars == NULL) return;
    for (int i = 0; i < os->nvars; i++) {
        if (os->vars[i] != NULL) dpiVar_release(os->vars[i]);
    }
    free(os->vars);
    os->vars = NULL;
    os->nvars = 0;
}

static void ora_stmt_close(void *stmt)
{
    ora_stmt_t *os = stmt;
    if (os == NULL) return;

    if (os->stmt != NULL) dpiStmt_release(os->stmt);
    ora_vars_release(os);
    free(os->sql);
    free(os);
}

static int ora_stmt_bind(void *stmt, const q_value_t *params, int n,
                         char *err, size_t errlen)
{
    ora_stmt_t *os = stmt;

    if (os == NULL || params == NULL) return Q_ERR_INVAL;
    if (n < 0 || n > os->nparams) return Q_ERR_INVAL;

    ora_vars_release(os);
    if (n == 0) return Q_OK;

    os->vars = calloc((size_t)n, sizeof(dpiVar *));
    if (os->vars == NULL) {
        ora_set_err(err, errlen, "out of memory");
        return Q_ERR_NOMEM;
    }
    os->nvars = n;

    for (int i = 0; i < n; i++) {
        const q_value_t *v = &params[i];
        dpiOracleTypeNum oracle_type = DPI_ORACLE_TYPE_VARCHAR;
        dpiNativeTypeNum native_type = DPI_NATIVE_TYPE_BYTES;
        uint32_t         size = 1;
        int              size_is_bytes = 1;
        dpiVar          *var = NULL;
        dpiData         *data = NULL;
        dpiLob          *lob = NULL;
        int              use_lob = 0;

        switch (v->type) {
        case Q_VAL_INT:
            oracle_type   = DPI_ORACLE_TYPE_NUMBER;
            native_type   = DPI_NATIVE_TYPE_INT64;
            size          = 0;
            size_is_bytes = 0;
            break;
        case Q_VAL_DOUBLE:
            oracle_type   = DPI_ORACLE_TYPE_NUMBER;
            native_type   = DPI_NATIVE_TYPE_DOUBLE;
            size          = 0;
            size_is_bytes = 0;
            break;
        case Q_VAL_STRING:
            if (v->len > UINT32_MAX) {
                ora_set_err(err, errlen, "string parameter too large");
                return Q_ERR_INVAL;
            }
            if (v->len > 32767) {
                oracle_type = DPI_ORACLE_TYPE_CLOB;
                native_type = DPI_NATIVE_TYPE_LOB;
                size = 0;
                use_lob = 1;
            } else {
                oracle_type = DPI_ORACLE_TYPE_VARCHAR;
                size = v->len > 0 ? (uint32_t)v->len : 1;
            }
            break;
        case Q_VAL_BLOB:
            if (v->len > UINT32_MAX) {
                ora_set_err(err, errlen, "blob parameter too large");
                return Q_ERR_INVAL;
            }
            oracle_type = DPI_ORACLE_TYPE_LONG_RAW;
            size = v->len > 0 ? (uint32_t)v->len : 1;
            break;
        case Q_VAL_NULL:
        default:
            oracle_type = DPI_ORACLE_TYPE_VARCHAR;
            native_type = DPI_NATIVE_TYPE_BYTES;
            size = 1;
            break;
        }

        if (dpiConn_newVar(os->conn, oracle_type, native_type, 1, size,
                           size_is_bytes, 0, NULL, &var, &data) < 0) {
            ora_copy_dpi_err(err, errlen, os->ctx, NULL);
            return Q_ERR;
        }
        os->vars[i] = var;

        if (v->type == Q_VAL_NULL) {
            data->isNull = 1;
        } else if (v->type == Q_VAL_INT) {
            data->isNull = 0;
            data->value.asInt64 = v->i64;
        } else if (v->type == Q_VAL_DOUBLE) {
            data->isNull = 0;
            data->value.asDouble = v->dbl;
        } else if (use_lob) {
            if (dpiConn_newTempLob(os->conn, DPI_ORACLE_TYPE_CLOB, &lob) < 0 ||
                dpiLob_setFromBytes(lob, v->str != NULL ? v->str : "",
                                    v->len) < 0 ||
                dpiVar_setFromLob(var, 0, lob) < 0) {
                ora_copy_dpi_err(err, errlen, os->ctx, NULL);
                if (lob != NULL) dpiLob_release(lob);
                return Q_ERR;
            }
            dpiLob_release(lob);
        } else {
            if (dpiVar_setFromBytes(var, 0,
                                    v->str != NULL ? v->str : "",
                                    v->len > UINT32_MAX ? 0 : (uint32_t)v->len) < 0) {
                ora_copy_dpi_err(err, errlen, os->ctx, NULL);
                return Q_ERR;
            }
        }

        if (dpiStmt_bindByPos(os->stmt, (uint32_t)i + 1, var) < 0) {
            ora_copy_dpi_err(err, errlen, os->ctx, NULL);
            return Q_ERR;
        }
    }
    return Q_OK;
}

static int ora_stmt_exec(void *stmt, void **res, uint64_t *affected,
                         uint64_t *insert_id, char *err, size_t errlen)
{
    ora_stmt_t *os = stmt;
    uint32_t    numcols = 0;
    uint64_t    count = 0;

    if (os == NULL) return Q_ERR_INVAL;
    if (affected != NULL)  *affected = 0;
    if (insert_id != NULL) *insert_id = 0;

    if (dpiStmt_setFetchArraySize(os->stmt, ORA_FETCH_ARRAY) < 0) {
        ora_copy_dpi_err(err, errlen, os->ctx, NULL);
        return Q_ERR;
    }
    if (dpiStmt_execute(os->stmt, DPI_MODE_EXEC_DEFAULT, &numcols) < 0) {
        ora_copy_dpi_err(err, errlen, os->ctx, NULL);
        return Q_ERR;
    }
    dpiStmt_getRowCount(os->stmt, &count);
    if (affected != NULL) *affected = count;

    if (res == NULL) return Q_OK;
    *res = NULL;
    if (numcols == 0) return Q_OK;

    ora_res_t *r = calloc(1, sizeof(*r));
    if (r == NULL) {
        ora_set_err(err, errlen, "out of memory");
        return Q_ERR_NOMEM;
    }
    r->ctx       = os->ctx;
    r->conn      = os->conn;
    r->stmt      = os->stmt;
    r->ncols     = (int)numcols;
    r->owns_stmt = 0;
    r->affected  = count;

    if (ora_define_columns(r, err, errlen) != Q_OK) {
        ora_res_free(r);
        return Q_ERR;
    }
    *res = r;
    return Q_OK;
}

/*
 * Oracle 批量 DML 执行。
 *
 * rows[r][c] 表示第 r 行第 c 个绑定参数。
 * 同一列所有行必须使用相同类型；字符串长度按该列最大值分配。
 * 字符串超过 32767 字节时整列按临时 CLOB 数组绑定。
 */
static int ora_stmt_exec_batch(void *stmt, const q_value_t * const *rows,
                               uint32_t nrows, uint32_t ncols,
                               uint64_t *affected, char *err, size_t errlen)
{
    ora_stmt_t *os = stmt;
    uint64_t    count = 0;
    int         rc = Q_OK;

    if (affected != NULL) *affected = 0;
    if (os == NULL || rows == NULL) return Q_ERR_INVAL;
    if (nrows == 0 || ncols == 0 || ncols > (uint32_t)os->nparams) return Q_ERR_INVAL;

    ora_vars_release(os);
    os->vars = calloc(ncols, sizeof(dpiVar *));
    if (os->vars == NULL) {
        ora_set_err(err, errlen, "out of memory");
        return Q_ERR_NOMEM;
    }
    os->nvars = (int)ncols;

    for (uint32_t col = 0; col < ncols; col++) {
        q_val_type_t     base = Q_VAL_NULL;
        dpiOracleTypeNum oracle_type = DPI_ORACLE_TYPE_VARCHAR;
        dpiNativeTypeNum native_type = DPI_NATIVE_TYPE_BYTES;
        uint32_t         size = 1;
        int              size_is_bytes = 1;
        int              use_lob = 0;
        size_t           maxlen = 0;
        dpiVar          *var = NULL;
        dpiData         *data = NULL;
        int              found_type = 0;

        for (uint32_t r = 0; r < nrows; r++) {
            const q_value_t *v = &rows[r][col];
            if (v->type != Q_VAL_NULL) {
                if (!found_type) {
                    base = v->type;
                    found_type = 1;
                } else if (v->type != base) {
                    snprintf(err, errlen, "batch column %u has mixed types", col);
                    return Q_ERR_INVAL;
                }
            }
        }

        switch (base) {
        case Q_VAL_INT:
            oracle_type = DPI_ORACLE_TYPE_NUMBER;
            native_type = DPI_NATIVE_TYPE_INT64;
            size = 0;
            size_is_bytes = 0;
            break;
        case Q_VAL_DOUBLE:
            oracle_type = DPI_ORACLE_TYPE_NUMBER;
            native_type = DPI_NATIVE_TYPE_DOUBLE;
            size = 0;
            size_is_bytes = 0;
            break;
        case Q_VAL_STRING:
            for (uint32_t r = 0; r < nrows; r++) {
                const q_value_t *v = &rows[r][col];
                if (v->type == Q_VAL_NULL) continue;
                if (v->len > maxlen) maxlen = v->len;
            }
            if (maxlen > UINT32_MAX) {
                ora_set_err(err, errlen, "batch string parameter too large");
                return Q_ERR_INVAL;
            }
            if (maxlen > 32767) {
                oracle_type = DPI_ORACLE_TYPE_CLOB;
                native_type = DPI_NATIVE_TYPE_LOB;
                size = 0;
                use_lob = 1;
            } else {
                oracle_type = DPI_ORACLE_TYPE_VARCHAR;
                size = maxlen > 0 ? (uint32_t)maxlen : 1;
            }
            break;
        case Q_VAL_BLOB:
            for (uint32_t r = 0; r < nrows; r++) {
                const q_value_t *v = &rows[r][col];
                if (v->type == Q_VAL_NULL) continue;
                if (v->len > maxlen) maxlen = v->len;
            }
            if (maxlen > UINT32_MAX) {
                ora_set_err(err, errlen, "batch blob parameter too large");
                return Q_ERR_INVAL;
            }
            oracle_type = DPI_ORACLE_TYPE_LONG_RAW;
            size = maxlen > 0 ? (uint32_t)maxlen : 1;
            break;
        case Q_VAL_NULL:
        default:
            break;
        }

        if (dpiConn_newVar(os->conn, oracle_type, native_type, nrows, size,
                           size_is_bytes, 0, NULL, &var, &data) < 0) {
            ora_copy_dpi_err(err, errlen, os->ctx, NULL);
            return Q_ERR;
        }
        os->vars[col] = var;

        for (uint32_t r = 0; r < nrows; r++) {
            const q_value_t *v = &rows[r][col];

            if (v->type == Q_VAL_NULL) {
                data[r].isNull = 1;
                continue;
            }
            data[r].isNull = 0;

            if (v->type == Q_VAL_INT) {
                data[r].value.asInt64 = v->i64;
            } else if (v->type == Q_VAL_DOUBLE) {
                data[r].value.asDouble = v->dbl;
            } else if (use_lob) {
                dpiLob *lob = NULL;
                if (dpiConn_newTempLob(os->conn, DPI_ORACLE_TYPE_CLOB, &lob) < 0 ||
                    dpiLob_setFromBytes(lob, v->str != NULL ? v->str : "", v->len) < 0 ||
                    dpiVar_setFromLob(var, r, lob) < 0) {
                    ora_copy_dpi_err(err, errlen, os->ctx, NULL);
                    if (lob != NULL) dpiLob_release(lob);
                    return Q_ERR;
                }
                dpiLob_release(lob);
            } else {
                if (dpiVar_setFromBytes(var, r,
                                        v->str != NULL ? v->str : "",
                                        v->len > UINT32_MAX ? 0 : (uint32_t)v->len) < 0) {
                    ora_copy_dpi_err(err, errlen, os->ctx, NULL);
                    return Q_ERR;
                }
            }
        }

        if (dpiStmt_bindByPos(os->stmt, col + 1, var) < 0) {
            ora_copy_dpi_err(err, errlen, os->ctx, NULL);
            return Q_ERR;
        }
    }

    if (dpiStmt_executeMany(os->stmt, DPI_MODE_EXEC_DEFAULT, nrows) < 0) {
        ora_copy_dpi_err(err, errlen, os->ctx, NULL);
        return Q_ERR;
    }
    dpiStmt_getRowCount(os->stmt, &count);
    if (affected != NULL) *affected = count;

    return rc;
}

/* ---------------- 方言与注册 ---------------- */

static const q_db_ops_t oracle_ops = {
    .connect    = ora_connect,
    .close      = ora_close,
    .ping       = ora_ping,
    .exec       = ora_exec,
    .prepare    = ora_prepare,
    .stmt_close = ora_stmt_close,
    .stmt_bind  = ora_stmt_bind,
    .stmt_exec  = ora_stmt_exec,
    .stmt_exec_batch = ora_stmt_exec_batch,
    .res_cols   = ora_res_cols,
    .res_row    = ora_res_row,
    .res_free   = ora_res_free,
    .tx_begin   = ora_tx_begin
};

static const q_dialect_t oracle_dialect = {
    .name              = "oracle",
    .placeholder       = ':',
    .support_returning = 1,
    .paginate          = q_db_oracle_paginate
};

static const q_db_driver_t oracle_driver = {
    .name    = "oracle",
    .ops     = &oracle_ops,
    .dialect = &oracle_dialect
};

int q_db_register_oracle(void)
{
    return q_db_register(&oracle_driver);
}
