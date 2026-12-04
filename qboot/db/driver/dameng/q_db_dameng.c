/*
 * 达梦驱动：基于 DM DPI（$DM_HOME/include/DPI.h + libdmdpi）。
 *
 * DM DPI 原生使用 ? 占位符，因此本驱动不需要改写 SQL；仅负责 DPI 句柄生命周期、
 * 参数绑定、结果列绑定、类型映射与达梦方言。
 */

#include <q_db.h>
#include <q_core_types.h>

#include <DPI.h>
#include <DPIext.h>

#include "q_db_dameng_int.h"

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef DSQL_SUCCEEDED
#define DSQL_SUCCEEDED(rt) ((rt) == DSQL_SUCCESS || (rt) == DSQL_SUCCESS_WITH_INFO)
#endif
#ifndef DSQL_NULL_DATA
#define DSQL_NULL_DATA ((slength)-1)
#endif

#define DM_ERRBUF        256
#define DM_MAX_COL_BYTES 32767

/* ---------------- 错误 ---------------- */

static void dm_set_err(char *err, size_t errlen, const char *msg)
{
    if (err != NULL && errlen > 0) {
        snprintf(err, errlen, "%s", msg != NULL ? msg : "unknown error");
    }
}

static void dm_copy_err(char *err, size_t errlen, sdint2 htype, dhandle h,
                        const char *fallback)
{
    sdint4 code = 0;
    sdint2 msglen = 0;
    sdbyte msg[512];

    if (err == NULL || errlen == 0) return;
    err[0] = '\0';

    memset(msg, 0, sizeof(msg));
    if (DSQL_SUCCEEDED(dpi_get_diag_rec(htype, h, 1, &code, msg,
                                       (sdint2)sizeof(msg) - 1, &msglen)) &&
        msglen > 0) {
        size_t n = (size_t)msglen;
        if (n >= sizeof(msg)) n = sizeof(msg) - 1;
        snprintf(err, errlen, "DM-%d: %.*s", (int)code, (int)n, (const char *)msg);
        return;
    }
    dm_set_err(err, errlen, fallback);
}

/* ---------------- SQL 占位符计数 ---------------- */

enum dm_scan_state {
    DM_SCAN_NORMAL = 0,
    DM_SCAN_SQ,
    DM_SCAN_DQ,
    DM_SCAN_LINE,
    DM_SCAN_BLOCK
};

int q_db_dameng_count_params(const char *sql, size_t len)
{
    enum dm_scan_state state = DM_SCAN_NORMAL;
    int count = 0;
    size_t i = 0;

    if (sql == NULL) return -1;

    while (i < len) {
        unsigned char c  = (unsigned char)sql[i];
        unsigned char nc = (i + 1 < len) ? (unsigned char)sql[i + 1] : 0;

        switch (state) {
        case DM_SCAN_NORMAL:
            if (c == '\'') {
                state = DM_SCAN_SQ;
            } else if (c == '"') {
                state = DM_SCAN_DQ;
            } else if (c == '-' && nc == '-') {
                state = DM_SCAN_LINE;
                i++;
            } else if (c == '/' && nc == '*') {
                state = DM_SCAN_BLOCK;
                i++;
            } else if (c == '?') {
                if (count >= INT_MAX) return -1;
                count++;
            }
            break;
        case DM_SCAN_SQ:
            if (c == '\'') {
                if (nc == '\'') i++;
                else state = DM_SCAN_NORMAL;
            }
            break;
        case DM_SCAN_DQ:
            if (c == '"') {
                if (nc == '"') i++;
                else state = DM_SCAN_NORMAL;
            }
            break;
        case DM_SCAN_LINE:
            if (c == '\n') state = DM_SCAN_NORMAL;
            break;
        case DM_SCAN_BLOCK:
            if (c == '*' && nc == '/') {
                i++;
                state = DM_SCAN_NORMAL;
            }
            break;
        }
        i++;
    }
    return (state == DM_SCAN_SQ || state == DM_SCAN_DQ || state == DM_SCAN_BLOCK) ? -1 : count;
}

void q_db_dameng_paginate(char *buf, size_t cap, long long offset, long long limit)
{
    if (buf == NULL || cap == 0) return;
    buf[0] = '\0';
    if (limit <= 0) return;
    if (offset < 0) offset = 0;
    snprintf(buf, cap, " LIMIT %lld,%lld", offset, limit);
}

/* ---------------- 驱动内部对象 ---------------- */

typedef struct {
    dhenv env;
    dhcon con;
} dm_conn_t;

typedef struct {
    sdint2 ctype;
    sdint2 dtype;
    ulength precision;
    sdint2 scale;
    int64_t i64;
    double  dbl;
    char   *bytes;
    size_t  cap;
    slength ind;
} dm_param_t;

typedef struct {
    dhstmt      stmt;
    dm_param_t *params;
    int         nparams;
    char       *sql;

    /* 批量绑定：每列一块连续数据缓冲 + indicator/actual length 数组 */
    char      **batch_data;
    slength    *batch_ind;
    slength    *batch_act;
    size_t     *batch_elem;
    uint32_t    batch_ncols;
} dm_stmt_t;

typedef struct {
    sdint2 ctype;
    char  *buf;
    size_t cap;
    slength ind;
    int    binary;
    int    as_int;
} dm_col_t;

typedef struct {
    dhstmt   stmt;
    dm_col_t *cols;
    char    **names;
    int      ncols;
    int      owns_stmt;
} dm_res_t;

/* ---------------- 连接 ---------------- */

static int dm_connect(void **out, const q_dsn_t *dsn, char *err, size_t errlen)
{
    dhenv    env = NULL;
    dhcon    con = NULL;
    dm_conn_t *dc;
    char      svr[256];
    DPIRETURN rt;

    if (out == NULL || dsn == NULL) return Q_ERR_INVAL;
    *out = NULL;

    rt = dpi_alloc_env(&env);
    if (!DSQL_SUCCEEDED(rt)) {
        dm_copy_err(err, errlen, DSQL_HANDLE_ENV, (dhandle)env, "dpi_alloc_env failed");
        return Q_ERR;
    }
    rt = dpi_alloc_con(env, &con);
    if (!DSQL_SUCCEEDED(rt)) {
        dm_copy_err(err, errlen, DSQL_HANDLE_ENV, (dhandle)env, "dpi_alloc_con failed");
        dpi_free_env(env);
        return Q_ERR;
    }

    snprintf(svr, sizeof(svr), "%s:%d",
             dsn->host[0] ? dsn->host : "127.0.0.1", dsn->port);
    rt = dpi_login(con, (sdbyte *)svr, (sdbyte *)dsn->user, (sdbyte *)dsn->pass);
    if (!DSQL_SUCCEEDED(rt)) {
        dm_copy_err(err, errlen, DSQL_HANDLE_DBC, (dhandle)con, "dpi_login failed");
        dpi_free_con(con);
        dpi_free_env(env);
        return Q_ERR;
    }

#ifdef DSQL_ATTR_AUTOCOMMIT
    rt = dpi_set_con_attr(con, DSQL_ATTR_AUTOCOMMIT,
                          (dpointer)DSQL_AUTOCOMMIT_OFF, 0);
    if (!DSQL_SUCCEEDED(rt)) {
        dm_copy_err(err, errlen, DSQL_HANDLE_DBC, (dhandle)con,
                    "disable autocommit failed");
        dpi_logout(con);
        dpi_free_con(con);
        dpi_free_env(env);
        return Q_ERR;
    }
#endif
#ifdef DSQL_ATTR_CURRENT_SCHEMA
    if (dsn->name[0] != '\0') {
        dpi_set_con_attr(con, DSQL_ATTR_CURRENT_SCHEMA,
                         (dpointer)(void *)dsn->name, (sdint4)strlen(dsn->name));
    }
#endif

    dc = calloc(1, sizeof(*dc));
    if (dc == NULL) {
        dpi_logout(con);
        dpi_free_con(con);
        dpi_free_env(env);
        dm_set_err(err, errlen, "out of memory");
        return Q_ERR_NOMEM;
    }
    dc->env = env;
    dc->con = con;
    *out = dc;
    return Q_OK;
}

static void dm_close(void *h)
{
    dm_conn_t *dc = h;
    if (dc == NULL) return;
    if (dc->con != NULL) {
        dpi_logout(dc->con);
        dpi_free_con(dc->con);
    }
    if (dc->env != NULL) dpi_free_env(dc->env);
    free(dc);
}

static int dm_ping(void *h, char *err, size_t errlen)
{
    dm_conn_t *dc = h;
#ifdef DSQL_ATTR_CONNECTION_DEAD
    udint4 dead = 0;
    DPIRETURN rt;
#endif

    if (dc == NULL || dc->con == NULL) return Q_ERR_INVAL;
#ifdef DSQL_ATTR_CONNECTION_DEAD
    rt = dpi_get_con_attr(dc->con, DSQL_ATTR_CONNECTION_DEAD,
                          &dead, (sdint4)sizeof(dead), NULL);
    if (!DSQL_SUCCEEDED(rt)) {
        dm_copy_err(err, errlen, DSQL_HANDLE_DBC, (dhandle)dc->con,
                    "connection dead check failed");
        return Q_ERR;
    }
    return dead == DSQL_CD_TRUE ? Q_ERR : Q_OK;
#else
    (void)err; (void)errlen;
    return Q_OK;
#endif
}

static int dm_tx_begin(void *h, char *err, size_t errlen)
{
    (void)h;
    if (err != NULL && errlen > 0) err[0] = '\0';
    /* 连接建立时已关闭自动提交，DM 隐式开启事务。 */
    return Q_OK;
}

/* ---------------- 结果列 ---------------- */

static size_t dm_col_cap(sdint2 sqltype, ulength col_sz, int *as_int, int *binary)
{
    size_t cap;

    *as_int = 0;
    *binary = 0;

    switch (sqltype) {
    case DSQL_TINYINT:
    case DSQL_SMALLINT:
    case DSQL_INT:
    case DSQL_BIGINT:
    case DSQL_BIT:
        *as_int = 1;
        return sizeof(int64_t);
    case DSQL_DEC:
#ifdef DSQL_NUMERIC
    case DSQL_NUMERIC:
#endif
#ifdef DSQL_NUMBER
    case DSQL_NUMBER:
#endif
        *as_int = 1;              /* 有小数位时在 bind 阶段改回 double */
        return sizeof(int64_t);
    case DSQL_FLOAT:
    case DSQL_DOUBLE:
#ifdef DSQL_REAL
    case DSQL_REAL:
#endif
        return sizeof(double);
    case DSQL_BLOB:
#ifdef DSQL_BINARY
    case DSQL_BINARY:
#endif
#ifdef DSQL_VARBINARY
    case DSQL_VARBINARY:
#endif
#ifdef DSQL_LONGVARBINARY
    case DSQL_LONGVARBINARY:
#endif
        *binary = 1;
        cap = (size_t)col_sz + 1;
        break;
    default:
        cap = (size_t)col_sz + 1;
        break;
    }
    if (cap < 64) cap = 64;
    if (cap > DM_MAX_COL_BYTES + 1) cap = DM_MAX_COL_BYTES + 1;
    return cap;
}

static int dm_bind_columns(dm_res_t *r, char *err, size_t errlen)
{
    r->names = calloc((size_t)(r->ncols > 0 ? r->ncols : 1), sizeof(char *));
    r->cols  = calloc((size_t)(r->ncols > 0 ? r->ncols : 1), sizeof(dm_col_t));
    if (r->names == NULL || r->cols == NULL) {
        dm_set_err(err, errlen, "out of memory");
        return Q_ERR_NOMEM;
    }

    for (int i = 0; i < r->ncols; i++) {
        sdbyte   namebuf[256];
        sdint2   name_len = 0, sqltype = 0, dec_digits = 0, nullable = 0;
        ulength  col_sz = 0;
        DPIRETURN rt;
        dm_col_t *c = &r->cols[i];

        memset(namebuf, 0, sizeof(namebuf));
        rt = dpi_desc_column(r->stmt, (sdint2)i + 1, namebuf,
                             (sdint2)sizeof(namebuf) - 1, &name_len,
                             &sqltype, &col_sz, &dec_digits, &nullable);
        if (!DSQL_SUCCEEDED(rt)) {
            dm_copy_err(err, errlen, DSQL_HANDLE_STMT, (dhandle)r->stmt,
                        "dpi_desc_column failed");
            return Q_ERR;
        }
        (void)nullable;

        size_t n = name_len > 0 ? (size_t)name_len : 0;
        if (n >= sizeof(namebuf)) n = sizeof(namebuf) - 1;
        r->names[i] = malloc(n + 1);
        if (r->names[i] == NULL) {
            dm_set_err(err, errlen, "out of memory");
            return Q_ERR_NOMEM;
        }
        memcpy(r->names[i], namebuf, n);
        r->names[i][n] = '\0';

        c->cap = dm_col_cap(sqltype, col_sz, &c->as_int, &c->binary);
        if (c->as_int && dec_digits > 0) {
            c->as_int = 0;
            c->cap = sizeof(double);
        }
        c->buf = calloc(1, c->cap + 1);
        if (c->buf == NULL) {
            dm_set_err(err, errlen, "out of memory");
            return Q_ERR_NOMEM;
        }

        if (c->as_int)       c->ctype = DSQL_C_SBIGINT;
        else if (c->binary)  c->ctype = DSQL_C_BINARY;
        else if (c->cap == sizeof(double)) c->ctype = DSQL_C_DOUBLE;
        else                 c->ctype = DSQL_C_NCHAR;

        rt = dpi_bind_col(r->stmt, (sdint2)i + 1, c->ctype,
                          c->buf, (slength)c->cap, &c->ind);
        if (!DSQL_SUCCEEDED(rt)) {
            dm_copy_err(err, errlen, DSQL_HANDLE_STMT, (dhandle)r->stmt,
                        "dpi_bind_col failed");
            return Q_ERR;
        }
    }
    return Q_OK;
}

static void dm_res_free(void *res)
{
    dm_res_t *r = res;
    if (r == NULL) return;

    if (r->cols != NULL) {
        for (int i = 0; i < r->ncols; i++) free(r->cols[i].buf);
        free(r->cols);
    }
    if (r->names != NULL) {
        for (int i = 0; i < r->ncols; i++) free(r->names[i]);
        free(r->names);
    }
    if (r->owns_stmt && r->stmt != NULL) dpi_free_stmt(r->stmt);
    free(r);
}

static int dm_res_cols(void *res, const char ***names, int *ncols)
{
    dm_res_t *r = res;
    if (r == NULL || names == NULL || ncols == NULL) return Q_ERR_INVAL;
    *names = (const char **)r->names;
    *ncols = r->ncols;
    return Q_OK;
}

static int dm_res_row(void *res, q_value_t *vals, int ncols, char *err, size_t errlen)
{
    dm_res_t  *r = res;
    ulength    row_num = 0;
    DPIRETURN  rt;
    int        n;

    if (r == NULL || vals == NULL) return Q_ERR_INVAL;
    rt = dpi_fetch(r->stmt, &row_num);
    if (rt == DSQL_NO_DATA) return 0;
    if (!DSQL_SUCCEEDED(rt)) {
        dm_copy_err(err, errlen, DSQL_HANDLE_STMT, (dhandle)r->stmt,
                    "dpi_fetch failed");
        return Q_ERR;
    }

    n = ncols < r->ncols ? ncols : r->ncols;
    for (int i = 0; i < n; i++) {
        dm_col_t *c = &r->cols[i];
        memset(&vals[i], 0, sizeof(vals[i]));

        if (c->ind == DSQL_NULL_DATA) {
            vals[i].type = Q_VAL_NULL;
            continue;
        }
        if (c->as_int) {
            vals[i].type = Q_VAL_INT;
            memcpy(&vals[i].i64, c->buf, sizeof(int64_t));
        } else if (c->ctype == DSQL_C_DOUBLE) {
            vals[i].type = Q_VAL_DOUBLE;
            memcpy(&vals[i].dbl, c->buf, sizeof(double));
        } else {
            size_t len = c->ind > 0 ? (size_t)c->ind : strlen(c->buf);
            if (len > c->cap) len = c->cap;
            vals[i].type = c->binary ? Q_VAL_BLOB : Q_VAL_STRING;
            vals[i].str  = c->buf;
            vals[i].len  = len;
        }
    }
    return 1;
}

/* ---------------- 语句与执行 ---------------- */

static char *dm_sql_copy(const char *sql, size_t len)
{
    char *p = malloc(len + 1);
    if (p == NULL) return NULL;
    memcpy(p, sql, len);
    p[len] = '\0';
    return p;
}

static int dm_make_result(dm_res_t **out, dhstmt stmt, int owns_stmt,
                          char *err, size_t errlen)
{
    sdint2    col_cnt = 0;
    DPIRETURN rt;
    dm_res_t *r;

    *out = NULL;
    rt = dpi_number_columns(stmt, &col_cnt);
    if (!DSQL_SUCCEEDED(rt)) {
        dm_copy_err(err, errlen, DSQL_HANDLE_STMT, (dhandle)stmt,
                    "dpi_number_columns failed");
        return Q_ERR;
    }
    if (col_cnt <= 0) return Q_OK;

    r = calloc(1, sizeof(*r));
    if (r == NULL) {
        dm_set_err(err, errlen, "out of memory");
        return Q_ERR_NOMEM;
    }
    r->stmt      = stmt;
    r->ncols     = col_cnt;
    r->owns_stmt = owns_stmt;
    if (dm_bind_columns(r, err, errlen) != Q_OK) {
        dm_res_free(r);
        return Q_ERR;
    }
    *out = r;
    return Q_OK;
}

static uint64_t dm_affected(dhstmt stmt)
{
    sdint8 count = 0;
    if (!DSQL_SUCCEEDED(dpi_row_count(stmt, &count)) || count < 0) return 0;
    return (uint64_t)count;
}

static int dm_exec(void *h, const char *sql, size_t len, void **res,
                   uint64_t *affected, uint64_t *insert_id, char *err, size_t errlen)
{
    dm_conn_t *dc = h;
    dhstmt     stmt = NULL;
    char      *sqlz;
    DPIRETURN  rt;
    dm_res_t  *r = NULL;
    int        rc;

    if (dc == NULL || dc->con == NULL || sql == NULL) return Q_ERR_INVAL;
    if (affected != NULL)  *affected = 0;
    if (insert_id != NULL) *insert_id = 0;

    sqlz = dm_sql_copy(sql, len);
    if (sqlz == NULL) {
        dm_set_err(err, errlen, "out of memory");
        return Q_ERR_NOMEM;
    }

    rt = dpi_alloc_stmt(dc->con, &stmt);
    if (!DSQL_SUCCEEDED(rt)) {
        dm_copy_err(err, errlen, DSQL_HANDLE_DBC, (dhandle)dc->con,
                    "dpi_alloc_stmt failed");
        free(sqlz);
        return Q_ERR;
    }
    rt = dpi_exec_direct(stmt, (sdbyte *)sqlz);
    free(sqlz);
    if (!DSQL_SUCCEEDED(rt)) {
        dm_copy_err(err, errlen, DSQL_HANDLE_STMT, (dhandle)stmt,
                    "dpi_exec_direct failed");
        dpi_free_stmt(stmt);
        return Q_ERR;
    }

    if (affected != NULL) *affected = dm_affected(stmt);
    if (res == NULL) {
        dpi_free_stmt(stmt);
        return Q_OK;
    }
    *res = NULL;

    rc = dm_make_result(&r, stmt, 1, err, errlen);
    if (rc != Q_OK) return rc;   /* 失败路径由 dm_make_result 释放 stmt */
    *res = r;
    return Q_OK;
}

static int dm_prepare(void *h, void **stmt, const char *sql, size_t len,
                      int *nparams, char *err, size_t errlen)
{
    dm_conn_t *dc = h;
    dhstmt     st = NULL;
    char      *sqlz;
    DPIRETURN  rt;
    dm_stmt_t *ds;
    int        n;

    if (dc == NULL || dc->con == NULL || stmt == NULL || sql == NULL) return Q_ERR_INVAL;
    *stmt = NULL;

    n = q_db_dameng_count_params(sql, len);
    if (n < 0) {
        dm_set_err(err, errlen, "unterminated string or comment in SQL");
        return Q_ERR_INVAL;
    }

    sqlz = dm_sql_copy(sql, len);
    if (sqlz == NULL) {
        dm_set_err(err, errlen, "out of memory");
        return Q_ERR_NOMEM;
    }
    rt = dpi_alloc_stmt(dc->con, &st);
    if (!DSQL_SUCCEEDED(rt)) {
        dm_copy_err(err, errlen, DSQL_HANDLE_DBC, (dhandle)dc->con,
                    "dpi_alloc_stmt failed");
        free(sqlz);
        return Q_ERR;
    }
    rt = dpi_prepare(st, (sdbyte *)sqlz);
    if (!DSQL_SUCCEEDED(rt)) {
        dm_copy_err(err, errlen, DSQL_HANDLE_STMT, (dhandle)st,
                    "dpi_prepare failed");
        dpi_free_stmt(st);
        free(sqlz);
        return Q_ERR;
    }

    ds = calloc(1, sizeof(*ds));
    if (ds == NULL) {
        dpi_free_stmt(st);
        free(sqlz);
        dm_set_err(err, errlen, "out of memory");
        return Q_ERR_NOMEM;
    }
    ds->stmt    = st;
    ds->sql     = sqlz;
    ds->nparams = n;
    *stmt = ds;
    if (nparams != NULL) *nparams = n;
    return Q_OK;
}

static void dm_batch_release(dm_stmt_t *ds)
{
    if (ds == NULL) return;
    if (ds->batch_data != NULL) {
        for (uint32_t i = 0; i < ds->batch_ncols; i++) free(ds->batch_data[i]);
        free(ds->batch_data);
    }
    free(ds->batch_ind);
    free(ds->batch_act);
    free(ds->batch_elem);
    ds->batch_data = NULL;
    ds->batch_ind = NULL;
    ds->batch_act = NULL;
    ds->batch_elem = NULL;
    ds->batch_ncols = 0;
}

static void dm_stmt_close(void *stmt)
{
    dm_stmt_t *ds = stmt;
    if (ds == NULL) return;

    if (ds->stmt != NULL) dpi_free_stmt(ds->stmt);
    dm_batch_release(ds);
    if (ds->params != NULL) {
        for (int i = 0; i < ds->nparams; i++) free(ds->params[i].bytes);
        free(ds->params);
    }
    free(ds->sql);
    free(ds);
}

static int dm_stmt_bind(void *stmt, const q_value_t *params, int n,
                        char *err, size_t errlen)
{
    dm_stmt_t *ds = stmt;

    if (ds == NULL || params == NULL) return Q_ERR_INVAL;
    if (n < 0 || n > ds->nparams) return Q_ERR_INVAL;

    /* 单条绑定前清理批量状态，避免复用缓存语句时仍保留 PARAMSET_SIZE。 */
    dm_batch_release(ds);
    if (dpi_set_stmt_attr(ds->stmt, DSQL_ATTR_PARAMSET_SIZE, (dpointer)1, 0) < 0) {
        dm_copy_err(err, errlen, DSQL_HANDLE_STMT, (dhandle)ds->stmt,
                    "set paramset size failed");
        return Q_ERR;
    }

    if (ds->params != NULL) {
        for (int i = 0; i < ds->nparams; i++) free(ds->params[i].bytes);
        free(ds->params);
        ds->params = NULL;
    }
    if (n == 0) return Q_OK;

    ds->params = calloc((size_t)n, sizeof(dm_param_t));
    if (ds->params == NULL) {
        dm_set_err(err, errlen, "out of memory");
        return Q_ERR_NOMEM;
    }

    for (int i = 0; i < n; i++) {
        const q_value_t *v = &params[i];
        dm_param_t      *p = &ds->params[i];

        p->dtype = DSQL_VARCHAR;
        p->ctype = DSQL_C_NCHAR;
        p->ind   = DSQL_NULL_DATA;

        switch (v->type) {
        case Q_VAL_INT:
            p->ctype     = DSQL_C_SBIGINT;
            p->dtype     = DSQL_BIGINT;
            p->i64       = v->i64;
            p->precision = sizeof(int64_t);
            p->ind       = (slength)sizeof(int64_t);
            break;
        case Q_VAL_DOUBLE:
            p->ctype     = DSQL_C_DOUBLE;
            p->dtype     = DSQL_DOUBLE;
            p->dbl       = v->dbl;
            p->precision = sizeof(double);
            p->ind       = (slength)sizeof(double);
            break;
        case Q_VAL_STRING:
        case Q_VAL_BLOB:
            if (v->len > (size_t)INT_MAX - 1) {
                dm_set_err(err, errlen, "parameter too large");
                return Q_ERR_INVAL;
            }
            p->cap = (size_t)v->len + 1;
            p->bytes = calloc(1, p->cap);
            if (p->bytes == NULL) {
                dm_set_err(err, errlen, "out of memory");
                return Q_ERR_NOMEM;
            }
            if (v->len > 0) memcpy(p->bytes, v->str, v->len);
            p->ctype     = (v->type == Q_VAL_BLOB) ? DSQL_C_BINARY : DSQL_C_NCHAR;
            p->dtype     = (v->type == Q_VAL_BLOB) ? DSQL_BLOB : DSQL_VARCHAR;
            p->precision = (ulength)v->len;
            p->ind       = (slength)v->len;
            break;
        case Q_VAL_NULL:
        default:
            p->cap = 1;
            p->bytes = calloc(1, 1);
            if (p->bytes == NULL) {
                dm_set_err(err, errlen, "out of memory");
                return Q_ERR_NOMEM;
            }
            p->precision = 0;
            p->ind = DSQL_NULL_DATA;
            break;
        }

        {
            dpointer buf = p->bytes != NULL ? (dpointer)p->bytes : (dpointer)&p->i64;
            if (p->ctype == DSQL_C_SBIGINT)  buf = (dpointer)&p->i64;
            if (p->ctype == DSQL_C_DOUBLE)   buf = (dpointer)&p->dbl;
            if (!DSQL_SUCCEEDED(dpi_bind_param(ds->stmt, (udint2)i + 1,
                                               DSQL_PARAM_INPUT, p->ctype, p->dtype,
                                               p->precision, p->scale, buf,
                                               (slength)(p->cap > 0 ? p->cap : sizeof(int64_t)),
                                               &p->ind))) {
                dm_copy_err(err, errlen, DSQL_HANDLE_STMT, (dhandle)ds->stmt,
                            "dpi_bind_param failed");
                return Q_ERR;
            }
        }
    }
    return Q_OK;
}

static int dm_stmt_exec(void *stmt, void **res, uint64_t *affected,
                        uint64_t *insert_id, char *err, size_t errlen)
{
    dm_stmt_t *ds = stmt;
    DPIRETURN  rt;
    dm_res_t  *r = NULL;
    int        rc;

    if (ds == NULL) return Q_ERR_INVAL;
    if (affected != NULL)  *affected = 0;
    if (insert_id != NULL) *insert_id = 0;

    rt = dpi_exec(ds->stmt);
    if (rt == DSQL_NEED_DATA) {
        dm_set_err(err, errlen, "streaming large object parameters are not supported");
        return Q_ERR;
    }
    if (!DSQL_SUCCEEDED(rt)) {
        dm_copy_err(err, errlen, DSQL_HANDLE_STMT, (dhandle)ds->stmt,
                    "dpi_exec failed");
        return Q_ERR;
    }

    if (affected != NULL) *affected = dm_affected(ds->stmt);
    if (res == NULL) return Q_OK;
    *res = NULL;

    rc = dm_make_result(&r, ds->stmt, 0, err, errlen);
    if (rc != Q_OK) return rc;
    *res = r;
    return Q_OK;
}

/*
 * 达梦数组绑定执行。
 *
 * DM DPI 的做法与 Oracle 不同：
 *   1.每列绑定一块连续缓冲，元素个数为 nrows；
 *   2.同时绑定 indicator / actual length 数组；
 *   3.通过 DSQL_ATTR_PARAMSET_SIZE 告诉驱动参数集大小；
 *   4.调用一次 dpi_exec()，由驱动逐行执行。
 *
 * 这仍然是真正的批量绑定，不是 qboot 层循环调用 execute。
 */
static int dm_stmt_exec_batch(void *stmt, const q_value_t * const *rows,
                              uint32_t nrows, uint32_t ncols,
                              uint64_t *affected, char *err, size_t errlen)
{
    dm_stmt_t *ds = stmt;
    int        rc = Q_ERR;

    if (affected != NULL) *affected = 0;
    if (ds == NULL || rows == NULL) return Q_ERR_INVAL;
    if (nrows == 0 || ncols == 0 || ncols > (uint32_t)ds->nparams) return Q_ERR_INVAL;

    dm_batch_release(ds);
    ds->batch_data = calloc(ncols, sizeof(char *));
    ds->batch_ind  = calloc((size_t)ncols * nrows, sizeof(slength));
    ds->batch_act  = calloc((size_t)ncols * nrows, sizeof(slength));
    ds->batch_elem = calloc(ncols, sizeof(size_t));
    if (ds->batch_data == NULL || ds->batch_ind == NULL ||
        ds->batch_act == NULL || ds->batch_elem == NULL) {
        dm_set_err(err, errlen, "out of memory");
        goto fail;
    }
    ds->batch_ncols = ncols;

    for (uint32_t col = 0; col < ncols; col++) {
        q_val_type_t base = Q_VAL_NULL;
        size_t       maxlen = 0;
        size_t       elem = 1;
        sdint2       ctype = DSQL_C_NCHAR;
        sdint2       dtype = DSQL_VARCHAR;
        ulength      precision = 0;
        int          found = 0;

        for (uint32_t r = 0; r < nrows; r++) {
            const q_value_t *v = &rows[r][col];
            if (v->type == Q_VAL_NULL) continue;
            if (!found) {
                base = v->type;
                found = 1;
            } else if (v->type != base) {
                snprintf(err, errlen, "batch column %u has mixed types", col);
                goto fail;
            }
        }

        switch (base) {
        case Q_VAL_INT:
            ctype = DSQL_C_SBIGINT;
            dtype = DSQL_BIGINT;
            elem = sizeof(int64_t);
            precision = sizeof(int64_t);
            break;
        case Q_VAL_DOUBLE:
            ctype = DSQL_C_DOUBLE;
            dtype = DSQL_DOUBLE;
            elem = sizeof(double);
            precision = sizeof(double);
            break;
        case Q_VAL_STRING:
        case Q_VAL_BLOB:
            for (uint32_t r = 0; r < nrows; r++) {
                const q_value_t *v = &rows[r][col];
                if (v->type == Q_VAL_NULL) continue;
                if (v->len > maxlen) maxlen = v->len;
            }
            if (maxlen > (size_t)INT32_MAX) {
                dm_set_err(err, errlen, "batch parameter too large");
                goto fail;
            }
            if (base == Q_VAL_BLOB) {
                ctype = DSQL_C_BINARY;
                dtype = DSQL_BLOB;
            } else if (maxlen > 8188) {
                dtype = DSQL_CLOB;
            }
            elem = maxlen > 0 ? maxlen : 1;
            precision = (ulength)maxlen;
            break;
        case Q_VAL_NULL:
        default:
            elem = 1;
            precision = 0;
            break;
        }

        ds->batch_data[col] = calloc(nrows, elem);
        if (ds->batch_data[col] == NULL) {
            dm_set_err(err, errlen, "out of memory");
            goto fail;
        }
        ds->batch_elem[col] = elem;

        slength *ind = ds->batch_ind + (size_t)col * nrows;
        slength *act = ds->batch_act + (size_t)col * nrows;
        char    *buf = ds->batch_data[col];

        for (uint32_t r = 0; r < nrows; r++) {
            const q_value_t *v = &rows[r][col];

            if (v->type == Q_VAL_NULL) {
                ind[r] = DSQL_NULL_DATA;
                act[r] = 0;
                continue;
            }
            if (base == Q_VAL_INT) {
                ((int64_t *)buf)[r] = v->i64;
                ind[r] = (slength)sizeof(int64_t);
                act[r] = (slength)sizeof(int64_t);
            } else if (base == Q_VAL_DOUBLE) {
                ((double *)buf)[r] = v->dbl;
                ind[r] = (slength)sizeof(double);
                act[r] = (slength)sizeof(double);
            } else {
                size_t n = v->len > 0 ? v->len : 0;
                memcpy(buf + (size_t)r * elem, v->str != NULL ? v->str : "", n);
                ind[r] = (slength)n;
                act[r] = (slength)n;
            }
        }

        if (dpi_bind_param2(ds->stmt, (udint2)col + 1, DSQL_PARAM_INPUT,
                            ctype, dtype, precision, 0,
                            (dpointer)buf, (slength)elem, ind, act) < 0) {
            dm_copy_err(err, errlen, DSQL_HANDLE_STMT, (dhandle)ds->stmt,
                        "batch bind failed");
            goto fail;
        }
    }

    if (dpi_set_stmt_attr(ds->stmt, DSQL_ATTR_PARAMSET_SIZE,
                          (dpointer)(uint64_t)nrows, 0) < 0) {
        dm_copy_err(err, errlen, DSQL_HANDLE_STMT, (dhandle)ds->stmt,
                    "set paramset size failed");
        goto fail;
    }
    if (dpi_exec(ds->stmt) < 0) {
        dm_copy_err(err, errlen, DSQL_HANDLE_STMT, (dhandle)ds->stmt,
                    "batch exec failed");
        goto fail;
    }

    if (affected != NULL) *affected = dm_affected(ds->stmt);
    rc = Q_OK;

fail:
    if (rc != Q_OK) dm_batch_release(ds);
    return rc;
}

/* ---------------- 方言与注册 ---------------- */

static const q_db_ops_t dameng_ops = {
    .connect    = dm_connect,
    .close      = dm_close,
    .ping       = dm_ping,
    .exec       = dm_exec,
    .prepare    = dm_prepare,
    .stmt_close = dm_stmt_close,
    .stmt_bind  = dm_stmt_bind,
    .stmt_exec  = dm_stmt_exec,
    .stmt_exec_batch = dm_stmt_exec_batch,
    .res_cols   = dm_res_cols,
    .res_row    = dm_res_row,
    .res_free   = dm_res_free,
    .tx_begin   = dm_tx_begin
};

static const q_dialect_t dameng_dialect = {
    .name              = "dameng",
    .placeholder       = '?',
    .support_returning = 1,
    .paginate          = q_db_dameng_paginate
};

static const q_db_driver_t dameng_driver = {
    .name    = "dameng",
    .ops     = &dameng_ops,
    .dialect = &dameng_dialect
};

int q_db_register_dameng(void)
{
    return q_db_register(&dameng_driver);
}
