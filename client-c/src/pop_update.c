#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#endif
#endif

#include "pop_update.h"
#include "pop_cli.h"

#include <ctype.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <direct.h>
#include <process.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#ifdef __APPLE__
#include <limits.h>
#include <mach-o/dyld.h>
#endif

#define POP_UPD_PATH_MAX      1024
#define POP_UPD_URL_MAX       1024
#define POP_UPD_VER_MAX       128
#define POP_UPD_MANIFEST_MAX  (256u * 1024u)
#define POP_UPD_THROTTLE_SECS (6L * 3600L)

/* ------------------------------------------------------------------------- */
/* Self-contained SHA-256 (FIPS 180-4)                                       */
/* ------------------------------------------------------------------------- */

typedef struct sha256_ctx {
    uint32_t state[8];
    uint64_t bitlen;
    uint8_t buf[64];
    size_t buflen;
} sha256_ctx_t;

static const uint32_t k_sha256_k[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
    0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
    0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
    0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

static uint32_t sha256_rotr(uint32_t x, uint32_t n) {
    return (x >> n) | (x << (32u - n));
}

static void sha256_init(sha256_ctx_t *ctx) {
    ctx->state[0] = 0x6a09e667u;
    ctx->state[1] = 0xbb67ae85u;
    ctx->state[2] = 0x3c6ef372u;
    ctx->state[3] = 0xa54ff53au;
    ctx->state[4] = 0x510e527fu;
    ctx->state[5] = 0x9b05688cu;
    ctx->state[6] = 0x1f83d9abu;
    ctx->state[7] = 0x5be0cd19u;
    ctx->bitlen = 0;
    ctx->buflen = 0;
}

static void sha256_transform(sha256_ctx_t *ctx, const uint8_t block[64]) {
    uint32_t w[64];
    for (size_t i = 0; i < 16; i++) {
        w[i] = ((uint32_t)block[i * 4] << 24) |
               ((uint32_t)block[i * 4 + 1] << 16) |
               ((uint32_t)block[i * 4 + 2] << 8) |
               ((uint32_t)block[i * 4 + 3]);
    }
    for (size_t i = 16; i < 64; i++) {
        uint32_t s0 = sha256_rotr(w[i - 15], 7) ^ sha256_rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = sha256_rotr(w[i - 2], 17) ^ sha256_rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    uint32_t a = ctx->state[0];
    uint32_t b = ctx->state[1];
    uint32_t c = ctx->state[2];
    uint32_t d = ctx->state[3];
    uint32_t e = ctx->state[4];
    uint32_t f = ctx->state[5];
    uint32_t g = ctx->state[6];
    uint32_t h = ctx->state[7];

    for (size_t i = 0; i < 64; i++) {
        uint32_t S1 = sha256_rotr(e, 6) ^ sha256_rotr(e, 11) ^ sha256_rotr(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t temp1 = h + S1 + ch + k_sha256_k[i] + w[i];
        uint32_t S0 = sha256_rotr(a, 2) ^ sha256_rotr(a, 13) ^ sha256_rotr(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t temp2 = S0 + maj;

        h = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }

    ctx->state[0] += a;
    ctx->state[1] += b;
    ctx->state[2] += c;
    ctx->state[3] += d;
    ctx->state[4] += e;
    ctx->state[5] += f;
    ctx->state[6] += g;
    ctx->state[7] += h;
}

static void sha256_update(sha256_ctx_t *ctx, const uint8_t *data, size_t len) {
    for (size_t i = 0; i < len; i++) {
        ctx->buf[ctx->buflen++] = data[i];
        if (ctx->buflen == 64) {
            sha256_transform(ctx, ctx->buf);
            ctx->bitlen += 512u;
            ctx->buflen = 0;
        }
    }
}

static void sha256_final(sha256_ctx_t *ctx, uint8_t hash[32]) {
    ctx->bitlen += (uint64_t)ctx->buflen * 8u;
    ctx->buf[ctx->buflen++] = 0x80u;

    if (ctx->buflen > 56) {
        while (ctx->buflen < 64) {
            ctx->buf[ctx->buflen++] = 0;
        }
        sha256_transform(ctx, ctx->buf);
        ctx->buflen = 0;
    }
    while (ctx->buflen < 56) {
        ctx->buf[ctx->buflen++] = 0;
    }

    for (int i = 0; i < 8; i++) {
        ctx->buf[56 + i] = (uint8_t)((ctx->bitlen >> ((7 - i) * 8)) & 0xffu);
    }
    sha256_transform(ctx, ctx->buf);

    for (size_t i = 0; i < 8; i++) {
        hash[i * 4]     = (uint8_t)((ctx->state[i] >> 24) & 0xffu);
        hash[i * 4 + 1] = (uint8_t)((ctx->state[i] >> 16) & 0xffu);
        hash[i * 4 + 2] = (uint8_t)((ctx->state[i] >> 8) & 0xffu);
        hash[i * 4 + 3] = (uint8_t)(ctx->state[i] & 0xffu);
    }
}

static bool sha256_file_hex(const char *path, char out_hex[65]) {
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return false;
    }

    sha256_ctx_t ctx;
    sha256_init(&ctx);

    uint8_t chunk[16384];
    for (;;) {
        size_t n = fread(chunk, 1, sizeof(chunk), fp);
        if (n > 0) {
            sha256_update(&ctx, chunk, n);
        }
        if (n < sizeof(chunk)) {
            if (ferror(fp)) {
                fclose(fp);
                return false;
            }
            break;
        }
    }
    fclose(fp);

    uint8_t digest[32];
    sha256_final(&ctx, digest);

    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < 32; i++) {
        out_hex[i * 2]     = hex[(digest[i] >> 4) & 0x0fu];
        out_hex[i * 2 + 1] = hex[digest[i] & 0x0fu];
    }
    out_hex[64] = '\0';
    return true;
}

/* ------------------------------------------------------------------------- */
/* Minimal JSON parser for latest.json                                       */
/* ------------------------------------------------------------------------- */

typedef struct pop_manifest {
    char version[POP_UPD_VER_MAX];
    char url[POP_UPD_URL_MAX];
    char sha256[65];
} pop_manifest_t;

typedef struct json_cursor {
    const char *p;
    const char *end;
} json_cursor_t;

static void json_skip_ws(json_cursor_t *c) {
    while (c->p < c->end && (*c->p == ' ' || *c->p == '\t' || *c->p == '\r' || *c->p == '\n')) {
        c->p++;
    }
}

static bool json_read_string(json_cursor_t *c, char *out, size_t cap) {
    json_skip_ws(c);
    if (c->p >= c->end || *c->p != '"') {
        return false;
    }
    c->p++;

    size_t len = 0;
    while (c->p < c->end && *c->p != '"') {
        char ch = *c->p++;
        if (ch == '\\') {
            if (c->p >= c->end) {
                return false;
            }
            char esc = *c->p++;
            switch (esc) {
                case '"':  ch = '"';  break;
                case '\\': ch = '\\'; break;
                case '/':  ch = '/';  break;
                case 'b':  ch = '\b'; break;
                case 'f':  ch = '\f'; break;
                case 'n':  ch = '\n'; break;
                case 'r':  ch = '\r'; break;
                case 't':  ch = '\t'; break;
                case 'u':
                    if (c->end - c->p < 4) {
                        return false;
                    }
                    c->p += 4;
                    ch = '?';
                    break;
                default:
                    return false;
            }
        }
        if (out && cap > 0 && len + 1 < cap) {
            out[len++] = ch;
        }
    }
    if (c->p >= c->end || *c->p != '"') {
        return false;
    }
    c->p++;
    if (out && cap > 0) {
        out[len] = '\0';
    }
    return true;
}

static bool json_skip_value(json_cursor_t *c, int depth) {
    if (depth > 32) {
        return false;
    }
    json_skip_ws(c);
    if (c->p >= c->end) {
        return false;
    }
    char ch = *c->p;
    if (ch == '"') {
        return json_read_string(c, NULL, 0);
    }
    if (ch == '{') {
        c->p++;
        json_skip_ws(c);
        if (c->p < c->end && *c->p == '}') {
            c->p++;
            return true;
        }
        for (;;) {
            if (!json_read_string(c, NULL, 0)) {
                return false;
            }
            json_skip_ws(c);
            if (c->p >= c->end || *c->p != ':') {
                return false;
            }
            c->p++;
            if (!json_skip_value(c, depth + 1)) {
                return false;
            }
            json_skip_ws(c);
            if (c->p >= c->end) {
                return false;
            }
            if (*c->p == ',') {
                c->p++;
                continue;
            }
            if (*c->p == '}') {
                c->p++;
                return true;
            }
            return false;
        }
    }
    if (ch == '[') {
        c->p++;
        json_skip_ws(c);
        if (c->p < c->end && *c->p == ']') {
            c->p++;
            return true;
        }
        for (;;) {
            if (!json_skip_value(c, depth + 1)) {
                return false;
            }
            json_skip_ws(c);
            if (c->p >= c->end) {
                return false;
            }
            if (*c->p == ',') {
                c->p++;
                continue;
            }
            if (*c->p == ']') {
                c->p++;
                return true;
            }
            return false;
        }
    }
    while (c->p < c->end && *c->p != ',' && *c->p != '}' && *c->p != ']' &&
           *c->p != ' ' && *c->p != '\t' && *c->p != '\r' && *c->p != '\n') {
        c->p++;
    }
    return true;
}

static bool json_parse_target_obj(json_cursor_t *c, pop_manifest_t *out) {
    json_skip_ws(c);
    if (c->p >= c->end || *c->p != '{') {
        return false;
    }
    c->p++;
    json_skip_ws(c);
    if (c->p < c->end && *c->p == '}') {
        c->p++;
        return true;
    }
    for (;;) {
        char key[64];
        if (!json_read_string(c, key, sizeof(key))) {
            return false;
        }
        json_skip_ws(c);
        if (c->p >= c->end || *c->p != ':') {
            return false;
        }
        c->p++;
        if (strcmp(key, "url") == 0) {
            if (!json_read_string(c, out->url, sizeof(out->url))) {
                return false;
            }
        } else if (strcmp(key, "sha256") == 0) {
            if (!json_read_string(c, out->sha256, sizeof(out->sha256))) {
                return false;
            }
        } else {
            if (!json_skip_value(c, 0)) {
                return false;
            }
        }
        json_skip_ws(c);
        if (c->p >= c->end) {
            return false;
        }
        if (*c->p == ',') {
            c->p++;
            continue;
        }
        if (*c->p == '}') {
            c->p++;
            return true;
        }
        return false;
    }
}

static bool json_parse_targets_map(json_cursor_t *c, const char *platform, pop_manifest_t *out) {
    json_skip_ws(c);
    if (c->p >= c->end || *c->p != '{') {
        return false;
    }
    c->p++;
    json_skip_ws(c);
    if (c->p < c->end && *c->p == '}') {
        c->p++;
        return true;
    }
    for (;;) {
        char key[64];
        if (!json_read_string(c, key, sizeof(key))) {
            return false;
        }
        json_skip_ws(c);
        if (c->p >= c->end || *c->p != ':') {
            return false;
        }
        c->p++;
        if (strcmp(key, platform) == 0) {
            if (!json_parse_target_obj(c, out)) {
                return false;
            }
        } else {
            if (!json_skip_value(c, 0)) {
                return false;
            }
        }
        json_skip_ws(c);
        if (c->p >= c->end) {
            return false;
        }
        if (*c->p == ',') {
            c->p++;
            continue;
        }
        if (*c->p == '}') {
            c->p++;
            return true;
        }
        return false;
    }
}

static bool parse_manifest_file(const char *path, const char *platform, pop_manifest_t *out) {
    memset(out, 0, sizeof(*out));
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return false;
    }
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return false;
    }
    long sz = ftell(fp);
    if (sz <= 0 || (unsigned long)sz > POP_UPD_MANIFEST_MAX) {
        fclose(fp);
        return false;
    }
    if (fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return false;
    }
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) {
        fclose(fp);
        return false;
    }
    size_t got = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    if (got != (size_t)sz) {
        free(buf);
        return false;
    }
    buf[sz] = '\0';

    json_cursor_t cur = { buf, buf + sz };
    json_skip_ws(&cur);
    bool ok = false;
    if (cur.p < cur.end && *cur.p == '{') {
        cur.p++;
        json_skip_ws(&cur);
        if (cur.p < cur.end && *cur.p == '}') {
            cur.p++;
            ok = true;
        } else {
            for (;;) {
                char key[64];
                if (!json_read_string(&cur, key, sizeof(key))) {
                    break;
                }
                json_skip_ws(&cur);
                if (cur.p >= cur.end || *cur.p != ':') {
                    break;
                }
                cur.p++;
                if (strcmp(key, "version") == 0) {
                    if (!json_read_string(&cur, out->version, sizeof(out->version))) {
                        break;
                    }
                } else if (strcmp(key, "targets") == 0) {
                    if (!json_parse_targets_map(&cur, platform, out)) {
                        break;
                    }
                } else {
                    if (!json_skip_value(&cur, 0)) {
                        break;
                    }
                }
                json_skip_ws(&cur);
                if (cur.p >= cur.end) {
                    break;
                }
                if (*cur.p == ',') {
                    cur.p++;
                    continue;
                }
                if (*cur.p == '}') {
                    cur.p++;
                    ok = true;
                    break;
                }
                break;
            }
        }
    }
    free(buf);

    if (!ok || out->version[0] == '\0' || out->url[0] == '\0' || strlen(out->sha256) != 64) {
        return false;
    }
    for (size_t i = 0; i < 64; i++) {
        unsigned char c = (unsigned char)out->sha256[i];
        if (!isxdigit(c)) {
            return false;
        }
        out->sha256[i] = (char)tolower(c);
    }
    return true;
}

/* ------------------------------------------------------------------------- */
/* Platform helpers: URL check, subprocess, paths, temp dir, atomic swap     */
/* ------------------------------------------------------------------------- */

static bool is_safe_url(const char *url, bool allow_http) {
    if (!url || !url[0]) {
        return false;
    }
    bool scheme_ok = strncmp(url, "https://", 8) == 0 ||
                     (allow_http && strncmp(url, "http://", 7) == 0);
    if (!scheme_ok) {
        return false;
    }
    for (const char *p = url; *p; p++) {
        unsigned char ch = (unsigned char)*p;
        if (ch <= 0x20u || ch >= 0x7fu || ch == '"' || ch == '\'' || ch == '`' || ch == '\\') {
            return false;
        }
    }
    return true;
}

static int run_subprocess(const char *const *argv, bool quiet) {
#ifdef _WIN32
    char cmdline[4096];
    size_t pos = 0;
    for (size_t i = 0; argv[i] != NULL; i++) {
        if (i > 0) {
            if (pos + 1 >= sizeof(cmdline)) {
                return -1;
            }
            cmdline[pos++] = ' ';
        }
        const char *arg = argv[i];
        bool need_quote = (arg[0] == '\0');
        for (const char *p = arg; *p; p++) {
            if (*p == ' ' || *p == '\t' || *p == '"') {
                need_quote = true;
                break;
            }
        }
        if (need_quote) {
            if (pos + 1 >= sizeof(cmdline)) {
                return -1;
            }
            cmdline[pos++] = '"';
            for (const char *p = arg; *p; p++) {
                if (*p == '"') {
                    if (pos + 2 >= sizeof(cmdline)) {
                        return -1;
                    }
                    cmdline[pos++] = '\\';
                    cmdline[pos++] = '"';
                } else {
                    if (pos + 1 >= sizeof(cmdline)) {
                        return -1;
                    }
                    cmdline[pos++] = *p;
                }
            }
            if (pos + 1 >= sizeof(cmdline)) {
                return -1;
            }
            cmdline[pos++] = '"';
        } else {
            size_t alen = strlen(arg);
            if (pos + alen >= sizeof(cmdline)) {
                return -1;
            }
            memcpy(cmdline + pos, arg, alen);
            pos += alen;
        }
    }
    cmdline[pos] = '\0';

    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    ZeroMemory(&pi, sizeof(pi));
    si.cb = sizeof(si);

    HANDLE nul_handle = INVALID_HANDLE_VALUE;
    BOOL inherit = FALSE;
    if (quiet) {
        SECURITY_ATTRIBUTES sa;
        sa.nLength = sizeof(sa);
        sa.lpSecurityDescriptor = NULL;
        sa.bInheritHandle = TRUE;
        nul_handle = CreateFileA("NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (nul_handle != INVALID_HANDLE_VALUE) {
            si.dwFlags |= STARTF_USESTDHANDLES;
            si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
            si.hStdOutput = nul_handle;
            si.hStdError = nul_handle;
            inherit = TRUE;
        }
    }

    BOOL created = CreateProcessA(NULL, cmdline, NULL, NULL, inherit,
                                  CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    if (nul_handle != INVALID_HANDLE_VALUE) {
        CloseHandle(nul_handle);
    }
    if (!created) {
        return -1;
    }

    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return (int)exit_code;
#else
    pid_t pid = fork();
    if (pid < 0) {
        return -1;
    }
    if (pid == 0) {
        if (quiet) {
            int devnull = open("/dev/null", O_WRONLY);
            if (devnull >= 0) {
                (void)dup2(devnull, STDOUT_FILENO);
                (void)dup2(devnull, STDERR_FILENO);
                if (devnull > STDERR_FILENO) {
                    close(devnull);
                }
            }
        }
        execvp(argv[0], (char *const *)argv);
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            return -1;
        }
    }
    if (WIFEXITED(status)) {
        return WEXITSTATUS(status);
    }
    return -1;
#endif
}

static bool download_file(const char *url,
                          const char *dst_path,
                          const char *connect_timeout,
                          const char *max_time,
                          bool quiet) {
    const char *argv[] = {
        "curl", "-fsSL",
        "--connect-timeout", connect_timeout,
        "--max-time", max_time,
        "-o", dst_path,
        url,
        NULL
    };
    return run_subprocess(argv, quiet) == 0;
}

static bool resolve_self_exe(char *out, size_t cap) {
    if (!out || cap < 2) {
        return false;
    }
#if defined(_WIN32)
    DWORD n = GetModuleFileNameA(NULL, out, (DWORD)cap);
    return n > 0 && n < (DWORD)cap;
#elif defined(__APPLE__)
    char raw[POP_UPD_PATH_MAX];
    uint32_t sz = (uint32_t)sizeof(raw);
    if (_NSGetExecutablePath(raw, &sz) != 0) {
        return false;
    }
#ifdef PATH_MAX
    char resolved[PATH_MAX];
#else
    char resolved[POP_UPD_PATH_MAX];
#endif
    if (realpath(raw, resolved) != NULL) {
        size_t len = strlen(resolved);
        if (len < cap) {
            memcpy(out, resolved, len + 1);
            return true;
        }
    }
    size_t rlen = strlen(raw);
    if (rlen < cap) {
        memcpy(out, raw, rlen + 1);
        return true;
    }
    return false;
#elif defined(__linux__)
    ssize_t n = readlink("/proc/self/exe", out, cap - 1);
    if (n <= 0 || (size_t)n >= cap) {
        return false;
    }
    out[n] = '\0';
    return true;
#else
    (void)out;
    (void)cap;
    return false;
#endif
}

static bool make_dir_single(const char *path) {
#ifdef _WIN32
    if (_mkdir(path) == 0) {
        return true;
    }
#else
    if (mkdir(path, 0755) == 0) {
        return true;
    }
#endif
    return errno == EEXIST;
}

static bool ensure_parent_dirs(const char *file_path) {
    char tmp[POP_UPD_PATH_MAX];
    size_t len = strlen(file_path);
    if (len == 0 || len >= sizeof(tmp)) {
        return false;
    }
    memcpy(tmp, file_path, len + 1);

    /* Walk separators and create each directory component before the final filename. */
    for (size_t i = 1; i < len; i++) {
        if (tmp[i] == '/' || tmp[i] == '\\') {
            if (i == 2 && tmp[1] == ':') {
                continue;
            }
            char saved = tmp[i];
            tmp[i] = '\0';
            (void)make_dir_single(tmp);
            tmp[i] = saved;
        }
    }
    return true;
}

static bool create_temp_dir(char *out, size_t cap) {
    unsigned long pid = 0;
#ifdef _WIN32
    pid = (unsigned long)_getpid();
    char base[POP_UPD_PATH_MAX];
    DWORD n = GetTempPathA((DWORD)sizeof(base), base);
    if (n == 0 || n >= sizeof(base)) {
        return false;
    }
    while (n > 1 && (base[n - 1] == '\\' || base[n - 1] == '/')) {
        base[--n] = '\0';
    }
#else
    pid = (unsigned long)getpid();
    const char *env_tmp = getenv("TMPDIR");
    const char *base = (env_tmp && env_tmp[0]) ? env_tmp : "/tmp";
#endif
    unsigned long now = (unsigned long)time(NULL);
    for (int attempt = 0; attempt < 32; attempt++) {
        int m = snprintf(out, cap, "%s/poppytroppy-upd-%lu-%lu-%d", base, pid, now, attempt);
        if (m <= 0 || (size_t)m >= cap) {
            return false;
        }
#ifdef _WIN32
        if (_mkdir(out) == 0) {
            return true;
        }
#else
        if (mkdir(out, 0700) == 0) {
            return true;
        }
#endif
    }
    return false;
}

static void remove_tree_recursive(const char *path) {
#ifdef _WIN32
    char pattern[POP_UPD_PATH_MAX];
    int n = snprintf(pattern, sizeof(pattern), "%s\\*", path);
    if (n > 0 && (size_t)n < sizeof(pattern)) {
        WIN32_FIND_DATAA fd;
        HANDLE h = FindFirstFileA(pattern, &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) {
                    continue;
                }
                char child[POP_UPD_PATH_MAX];
                int cn = snprintf(child, sizeof(child), "%s\\%s", path, fd.cFileName);
                if (cn > 0 && (size_t)cn < sizeof(child)) {
                    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                        remove_tree_recursive(child);
                    } else {
                        DeleteFileA(child);
                    }
                }
            } while (FindNextFileA(h, &fd));
            FindClose(h);
        }
    }
    RemoveDirectoryA(path);
#else
    DIR *dir = opendir(path);
    if (!dir) {
        (void)unlink(path);
        return;
    }
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
            continue;
        }
        char child[POP_UPD_PATH_MAX];
        int cn = snprintf(child, sizeof(child), "%s/%s", path, ent->d_name);
        if (cn <= 0 || (size_t)cn >= sizeof(child)) {
            continue;
        }
        struct stat st;
        if (lstat(child, &st) == 0 && S_ISDIR(st.st_mode)) {
            remove_tree_recursive(child);
        } else {
            (void)unlink(child);
        }
    }
    closedir(dir);
    (void)rmdir(path);
#endif
}

static bool find_extracted_binary(const char *dir_path,
                                  const char *target_name,
                                  int depth,
                                  char *out_path,
                                  size_t out_cap) {
    if (depth > 3) {
        return false;
    }
#ifdef _WIN32
    char pattern[POP_UPD_PATH_MAX];
    int n = snprintf(pattern, sizeof(pattern), "%s\\*", dir_path);
    if (n <= 0 || (size_t)n >= sizeof(pattern)) {
        return false;
    }
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    bool found = false;
    do {
        if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) {
            continue;
        }
        char child[POP_UPD_PATH_MAX];
        int cn = snprintf(child, sizeof(child), "%s\\%s", dir_path, fd.cFileName);
        if (cn <= 0 || (size_t)cn >= sizeof(child)) {
            continue;
        }
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (find_extracted_binary(child, target_name, depth + 1, out_path, out_cap)) {
                found = true;
                break;
            }
        } else if (strcmp(fd.cFileName, target_name) == 0) {
            if ((size_t)cn < out_cap) {
                memcpy(out_path, child, (size_t)cn + 1);
                found = true;
                break;
            }
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return found;
#else
    DIR *dir = opendir(dir_path);
    if (!dir) {
        return false;
    }
    bool found = false;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
            continue;
        }
        char child[POP_UPD_PATH_MAX];
        int cn = snprintf(child, sizeof(child), "%s/%s", dir_path, ent->d_name);
        if (cn <= 0 || (size_t)cn >= sizeof(child)) {
            continue;
        }
        struct stat st;
        if (stat(child, &st) != 0) {
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            if (find_extracted_binary(child, target_name, depth + 1, out_path, out_cap)) {
                found = true;
                break;
            }
        } else if (S_ISREG(st.st_mode) && strcmp(ent->d_name, target_name) == 0) {
            if ((size_t)cn < out_cap) {
                memcpy(out_path, child, (size_t)cn + 1);
                found = true;
                break;
            }
        }
    }
    closedir(dir);
    return found;
#endif
}

static bool copy_file_binary(const char *src_path, const char *dst_path) {
    FILE *in = fopen(src_path, "rb");
    if (!in) {
        return false;
    }
    FILE *out = fopen(dst_path, "wb");
    if (!out) {
        fclose(in);
        return false;
    }

    uint8_t buf[32768];
    bool ok = true;
    for (;;) {
        size_t n = fread(buf, 1, sizeof(buf), in);
        if (n > 0) {
            if (fwrite(buf, 1, n, out) != n) {
                ok = false;
                break;
            }
        }
        if (n < sizeof(buf)) {
            if (ferror(in)) {
                ok = false;
            }
            break;
        }
    }
    if (fclose(out) != 0) {
        ok = false;
    }
    fclose(in);
    return ok;
}

static bool replace_self_binary(const char *new_bin_path, bool quiet) {
    char self_exe[POP_UPD_PATH_MAX];
    if (!resolve_self_exe(self_exe, sizeof(self_exe))) {
        if (!quiet) {
            fprintf(stderr, "error: failed to resolve current executable path\n");
        }
        return false;
    }

    char exe_dir[POP_UPD_PATH_MAX];
    const char *s1 = strrchr(self_exe, '/');
    const char *s2 = strrchr(self_exe, '\\');
    const char *sep = (s1 && s2) ? (s1 > s2 ? s1 : s2) : (s1 ? s1 : s2);
    if (!sep) {
        if (!quiet) {
            fprintf(stderr, "error: cannot determine executable directory for %s\n", self_exe);
        }
        return false;
    }
    size_t dlen = (size_t)(sep - self_exe);
    if (dlen == 0) {
        dlen = 1;
    }
    if (dlen >= sizeof(exe_dir)) {
        return false;
    }
    memcpy(exe_dir, self_exe, dlen);
    exe_dir[dlen] = '\0';

#ifdef _WIN32
    unsigned long pid = (unsigned long)_getpid();
    char stage_path[POP_UPD_PATH_MAX];
    char old_path[POP_UPD_PATH_MAX];
    int sn = snprintf(stage_path, sizeof(stage_path), "%s\\.poppytroppy.new.%lu.exe", exe_dir, pid);
    int on = snprintf(old_path, sizeof(old_path), "%s.old", self_exe);
    if (sn <= 0 || (size_t)sn >= sizeof(stage_path) ||
        on <= 0 || (size_t)on >= sizeof(old_path)) {
        return false;
    }

    if (!copy_file_binary(new_bin_path, stage_path)) {
        if (!quiet) {
            fprintf(stderr, "error: failed to stage update at %s\n", stage_path);
        }
        DeleteFileA(stage_path);
        return false;
    }

    DeleteFileA(old_path);
    if (!MoveFileExA(self_exe, old_path, MOVEFILE_REPLACE_EXISTING)) {
        if (!quiet) {
            fprintf(stderr, "error: failed to move current binary to %s\n", old_path);
        }
        DeleteFileA(stage_path);
        return false;
    }
    if (!MoveFileExA(stage_path, self_exe, MOVEFILE_REPLACE_EXISTING)) {
        if (!quiet) {
            fprintf(stderr, "error: failed to move staged binary into %s\n", self_exe);
        }
        (void)MoveFileExA(old_path, self_exe, MOVEFILE_REPLACE_EXISTING);
        DeleteFileA(stage_path);
        return false;
    }
    return true;
#else
    unsigned long pid = (unsigned long)getpid();
    char stage_path[POP_UPD_PATH_MAX];
    int sn = snprintf(stage_path, sizeof(stage_path), "%s/.poppytroppy.new.%lu", exe_dir, pid);
    if (sn <= 0 || (size_t)sn >= sizeof(stage_path)) {
        return false;
    }

    if (!copy_file_binary(new_bin_path, stage_path)) {
        if (!quiet) {
            fprintf(stderr, "error: failed to stage update at %s: %s\n",
                    stage_path, strerror(errno));
        }
        (void)unlink(stage_path);
        return false;
    }
    if (chmod(stage_path, 0755) != 0) {
        if (!quiet) {
            fprintf(stderr, "error: chmod 0755 failed on %s: %s\n",
                    stage_path, strerror(errno));
        }
        (void)unlink(stage_path);
        return false;
    }
    if (rename(stage_path, self_exe) != 0) {
        if (!quiet) {
            fprintf(stderr, "error: atomic rename %s -> %s failed: %s\n",
                    stage_path, self_exe, strerror(errno));
        }
        (void)unlink(stage_path);
        return false;
    }
    return true;
#endif
}

static bool perform_download_and_install(const pop_manifest_t *manifest,
                                         bool allow_http,
                                         bool quiet) {
    if (!is_safe_url(manifest->url, allow_http)) {
        if (!quiet) {
            fprintf(stderr, "error: rejected unsafe download URL: %s\n", manifest->url);
        }
        return false;
    }

    char tmpdir[POP_UPD_PATH_MAX];
    if (!create_temp_dir(tmpdir, sizeof(tmpdir))) {
        if (!quiet) {
            fprintf(stderr, "error: failed to create temporary update directory\n");
        }
        return false;
    }

    char archive_path[POP_UPD_PATH_MAX];
    char extract_dir[POP_UPD_PATH_MAX];
    bool ok = false;

#ifdef _WIN32
    const char *archive_name = "release.zip";
    const char *bin_name = "poppytroppy.exe";
#else
    const char *archive_name = "release.tar.gz";
    const char *bin_name = "poppytroppy";
#endif

    int an = snprintf(archive_path, sizeof(archive_path), "%s/%s", tmpdir, archive_name);
    int en = snprintf(extract_dir, sizeof(extract_dir), "%s/extracted", tmpdir);
    if (an <= 0 || (size_t)an >= sizeof(archive_path) ||
        en <= 0 || (size_t)en >= sizeof(extract_dir)) {
        remove_tree_recursive(tmpdir);
        return false;
    }

    if (!make_dir_single(extract_dir)) {
        remove_tree_recursive(tmpdir);
        return false;
    }

    if (!download_file(manifest->url, archive_path, "5", "60", quiet)) {
        if (!quiet) {
            fprintf(stderr, "error: failed to download update archive from %s\n", manifest->url);
        }
        remove_tree_recursive(tmpdir);
        return false;
    }

    char actual_sha[65];
    if (!sha256_file_hex(archive_path, actual_sha)) {
        if (!quiet) {
            fprintf(stderr, "error: failed to compute SHA-256 of downloaded archive\n");
        }
        remove_tree_recursive(tmpdir);
        return false;
    }

    if (strcmp(actual_sha, manifest->sha256) != 0) {
        if (!quiet) {
            fprintf(stderr, "error: SHA-256 verification failed\n  expected: %s\n  actual:   %s\n",
                    manifest->sha256, actual_sha);
        }
        remove_tree_recursive(tmpdir);
        return false;
    }

#ifdef _WIN32
    const char *tar_argv[] = { "tar", "-xf", archive_path, "-C", extract_dir, NULL };
#else
    const char *tar_argv[] = { "tar", "-xzf", archive_path, "-C", extract_dir, NULL };
#endif
    if (run_subprocess(tar_argv, quiet) != 0) {
        if (!quiet) {
            fprintf(stderr, "error: failed to extract update archive %s\n", archive_path);
        }
        remove_tree_recursive(tmpdir);
        return false;
    }

    char extracted_bin[POP_UPD_PATH_MAX];
    if (!find_extracted_binary(extract_dir, bin_name, 0, extracted_bin, sizeof(extracted_bin))) {
        if (!quiet) {
            fprintf(stderr, "error: %s not found inside downloaded archive\n", bin_name);
        }
        remove_tree_recursive(tmpdir);
        return false;
    }

    ok = replace_self_binary(extracted_bin, quiet);
    remove_tree_recursive(tmpdir);
    return ok;
}

static bool fetch_manifest(pop_manifest_t *out,
                           bool *out_allow_http,
                           const char *connect_timeout,
                           const char *max_time,
                           bool quiet) {
    const char *env_url = getenv("POPPYTROPPY_MANIFEST_URL");
    bool allow_http = (env_url && env_url[0] != '\0');
    const char *manifest_url = allow_http ? env_url : POP_UPDATE_DEFAULT_MANIFEST_URL;
    if (out_allow_http) {
        *out_allow_http = allow_http;
    }

    if (!is_safe_url(manifest_url, allow_http)) {
        if (!quiet) {
            fprintf(stderr, "error: rejected unsafe manifest URL: %s\n", manifest_url);
        }
        return false;
    }

    char tmpdir[POP_UPD_PATH_MAX];
    if (!create_temp_dir(tmpdir, sizeof(tmpdir))) {
        if (!quiet) {
            fprintf(stderr, "error: failed to create temporary directory\n");
        }
        return false;
    }

    char manifest_path[POP_UPD_PATH_MAX];
    int mn = snprintf(manifest_path, sizeof(manifest_path), "%s/latest.json", tmpdir);
    if (mn <= 0 || (size_t)mn >= sizeof(manifest_path)) {
        remove_tree_recursive(tmpdir);
        return false;
    }

    if (!download_file(manifest_url, manifest_path, connect_timeout, max_time, quiet)) {
        if (!quiet) {
            fprintf(stderr, "error: failed to fetch update manifest from %s\n", manifest_url);
        }
        remove_tree_recursive(tmpdir);
        return false;
    }

    bool parsed = parse_manifest_file(manifest_path, POP_PLATFORM, out);
    remove_tree_recursive(tmpdir);
    if (!parsed && !quiet) {
        fprintf(stderr, "error: invalid manifest or no release target for %s\n", POP_PLATFORM);
    }
    return parsed;
}

static bool get_throttle_file_path(char *out, size_t cap) {
#ifdef _WIN32
    const char *local_app = getenv("LOCALAPPDATA");
    if (!local_app || !local_app[0]) {
        return false;
    }
    int n = snprintf(out, cap, "%s\\PoppyTroppy\\last_update_check", local_app);
    return n > 0 && (size_t)n < cap;
#else
    const char *xdg = getenv("XDG_CACHE_HOME");
    if (xdg && xdg[0]) {
        int n = snprintf(out, cap, "%s/poppytroppy/last_update_check", xdg);
        return n > 0 && (size_t)n < cap;
    }
    const char *home = getenv("HOME");
    if (!home || !home[0]) {
        return false;
    }
    int n = snprintf(out, cap, "%s/.cache/poppytroppy/last_update_check", home);
    return n > 0 && (size_t)n < cap;
#endif
}

/* ------------------------------------------------------------------------- */
/* Public API                                                                */
/* ------------------------------------------------------------------------- */

void pop_update_print_version(void) {
    printf("poppytroppy %s (%s)\n", POP_VERSION, POP_PLATFORM);
}

void pop_update_cleanup_old(void) {
#ifdef _WIN32
    char self_exe[POP_UPD_PATH_MAX];
    if (!resolve_self_exe(self_exe, sizeof(self_exe))) {
        return;
    }
    char old_path[POP_UPD_PATH_MAX];
    int n = snprintf(old_path, sizeof(old_path), "%s.old", self_exe);
    if (n > 0 && (size_t)n < sizeof(old_path)) {
        (void)DeleteFileA(old_path);
    }
#endif
}

int pop_update_cmd(bool check_only, bool force) {
    pop_manifest_t manifest;
    bool allow_http = false;
    if (!fetch_manifest(&manifest, &allow_http, "5", "60", false)) {
        return 1;
    }

    printf("current: %s (%s)\n", POP_VERSION, POP_PLATFORM);
    printf("latest:  %s\n", manifest.version);

    bool same = (strcmp(manifest.version, POP_VERSION) == 0);
    if (same && !force) {
        puts("poppytroppy is already up to date.");
        return 0;
    }

    if (check_only) {
        if (!same) {
            printf("update available: %s -> %s\n", POP_VERSION, manifest.version);
        }
        return 0;
    }

    if (!perform_download_and_install(&manifest, allow_http, false)) {
        return 1;
    }

    (void)pop_cli_install_bash_completion(NULL, 0);
    printf("updated poppytroppy: %s -> %s (sha256 verified)\n", POP_VERSION, manifest.version);
    return 0;
}

void pop_update_auto_check(void) {
    if (strcmp(POP_VERSION, "dev") == 0) {
        return;
    }
    const char *disable = getenv("POPPYTROPPY_NO_AUTOUPDATE");
    if (disable && strcmp(disable, "1") == 0) {
        return;
    }

    char stamp_path[POP_UPD_PATH_MAX];
    time_t now = time(NULL);
    bool have_stamp_path = get_throttle_file_path(stamp_path, sizeof(stamp_path));
    if (have_stamp_path) {
        FILE *fp = fopen(stamp_path, "r");
        if (fp) {
            long long last_ts = 0;
            if (fscanf(fp, "%lld", &last_ts) == 1) {
                if (last_ts > 0 && (long long)now - last_ts < (long long)POP_UPD_THROTTLE_SECS) {
                    fclose(fp);
                    return;
                }
            }
            fclose(fp);
        }
        if (ensure_parent_dirs(stamp_path)) {
            FILE *wfp = fopen(stamp_path, "w");
            if (wfp) {
                fprintf(wfp, "%lld\n", (long long)now);
                fclose(wfp);
            }
        }
    }

    pop_manifest_t manifest;
    bool allow_http = false;
    if (!fetch_manifest(&manifest, &allow_http, "2", "3", true)) {
        return;
    }
    if (strcmp(manifest.version, POP_VERSION) == 0) {
        return;
    }
    if (perform_download_and_install(&manifest, allow_http, true)) {
        (void)pop_cli_install_bash_completion(NULL, 0);
        printf("poppytroppy: updated %s -> %s (restart to use new version)\n",
               POP_VERSION, manifest.version);
    }
}
