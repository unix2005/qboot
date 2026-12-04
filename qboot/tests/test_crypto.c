#include <q_crypto.h>

#include <stdio.h>
#include <string.h>

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg)                                                   \
    do {                                                                   \
        if (cond) { g_pass++; printf("  ok   %s\n", msg); }                \
        else { g_fail++; printf("  FAIL %s (line %d)\n", msg, __LINE__); } \
    } while (0)

int main(void)
{
    char keyhex[65] = "";
    char wronghex[65] = "";
    char enc[512] = "";
    char plain[128] = "";
    unsigned char key[Q_CRYPTO_KEY_LEN];

    printf("== qboot crypto tests ==\n\n");

    CHECK(q_crypto_keygen_hex(keyhex, sizeof(keyhex)) == 0 &&
          strlen(keyhex) == 64 &&
          q_crypto_key_load(keyhex, NULL, key) == 0,
          "keygen produces loadable 64-hex key");

    CHECK(!q_crypto_password_is_encrypted("123456") &&
          q_crypto_password_is_encrypted(Q_CRYPTO_PASSWORD_PREFIX "abc"),
          "password prefix detection");

    CHECK(q_crypto_password_encrypt("p@ss:wo?rd&", keyhex, NULL,
                                    enc, sizeof(enc)) == 0 &&
          q_crypto_password_is_encrypted(enc),
          "encrypt password with special characters");

    CHECK(q_crypto_password_decrypt(enc, keyhex, NULL,
                                    plain, sizeof(plain)) == 0 &&
          strcmp(plain, "p@ss:wo?rd&") == 0,
          "decrypt password roundtrip");

    CHECK(q_crypto_keygen_hex(wronghex, sizeof(wronghex)) == 0 &&
          q_crypto_password_decrypt(enc, wronghex, NULL,
                                    plain, sizeof(plain)) != 0,
          "wrong key cannot decrypt");

    printf("passed=%d failed=%d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
