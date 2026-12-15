#include <q_uuid.h>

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
    char a[Q_UUID_BUF_LEN] = "";
    char b[Q_UUID_BUF_LEN] = "";
    int i, dup = 0;

    printf("== qboot uuid tests ==\n\n");

    CHECK(q_uuid_v4(a) == 0 && strlen(a) == Q_UUID_STR_LEN && q_uuid_is_valid(a),
          "v4 produces valid 36-char uuid");

    CHECK(a[14] == '4', "version nibble is 4");
    CHECK(a[19] == '8' || a[19] == '9' || a[19] == 'a' || a[19] == 'b',
          "variant nibble is 8/9/a/b");

    CHECK(!q_uuid_is_valid("not-a-uuid") && !q_uuid_is_valid("") && !q_uuid_is_valid(NULL),
          "invalid strings rejected");

    for (i = 0; i < 1000; i++)
    {
        if (q_uuid_v4(b) != 0 || strcmp(a, b) == 0) { dup = 1; break; }
    }
    CHECK(!dup, "1000 generated uuids are unique");

    printf("passed=%d failed=%d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
