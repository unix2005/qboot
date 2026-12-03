#!/usr/bin/env bash
#
# 可选真库冒烟：用 qboot 的 Oracle(ODPI-C) 驱动跑一遍连接、建表、
# 预处理插入、查询、提交与回滚。默认不纳入 test_all.sh。
#
# 前置：
#   1) 安装 ODPI-C 与 Oracle Instant Client，并能被动态链接器找到
#   2) 用 ./scripts/build.sh 构建出 libq_db_oracle.a
#
# 跑：
#   QBOOT_ORACLE_DSN='oracle://user:pass@127.0.0.1:1521/ORCLPDB1' \
#     ./scripts/smoke_oracle.sh
#
# 可选：ODPI_ROOT=/opt/odpi 指定 ODPI-C 头/库位置。
#
set -euo pipefail
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/common.sh"

arg_init "用真实 Oracle 跑 qboot 驱动冒烟"
arg_str  "build-dir" "build" "构建目录"
arg_bool "build"     0      "跑之前先编译"
arg_help "$@"
arg_parse "$@"

BDIR="$QBOOT_ROOT/$(arg_get build-dir)"
DSN="${QBOOT_ORACLE_DSN:-}"
ODPI_ROOT="${ODPI_ROOT:-}"

[ -n "$DSN" ] || die "请设置 QBOOT_ORACLE_DSN" \
    "QBOOT_ORACLE_DSN='oracle://user:pass@127.0.0.1:1521/ORCLPDB1' $0"
case "$DSN" in
    oracle://*) ;;
    *) die "QBOOT_ORACLE_DSN 必须以 oracle:// 开头" ;;
esac

step "构建产物检查"
if [ "$(arg_get build)" = "1" ] || [ ! -d "$BDIR" ]; then
    cmake -S "$QBOOT_ROOT" -B "$BDIR" >/dev/null
    cmake --build "$BDIR" -j"$NPROC" 2>&1 | tail -5
fi
[ -f "$BDIR/lib/libq_db_oracle.a" ] || die \
    "找不到 $BDIR/lib/libq_db_oracle.a" \
    "确认 ODPI-C 已安装，然后重新 cmake 配置构建" \
    "可设置 ODPI_ROOT=/path/to/odpi 后重编"
ok "libq_db_oracle.a 已就绪"

TMPDIR_SMOKE="$(mktemp -d)"
trap 'rm -rf "$TMPDIR_SMOKE"' EXIT

cat > "$TMPDIR_SMOKE/smoke.c" <<'EOF'
#include <q_db.h>

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#define FAIL(msg, err) do {                                                \
    fprintf(stderr, "smoke failed: %s (%s)\n", (msg), (err)[0] ? (err) : "no detail"); \
    goto done;                                                             \
} while (0)

int main(int argc, char **argv)
{
    char       err[256] = "";
    q_dbp_t   *pool = NULL;
    q_conn_t  *conn = NULL;
    q_stmt_t  *stmt = NULL;
    q_result_t *res = NULL;
    int        rc = 1;

    if (argc != 2) {
        fprintf(stderr, "usage: %s oracle://user:pass@host:port/service\n", argv[0]);
        return 2;
    }

    q_db_register_oracle();
    pool = q_dbp_new(argv[1], 2, 60, 1);
    if (pool == NULL) {
        fprintf(stderr, "smoke failed: q_dbp_new\n");
        return 1;
    }
    conn = q_dbp_get(pool, err, sizeof(err));
    if (conn == NULL) FAIL("connect", err);

    q_conn_exec(conn, "DROP TABLE qboot_odpi_smoke PURGE", NULL, NULL, err, sizeof(err));
    err[0] = '\0';
    if (q_conn_exec(conn,
                    "CREATE TABLE qboot_odpi_smoke (id NUMBER PRIMARY KEY, name VARCHAR2(64))",
                    NULL, NULL, err, sizeof(err)) != Q_OK) FAIL("create table", err);

    if (q_conn_exec(conn, "DELETE FROM qboot_odpi_smoke", NULL, NULL,
                    err, sizeof(err)) != Q_OK) FAIL("delete before insert", err);

    int nparams = 0;
    if (q_conn_prepare(conn,
                       "INSERT INTO qboot_odpi_smoke(id, name) VALUES (?, ?)",
                       &stmt, &nparams, err, sizeof(err)) != Q_OK) FAIL("prepare", err);
    if (nparams != 2) FAIL("bind parameter count", err);

    q_value_t params[2] = { q_val_int(1), q_val_str("oracle-odpi") };
    if (q_stmt_bind(stmt, params, 2, err, sizeof(err)) != Q_OK) FAIL("bind", err);

    uint64_t affected = 0;
    if (q_stmt_exec(stmt, NULL, &affected, NULL, err, sizeof(err)) != Q_OK) FAIL("insert", err);
    q_stmt_close(stmt);
    stmt = NULL;

    if (q_conn_exec(conn, "COMMIT", NULL, NULL, err, sizeof(err)) != Q_OK) FAIL("commit", err);

    if (q_conn_query(conn, "SELECT id, name FROM qboot_odpi_smoke WHERE id = 1",
                     &res, err, sizeof(err)) != Q_OK) FAIL("query", err);

    int rows = 0;
    int next;
    while ((next = q_result_next(res)) == 1) {
        int64_t id = q_val_as_int(&res->row[0]);
        const char *name = q_val_as_str(&res->row[1]);
        if (id != 1 || strcmp(name, "oracle-odpi") != 0) FAIL("row content", err);
        rows++;
    }
    if (next < 0) FAIL("fetch", err);
    if (rows != 1) FAIL("expected exactly one row", err);
    q_result_free(res);
    res = NULL;

    if (q_conn_exec(conn, "DELETE FROM qboot_odpi_smoke WHERE id = 1",
                    NULL, NULL, err, sizeof(err)) != Q_OK) FAIL("delete", err);
    if (q_conn_exec(conn, "ROLLBACK", NULL, NULL, err, sizeof(err)) != Q_OK) FAIL("rollback", err);

    printf("oracle smoke passed: affected=%" PRIu64 " rows=%d\n", affected, rows);
    rc = 0;

done:
    if (res)  q_result_free(res);
    if (stmt) q_stmt_close(stmt);
    if (conn) q_dbp_put(conn);
    if (pool) q_dbp_free(pool);
    return rc;
}
EOF

step "编译冒烟程序"
INCS="-I$QBOOT_ROOT/qboot/db/include -I$QBOOT_ROOT/qboot/core/include -I$QBOOT_ROOT/qboot/log/include"
LIBDIR=""
if [ -n "$ODPI_ROOT" ]; then
    INCS="$INCS -I$ODPI_ROOT/include"
    LIBDIR="-L$ODPI_ROOT/lib"
fi
# shellcheck disable=SC2086
need cc "安装 C 编译器"
# shellcheck disable=SC2086
cc -std=c11 $INCS "$TMPDIR_SMOKE/smoke.c" \
    "$BDIR/lib/libq_db_oracle.a" "$BDIR/lib/libq_db.a" \
    "$BDIR/lib/libq_log.a" "$BDIR/lib/libq_core.a" \
    $LIBDIR -lodpic -lpthread -lm -ldl \
    -o "$TMPDIR_SMOKE/smoke" \
    || die "编译冒烟程序失败" "检查 ODPI_ROOT 与构建库顺序"

step "连接 Oracle 并执行冒烟 SQL"
log "dsn = $DSN"
"$TMPDIR_SMOKE/smoke" "$DSN" || die "Oracle 冒烟失败" \
    "检查 DSN、用户权限与 Oracle Instant Client 动态库路径"
ok "Oracle 驱动真库冒烟通过"
