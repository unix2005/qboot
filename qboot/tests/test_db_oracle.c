#include <q/db.h>

#include "q_db_oracle_int.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg)                                                   \
    do {                                                                   \
        if (cond) { g_pass++; printf("  ok   %s\n", msg); }                \
        else { g_fail++; printf("  FAIL %s (line %d)\n", msg, __LINE__); } \
    } while (0)

static int rewrite_eq(const char *sql, const char *expect, int expect_nparams)
{
    char    err[256] = "";
    char   *out = NULL;
    int     nparams = -1;
    int     rc = q_db_oracle_rewrite_sql(sql, strlen(sql), &out, &nparams,
                                         err, sizeof(err));
    int     ok = (rc == Q_OK && out != NULL && nparams == expect_nparams &&
                  strcmp(out, expect) == 0);
    if (!ok) {
        printf("       rc=%d nparams=%d out=[%s] err=[%s]\n",
               rc, nparams, out ? out : "(null)", err);
    }
    free(out);
    return ok;
}

static void test_rewrite(void)
{
    printf("[rewrite]\n");

    CHECK(rewrite_eq("SELECT * FROM t WHERE a=? AND b='x?y' -- ?\n AND c=?",
                     "SELECT * FROM t WHERE a=:1 AND b='x?y' -- ?\n AND c=:2", 2),
          "rewrite skips strings and line comments");
    CHECK(rewrite_eq("SELECT \"a?b\", ? FROM t /* ? */ WHERE x=?",
                     "SELECT \"a?b\", :1 FROM t /* ? */ WHERE x=:2", 2),
          "rewrite skips quoted identifiers and block comments");
    CHECK(rewrite_eq("SELECT 'it''s ?' FROM t WHERE x=?",
                     "SELECT 'it''s ?' FROM t WHERE x=:1", 1),
          "rewrite handles escaped quotes");
    CHECK(rewrite_eq("SELECT * FROM t WHERE id=:2",
                     "SELECT * FROM t WHERE id=:2", 2),
          "rewrite counts numeric Oracle placeholders");

    char err[256] = "";
    char *out = NULL;
    int   nparams = 0;
    const char *mixed = "SELECT ? FROM t WHERE x=:name";
    int   rc = q_db_oracle_rewrite_sql(mixed, strlen(mixed),
                                       &out, &nparams, err, sizeof(err));
    CHECK(rc == Q_ERR_INVAL && strstr(err, "cannot mix") != NULL,
          "reject mixed ? and :name placeholders");
    free(out);

    const char *unterminated = "SELECT 'unterminated";
    rc = q_db_oracle_rewrite_sql(unterminated, strlen(unterminated),
                                 &out, &nparams, err, sizeof(err));
    CHECK(rc == Q_ERR_INVAL && strstr(err, "unterminated string") != NULL,
          "reject unterminated string literal");
    free(out);
    printf("\n");
}

static void test_dialect(void)
{
    printf("[dialect]\n");
    char buf[128] = "";

    q_db_oracle_paginate(buf, sizeof(buf), 20, 10);
    CHECK(strcmp(buf, " OFFSET 20 ROWS FETCH NEXT 10 ROWS ONLY") == 0,
          "OFFSET/FETCH pagination");

    q_db_oracle_paginate(buf, sizeof(buf), 0, 5);
    CHECK(strcmp(buf, " OFFSET 0 ROWS FETCH NEXT 5 ROWS ONLY") == 0,
          "zero offset pagination");

    q_db_oracle_paginate(buf, sizeof(buf), 10, 0);
    CHECK(buf[0] == '\0', "empty pagination for non-positive limit");
    printf("\n");
}

static void test_register(void)
{
    printf("[register]\n");
    int rc = q_db_register_oracle();
    CHECK(rc == Q_OK || rc == Q_ERR_EXIST, "register oracle driver");

    const q_db_driver_t *d = q_db_find("oracle");
    CHECK(d != NULL, "find oracle driver");
    if (d != NULL) {
        CHECK(d->ops != NULL && d->ops->tx_begin != NULL,
              "oracle driver provides tx_begin callback");
        CHECK(d->dialect != NULL && strcmp(d->dialect->name, "oracle") == 0,
              "oracle dialect name");
        CHECK(d->dialect != NULL && d->dialect->placeholder == ':',
              "oracle dialect placeholder");
        CHECK(d->dialect != NULL && d->dialect->support_returning == 1,
              "oracle dialect supports RETURNING");
    }
    printf("\n");
}

int main(void)
{
    printf("== qboot oracle driver tests ==\n\n");
    test_rewrite();
    test_dialect();
    test_register();
    printf("passed=%d failed=%d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
