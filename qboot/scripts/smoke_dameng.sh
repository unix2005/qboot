#!/usr/bin/env bash
#
# 可选真库冒烟：用 qboot 的达梦(DM DPI) 驱动跑一遍连接、建表、
# 预处理插入、查询、提交与回滚。默认不纳入 test_all.sh。
#
# 前置：
#   1) 安装达梦客户端，设置 DM_HOME
#   2) 保证 $DM_HOME/bin/libdmdpi.so 可被动态链接器找到
#   3) 用 ./scripts/build.sh 构建出 libq_db_dameng.a
#
# 跑：
#   QBOOT_DAMENG_DSN='dameng://SYSDBA:password@127.0.0.1:5236/DBNAME' \
#     ./scripts/smoke_dameng.sh
#
set -euo pipefail
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/common.sh"

arg_init "用真实达梦数据库跑 qboot 驱动冒烟"
arg_str  "build-dir" "build" "构建目录"
arg_bool "build"     0      "跑之前先编译"
arg_help "$@"
arg_parse "$@"

BDIR="$QBOOT_ROOT/$(arg_get build-dir)"
DSN="${QBOOT_DAMENG_DSN:-}"
DM_HOME="${DM_HOME:-}"

[ -n "$DSN" ] || die "请设置 QBOOT_DAMENG_DSN" \
    "QBOOT_DAMENG_DSN='dameng://SYSDBA:password@127.0.0.1:5236/DBNAME' $0"
case "$DSN" in
    dameng://*) ;;
    *) die "QBOOT_DAMENG_DSN 必须以 dameng:// 开头" ;;
esac

step "构建产物检查"
if [ "$(arg_get build)" = "1" ] || [ ! -d "$BDIR" ]; then
    cmake -S "$QBOOT_ROOT" -B "$BDIR" >/dev/null
    cmake --build "$BDIR" -j"$NPROC" 2>&1 | tail -5
fi
[ -f "$BDIR/lib/libq_db_dameng.a" ] || die \
    "找不到 $BDIR/lib/libq_db_dameng.a" \
    "确认 DM_HOME 已设置并能找到 DPI.h / libdmdpi，然后重新 cmake 配置构建"
ok "libq_db_dameng.a 已就绪"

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
    char        err[256] = "";
    q_dbp_t    *pool = NULL;
    q_conn_t   *conn = NULL;
    q_stmt_t   *stmt = NULL;
    q_result_t *res = NULL;
    int         rc = 1;

    if (argc != 2) {
        fprintf(stderr, "usage: %s dameng://user:pass@host:port/schema\n", argv[0]);
        return 2;
    }

    q_db_register_dameng();
    pool = q_dbp_new(argv[1], 2, 60, 1);
    if (pool == NULL) {
        fprintf(stderr, "smoke failed: q_dbp_new\n");
        return 1;
    }
    conn = q_dbp_get(pool, err, sizeof(err));
    if (conn == NULL) FAIL("connect", err);

    q_conn_exec(conn, "DROP TABLE qboot_dm_smoke", NULL, NULL, err, sizeof(err));
    err[0] = '\0';
    if (q_conn_exec(conn,
                    "CREATE TABLE qboot_dm_smoke (id INT PRIMARY KEY, name VARCHAR(64))",
                    NULL, NULL, err, sizeof(err)) != Q_OK) FAIL("create table", err);

    if (q_conn_exec(conn, "DELETE FROM qboot_dm_smoke", NULL, NULL,
                    err, sizeof(err)) != Q_OK) FAIL("delete before insert", err);

    int nparams = 0;
    if (q_conn_prepare(conn,
                       "INSERT INTO qboot_dm_smoke(id, name) VALUES (?, ?)",
                       &stmt, &nparams, err, sizeof(err)) != Q_OK) FAIL("prepare", err);
    if (nparams != 2) FAIL("bind parameter count", err);

    q_value_t params[2] = { q_val_int(1), q_val_str("dameng-dpi") };
    if (q_stmt_bind(stmt, params, 2, err, sizeof(err)) != Q_OK) FAIL("bind", err);

    uint64_t affected = 0;
    if (q_stmt_exec(stmt, NULL, &affected, NULL, err, sizeof(err)) != Q_OK) FAIL("insert", err);
    q_stmt_close(stmt);
    stmt = NULL;

    if (q_conn_exec(conn, "COMMIT", NULL, NULL, err, sizeof(err)) != Q_OK) FAIL("commit", err);

    if (q_conn_query(conn, "SELECT id, name FROM qboot_dm_smoke WHERE id = 1",
                     &res, err, sizeof(err)) != Q_OK) FAIL("query", err);

    int rows = 0;
    int next;
    while ((next = q_result_next(res)) == 1) {
        int64_t id = q_val_as_int(&res->row[0]);
        const char *name = q_val_as_str(&res->row[1]);
        if (id != 1 || strcmp(name, "dameng-dpi") != 0) FAIL("row content", err);
        rows++;
    }
    if (next < 0) FAIL("fetch", err);
    if (rows != 1) FAIL("expected exactly one row", err);
    q_result_free(res);
    res = NULL;

    if (q_conn_exec(conn, "DELETE FROM qboot_dm_smoke WHERE id = 1",
                    NULL, NULL, err, sizeof(err)) != Q_OK) FAIL("delete", err);
    if (q_conn_exec(conn, "ROLLBACK", NULL, NULL, err, sizeof(err)) != Q_OK) FAIL("rollback", err);

    printf("dameng smoke passed: affected=%" PRIu64 " rows=%d\n", affected, rows);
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
if [ -n "$DM_HOME" ]; then
    INCS="$INCS -I$DM_HOME/include"
    LIBDIR="-L$DM_HOME/bin"
fi
need cc "安装 C 编译器"
# shellcheck disable=SC2086
cc -std=c11 -DDM64 $INCS "$TMPDIR_SMOKE/smoke.c" \
    "$BDIR/lib/libq_db_dameng.a" "$BDIR/lib/libq_db.a" \
    "$BDIR/lib/libq_log.a" "$BDIR/lib/libq_core.a" \
    $LIBDIR -ldmdpi -lpthread -lm -ldl \
    -o "$TMPDIR_SMOKE/smoke" \
    || die "编译冒烟程序失败" "检查 DM_HOME 与构建库顺序"

step "连接达梦并执行冒烟 SQL"
log "dsn = $DSN"
"$TMPDIR_SMOKE/smoke" "$DSN" || die "达梦冒烟失败" \
    "检查 DSN、用户权限与 DM_HOME/bin 动态库路径"
ok "达梦驱动真库冒烟通过"
