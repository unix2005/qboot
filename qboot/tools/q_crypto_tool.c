/*
 * q_crypto_tool —— qboot 加解密小工具。
 *
 * 用法：
 *   q_crypto_tool encrypt -p PASSWORD [-k | -f FILE] [--key HEX | --key-file KEYFILE]
 *   q_crypto_tool decrypt [-k | -f FILE] --key HEX | --key-file KEYFILE
 *   q_crypto_tool keygen
 *
 * -p PASSWORD  直接传入明文密码（encrypt 专用）；不传时仍从 stdin 读一行。
 * -k           把结果打印到屏幕（默认行为）。
 * -f FILE      把结果写入指定文件。
 * --key HEX / --key-file KEYFILE  使用已有密钥；不传则自动生成密钥。
 *
 * 自动生成密钥时，密钥打印到 stderr：Q_DB_PASSWORD_KEY=<64 位 hex>。
 * 结果始终是 enc:v1:... 密文（encrypt）或解密后的明文（decrypt）。
 */

#include <q_crypto.h>

#include <stdio.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

enum { Q_OUT_STDOUT = 0, Q_OUT_FILE = 1 };

static void usage(void)
{
    fprintf(stderr,
            "usage:\n"
            "  q_crypto_tool encrypt -p PASSWORD [-k | -f FILE] [--key HEX | --key-file KEYFILE]\n"
            "  q_crypto_tool decrypt [-k | -f FILE] --key HEX | --key-file KEYFILE\n"
            "  q_crypto_tool keygen\n"
            "\n"
            "  -p PASSWORD  plaintext password for encrypt\n"
            "  -k           print result to stdout (default)\n"
            "  -f FILE      write result to FILE\n"
            "  --key HEX / --key-file FILE  use existing key\n");
}

static int read_input_line(const char *prompt, char *buf, size_t cap)
{
    struct termios old, noecho;
    int interactive = isatty(STDIN_FILENO) ? 1 : 0;
    size_t n;

    if (interactive) {
        if (tcgetattr(STDIN_FILENO, &old) != 0) return -1;
        noecho = old;
        noecho.c_lflag &= (tcflag_t)~ECHO;
        if (tcsetattr(STDIN_FILENO, TCSANOW, &noecho) != 0) return -1;
        fputs(prompt, stderr);
        fflush(stderr);
    }

    if (fgets(buf, (int)cap, stdin) == NULL) {
        if (interactive) {
            fputc('\n', stderr);
            tcsetattr(STDIN_FILENO, TCSANOW, &old);
        }
        return -1;
    }

    if (interactive) {
        fputc('\n', stderr);
        tcsetattr(STDIN_FILENO, TCSANOW, &old);
    }

    n = strlen(buf);
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) buf[--n] = '\0';
    return n > 0 ? 0 : -1;
}

static int write_result(const char *result, int out_mode, const char *out_file)
{
    FILE *fp;

    if (out_mode == Q_OUT_STDOUT) {
        puts(result);
        fflush(stdout);
        return 0;
    }

    fp = fopen(out_file, "wb");
    if (fp == NULL) {
        fprintf(stderr, "cannot write result file: %s\n", out_file);
        return -1;
    }
    if (fputs(result, fp) == EOF || fputc('\n', fp) == EOF) {
        fclose(fp);
        fprintf(stderr, "write result file failed: %s\n", out_file);
        return -1;
    }
    fclose(fp);
    fprintf(stderr, "result written to %s\n", out_file);
    return 0;
}

int main(int argc, char **argv)
{
    const char *cmd;
    const char *plain_arg = NULL;
    const char *key_hex = NULL;
    const char *key_file = NULL;
    const char *out_file = NULL;
    char gen_key[65] = "";
    char input[1024];
    char out[1024];
    int out_mode = Q_OUT_STDOUT;
    int generated = 0;
    int i, rc;

    if (argc < 2) {
        usage();
        return 2;
    }
    cmd = argv[1];

    if (strcmp(cmd, "keygen") == 0) {
        if (argc != 2) {
            usage();
            return 2;
        }
        if (q_crypto_keygen_hex(out, sizeof(out)) != 0) {
            fprintf(stderr, "keygen failed\n");
            return 1;
        }
        puts(out);
        return 0;
    }

    if (strcmp(cmd, "encrypt") != 0 && strcmp(cmd, "decrypt") != 0) {
        usage();
        return 2;
    }

    for (i = 2; i < argc; i++) {
        if (strcmp(argv[i], "-p") == 0 && i + 1 < argc) {
            plain_arg = argv[++i];
        } else if (strcmp(argv[i], "-k") == 0) {
            out_mode = Q_OUT_STDOUT;
        } else if (strcmp(argv[i], "-f") == 0 && i + 1 < argc) {
            out_file = argv[++i];
            out_mode = Q_OUT_FILE;
        } else if (strcmp(argv[i], "--key") == 0 && i + 1 < argc) {
            key_hex = argv[++i];
        } else if (strcmp(argv[i], "--key-file") == 0 && i + 1 < argc) {
            key_file = argv[++i];
        } else {
            usage();
            return 2;
        }
    }

    if (strcmp(cmd, "decrypt") == 0 && plain_arg != NULL) {
        fprintf(stderr, "-p is only valid for encrypt\n");
        return 2;
    }

    if (key_hex == NULL && key_file == NULL) {
        if (strcmp(cmd, "decrypt") == 0) {
            fprintf(stderr, "decrypt requires --key HEX or --key-file FILE\n");
            return 2;
        }
        if (q_crypto_keygen_hex(gen_key, sizeof(gen_key)) != 0) {
            fprintf(stderr, "generate key failed\n");
            return 1;
        }
        key_hex = gen_key;
        generated = 1;
    }

    if (plain_arg != NULL) {
        snprintf(input, sizeof(input), "%s", plain_arg);
    } else if (read_input_line(strcmp(cmd, "encrypt") == 0 ? "password: " : "ciphertext: ",
                               input, sizeof(input)) != 0) {
        fprintf(stderr, "read input failed or empty\n");
        memset(gen_key, 0, sizeof(gen_key));
        return 1;
    }

    if (strcmp(cmd, "encrypt") == 0) {
        rc = q_crypto_password_encrypt(input, key_hex, key_file,
                                       out, sizeof(out));
    } else {
        rc = q_crypto_password_decrypt(input, key_hex, key_file,
                                       out, sizeof(out));
    }
    if (rc != 0) {
        fprintf(stderr, "%s failed (check key and input format)\n", cmd);
        memset(input, 0, sizeof(input));
        memset(out, 0, sizeof(out));
        memset(gen_key, 0, sizeof(gen_key));
        return 1;
    }

    if (write_result(out, out_mode, out_file) != 0) {
        memset(input, 0, sizeof(input));
        memset(out, 0, sizeof(out));
        memset(gen_key, 0, sizeof(gen_key));
        return 1;
    }

    if (generated) {
        fprintf(stderr,
                "generated key (save it securely, do not commit):\n"
                "Q_DB_PASSWORD_KEY=%s\n",
                gen_key);
    }

    memset(input, 0, sizeof(input));
    memset(out, 0, sizeof(out));
    memset(gen_key, 0, sizeof(gen_key));
    return 0;
}
