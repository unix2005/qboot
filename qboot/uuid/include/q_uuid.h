#ifndef Q_UUID_H
#define Q_UUID_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * qboot 通用 UUID 模块。
 *
 * 生成 RFC4122 version 4 UUID，标准 36 字符格式（含 4 个连字符）+ '\0'：
 *   xxxxxxxx-xxxx-4xxx-yxxx-xxxxxxxxxxxx
 * 其中 y 的高两位固定为 10（variant RFC4122）。
 *
 * 所有函数成功返回 0，失败返回 -1；out 至少 37 字节。
 */

#define Q_UUID_STR_LEN 36   /* 不含结尾 '\0' */
#define Q_UUID_BUF_LEN 37   /* 36 字符 + '\0' */

/*
 * 生成一个 UUID v4 字符串。
 * 优先读取 /dev/urandom 获取 16 字节随机源；不可用时回退到
 * "时间 + 进程ID + 静态计数器" 的伪随机源（格式合法，但不保证密码学随机）。
 */
int q_uuid_v4(char out[Q_UUID_BUF_LEN]);

/* 校验字符串是否为标准 36 字符 UUID（只校验格式，不校验版本位）。 */
int q_uuid_is_valid(const char *s);

#ifdef __cplusplus
}
#endif

#endif /* Q_UUID_H */
