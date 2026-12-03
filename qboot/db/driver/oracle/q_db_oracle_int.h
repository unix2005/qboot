#ifndef Q_DB_ORACLE_INT_H
#define Q_DB_ORACLE_INT_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * 仅供单元测试使用的纯逻辑辅助函数，不安装到公开 include 目录。
 * 返回 Q_OK / Q_ERR_*（调用方需先包含 <q_db.h>）。
 */
int  q_db_oracle_rewrite_sql(const char *sql, size_t len, char **out,
                             int *nparams, char *err, size_t errlen);
void q_db_oracle_paginate(char *buf, size_t cap, long long offset, long long limit);

#ifdef __cplusplus
}
#endif

#endif /* Q_DB_ORACLE_INT_H */
