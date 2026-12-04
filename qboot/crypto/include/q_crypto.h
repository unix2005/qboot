#ifndef Q_CRYPTO_H
#define Q_CRYPTO_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * qboot 通用加解密模块。
 *
 * 当前实现：AES-256-GCM，密文格式 enc:v1:base64(IV || TAG || CIPHERTEXT)。
 * 所有函数成功返回 0，失败返回 -1；不输出密码/密钥到日志。
 */

#define Q_CRYPTO_KEY_LEN        32
#define Q_CRYPTO_PASSWORD_PREFIX "enc:v1:"

/* 生成 64 位 hex 密钥字符串（32 字节随机密钥）。cap 至少 65。 */
int q_crypto_keygen_hex(char *out, size_t cap);

/*
 * 从 hex 字符串或文件加载 32 字节密钥。
 * - hex 非空时优先使用，必须是 64 位 hex；
 * - path 文件内容可以是 32 字节原始密钥，也可以是 64 位 hex 文本。
 */
int q_crypto_key_load(const char *hex, const char *path,
                      unsigned char key[Q_CRYPTO_KEY_LEN]);

/* 判断字符串是否是 qboot 密码密文。 */
int q_crypto_password_is_encrypted(const char *s);

/* 使用原始 32 字节密钥加解密。 */
int q_crypto_aes_gcm_encrypt(const unsigned char key[Q_CRYPTO_KEY_LEN],
                             const char *plain, char *out, size_t cap);
int q_crypto_aes_gcm_decrypt(const unsigned char key[Q_CRYPTO_KEY_LEN],
                             const char *enc, char *out, size_t cap);

/*
 * 高层封装：自动加载密钥并加解密密码。
 * key_hex/key_file 至少给一个；两者都给时 key_hex 优先。
 */
int q_crypto_password_encrypt(const char *plain,
                              const char *key_hex, const char *key_file,
                              char *out, size_t cap);
int q_crypto_password_decrypt(const char *enc,
                              const char *key_hex, const char *key_file,
                              char *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* Q_CRYPTO_H */
