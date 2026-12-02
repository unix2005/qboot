#include <q/db.h>

#include "q_db_dameng_int.h"

#include <stdio.h>
#include <string.h>

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg)                                                   \
    do {                                                                   \
        if (cond) { g_pass++; printf("  ok   %s\n", msg); }                \
        else { g_fail++; printf("  FAIL %s (line %d)\n", msg, __LINE__); } \
    } while (0)

static void test_params(void)
{
    printf("[params]\n");
    CHECK(q_db_dameng_count_params("SELECT * FROM t WHERE a=? AND b='x?y' -- ?\n AND c=?",
                                   strlen("SELECT * FROM t WHERE a=? AND b='x?y' -- ?\n AND c=?")) == 2,
          "count skips strings and line comments");
    CHECK(q_db_dameng_count_params("SELECT \"a?b\", ? FROM t /* ? */ WHERE x=?",
                                   strlen("SELECT \"a?b\", ? FROM t /* ? */ WHERE x=?")) == 2,
          "count skips quoted identifiers and block comments");
    CHECK(q_db_dameng_count_params("SELECT 'it''s ?' FROM t WHERE x=?",
                                   strlen("SELECT 'it''s ?' FROM t WHERE x=?")) == 1,
          "count handles escaped quotes");
    CHECK(q_db_dameng_count_params("SELECT 'unterminated", 19) == -1,
          "reject unterminated string literal");
    printf("\n");
}

static void test_dialect(void)
{
    printf("[dialect]\n");
    char buf[128] = "";

    q_db_dameng_paginate(buf, sizeof(buf), 20, 10);
    CHECK(strcmp(buf, " LIMIT 20,10") == 0, "LIMIT offset,count pagination");

    q_db_dameng_paginate(buf, sizeof(buf), 0, 5);
    CHECK(strcmp(buf, " LIMIT 0,5") == 0, "zero offset pagination");

    q_db_dameng_paginate(buf, sizeof(buf), 10, 0);
    CHECK(buf[0] == '\0', "empty pagination for non-positive limit");
    printf("\n");
}

static void test_register(void)
{
    printf("[register]\n");
    int rc = q_db_register_dameng();
    CHECK(rc == Q_OK || rc == Q_ERR_EXIST, "register dameng driver");

    const q_db_driver_t *d = q_db_find("dameng");
    CHECK(d != NULL, "find dameng driver");
    if (d != NULL) {
        CHECK(d->ops != NULL && d->ops->tx_begin != NULL,
              "dameng driver provides tx_begin callback");
        CHECK(d->dialect != NULL && strcmp(d->dialect->name, "dameng") == 0,
              "dameng dialect name");
        CHECK(d->dialect != NULL && d->dialect->placeholder == '?',
              "dameng uses ? placeholders");
        CHECK(d->dialect != NULL && d->dialect->support_returning == 1,
              "dameng dialect supports RETURNING");
    }
    printf("\n");
}

int main(void)
{
    printf("== qboot dameng driver tests ==\n\n");
    test_params();
    test_dialect();
    test_register();
    printf("passed=%d failed=%d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
