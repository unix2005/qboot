#include <q_crypto.h>

#include <openssl/evp.h>
#include <openssl/rand.h>

#include <stdio.h>
#include <string.h>

#define Q_CRYPTO_IV_LEN  12
#define Q_CRYPTO_TAG_LEN 16

static int crypto_hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int crypto_hex_decode(const char *hex, unsigned char *out, size_t outlen)
{
    size_t i;

    if (hex == NULL || strlen(hex) != outlen * 2) return -1;
    for (i = 0; i < outlen; i++) {
        int hi = crypto_hex_val(hex[i * 2]);
        int lo = crypto_hex_val(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) return -1;
        out[i] = (unsigned char)((hi << 4) | lo);
    }
    return 0;
}

int q_crypto_keygen_hex(char *out, size_t cap)
{
    static const char hex[] = "0123456789ABCDEF";
    unsigned char key[Q_CRYPTO_KEY_LEN];
    size_t i;

    if (out == NULL || cap < Q_CRYPTO_KEY_LEN * 2 + 1) return -1;
    if (RAND_bytes(key, Q_CRYPTO_KEY_LEN) != 1) return -1;

    for (i = 0; i < Q_CRYPTO_KEY_LEN; i++) {
        out[i * 2]     = hex[(key[i] >> 4) & 0xF];
        out[i * 2 + 1] = hex[key[i] & 0xF];
    }
    out[Q_CRYPTO_KEY_LEN * 2] = '\0';
    memset(key, 0, sizeof(key));
    return 0;
}

int q_crypto_key_load(const char *hex, const char *path,
                      unsigned char key[Q_CRYPTO_KEY_LEN])
{
    unsigned char buf[160];
    size_t n;
    FILE *fp;

    if (key == NULL) return -1;
    if (hex != NULL && *hex != '\0') return crypto_hex_decode(hex, key, Q_CRYPTO_KEY_LEN);
    if (path == NULL || *path == '\0') return -1;

    fp = fopen(path, "rb");
    if (fp == NULL) return -1;
    n = fread(buf, 1, sizeof(buf) - 1, fp);
    fclose(fp);

    if (n == Q_CRYPTO_KEY_LEN) {
        memcpy(key, buf, Q_CRYPTO_KEY_LEN);
        return 0;
    }
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) n--;
    if (n == Q_CRYPTO_KEY_LEN) {
        memcpy(key, buf, Q_CRYPTO_KEY_LEN);
        return 0;
    }
    buf[n] = '\0';
    return crypto_hex_decode((const char *)buf, key, Q_CRYPTO_KEY_LEN);
}

int q_crypto_password_is_encrypted(const char *s)
{
    size_t prefix = strlen(Q_CRYPTO_PASSWORD_PREFIX);
    return s != NULL && strncmp(s, Q_CRYPTO_PASSWORD_PREFIX, prefix) == 0;
}

static int crypto_b64_encode(const unsigned char *in, int inlen,
                             char *out, size_t cap)
{
    int n = EVP_EncodeBlock((unsigned char *)out, in, inlen);

    if (n < 0 || (size_t)n >= cap) return -1;
    out[n] = '\0';
    return 0;
}

static int crypto_b64_decode(const char *in, unsigned char *out,
                             size_t cap, size_t *outlen)
{
    size_t len = strlen(in);
    size_t pad = 0;
    int n;

    if (len == 0 || len % 4 != 0) return -1;
    if (in[len - 1] == '=') pad++;
    if (len >= 2 && in[len - 2] == '=') pad++;

    n = EVP_DecodeBlock(out, (const unsigned char *)in, (int)len);
    if (n < 0 || (size_t)n < pad || (size_t)n - pad > cap) return -1;
    *outlen = (size_t)n - pad;
    return 0;
}

int q_crypto_aes_gcm_encrypt(const unsigned char key[Q_CRYPTO_KEY_LEN],
                             const char *plain, char *out, size_t cap)
{
    unsigned char iv[Q_CRYPTO_IV_LEN];
    unsigned char blob[512];
    unsigned char *ct = blob + Q_CRYPTO_IV_LEN + Q_CRYPTO_TAG_LEN;
    EVP_CIPHER_CTX *ctx = NULL;
    size_t prefix = strlen(Q_CRYPTO_PASSWORD_PREFIX);
    size_t plainlen;
    int len = 0, ctlen = 0;

    if (key == NULL || plain == NULL || out == NULL || cap <= prefix) return -1;
    plainlen = strlen(plain);
    if (plainlen > sizeof(blob) - Q_CRYPTO_IV_LEN - Q_CRYPTO_TAG_LEN) return -1;
    if (RAND_bytes(iv, Q_CRYPTO_IV_LEN) != 1) return -1;
    ctx = EVP_CIPHER_CTX_new();
    if (ctx == NULL) return -1;

    do {
        if (EVP_EncryptInit_ex(ctx, EVP_aes_256_gcm(), NULL, NULL, NULL) != 1) break;
        if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN,
                                Q_CRYPTO_IV_LEN, NULL) != 1) break;
        if (EVP_EncryptInit_ex(ctx, NULL, NULL, key, iv) != 1) break;
        if (EVP_EncryptUpdate(ctx, ct, &len,
                              (const unsigned char *)plain, (int)plainlen) != 1) break;
        ctlen = len;
        if (EVP_EncryptFinal_ex(ctx, ct + ctlen, &len) != 1) break;
        ctlen += len;
        if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG,
                                Q_CRYPTO_TAG_LEN, blob + Q_CRYPTO_IV_LEN) != 1) break;

        memcpy(blob, iv, Q_CRYPTO_IV_LEN);
        snprintf(out, cap, "%s", Q_CRYPTO_PASSWORD_PREFIX);
        if (crypto_b64_encode(blob, Q_CRYPTO_IV_LEN + Q_CRYPTO_TAG_LEN + ctlen,
                              out + prefix, cap - prefix) != 0) {
            out[0] = '\0';
            break;
        }
        EVP_CIPHER_CTX_free(ctx);
        return 0;
    } while (0);

    EVP_CIPHER_CTX_free(ctx);
    out[0] = '\0';
    return -1;
}

int q_crypto_aes_gcm_decrypt(const unsigned char key[Q_CRYPTO_KEY_LEN],
                             const char *enc, char *out, size_t cap)
{
    unsigned char blob[512];
    size_t prefix = strlen(Q_CRYPTO_PASSWORD_PREFIX);
    size_t bloblen = 0, ctlen;
    EVP_CIPHER_CTX *ctx = NULL;
    int len = 0, plainlen = 0;

    if (key == NULL || enc == NULL || out == NULL || cap == 0) return -1;
    if (!q_crypto_password_is_encrypted(enc)) return -1;
    if (crypto_b64_decode(enc + prefix, blob, sizeof(blob), &bloblen) != 0) return -1;
    if (bloblen < Q_CRYPTO_IV_LEN + Q_CRYPTO_TAG_LEN) return -1;

    ctlen = bloblen - Q_CRYPTO_IV_LEN - Q_CRYPTO_TAG_LEN;
    if (ctlen + 1 > cap) return -1;

    ctx = EVP_CIPHER_CTX_new();
    if (ctx == NULL) return -1;

    do {
        if (EVP_DecryptInit_ex(ctx, EVP_aes_256_gcm(), NULL, NULL, NULL) != 1) break;
        if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN,
                                Q_CRYPTO_IV_LEN, NULL) != 1) break;
        if (EVP_DecryptInit_ex(ctx, NULL, NULL, key, blob) != 1) break;
        if (EVP_DecryptUpdate(ctx, (unsigned char *)out, &len,
                              blob + Q_CRYPTO_IV_LEN + Q_CRYPTO_TAG_LEN,
                              (int)ctlen) != 1) break;
        plainlen = len;
        if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG,
                                Q_CRYPTO_TAG_LEN, blob + Q_CRYPTO_IV_LEN) != 1) break;
        if (EVP_DecryptFinal_ex(ctx, (unsigned char *)out + plainlen, &len) != 1) break;
        plainlen += len;
        out[plainlen] = '\0';
        EVP_CIPHER_CTX_free(ctx);
        return 0;
    } while (0);

    EVP_CIPHER_CTX_free(ctx);
    out[0] = '\0';
    return -1;
}

int q_crypto_password_encrypt(const char *plain,
                              const char *key_hex, const char *key_file,
                              char *out, size_t cap)
{
    unsigned char key[Q_CRYPTO_KEY_LEN];
    int rc;

    if (q_crypto_key_load(key_hex, key_file, key) != 0) return -1;
    rc = q_crypto_aes_gcm_encrypt(key, plain, out, cap);
    memset(key, 0, sizeof(key));
    return rc;
}

int q_crypto_password_decrypt(const char *enc,
                              const char *key_hex, const char *key_file,
                              char *out, size_t cap)
{
    unsigned char key[Q_CRYPTO_KEY_LEN];
    int rc;

    if (q_crypto_key_load(key_hex, key_file, key) != 0) return -1;
    rc = q_crypto_aes_gcm_decrypt(key, enc, out, cap);
    memset(key, 0, sizeof(key));
    return rc;
}
