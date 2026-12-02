#ifndef Q_DB_DAMENG_INT_H
#define Q_DB_DAMENG_INT_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 仅供单元测试使用的纯逻辑辅助函数，不安装到公开 include 目录。 */
int  q_db_dameng_count_params(const char *sql, size_t len);
void q_db_dameng_paginate(char *buf, size_t cap, long long offset, long long limit);

#ifdef __cplusplus
}
#endif

#endif /* Q_DB_DAMENG_INT_H */
