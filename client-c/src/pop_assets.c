#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif

#include "pop_assets.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <direct.h>
#include <process.h>
#else
#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#define POP_ASSET_PATH_MAX    1024
#define POP_ASSET_URL_MAX     1536
#define POP_ASSET_NEG_MAX     512
#define POP_ASSET_NEG_KEY_MAX 256

static char g_neg_cache[POP_ASSET_NEG_MAX][POP_ASSET_NEG_KEY_MAX];
static size_t g_neg_count = 0;
static size_t g_neg_next = 0;

static bool is_sep(char c) {
    return c == '/' || c == '\\';
}

static bool file_is_nonempty(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0;
}

static bool make_dir_single(const char *path) {
    if (!path || !path[0]) {
        return false;
    }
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

static bool mkdir_p(const char *dir_path) {
    char tmp[POP_ASSET_PATH_MAX];
    size_t len = strlen(dir_path);
    if (len == 0 || len >= sizeof(tmp)) {
        return false;
    }
    memcpy(tmp, dir_path, len + 1);

    while (len > 1 && is_sep(tmp[len - 1])) {
        if (len == 3 && tmp[1] == ':') {
            break;
        }
        tmp[--len] = '\0';
    }

    for (size_t i = 1; i < len; i++) {
        if (is_sep(tmp[i])) {
            if (i == 2 && tmp[1] == ':') {
                continue;
            }
            char saved = tmp[i];
            tmp[i] = '\0';
            (void)make_dir_single(tmp);
            tmp[i] = saved;
        }
    }
    return make_dir_single(tmp);
}

static bool ensure_parent_dirs(const char *file_path) {
    char tmp[POP_ASSET_PATH_MAX];
    size_t len = strlen(file_path);
    if (len == 0 || len >= sizeof(tmp)) {
        return false;
    }
    memcpy(tmp, file_path, len + 1);

    for (size_t i = 1; i < len; i++) {
        if (is_sep(tmp[i])) {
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

static bool neg_cache_contains(const char *key) {
    for (size_t i = 0; i < g_neg_count; i++) {
        if (strcmp(g_neg_cache[i], key) == 0) {
            return true;
        }
    }
    return false;
}

static void neg_cache_add(const char *key) {
    if (!key || !key[0] || neg_cache_contains(key)) {
        return;
    }
    size_t len = strlen(key);
    if (len >= POP_ASSET_NEG_KEY_MAX) {
        return;
    }
    size_t idx = (g_neg_count < POP_ASSET_NEG_MAX) ? g_neg_count++ : g_neg_next;
    g_neg_next = (idx + 1) % POP_ASSET_NEG_MAX;
    memcpy(g_neg_cache[idx], key, len + 1);
}

static bool normalize_rel_path(const char *rel_path, char *out, size_t cap) {
    if (!rel_path || !out || cap < 2) {
        return false;
    }
    while (is_sep(*rel_path)) {
        rel_path++;
    }
    if (!rel_path[0]) {
        return false;
    }

    size_t pos = 0;
    const char *p = rel_path;
    while (*p) {
        char ch = (*p == '\\') ? '/' : *p;
        if (ch == '/' && pos > 0 && out[pos - 1] == '/') {
            p++;
            continue;
        }
        if ((unsigned char)ch < 0x20u || (unsigned char)ch == 0x7fu) {
            return false;
        }
        if (pos + 1 >= cap) {
            return false;
        }
        out[pos++] = ch;
        p++;
    }
    while (pos > 0 && out[pos - 1] == '/') {
        pos--;
    }
    if (pos == 0) {
        return false;
    }
    out[pos] = '\0';

    /* Reject path traversal segments so cache writes stay under assets_dir. */
    const char *seg = out;
    while (*seg) {
        const char *slash = strchr(seg, '/');
        size_t slen = slash ? (size_t)(slash - seg) : strlen(seg);
        if (slen == 2 && seg[0] == '.' && seg[1] == '.') {
            return false;
        }
        if (!slash) {
            break;
        }
        seg = slash + 1;
    }
    return true;
}

static int run_curl_download(const char *url, const char *dst_path) {
    const char *argv[] = {
        "curl", "-fsSL",
        "--connect-timeout", "5",
        "--max-time", "30",
        "-o", dst_path,
        url,
        NULL
    };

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

    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = TRUE;
    HANDLE nul_handle = CreateFileA("NUL", GENERIC_WRITE,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE,
                                    &sa, OPEN_EXISTING,
                                    FILE_ATTRIBUTE_NORMAL, NULL);
    BOOL inherit = FALSE;
    if (nul_handle != INVALID_HANDLE_VALUE) {
        si.dwFlags |= STARTF_USESTDHANDLES;
        si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
        si.hStdOutput = nul_handle;
        si.hStdError = nul_handle;
        inherit = TRUE;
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
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            (void)dup2(devnull, STDOUT_FILENO);
            (void)dup2(devnull, STDERR_FILENO);
            if (devnull > STDERR_FILENO) {
                close(devnull);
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

static void remove_file_quiet(const char *path) {
#ifdef _WIN32
    (void)DeleteFileA(path);
#else
    (void)unlink(path);
#endif
}

static bool atomic_replace_file(const char *src_path, const char *dst_path) {
#ifdef _WIN32
    return MoveFileExA(src_path, dst_path, MOVEFILE_REPLACE_EXISTING) != 0;
#else
    return rename(src_path, dst_path) == 0;
#endif
}

static bool try_fetch_from_base(const char *base_url,
                                const char *norm_rel,
                                const char *tmp_path) {
    size_t blen = strlen(base_url);
    while (blen > 0 && base_url[blen - 1] == '/') {
        blen--;
    }
    if (blen == 0) {
        return false;
    }
    char url[POP_ASSET_URL_MAX];
    int n = snprintf(url, sizeof(url), "%.*s/%s", (int)blen, base_url, norm_rel);
    if (n <= 0 || (size_t)n >= sizeof(url)) {
        return false;
    }
    remove_file_quiet(tmp_path);
    int rc = run_curl_download(url, tmp_path);
    if (rc == 0 && file_is_nonempty(tmp_path)) {
        return true;
    }
    remove_file_quiet(tmp_path);
    return false;
}

const char *pop_assets_default_cache_dir(char *buf, size_t cap) {
    if (!buf || cap < 2) {
        return NULL;
    }
    buf[0] = '\0';

#ifdef _WIN32
    const char *local_app = getenv("LOCALAPPDATA");
    int n = 0;
    if (local_app && local_app[0]) {
        n = snprintf(buf, cap, "%s\\PoppyTroppy\\assets", local_app);
    } else {
        const char *profile = getenv("USERPROFILE");
        if (profile && profile[0]) {
            n = snprintf(buf, cap, "%s\\AppData\\Local\\PoppyTroppy\\assets", profile);
        } else {
            n = snprintf(buf, cap, ".\\poppytroppy-assets");
        }
    }
#else
    const char *xdg = getenv("XDG_CACHE_HOME");
    const char *home = getenv("HOME");
    int n = 0;
    if (xdg && xdg[0]) {
        n = snprintf(buf, cap, "%s/poppytroppy/assets", xdg);
    } else if (home && home[0]) {
        n = snprintf(buf, cap, "%s/.cache/poppytroppy/assets", home);
    } else {
        n = snprintf(buf, cap, "/tmp/poppytroppy/assets");
    }
#endif
    if (n <= 0 || (size_t)n >= cap) {
        buf[0] = '\0';
        return NULL;
    }
    (void)mkdir_p(buf);
    return buf;
}

bool pop_assets_ensure_file(const char *assets_dir,
                            const char *rel_path,
                            char *out_path,
                            size_t out_cap) {
    if (!assets_dir || !assets_dir[0] || !rel_path || !rel_path[0]) {
        return false;
    }

    char norm_rel[POP_ASSET_PATH_MAX];
    if (!normalize_rel_path(rel_path, norm_rel, sizeof(norm_rel))) {
        return false;
    }

    size_t dlen = strlen(assets_dir);
    while (dlen > 1 && is_sep(assets_dir[dlen - 1])) {
        if (dlen == 3 && assets_dir[1] == ':') {
            break;
        }
        dlen--;
    }

    char full[POP_ASSET_PATH_MAX];
    int n = snprintf(full, sizeof(full), "%.*s/%s", (int)dlen, assets_dir, norm_rel);
    if (n <= 0 || (size_t)n >= sizeof(full)) {
        return false;
    }

    if (file_is_nonempty(full)) {
        if (out_path && out_cap > 0) {
            if ((size_t)n >= out_cap) {
                return false;
            }
            memcpy(out_path, full, (size_t)n + 1);
        }
        return true;
    }

    const char *offline = getenv("POPPYTROPPY_OFFLINE");
    if (offline && strcmp(offline, "1") == 0) {
        return false;
    }

    if (neg_cache_contains(norm_rel)) {
        return false;
    }

    if (!ensure_parent_dirs(full)) {
        return false;
    }

    unsigned long pid = 0;
#ifdef _WIN32
    pid = (unsigned long)_getpid();
#else
    pid = (unsigned long)getpid();
#endif

    char tmp_path[POP_ASSET_PATH_MAX + 32];
    int tn = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp.%lu", full, pid);
    if (tn <= 0 || (size_t)tn >= sizeof(tmp_path)) {
        return false;
    }

    bool ok = false;
    const char *env_base = getenv("POPPYTROPPY_ASSET_BASE");
    if (env_base && env_base[0]) {
        ok = try_fetch_from_base(env_base, norm_rel, tmp_path);
    } else {
        ok = try_fetch_from_base(POP_ASSETS_DEFAULT_BASE_URL, norm_rel, tmp_path);
        if (!ok) {
            ok = try_fetch_from_base(POP_ASSETS_FALLBACK_BASE_URL, norm_rel, tmp_path);
        }
    }

    if (!ok) {
        remove_file_quiet(tmp_path);
        neg_cache_add(norm_rel);
        return false;
    }

    if (!atomic_replace_file(tmp_path, full)) {
        remove_file_quiet(tmp_path);
        return false;
    }

    if (out_path && out_cap > 0) {
        if ((size_t)n >= out_cap) {
            return false;
        }
        memcpy(out_path, full, (size_t)n + 1);
    }
    return true;
}

bool pop_assets_ensure_path(const char *assets_dir, const char *full_path) {
    if (!assets_dir || !assets_dir[0] || !full_path || !full_path[0]) {
        return false;
    }
    if (file_is_nonempty(full_path)) {
        return true;
    }

    size_t dlen = strlen(assets_dir);
    while (dlen > 1 && is_sep(assets_dir[dlen - 1])) {
        if (dlen == 3 && assets_dir[1] == ':') {
            break;
        }
        dlen--;
    }

    if (strncmp(full_path, assets_dir, dlen) != 0) {
        return false;
    }
    const char *rest = full_path + dlen;
    if (!is_sep(*rest)) {
        return false;
    }
    while (is_sep(*rest)) {
        rest++;
    }
    if (!rest[0]) {
        return false;
    }
    return pop_assets_ensure_file(assets_dir, rest, NULL, 0);
}
