#include <q_uuid.h>

#include <stdio.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/types.h>
#include <unistd.h>
#endif

static int uuid_random_bytes(unsigned char b[16])
{
    FILE *fp = fopen("/dev/urandom", "rb");
    size_t n;

    if (fp == NULL) return -1;
    n = fread(b, 1, 16, fp);
    fclose(fp);
    return n == 16 ? 0 : -1;
}

/* /dev/urandom 不可用时的回退源：时间 + pid + 静态计数器，重复调用会变化。 */
static void uuid_fallback_bytes(unsigned char b[16])
{
    static unsigned int counter = 0;
    unsigned long long seed;
    int i;

#ifdef _WIN32
    seed = (unsigned long long)GetTickCount64();
    seed ^= (unsigned long long)GetCurrentProcessId() << 32;
#else
    seed = (unsigned long long)time(NULL);
    seed ^= (unsigned long long)getpid() << 32;
#endif
    seed ^= (unsigned long long)counter++ * 0x9E3779B97F4A7C15ULL;

    for (i = 0; i < 16; i++)
    {
        seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
        b[i] = (unsigned char)(seed >> 33);
    }
}

int q_uuid_v4(char out[Q_UUID_BUF_LEN])
{
    static const char hex[] = "0123456789abcdef";
    unsigned char b[16];
    char tmp[Q_UUID_BUF_LEN];
    int i, j;

    if (out == NULL) return -1;

    if (uuid_random_bytes(b) != 0)
        uuid_fallback_bytes(b);

    b[6] = (unsigned char)((b[6] & 0x0f) | 0x40);   /* version 4 */
    b[8] = (unsigned char)((b[8] & 0x3f) | 0x80);   /* variant RFC4122 */

    j = 0;
    for (i = 0; i < 16; i++)
    {
        if (i == 4 || i == 6 || i == 8 || i == 10)
            tmp[j++] = '-';
        tmp[j++] = hex[(b[i] >> 4) & 0xF];
        tmp[j++] = hex[b[i] & 0xF];
    }
    tmp[j] = '\0';
    memcpy(out, tmp, sizeof(tmp));
    return 0;
}

int q_uuid_is_valid(const char *s)
{
    int i;

    if (s == NULL || strlen(s) != Q_UUID_STR_LEN) return 0;
    for (i = 0; i < Q_UUID_STR_LEN; i++)
    {
        if (i == 8 || i == 13 || i == 18 || i == 23)
        {
            if (s[i] != '-') return 0;
        }
        else
        {
            char c = s[i];
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
                  (c >= 'A' && c <= 'F')))
                return 0;
        }
    }
    return 1;
}
