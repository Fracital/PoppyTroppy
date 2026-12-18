/*
 * poppytroppy-server: C11 + SQLite3 backend server for Poptropica HTML5.
 * Implements game.managers.ServerCallManager endpoints over HTTP/1.1.
 */
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <sqlite3.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include "pt_core.h"
#include "sfs2x.h"

#define MAX_CONCURRENT_CONNS     256
#define MAX_GAME_SCORE           1000000
#define MAX_USER_CREDITS         1000000
#define GAME_CREDIT_REWARD       25
#define GAME_REWARD_COOLDOWN_SEC 30
#define DAILY_BONUS_CREDITS      500
#define DAILY_BONUS_COOLDOWN_SEC 86400
#define MAX_ADMIN_GRANT          100000
#define MAX_STORE_ITEMS          4096

typedef struct {
    char *data;
    size_t len;
} SnapEntry;

typedef struct {
    char id[65];
    int price;
} StoreItem;

struct PtCore {
    sqlite3         *db;
    pthread_mutex_t  db_mu;
    pthread_rwlock_t snap_rwlock;
    char             db_path[512];
    char             snap_dir[512];
    SnapEntry        snap_avatar_parts;
    SnapEntry        snap_redeemable;
    SnapEntry        snap_npcs;
    StoreItem        store_items[MAX_STORE_ITEMS];
    size_t           store_item_count;
};

#ifndef POPPYTROPPY_HW_MODULE
static volatile sig_atomic_t g_running = 1;
static int g_listen_fd = -1;
static PtCore *g_core = NULL;
static atomic_int g_active_conns = 0;

static char g_db_path[512] = "poppytroppy.db";
static char g_snap_dir[512] = "../archive/api_snapshots";
static char g_static_dir[512] = "";
static char g_static_real[PATH_MAX] = "";
static size_t g_static_real_len = 0;
static char g_bind_host[128] = "0.0.0.0";
static int g_bind_port = 8788;
#endif

static bool parse_i64_strict(const char *s, int64_t *out);

static int store_lookup_price_locked(const PtCore *core, const char *item_id) {
    if (!core || !item_id || !item_id[0]) return -1;
    for (size_t i = 0; i < core->store_item_count; i++) {
        if (strcmp(core->store_items[i].id, item_id) == 0) {
            return core->store_items[i].price;
        }
    }
    return -1;
}

static void store_catalog_parse_locked(PtCore *core, const char *buf, size_t len) {
    core->store_item_count = 0;
    if (!buf || len == 0) return;

    const char *p = buf;
    const char *end = buf + len;
    while (p < end && core->store_item_count < MAX_STORE_ITEMS) {
        const char *id_key = strstr(p, "\"id\":\"");
        if (!id_key || id_key >= end) break;
        const char *id_start = id_key + 6;
        const char *id_end = memchr(id_start, '"', (size_t)(end - id_start));
        if (!id_end) break;
        size_t id_len = (size_t)(id_end - id_start);

        /* Find closing brace of the current item object, skipping quoted strings */
        const char *scan = id_end + 1;
        const char *obj_end = NULL;
        bool in_str = false;
        while (scan < end) {
            if (in_str) {
                if (*scan == '\\' && scan + 1 < end) {
                    scan += 2;
                    continue;
                }
                if (*scan == '"') in_str = false;
            } else {
                if (*scan == '"') in_str = true;
                else if (*scan == '}') {
                    obj_end = scan;
                    break;
                }
            }
            scan++;
        }
        if (!obj_end) break;

        if (id_len > 0 && id_len < sizeof(core->store_items[0].id)) {
            char id_buf[65];
            memcpy(id_buf, id_start, id_len);
            id_buf[id_len] = '\0';

            const char *price_key = strstr(id_end + 1, "\"price\":");
            if (price_key && price_key < obj_end) {
                const char *vp = price_key + 8;
                while (vp < obj_end && (*vp == ' ' || *vp == '\t')) vp++;
                bool quoted = false;
                if (vp < obj_end && *vp == '"') {
                    quoted = true;
                    vp++;
                }
                const char *num_start = vp;
                while (vp < obj_end && isdigit((unsigned char)*vp)) vp++;
                size_t num_len = (size_t)(vp - num_start);
                if (num_len > 0 && num_len < 16 && (!quoted || (vp < obj_end && *vp == '"'))) {
                    char num_buf[16];
                    memcpy(num_buf, num_start, num_len);
                    num_buf[num_len] = '\0';
                    int64_t price_val = 0;
                    if (parse_i64_strict(num_buf, &price_val) &&
                        price_val >= 0 && price_val <= MAX_USER_CREDITS &&
                        store_lookup_price_locked(core, id_buf) < 0) {
                        memcpy(core->store_items[core->store_item_count].id, id_buf, id_len + 1);
                        core->store_items[core->store_item_count].price = (int)price_val;
                        core->store_item_count++;
                    }
                }
            }
        }

        p = obj_end + 1;
    }
}

static void snap_load_one(const char *snap_dir, SnapEntry *e, const char *filename, const char *fallback) {
    char fp[768];
    snprintf(fp, sizeof(fp), "%s/%s", snap_dir, filename);
    FILE *fp_in = fopen(fp, "rb");
    if (fp_in) {
        if (fseek(fp_in, 0, SEEK_END) == 0) {
            long sz = ftell(fp_in);
            if (sz >= 0 && sz <= 16 * 1024 * 1024) {
                rewind(fp_in);
                char *buf = malloc((size_t)sz + 1);
                if (buf) {
                    size_t rd = fread(buf, 1, (size_t)sz, fp_in);
                    buf[rd] = '\0';
                    fclose(fp_in);
                    e->data = buf;
                    e->len = rd;
                    return;
                }
            }
        }
        fclose(fp_in);
    }
    e->len = strlen(fallback);
    e->data = malloc(e->len + 1);
    if (e->data) memcpy(e->data, fallback, e->len + 1);
    else e->len = 0;
}

static void snap_cache_load_locked(PtCore *core) {
    snap_load_one(core->snap_dir, &core->snap_avatar_parts, "get_avatar_parts.php", "{\"M\":{},\"F\":{}}");
    snap_load_one(core->snap_dir, &core->snap_redeemable, "list_redeemable_items.php", "items_info={}");
    snap_load_one(core->snap_dir, &core->snap_npcs, "npcs.php", "[]");
    store_catalog_parse_locked(core, core->snap_redeemable.data, core->snap_redeemable.len);
}

static void snap_cache_free_locked(PtCore *core) {
    free(core->snap_avatar_parts.data);
    free(core->snap_redeemable.data);
    free(core->snap_npcs.data);
    core->snap_avatar_parts.data = NULL; core->snap_avatar_parts.len = 0;
    core->snap_redeemable.data = NULL;   core->snap_redeemable.len = 0;
    core->snap_npcs.data = NULL;         core->snap_npcs.len = 0;
    core->store_item_count = 0;
}

/* Constant-time string comparison for password hashes */
static bool consttime_eq(const char *a, const char *b) {
    if (!a || !b) return false;
    size_t la = strlen(a);
    size_t lb = strlen(b);
    size_t maxl = la > lb ? la : lb;
    unsigned char diff = (unsigned char)(la != lb);
    for (size_t i = 0; i < maxl; i++) {
        unsigned char ca = (i < la) ? (unsigned char)a[i] : 0;
        unsigned char cb = (i < lb) ? (unsigned char)b[i] : 0;
        diff |= (unsigned char)(ca ^ cb);
    }
    return diff == 0;
}

static bool is_valid_item_id(const char *s) {
    if (!s || !s[0]) return false;
    size_t len = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (!(isalnum(*p) || *p == '_')) return false;
        if (++len > 64) return false;
    }
    return len > 0;
}

static bool is_valid_login(const char *s) {
    if (!s || !s[0]) return false;
    size_t len = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (!(isalnum(*p) || *p == '_' || *p == '-' || *p == '.')) return false;
        if (++len > 64) return false;
    }
    return len > 0;
}

static bool is_valid_ident(const char *s) {
    if (!s || !s[0]) return false;
    size_t len = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (!(isalnum(*p) || *p == '_' || *p == '-')) return false;
        if (++len > 64) return false;
    }
    return len > 0;
}

static bool parse_i64_strict(const char *s, int64_t *out) {
    if (!s || !s[0]) return false;
    if (isspace((unsigned char)s[0])) return false;
    errno = 0;
    char *end = NULL;
    long long v = strtoll(s, &end, 10);
    if (errno == ERANGE || end == s || *end != '\0') return false;
    *out = (int64_t)v;
    return true;
}

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} Buf;

static void buf_init(Buf *b) {
    /* Lazy allocation avoids malloc/free on endpoints that emit static or cached buffers. */
    b->cap = 0;
    b->len = 0;
    b->data = NULL;
}

static void buf_free(Buf *b) {
    free(b->data);
    b->data = NULL;
    b->len = b->cap = 0;
}

static bool buf_reserve(Buf *b, size_t extra) {
    if (extra > SIZE_MAX - b->len - 1) return false;
    if (b->len + extra + 1 <= b->cap) return true;
    size_t ncap = b->cap ? b->cap * 2 : 1024;
    while (ncap < b->len + extra + 1) {
        if (ncap > SIZE_MAX / 2) return false;
        ncap *= 2;
    }
    char *nd = realloc(b->data, ncap);
    if (!nd) return false;
    b->data = nd;
    b->cap = ncap;
    return true;
}

static void buf_append_n(Buf *b, const char *s, size_t n) {
    if (!buf_reserve(b, n) || !b->data) return;
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
}

static void buf_append(Buf *b, const char *s) {
    if (!s) return;
    buf_append_n(b, s, strlen(s));
}

static void buf_appendf(Buf *b, const char *fmt, ...) {
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int need = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (need > 0) {
        if (buf_reserve(b, (size_t)need) && b->data) {
            vsnprintf(b->data + b->len, (size_t)need + 1, fmt, ap2);
            b->len += (size_t)need;
        }
    }
    va_end(ap2);
}

static void buf_append_json_str(Buf *b, const char *s) {
    buf_append_n(b, "\"", 1);
    if (s) {
        for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
            switch (*p) {
                case '"':  buf_append_n(b, "\\\"", 2); break;
                case '\\': buf_append_n(b, "\\\\", 2); break;
                case '\b': buf_append_n(b, "\\b", 2); break;
                case '\f': buf_append_n(b, "\\f", 2); break;
                case '\n': buf_append_n(b, "\\n", 2); break;
                case '\r': buf_append_n(b, "\\r", 2); break;
                case '\t': buf_append_n(b, "\\t", 2); break;
                default:
                    if (*p < 0x20) {
                        buf_appendf(b, "\\u%04x", *p);
                    } else {
                        buf_append_n(b, (const char *)p, 1);
                    }
                    break;
            }
        }
    }
    buf_append_n(b, "\"", 1);
}

static void buf_append_urlenc(Buf *b, const char *s) {
    static const char hex[] = "0123456789ABCDEF";
    if (!s) return;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (isalnum(*p) || *p == '-' || *p == '_' || *p == '.' || *p == '~') {
            buf_append_n(b, (const char *)p, 1);
        } else {
            char enc[3] = { '%', hex[*p >> 4], hex[*p & 0x0F] };
            buf_append_n(b, enc, 3);
        }
    }
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static char *url_decode(const char *s, size_t len) {
    char *out = malloc(len + 1);
    if (!out) return NULL;
    size_t j = 0;
    for (size_t i = 0; i < len; i++) {
        if (s[i] == '+') {
            out[j++] = ' ';
        } else if (s[i] == '%' && i + 2 < len) {
            int hi = hex_val(s[i + 1]);
            int lo = hex_val(s[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out[j++] = (char)((hi << 4) | lo);
                i += 2;
            } else {
                out[j++] = s[i];
            }
        } else {
            out[j++] = s[i];
        }
    }
    out[j] = '\0';
    return out;
}

void pt_params_free(Params *ps) {
    for (int i = 0; i < ps->count; i++) {
        free(ps->items[i].key);
        free(ps->items[i].val);
    }
    ps->count = 0;
}

void pt_params_parse(Params *ps, const char *qs) {
    if (!qs || !*qs) return;
    const char *p = qs;
    while (*p && ps->count < MAX_PARAMS) {
        const char *amp = strchr(p, '&');
        size_t seg_len = amp ? (size_t)(amp - p) : strlen(p);
        if (seg_len > 0) {
            const char *eq = memchr(p, '=', seg_len);
            if (eq) {
                size_t klen = (size_t)(eq - p);
                size_t vlen = seg_len - klen - 1;
                ps->items[ps->count].key = url_decode(p, klen);
                ps->items[ps->count].val = url_decode(eq + 1, vlen);
                ps->count++;
            } else {
                ps->items[ps->count].key = url_decode(p, seg_len);
                ps->items[ps->count].val = strdup("");
                ps->count++;
            }
        }
        if (!amp) break;
        p = amp + 1;
    }
}

static const char *param_get(const Params *ps, const char *key, const char *def) {
    for (int i = 0; i < ps->count; i++) {
        if (ps->items[i].key && strcmp(ps->items[i].key, key) == 0) {
            return ps->items[i].val ? ps->items[i].val : def;
        }
    }
    return def;
}

static int db_init(sqlite3 **out_db, const char *path, char *err_out, size_t err_cap) {
    sqlite3 *db = NULL;
    if (sqlite3_open(path, &db) != SQLITE_OK) {
        const char *msg = db ? sqlite3_errmsg(db) : "out of memory";
        if (err_out && err_cap) {
            snprintf(err_out, err_cap, "sqlite3_open(%s) failed: %s", path, msg);
        } else {
            fprintf(stderr, "sqlite3_open(%s) failed: %s\n", path, msg);
        }
        if (db) sqlite3_close(db);
        return -1;
    }
    sqlite3_busy_timeout(db, 5000);
    const char *schema =
        "PRAGMA journal_mode=WAL;"
        "PRAGMA synchronous=NORMAL;"
        "PRAGMA foreign_keys=ON;"
        "PRAGMA temp_store=MEMORY;"
        "PRAGMA cache_size=-4000;"
        "PRAGMA mmap_size=33554432;"
        "CREATE TABLE IF NOT EXISTS users ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  login TEXT UNIQUE NOT NULL COLLATE NOCASE,"
        "  pass_hash TEXT NOT NULL,"
        "  fname TEXT NOT NULL DEFAULT 'Poptropican',"
        "  lname TEXT NOT NULL DEFAULT 'Hero',"
        "  age INTEGER NOT NULL DEFAULT 12,"
        "  gender INTEGER NOT NULL DEFAULT 1,"
        "  look TEXT NOT NULL DEFAULT '1,0xffe271,0x0,squint,1,1,1,1,1,1,1,1,1,1',"
        "  credits INTEGER NOT NULL DEFAULT 1000,"
        "  memstatus TEXT NOT NULL DEFAULT 'active-renew',"
        "  parent_email TEXT NOT NULL DEFAULT '',"
        "  last_island TEXT NOT NULL DEFAULT 'Hub',"
        "  last_room TEXT NOT NULL DEFAULT 'Town',"
        "  last_x INTEGER NOT NULL DEFAULT 1650,"
        "  last_y INTEGER NOT NULL DEFAULT 780,"
        "  created_at INTEGER NOT NULL DEFAULT (strftime('%s','now'))"
        ");"
        "CREATE TABLE IF NOT EXISTS events ("
        "  user_id INTEGER NOT NULL,"
        "  event_name TEXT NOT NULL,"
        "  PRIMARY KEY (user_id, event_name)"
        ");"
        "CREATE TABLE IF NOT EXISTS items ("
        "  user_id INTEGER NOT NULL,"
        "  item_id TEXT NOT NULL,"
        "  status INTEGER NOT NULL DEFAULT 1,"
        "  PRIMARY KEY (user_id, item_id)"
        ");"
        "CREATE TABLE IF NOT EXISTS islands ("
        "  user_id INTEGER NOT NULL,"
        "  island TEXT NOT NULL,"
        "  started_at INTEGER NOT NULL DEFAULT 0,"
        "  finished_at INTEGER NOT NULL DEFAULT 0,"
        "  PRIMARY KEY (user_id, island)"
        ");"
        "CREATE TABLE IF NOT EXISTS scenes ("
        "  user_id INTEGER NOT NULL,"
        "  island TEXT NOT NULL,"
        "  room TEXT NOT NULL,"
        "  x INTEGER NOT NULL DEFAULT 0,"
        "  y INTEGER NOT NULL DEFAULT 0,"
        "  updated_at INTEGER NOT NULL DEFAULT (strftime('%s','now')),"
        "  PRIMARY KEY (user_id, island)"
        ");"
        "CREATE TABLE IF NOT EXISTS user_fields ("
        "  user_id INTEGER NOT NULL,"
        "  field TEXT NOT NULL,"
        "  val TEXT NOT NULL,"
        "  PRIMARY KEY (user_id, field)"
        ");"
        "CREATE TABLE IF NOT EXISTS closet_looks ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  user_id INTEGER NOT NULL,"
        "  look TEXT NOT NULL,"
        "  look_type INTEGER NOT NULL DEFAULT 5020"
        ");"
        "CREATE TABLE IF NOT EXISTS decorations ("
        "  user_id INTEGER NOT NULL,"
        "  scene_id TEXT NOT NULL,"
        "  stickers TEXT NOT NULL DEFAULT '[]',"
        "  PRIMARY KEY (user_id, scene_id)"
        ");"
        "CREATE TABLE IF NOT EXISTS friends ("
        "  user_id INTEGER NOT NULL,"
        "  friend_login TEXT NOT NULL COLLATE NOCASE,"
        "  PRIMARY KEY (user_id, friend_login)"
        ");"
        "CREATE TABLE IF NOT EXISTS highscores ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  user_id INTEGER NOT NULL,"
        "  gamename TEXT NOT NULL,"
        "  score INTEGER NOT NULL,"
        "  created_at INTEGER NOT NULL DEFAULT (strftime('%s','now'))"
        ");"
        "CREATE TABLE IF NOT EXISTS wallet_ledger ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  user_id INTEGER NOT NULL,"
        "  delta INTEGER NOT NULL,"
        "  balance_after INTEGER NOT NULL,"
        "  reason TEXT NOT NULL,"
        "  item_id TEXT NOT NULL DEFAULT '',"
        "  created_at INTEGER NOT NULL DEFAULT (strftime('%s','now'))"
        ");"
        "CREATE INDEX IF NOT EXISTS idx_highscores_game_score ON highscores(gamename, score DESC);"
        "CREATE INDEX IF NOT EXISTS idx_highscores_user_time ON highscores(user_id, created_at DESC);"
        "CREATE INDEX IF NOT EXISTS idx_closet_looks_user ON closet_looks(user_id);"
        "CREATE INDEX IF NOT EXISTS idx_wallet_ledger_user ON wallet_ledger(user_id, id DESC);";
    char *err = NULL;
    if (sqlite3_exec(db, schema, NULL, NULL, &err) != SQLITE_OK) {
        if (err_out && err_cap) {
            snprintf(err_out, err_cap, "sqlite3 schema error: %s", err ? err : "unknown");
        } else {
            fprintf(stderr, "sqlite3 schema error: %s\n", err ? err : "unknown");
        }
        sqlite3_free(err);
        sqlite3_close(db);
        return -1;
    }
    *out_db = db;
    return 0;
}

static void db_ledger_record(sqlite3 *db, int64_t uid, int64_t delta, int64_t balance_after,
                             const char *reason, const char *item_id) {
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db,
            "INSERT INTO wallet_ledger (user_id, delta, balance_after, reason, item_id) "
            "VALUES (?1, ?2, ?3, ?4, ?5)",
            -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, uid);
        sqlite3_bind_int64(st, 2, delta);
        sqlite3_bind_int64(st, 3, balance_after);
        sqlite3_bind_text(st, 4, reason ? reason : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 5, item_id ? item_id : "", -1, SQLITE_TRANSIENT);
        sqlite3_step(st);
        sqlite3_finalize(st);
    }
}

static bool is_valid_memstatus(const char *s) {
    if (!s || !s[0]) return false;
    return strcmp(s, "active-renew") == 0 ||
           strcmp(s, "active-norenew") == 0 ||
           strcmp(s, "expired") == 0 ||
           strcmp(s, "none") == 0;
}

static int64_t get_daily_cooldown_sec(void) {
    const char *env = getenv("POPPYTROPPY_DAILY_COOLDOWN_SEC");
    if (env && env[0]) {
        int64_t v = 0;
        if (parse_i64_strict(env, &v) && v >= 0) return v;
    }
    return DAILY_BONUS_COOLDOWN_SEC;
}

/* Authenticate user by login + pass_hash (or dbid + pass_hash). Returns user_id or -1. */
static int64_t db_auth_user(sqlite3 *db, const Params *ps) {
    const char *login = param_get(ps, "login", "");
    const char *pass_hash = param_get(ps, "pass_hash", "");
    const char *dbid_s = param_get(ps, "dbid", "");
    if (!pass_hash || !pass_hash[0] || strlen(pass_hash) > 128) return -1;

    sqlite3_stmt *st = NULL;
    int64_t uid = -1;

    if (login[0]) {
        if (!is_valid_login(login)) return -1;
        if (sqlite3_prepare_v2(db,
                "SELECT id, pass_hash FROM users WHERE login=?1",
                -1, &st, NULL) == SQLITE_OK) {
            sqlite3_bind_text(st, 1, login, -1, SQLITE_TRANSIENT);
            if (sqlite3_step(st) == SQLITE_ROW) {
                const char *stored = (const char *)sqlite3_column_text(st, 1);
                if (stored && stored[0] && consttime_eq(stored, pass_hash)) {
                    uid = sqlite3_column_int64(st, 0);
                }
            }
            sqlite3_finalize(st);
        }
    } else if (dbid_s[0]) {
        int64_t id = 0;
        if (!parse_i64_strict(dbid_s, &id) || id <= 0) return -1;
        if (sqlite3_prepare_v2(db,
                "SELECT id, pass_hash FROM users WHERE id=?1",
                -1, &st, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(st, 1, id);
            if (sqlite3_step(st) == SQLITE_ROW) {
                const char *stored = (const char *)sqlite3_column_text(st, 1);
                if (stored && stored[0] && consttime_eq(stored, pass_hash)) {
                    uid = sqlite3_column_int64(st, 0);
                }
            }
            sqlite3_finalize(st);
        }
    }
    return uid;
}

#ifndef POPPYTROPPY_HW_MODULE
static void send_all(int fd, const char *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = send(fd, buf + off, len - off, MSG_NOSIGNAL);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            break;
        }
        off += (size_t)n;
    }
}

static bool origin_is_safe(const char *s, size_t max_len) {
    if (!s || !s[0]) return false;
    size_t len = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p < 0x20u || *p == 0x7Fu) return false;
        if (++len >= max_len) return false;
    }
    return len > 0;
}

static void send_response(int fd, int code, const char *status, const char *ctype,
                          const char *origin, const char *body, size_t body_len) {
    Buf hdr;
    buf_init(&hdr);
    buf_appendf(&hdr,
                "HTTP/1.1 %d %s\r\n"
                "Content-Type: %s\r\n"
                "Content-Length: %zu\r\n"
                "Cache-Control: no-store\r\n"
                "Connection: close\r\n",
                code, status, ctype, body_len);
    if (origin && origin_is_safe(origin, 256)) {
        buf_appendf(&hdr,
                    "Access-Control-Allow-Origin: %s\r\n"
                    "Access-Control-Allow-Credentials: true\r\n"
                    "Vary: Origin\r\n",
                    origin);
    } else {
        buf_append(&hdr, "Access-Control-Allow-Origin: *\r\n");
    }
    buf_append(&hdr,
               "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
               "Access-Control-Allow-Headers: Content-Type, X-Requested-With\r\n\r\n");
    if (hdr.data) send_all(fd, hdr.data, hdr.len);
    if (body && body_len > 0) send_all(fd, body, body_len);
    buf_free(&hdr);
}

static void standalone_write_response(void *ud, int code, const char *status, const char *ctype,
                                      const char *origin, const char *body, size_t body_len) {
    int fd = *(int *)ud;
    send_response(fd, code, status, ctype, origin, body, body_len);
}

static bool send_file_contents(int fd, const char *filepath, const char *ctype, const char *origin) {
    FILE *fp = fopen(filepath, "rb");
    if (!fp) return false;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return false; }
    long sz = ftell(fp);
    if (sz < 0) { fclose(fp); return false; }
    rewind(fp);
    char *data = malloc((size_t)sz + 1);
    if (!data) { fclose(fp); return false; }
    size_t rd = fread(data, 1, (size_t)sz, fp);
    fclose(fp);
    send_response(fd, 200, "OK", ctype, origin, data, rd);
    free(data);
    return true;
}

static const char *guess_mime(const char *path) {
    const char *dot = strrchr(path, '.');
    if (!dot) return "application/octet-stream";
    if (strcasecmp(dot, ".html") == 0) return "text/html; charset=utf-8";
    if (strcasecmp(dot, ".js") == 0)   return "application/javascript; charset=utf-8";
    if (strcasecmp(dot, ".css") == 0)  return "text/css; charset=utf-8";
    if (strcasecmp(dot, ".json") == 0) return "application/json; charset=utf-8";
    if (strcasecmp(dot, ".xml") == 0)  return "application/xml; charset=utf-8";
    if (strcasecmp(dot, ".png") == 0)  return "image/png";
    if (strcasecmp(dot, ".jpg") == 0 || strcasecmp(dot, ".jpeg") == 0) return "image/jpeg";
    if (strcasecmp(dot, ".gif") == 0)  return "image/gif";
    if (strcasecmp(dot, ".svg") == 0)  return "image/svg+xml";
    if (strcasecmp(dot, ".ico") == 0)  return "image/x-icon";
    if (strcasecmp(dot, ".zip") == 0)  return "application/zip";
    if (strcasecmp(dot, ".ogg") == 0)  return "audio/ogg";
    if (strcasecmp(dot, ".mp3") == 0)  return "audio/mpeg";
    if (strcasecmp(dot, ".woff") == 0) return "font/woff";
    if (strcasecmp(dot, ".ttf") == 0)  return "font/ttf";
    if (strcasecmp(dot, ".otf") == 0)  return "font/otf";
    if (strcasecmp(dot, ".eot") == 0)  return "application/vnd.ms-fontobject";
    if (strcasecmp(dot, ".txt") == 0)  return "text/plain; charset=utf-8";
    return "application/octet-stream";
}
#endif

PtCore *pt_core_create(const char *db_path, const char *snap_dir, char *err, size_t err_cap) {
    if (!db_path || !db_path[0]) {
        if (err && err_cap) snprintf(err, err_cap, "empty database path");
        return NULL;
    }
    PtCore *core = calloc(1, sizeof(*core));
    if (!core) {
        if (err && err_cap) snprintf(err, err_cap, "out of memory");
        return NULL;
    }
    snprintf(core->db_path, sizeof(core->db_path), "%s", db_path);
    snprintf(core->snap_dir, sizeof(core->snap_dir), "%s",
             (snap_dir && snap_dir[0]) ? snap_dir : "/opt/poppytroppy/snapshots");

    if (pthread_mutex_init(&core->db_mu, NULL) != 0) {
        if (err && err_cap) snprintf(err, err_cap, "pthread_mutex_init failed");
        free(core);
        return NULL;
    }
    if (pthread_rwlock_init(&core->snap_rwlock, NULL) != 0) {
        if (err && err_cap) snprintf(err, err_cap, "pthread_rwlock_init failed");
        pthread_mutex_destroy(&core->db_mu);
        free(core);
        return NULL;
    }
    if (db_init(&core->db, core->db_path, err, err_cap) != 0) {
        pthread_rwlock_destroy(&core->snap_rwlock);
        pthread_mutex_destroy(&core->db_mu);
        free(core);
        return NULL;
    }
    snap_cache_load_locked(core);
    return core;
}

int pt_core_reload(PtCore *core, char *err, size_t err_cap) {
    if (!core) {
        if (err && err_cap) snprintf(err, err_cap, "null state");
        return -1;
    }
    SnapEntry new_avatar = { NULL, 0 };
    SnapEntry new_redeem = { NULL, 0 };
    SnapEntry new_npcs   = { NULL, 0 };

    snap_load_one(core->snap_dir, &new_avatar, "get_avatar_parts.php", "{\"M\":{},\"F\":{}}");
    snap_load_one(core->snap_dir, &new_redeem, "list_redeemable_items.php", "items_info={}");
    snap_load_one(core->snap_dir, &new_npcs, "npcs.php", "[]");

    pthread_rwlock_wrlock(&core->snap_rwlock);
    SnapEntry old_avatar = core->snap_avatar_parts;
    SnapEntry old_redeem = core->snap_redeemable;
    SnapEntry old_npcs   = core->snap_npcs;

    core->snap_avatar_parts = new_avatar;
    core->snap_redeemable   = new_redeem;
    core->snap_npcs         = new_npcs;
    store_catalog_parse_locked(core, core->snap_redeemable.data, core->snap_redeemable.len);
    pthread_rwlock_unlock(&core->snap_rwlock);

    free(old_avatar.data);
    free(old_redeem.data);
    free(old_npcs.data);
    return 0;
}

int pt_core_health(PtCore *core, char *detail, size_t detail_cap) {
    if (!core) {
        if (detail && detail_cap) snprintf(detail, detail_cap, "null state");
        return -1;
    }

    int64_t user_count = 0;
    bool db_ok = false;
    char db_err[96] = "unknown";

    pthread_mutex_lock(&core->db_mu);
    if (!core->db) {
        snprintf(db_err, sizeof(db_err), "closed");
    } else {
        sqlite3_stmt *st = NULL;
        if (sqlite3_prepare_v2(core->db, "SELECT COUNT(*) FROM users", -1, &st, NULL) == SQLITE_OK) {
            if (sqlite3_step(st) == SQLITE_ROW) {
                user_count = sqlite3_column_int64(st, 0);
                db_ok = true;
            } else {
                snprintf(db_err, sizeof(db_err), "%s", sqlite3_errmsg(core->db));
            }
            sqlite3_finalize(st);
        } else {
            snprintf(db_err, sizeof(db_err), "%s", sqlite3_errmsg(core->db));
        }
    }
    pthread_mutex_unlock(&core->db_mu);

    if (!db_ok) {
        if (detail && detail_cap) {
            snprintf(detail, detail_cap, "db=error err=%s", db_err);
        }
        return -1;
    }

    pthread_rwlock_rdlock(&core->snap_rwlock);
    bool snaps_alloc = (core->snap_avatar_parts.data != NULL &&
                        core->snap_redeemable.data != NULL &&
                        core->snap_npcs.data != NULL);
    size_t store_items = core->store_item_count;
    pthread_rwlock_unlock(&core->snap_rwlock);

    bool snap_dir_ok = (core->snap_dir[0] != '\0' && access(core->snap_dir, R_OK | X_OK) == 0);
    int rc = (snaps_alloc && snap_dir_ok) ? 0 : 1;

    if (detail && detail_cap) {
        snprintf(detail, detail_cap, "db=ok users=%lld store_items=%zu snaps=%s",
                 (long long)user_count, store_items,
                 !snaps_alloc ? "unloaded" : (snap_dir_ok ? "ok" : "fallback"));
    }
    return rc;
}

void pt_core_destroy(PtCore *core) {
    if (!core) return;
    pthread_rwlock_wrlock(&core->snap_rwlock);
    snap_cache_free_locked(core);
    pthread_rwlock_unlock(&core->snap_rwlock);

    pthread_mutex_lock(&core->db_mu);
    if (core->db) {
        sqlite3_close(core->db);
        core->db = NULL;
    }
    pthread_mutex_unlock(&core->db_mu);

    pthread_rwlock_destroy(&core->snap_rwlock);
    pthread_mutex_destroy(&core->db_mu);
    free(core);
}

/* Build full login JSON payload expected by Poptropica.js check() */
static void build_login_json(sqlite3 *db, Buf *j, int64_t uid) {
    sqlite3_stmt *st = NULL;
    char login[128] = "", fname[128] = "Poptropican", lname[128] = "Hero";
    char look[512] = "1,0xffe271,0x0,squint,1,1,1,1,1,1,1,1,1,1";
    char memstatus[64] = "active-renew", parent_email[128] = "";
    char last_island[64] = "Hub", last_room[64] = "Town";
    int age = 12, gender = 1, credits = 1000, lx = 1650, ly = 780;

    if (sqlite3_prepare_v2(db,
            "SELECT login,fname,lname,age,gender,look,credits,memstatus,parent_email,"
            "last_island,last_room,last_x,last_y FROM users WHERE id=?1",
            -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, uid);
        if (sqlite3_step(st) == SQLITE_ROW) {
            snprintf(login, sizeof(login), "%s", (const char *)sqlite3_column_text(st, 0));
            snprintf(fname, sizeof(fname), "%s", (const char *)sqlite3_column_text(st, 1));
            snprintf(lname, sizeof(lname), "%s", (const char *)sqlite3_column_text(st, 2));
            age = sqlite3_column_int(st, 3);
            gender = sqlite3_column_int(st, 4);
            snprintf(look, sizeof(look), "%s", (const char *)sqlite3_column_text(st, 5));
            credits = sqlite3_column_int(st, 6);
            snprintf(memstatus, sizeof(memstatus), "%s", (const char *)sqlite3_column_text(st, 7));
            snprintf(parent_email, sizeof(parent_email), "%s", (const char *)sqlite3_column_text(st, 8));
            snprintf(last_island, sizeof(last_island), "%s", (const char *)sqlite3_column_text(st, 9));
            snprintf(last_room, sizeof(last_room), "%s", (const char *)sqlite3_column_text(st, 10));
            lx = sqlite3_column_int(st, 11);
            ly = sqlite3_column_int(st, 12);
        }
        sqlite3_finalize(st);
    }

    buf_append(j, "{");
    buf_appendf(j, "\"dbid\":%lld,\"login\":", (long long)uid);
    buf_append_json_str(j, login);
    buf_append(j, ",\"firstname\":"); buf_append_json_str(j, fname);
    buf_append(j, ",\"lastname\":");  buf_append_json_str(j, lname);
    buf_appendf(j, ",\"age\":%d,\"gender\":%d,\"credits\":%d", age, gender, credits);
    buf_append(j, ",\"memstatus\":");  buf_append_json_str(j, memstatus);
    buf_append(j, ",\"has_parent_email\":"); buf_append(j, parent_email[0] ? "true" : "false");
    buf_append(j, ",\"parent_email\":"); buf_append_json_str(j, parent_email);
    buf_append(j, ",\"island\":");     buf_append_json_str(j, last_island);
    buf_append(j, ",\"last_room\":");  buf_append_json_str(j, last_room);
    buf_appendf(j, ",\"lastx\":%d,\"lasty\":%d", lx, ly);
    buf_append(j, ",\"look\":");       buf_append_json_str(j, look);

    /* Events array */
    buf_append(j, ",\"events\":[");
    if (sqlite3_prepare_v2(db, "SELECT event_name FROM events WHERE user_id=?1", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, uid);
        bool first = true;
        while (sqlite3_step(st) == SQLITE_ROW) {
            if (!first) buf_append(j, ",");
            first = false;
            buf_append_json_str(j, (const char *)sqlite3_column_text(st, 0));
        }
        sqlite3_finalize(st);
    }
    buf_append(j, "]");

    /* Items object */
    buf_append(j, ",\"items\":{");
    if (sqlite3_prepare_v2(db, "SELECT item_id, status FROM items WHERE user_id=?1", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, uid);
        bool first = true;
        while (sqlite3_step(st) == SQLITE_ROW) {
            if (!first) buf_append(j, ",");
            first = false;
            buf_append_json_str(j, (const char *)sqlite3_column_text(st, 0));
            buf_appendf(j, ":%d", sqlite3_column_int(st, 1));
        }
        sqlite3_finalize(st);
    }
    buf_append(j, "}}");
}

static inline void emit_resp(const PtRespWriter *w, int code, const char *status, const char *ctype,
                             const char *origin, const char *body, size_t body_len) {
    if (w && w->write_fn) {
        w->write_fn(w->ud, code, status, ctype, origin, body, body_len);
    }
}

void pt_core_handle_api(PtCore *core, const char *path, const Params *ps,
                        const char *origin, const PtRespWriter *writer) {
    /* Normalize leading slashes and optional /api or /pop/api prefix */
    const char *ep = path ? path : "/";
    if (strncmp(ep, "/pop/api/", 9) == 0) ep += 8;
    else if (strncmp(ep, "/api/", 5) == 0) ep += 4;
    while (*ep == '/') ep++;

    Buf out;
    buf_init(&out);

    /* Health check */
    if (strcmp(ep, "healthz") == 0) {
        emit_resp(writer, 200, "OK", "application/json", origin, "{\"ok\":true}\n", 12);
        buf_free(&out);
        return;
    }

    /* Telemetry / error logs */
    if (strcmp(ep, "brain/track.php") == 0 || strcmp(ep, "crash-record.php") == 0) {
        emit_resp(writer, 200, "OK", "text/plain", origin, "ok", 2);
        buf_free(&out);
        return;
    }

    /* Snapshot-backed static catalog endpoints (served from memory cache under rwlock) */
    if (strcmp(ep, "get_avatar_parts.php") == 0) {
        pthread_rwlock_rdlock(&core->snap_rwlock);
        emit_resp(writer, 200, "OK", "application/json", origin,
                  core->snap_avatar_parts.data, core->snap_avatar_parts.len);
        pthread_rwlock_unlock(&core->snap_rwlock);
        buf_free(&out);
        return;
    }
    if (strcmp(ep, "list_redeemable_items.php") == 0) {
        pthread_rwlock_rdlock(&core->snap_rwlock);
        emit_resp(writer, 200, "OK", "text/plain; charset=utf-8", origin,
                  core->snap_redeemable.data, core->snap_redeemable.len);
        pthread_rwlock_unlock(&core->snap_rwlock);
        buf_free(&out);
        return;
    }
    if (strcmp(ep, "npcs.php") == 0) {
        pthread_rwlock_rdlock(&core->snap_rwlock);
        emit_resp(writer, 200, "OK", "application/json", origin,
                  core->snap_npcs.data, core->snap_npcs.len);
        pthread_rwlock_unlock(&core->snap_rwlock);
        buf_free(&out);
        return;
    }
    if (strcmp(ep, "generate_names.php") == 0) {
        static const char *firsts[] = {
            "Lucky", "Super", "Hyper", "Cosmic", "Speedy", "Brave", "Shadow", "Pixel",
            "Turbo", "Clever", "Sunny", "Silver", "Golden", "Magic", "Electric", "Mighty"
        };
        static const char *lasts[] = {
            "Penguin", "Tiger", "Shark", "Falcon", "Wizard", "Comet", "Dragon", "Fox",
            "Panda", "Knight", "Rider", "Jumper", "Star", "Wolf", "Bear", "Phoenix"
        };
        int count = atoi(param_get(ps, "count", "10"));
        if (count < 1) count = 10;
        if (count > 50) count = 50;
        buf_append(&out, "answer=ok&names=");
        Buf j; buf_init(&j);
        buf_append(&j, "[");
        unsigned int seed = (unsigned int)time(NULL) ^ (unsigned int)(uintptr_t)&out;
        for (int i = 0; i < count; i++) {
            if (i > 0) buf_append(&j, ",");
            char name[64];
            snprintf(name, sizeof(name), "%s %s",
                     firsts[(seed + (unsigned)i * 7) % 16],
                     lasts[(seed + (unsigned)i * 13) % 16]);
            buf_append_json_str(&j, name);
        }
        buf_append(&j, "]");
        buf_append_urlenc(&out, j.data);
        buf_free(&j);
        emit_resp(writer, 200, "OK", "application/x-www-form-urlencoded", origin, out.data, out.len);
        buf_free(&out);
        return;
    }
    if (strcmp(ep, "get_country_code.php") == 0) {
        emit_resp(writer, 200, "OK", "text/plain", origin, "US", 2);
        buf_free(&out);
        return;
    }
    if (strcmp(ep, "time.php") == 0) {
        buf_appendf(&out, "%lld", (long long)time(NULL));
        emit_resp(writer, 200, "OK", "text/plain", origin, out.data, out.len);
        buf_free(&out);
        return;
    }
    if (strcmp(ep, "get_campaigns_have_cap.php") == 0 ||
        strcmp(ep, "get_haxe_campaigns_have_xml.php") == 0) {
        emit_resp(writer, 200, "OK", "text/plain", origin, "answer=ok&json=%5B%5D", 21);
        buf_free(&out);
        return;
    }
    if (strcmp(ep, "get_campaign_list_game.php") == 0) {
        const char *resp = "answer=ok&on_main_json=[]&off_main_json=[]";
        emit_resp(writer, 200, "OK", "text/plain", origin, resp, strlen(resp));
        buf_free(&out);
        return;
    }
    if (strcmp(ep, "grant-me-access.php") == 0) {
        emit_resp(writer, 200, "OK", "text/plain", origin, "answer=ok", 9);
        buf_free(&out);
        return;
    }
    if (strcmp(ep, "interface/Features/getStatus") == 0) {
        const char *resp = "{\"answer\":\"ok\",\"feature_status\":\"on\",\"status\":true}";
        emit_resp(writer, 200, "OK", "application/json", origin, resp, strlen(resp));
        buf_free(&out);
        return;
    }
    if (strcmp(ep, "interface/PopPromos/getAutoLoginPromoInfo") == 0) {
        emit_resp(writer, 200, "OK", "application/json", origin, "{\"answer\":\"ok\",\"promos\":[]}", 27);
        buf_free(&out);
        return;
    }
    if (strcmp(ep, "interface/PopUser/getIslandInfo") == 0) {
        emit_resp(writer, 200, "OK", "application/json", origin, "{\"answer\":\"ok\",\"islands\":{}}", 28);
        buf_free(&out);
        return;
    }
    if (strcmp(ep, "interface/Decorations/list") == 0) {
        emit_resp(writer, 200, "OK", "application/json", origin, "{\"answer\":\"ok\",\"items\":[]}", 26);
        buf_free(&out);
        return;
    }
    if (strcmp(ep, "interface/Decorations/getUsageByIsland") == 0) {
        emit_resp(writer, 200, "OK", "application/json", origin, "{\"answer\":\"ok\",\"usage\":{}}", 26);
        buf_free(&out);
        return;
    }
    if (strcmp(ep, "friends/get_friends_list.php") == 0 ||
        strcmp(ep, "friends/get_friends_list2.php") == 0 ||
        strcmp(ep, "get_friend_requests.php") == 0 ||
        strcmp(ep, "get_join_room_requests2.php") == 0) {
        emit_resp(writer, 200, "OK", "application/x-www-form-urlencoded", origin,
                  "answer=ok&json=%5B%5D", 21);
        buf_free(&out);
        return;
    }
    if (strcmp(ep, "get_embedInfo.php") == 0) {
        emit_resp(writer, 200, "OK", "application/x-www-form-urlencoded", origin,
                  "answer=ok&credits=1000", 22);
        buf_free(&out);
        return;
    }
    if (strcmp(ep, "store/password_recovery.php") == 0) {
        emit_resp(writer, 200, "OK", "application/x-www-form-urlencoded", origin,
                  "answer=ok&has_parent_email=0", 28);
        buf_free(&out);
        return;
    }
    if (strcmp(ep, "login.php") == 0 && strcmp(param_get(ps, "logout", "0"), "1") == 0) {
        emit_resp(writer, 200, "OK", "application/x-www-form-urlencoded", origin, "answer=ok", 9);
        buf_free(&out);
        return;
    }

    /* All remaining endpoints touch SQLite */
    pthread_mutex_lock(&core->db_mu);

    if (strcmp(ep, "reguser.php") == 0) {
        const char *login = param_get(ps, "login", "");
        const char *pass_hash = param_get(ps, "pass_hash", "");
        const char *fname = param_get(ps, "fname", "Poptropican");
        const char *lname = param_get(ps, "lname", "Hero");
        int64_t age64 = 12;
        if (!parse_i64_strict(param_get(ps, "age", "12"), &age64) || age64 < 1 || age64 > 120) {
            age64 = 12;
        }
        int age = (int)age64;
        const char *gstr = param_get(ps, "gender", "1");
        int gender = (strcmp(gstr, "F") == 0 || strcmp(gstr, "0") == 0 || strcmp(gstr, "female") == 0) ? 0 : 1;
        const char *look = param_get(ps, "look", "1,0xffe271,0x0,squint,1,1,1,1,1,1,1,1,1,1");

        if (!is_valid_login(login)) {
            buf_append(&out, "answer=nologin&message=Invalid+username");
        } else if (!pass_hash[0] || strlen(pass_hash) > 128) {
            buf_append(&out, "answer=nopass&message=Password+required");
        } else if (strlen(fname) > 64 || strlen(lname) > 64 || strlen(look) > 512) {
            buf_append(&out, "answer=error&message=Field+too+long");
        } else {
            sqlite3_stmt *st = NULL;
            if (sqlite3_prepare_v2(core->db,
                    "INSERT INTO users (login,pass_hash,fname,lname,age,gender,look) "
                    "VALUES (?1,?2,?3,?4,?5,?6,?7)",
                    -1, &st, NULL) == SQLITE_OK) {
                sqlite3_bind_text(st, 1, login, -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(st, 2, pass_hash, -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(st, 3, fname, -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(st, 4, lname, -1, SQLITE_TRANSIENT);
                sqlite3_bind_int(st, 5, age);
                sqlite3_bind_int(st, 6, gender);
                sqlite3_bind_text(st, 7, look, -1, SQLITE_TRANSIENT);
                int rc = sqlite3_step(st);
                sqlite3_finalize(st);
                if (rc == SQLITE_DONE) {
                    int64_t uid = sqlite3_last_insert_rowid(core->db);
                    db_ledger_record(core->db, uid, 1000, 1000, "welcome_bonus", "");
                    Buf j; buf_init(&j);
                    build_login_json(core->db, &j, uid);
                    buf_appendf(&out, "answer=ok&dbid=%lld&login=", (long long)uid);
                    buf_append_urlenc(&out, login);
                    buf_append(&out, "&pass_hash="); buf_append_urlenc(&out, pass_hash);
                    buf_append(&out, "&credits=1000&memstatus=active-renew&json=");
                    buf_append_urlenc(&out, j.data);
                    buf_free(&j);
                } else {
                    buf_append(&out, "answer=exists&message=Username+already+taken");
                }
            } else {
                buf_append(&out, "answer=error&message=Database+error");
            }
        }
        pthread_mutex_unlock(&core->db_mu);
        emit_resp(writer, 200, "OK", "application/x-www-form-urlencoded", origin, out.data, out.len);
        buf_free(&out);
        return;
    }

    if (strcmp(ep, "login.php") == 0) {
        if (strcmp(param_get(ps, "logout", "0"), "1") == 0) {
            pthread_mutex_unlock(&core->db_mu);
            emit_resp(writer, 200, "OK", "application/x-www-form-urlencoded", origin, "answer=ok", 9);
            buf_free(&out);
            return;
        }
        const char *login = param_get(ps, "login", "");
        const char *pass_hash = param_get(ps, "pass_hash", "");
        sqlite3_stmt *st = NULL;
        int64_t uid = -1;
        char stored_hash[129] = "";
        if (is_valid_login(login) &&
            sqlite3_prepare_v2(core->db, "SELECT id, pass_hash FROM users WHERE login=?1", -1, &st, NULL) == SQLITE_OK) {
            sqlite3_bind_text(st, 1, login, -1, SQLITE_TRANSIENT);
            if (sqlite3_step(st) == SQLITE_ROW) {
                uid = sqlite3_column_int64(st, 0);
                const char *sh = (const char *)sqlite3_column_text(st, 1);
                if (sh) snprintf(stored_hash, sizeof(stored_hash), "%s", sh);
            }
            sqlite3_finalize(st);
        }
        if (uid < 0) {
            buf_append(&out, "answer=nologin&message=User+not+found.");
        } else if (!pass_hash[0] || !stored_hash[0] || !consttime_eq(stored_hash, pass_hash)) {
            buf_append(&out, "answer=wrongpass&message=Incorrect+password.");
        } else {
            Buf j; buf_init(&j);
            build_login_json(core->db, &j, uid);
            buf_appendf(&out, "answer=ok&dbid=%lld&json=", (long long)uid);
            buf_append_urlenc(&out, j.data);
            buf_free(&j);
        }
        pthread_mutex_unlock(&core->db_mu);
        emit_resp(writer, 200, "OK", "application/x-www-form-urlencoded", origin, out.data, out.len);
        buf_free(&out);
        return;
    }

    int64_t uid = db_auth_user(core->db, ps);
    int http_code = 200;
    const char *http_status = "OK";

    if (strcmp(ep, "status.php") == 0 || strcmp(ep, "get_credits.php") == 0) {
        if (uid <= 0) {
            http_code = 401; http_status = "Unauthorized";
            buf_append(&out, "answer=wrongpass&message=Unauthorized");
        } else {
            int credits = 1000;
            char memstatus[64] = "active-renew";
            sqlite3_stmt *st = NULL;
            if (sqlite3_prepare_v2(core->db, "SELECT credits, memstatus FROM users WHERE id=?1", -1, &st, NULL) == SQLITE_OK) {
                sqlite3_bind_int64(st, 1, uid);
                if (sqlite3_step(st) == SQLITE_ROW) {
                    credits = sqlite3_column_int(st, 0);
                    const char *ms = (const char *)sqlite3_column_text(st, 1);
                    if (ms && ms[0]) snprintf(memstatus, sizeof(memstatus), "%s", ms);
                }
                sqlite3_finalize(st);
            }
            buf_appendf(&out, "answer=ok&credits=%d&memstatus=%s", credits, memstatus);
        }
    } else if (strcmp(ep, "get_mem_status.php") == 0) {
        char memstatus[64] = "active-renew";
        if (uid > 0) {
            sqlite3_stmt *st = NULL;
            if (sqlite3_prepare_v2(core->db, "SELECT memstatus FROM users WHERE id=?1", -1, &st, NULL) == SQLITE_OK) {
                sqlite3_bind_int64(st, 1, uid);
                if (sqlite3_step(st) == SQLITE_ROW) {
                    const char *ms = (const char *)sqlite3_column_text(st, 0);
                    if (ms && ms[0]) snprintf(memstatus, sizeof(memstatus), "%s", ms);
                }
                sqlite3_finalize(st);
            }
        }
        buf_appendf(&out, "answer=ok&status=%s&memstatus=%s&memdate=2099-12-31", memstatus, memstatus);
    } else if (strcmp(ep, "wallet/balance") == 0) {
        if (uid <= 0) {
            pthread_mutex_unlock(&core->db_mu);
            emit_resp(writer, 401, "Unauthorized", "application/json", origin,
                          "{\"answer\":\"wrongpass\",\"message\":\"Unauthorized\"}", 47);
            buf_free(&out);
            return;
        }
        int64_t credits = 0;
        char memstatus[64] = "active-renew";
        sqlite3_stmt *st = NULL;
        if (sqlite3_prepare_v2(core->db, "SELECT credits, memstatus FROM users WHERE id=?1", -1, &st, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(st, 1, uid);
            if (sqlite3_step(st) == SQLITE_ROW) {
                credits = sqlite3_column_int64(st, 0);
                const char *ms = (const char *)sqlite3_column_text(st, 1);
                if (ms && ms[0]) snprintf(memstatus, sizeof(memstatus), "%s", ms);
            }
            sqlite3_finalize(st);
        }
        buf_appendf(&out, "{\"answer\":\"ok\",\"credits\":%lld,\"memstatus\":", (long long)credits);
        buf_append_json_str(&out, memstatus);
        buf_append(&out, ",\"ledger\":[");
        if (sqlite3_prepare_v2(core->db,
                "SELECT id, delta, balance_after, reason, item_id, created_at "
                "FROM wallet_ledger WHERE user_id=?1 ORDER BY id DESC LIMIT 20",
                -1, &st, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(st, 1, uid);
            bool first = true;
            while (sqlite3_step(st) == SQLITE_ROW) {
                if (!first) buf_append(&out, ",");
                first = false;
                buf_appendf(&out, "{\"id\":%lld,\"delta\":%lld,\"balance_after\":%lld,\"reason\":",
                            (long long)sqlite3_column_int64(st, 0),
                            (long long)sqlite3_column_int64(st, 1),
                            (long long)sqlite3_column_int64(st, 2));
                buf_append_json_str(&out, (const char *)sqlite3_column_text(st, 3));
                buf_append(&out, ",\"item_id\":");
                buf_append_json_str(&out, (const char *)sqlite3_column_text(st, 4));
                buf_appendf(&out, ",\"created_at\":%lld}", (long long)sqlite3_column_int64(st, 5));
            }
            sqlite3_finalize(st);
        }
        buf_append(&out, "]}");
        pthread_mutex_unlock(&core->db_mu);
        emit_resp(writer, 200, "OK", "application/json", origin, out.data, out.len);
        buf_free(&out);
        return;
    } else if (strcmp(ep, "wallet/daily") == 0) {
        if (uid <= 0) {
            pthread_mutex_unlock(&core->db_mu);
            emit_resp(writer, 401, "Unauthorized", "application/json", origin,
                          "{\"answer\":\"wrongpass\",\"message\":\"Unauthorized\"}", 47);
            buf_free(&out);
            return;
        }
        int64_t now = (int64_t)time(NULL);
        int64_t cooldown = get_daily_cooldown_sec();
        int64_t last_ts = 0;
        int64_t cur_credits = 0;
        sqlite3_stmt *st = NULL;
        bool in_tx = (sqlite3_exec(core->db, "BEGIN IMMEDIATE;", NULL, NULL, NULL) == SQLITE_OK);
        if (sqlite3_prepare_v2(core->db,
                "SELECT COALESCE(MAX(created_at), 0) FROM wallet_ledger WHERE user_id=?1 AND reason='daily_bonus'",
                -1, &st, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(st, 1, uid);
            if (sqlite3_step(st) == SQLITE_ROW) last_ts = sqlite3_column_int64(st, 0);
            sqlite3_finalize(st);
        }
        if (sqlite3_prepare_v2(core->db, "SELECT credits FROM users WHERE id=?1", -1, &st, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(st, 1, uid);
            if (sqlite3_step(st) == SQLITE_ROW) cur_credits = sqlite3_column_int64(st, 0);
            sqlite3_finalize(st);
        }
        int64_t granted = 0;
        if (last_ts == 0 || now - last_ts >= cooldown) {
            int64_t old_credits = cur_credits;
            if (sqlite3_prepare_v2(core->db,
                    "UPDATE users SET credits = MIN(credits + ?1, ?2) WHERE id=?3",
                    -1, &st, NULL) == SQLITE_OK) {
                sqlite3_bind_int(st, 1, DAILY_BONUS_CREDITS);
                sqlite3_bind_int(st, 2, MAX_USER_CREDITS);
                sqlite3_bind_int64(st, 3, uid);
                sqlite3_step(st);
                sqlite3_finalize(st);
            }
            if (sqlite3_prepare_v2(core->db, "SELECT credits FROM users WHERE id=?1", -1, &st, NULL) == SQLITE_OK) {
                sqlite3_bind_int64(st, 1, uid);
                if (sqlite3_step(st) == SQLITE_ROW) cur_credits = sqlite3_column_int64(st, 0);
                sqlite3_finalize(st);
            }
            granted = cur_credits - old_credits;
            db_ledger_record(core->db, uid, granted, cur_credits, "daily_bonus", "");
        }
        if (in_tx) sqlite3_exec(core->db, "COMMIT;", NULL, NULL, NULL);
        buf_appendf(&out, "{\"answer\":\"ok\",\"granted\":%lld,\"credits\":%lld}",
                    (long long)granted, (long long)cur_credits);
        pthread_mutex_unlock(&core->db_mu);
        emit_resp(writer, 200, "OK", "application/json", origin, out.data, out.len);
        buf_free(&out);
        return;
    } else if (strcmp(ep, "wallet/grant") == 0) {
        const char *env_tok = getenv("POPPYTROPPY_ADMIN_TOKEN");
        const char *req_tok = param_get(ps, "admin_token", "");
        if (!env_tok || !env_tok[0]) {
            pthread_mutex_unlock(&core->db_mu);
            emit_resp(writer, 403, "Forbidden", "application/json", origin,
                          "{\"answer\":\"error\",\"message\":\"Admin grants disabled\"}", 51);
            buf_free(&out);
            return;
        }
        if (!req_tok[0] || !consttime_eq(env_tok, req_tok)) {
            pthread_mutex_unlock(&core->db_mu);
            emit_resp(writer, 401, "Unauthorized", "application/json", origin,
                          "{\"answer\":\"wrongpass\",\"message\":\"Invalid admin token\"}", 54);
            buf_free(&out);
            return;
        }
        const char *target_login = param_get(ps, "target_login", "");
        const char *amount_s = param_get(ps, "amount", "");
        const char *new_mem = param_get(ps, "memstatus", "");
        int64_t amount = 0;
        if (!is_valid_login(target_login)) {
            pthread_mutex_unlock(&core->db_mu);
            emit_resp(writer, 400, "Bad Request", "application/json", origin,
                          "{\"answer\":\"error\",\"message\":\"Invalid target_login\"}", 50);
            buf_free(&out);
            return;
        }
        if (amount_s[0]) {
            if (!parse_i64_strict(amount_s, &amount) || amount < 1 || amount > MAX_ADMIN_GRANT) {
                pthread_mutex_unlock(&core->db_mu);
                emit_resp(writer, 400, "Bad Request", "application/json", origin,
                              "{\"answer\":\"error\",\"message\":\"Invalid amount\"}", 44);
                buf_free(&out);
                return;
            }
        } else if (!new_mem[0]) {
            pthread_mutex_unlock(&core->db_mu);
            emit_resp(writer, 400, "Bad Request", "application/json", origin,
                          "{\"answer\":\"error\",\"message\":\"Amount or memstatus required\"}", 58);
            buf_free(&out);
            return;
        }
        if (new_mem[0] && !is_valid_memstatus(new_mem)) {
            pthread_mutex_unlock(&core->db_mu);
            emit_resp(writer, 400, "Bad Request", "application/json", origin,
                          "{\"answer\":\"error\",\"message\":\"Invalid memstatus\"}", 47);
            buf_free(&out);
            return;
        }
        int64_t target_uid = -1;
        int64_t cur_credits = 0;
        char cur_mem[64] = "active-renew";
        sqlite3_stmt *st = NULL;
        if (sqlite3_prepare_v2(core->db, "SELECT id, credits, memstatus FROM users WHERE login=?1", -1, &st, NULL) == SQLITE_OK) {
            sqlite3_bind_text(st, 1, target_login, -1, SQLITE_TRANSIENT);
            if (sqlite3_step(st) == SQLITE_ROW) {
                target_uid = sqlite3_column_int64(st, 0);
                cur_credits = sqlite3_column_int64(st, 1);
                const char *ms = (const char *)sqlite3_column_text(st, 2);
                if (ms && ms[0]) snprintf(cur_mem, sizeof(cur_mem), "%s", ms);
            }
            sqlite3_finalize(st);
        }
        if (target_uid <= 0) {
            pthread_mutex_unlock(&core->db_mu);
            emit_resp(writer, 404, "Not Found", "application/json", origin,
                          "{\"answer\":\"nologin\",\"message\":\"Target user not found\"}", 53);
            buf_free(&out);
            return;
        }
        int64_t granted = 0;
        if (amount > 0) {
            int64_t old_credits = cur_credits;
            if (sqlite3_prepare_v2(core->db,
                    "UPDATE users SET credits = MIN(credits + ?1, ?2) WHERE id=?3",
                    -1, &st, NULL) == SQLITE_OK) {
                sqlite3_bind_int64(st, 1, amount);
                sqlite3_bind_int(st, 2, MAX_USER_CREDITS);
                sqlite3_bind_int64(st, 3, target_uid);
                sqlite3_step(st);
                sqlite3_finalize(st);
            }
            if (sqlite3_prepare_v2(core->db, "SELECT credits FROM users WHERE id=?1", -1, &st, NULL) == SQLITE_OK) {
                sqlite3_bind_int64(st, 1, target_uid);
                if (sqlite3_step(st) == SQLITE_ROW) cur_credits = sqlite3_column_int64(st, 0);
                sqlite3_finalize(st);
            }
            granted = cur_credits - old_credits;
            db_ledger_record(core->db, target_uid, granted, cur_credits, "admin_grant", "");
        }
        if (new_mem[0]) {
            if (sqlite3_prepare_v2(core->db, "UPDATE users SET memstatus=?1 WHERE id=?2", -1, &st, NULL) == SQLITE_OK) {
                sqlite3_bind_text(st, 1, new_mem, -1, SQLITE_TRANSIENT);
                sqlite3_bind_int64(st, 2, target_uid);
                sqlite3_step(st);
                sqlite3_finalize(st);
            }
            snprintf(cur_mem, sizeof(cur_mem), "%s", new_mem);
        }
        buf_append(&out, "{\"answer\":\"ok\",\"login\":");
        buf_append_json_str(&out, target_login);
        buf_appendf(&out, ",\"granted\":%lld,\"credits\":%lld,\"memstatus\":",
                    (long long)granted, (long long)cur_credits);
        buf_append_json_str(&out, cur_mem);
        buf_append(&out, "}");
        pthread_mutex_unlock(&core->db_mu);
        emit_resp(writer, 200, "OK", "application/json", origin, out.data, out.len);
        buf_free(&out);
        return;
    } else if (strcmp(ep, "save_event.php") == 0) {
        const char *ev = param_get(ps, "event_name", "");
        if (uid <= 0) {
            http_code = 401; http_status = "Unauthorized";
            buf_append(&out, "answer=wrongpass&message=Unauthorized");
        } else if (!ev[0] || strlen(ev) > 128) {
            http_code = 400; http_status = "Bad Request";
            buf_append(&out, "answer=error&message=Invalid+event_name");
        } else {
            sqlite3_stmt *st = NULL;
            if (sqlite3_prepare_v2(core->db, "INSERT OR IGNORE INTO events (user_id, event_name) VALUES (?1,?2)", -1, &st, NULL) == SQLITE_OK) {
                sqlite3_bind_int64(st, 1, uid);
                sqlite3_bind_text(st, 2, ev, -1, SQLITE_TRANSIENT);
                sqlite3_step(st);
                sqlite3_finalize(st);
            }
            buf_append(&out, "answer=ok");
        }
    } else if (strcmp(ep, "delete_user_events.php") == 0) {
        if (uid <= 0) {
            http_code = 401; http_status = "Unauthorized";
            buf_append(&out, "answer=wrongpass&message=Unauthorized");
        } else {
            for (int i = 0; i < ps->count; i++) {
                if (ps->items[i].key && strncmp(ps->items[i].key, "events", 6) == 0 &&
                    ps->items[i].val && ps->items[i].val[0]) {
                    sqlite3_stmt *st = NULL;
                    if (sqlite3_prepare_v2(core->db, "DELETE FROM events WHERE user_id=?1 AND event_name=?2", -1, &st, NULL) == SQLITE_OK) {
                        sqlite3_bind_int64(st, 1, uid);
                        sqlite3_bind_text(st, 2, ps->items[i].val, -1, SQLITE_TRANSIENT);
                        sqlite3_step(st);
                        sqlite3_finalize(st);
                    }
                }
            }
            buf_append(&out, "answer=ok");
        }
    } else if (strcmp(ep, "add_item.php") == 0) {
        const char *iid = param_get(ps, "item_id", "");
        if (uid <= 0) {
            http_code = 401; http_status = "Unauthorized";
            buf_append(&out, "answer=wrongpass&message=Unauthorized");
        } else if (!is_valid_item_id(iid)) {
            http_code = 400; http_status = "Bad Request";
            buf_append(&out, "answer=error&message=Invalid+item_id");
        } else {
            int credits = 1000;
            sqlite3_stmt *st = NULL;
            if (sqlite3_prepare_v2(core->db, "INSERT OR REPLACE INTO items (user_id, item_id, status) VALUES (?1,?2,1)", -1, &st, NULL) == SQLITE_OK) {
                sqlite3_bind_int64(st, 1, uid);
                sqlite3_bind_text(st, 2, iid, -1, SQLITE_TRANSIENT);
                sqlite3_step(st);
                sqlite3_finalize(st);
            }
            if (sqlite3_prepare_v2(core->db, "SELECT credits FROM users WHERE id=?1", -1, &st, NULL) == SQLITE_OK) {
                sqlite3_bind_int64(st, 1, uid);
                if (sqlite3_step(st) == SQLITE_ROW) credits = sqlite3_column_int(st, 0);
                sqlite3_finalize(st);
            }
            buf_appendf(&out, "answer=ok&credits=%d", credits);
        }
    } else if (strcmp(ep, "redeem_credits.php") == 0) {
        const char *iid = param_get(ps, "item_id", "");
        const char *cost_s = param_get(ps, "cost", NULL);
        if (!cost_s) cost_s = param_get(ps, "price", NULL);
        if (!cost_s) cost_s = param_get(ps, "credits", NULL);
        int64_t cost = 0;
        bool cost_ok = true;
        int catalog_price = -1;
        if (is_valid_item_id(iid)) {
            pthread_rwlock_rdlock(&core->snap_rwlock);
            catalog_price = store_lookup_price_locked(core, iid);
            pthread_rwlock_unlock(&core->snap_rwlock);
        }
        if (cost_s && cost_s[0]) {
            cost_ok = parse_i64_strict(cost_s, &cost);
        } else if (catalog_price > 0) {
            cost = catalog_price;
        }
        if (uid <= 0) {
            http_code = 401; http_status = "Unauthorized";
            buf_append(&out, "answer=wrongpass&message=Unauthorized");
        } else if (!is_valid_item_id(iid)) {
            http_code = 400; http_status = "Bad Request";
            buf_append(&out, "answer=error&message=Invalid+item_id");
        } else if (!cost_ok || cost < 0 || cost > MAX_USER_CREDITS) {
            http_code = 400; http_status = "Bad Request";
            buf_append(&out, "answer=error&message=Invalid+cost");
        } else {
            /* Enforce server-side store catalog price so clients cannot underpay for catalog items. */
            if (catalog_price > 0 && cost < catalog_price) {
                cost = catalog_price;
            }
            int64_t cur_credits = 0;
            sqlite3_stmt *st = NULL;
            bool in_tx = (sqlite3_exec(core->db, "BEGIN IMMEDIATE;", NULL, NULL, NULL) == SQLITE_OK);
            if (sqlite3_prepare_v2(core->db, "SELECT credits FROM users WHERE id=?1", -1, &st, NULL) == SQLITE_OK) {
                sqlite3_bind_int64(st, 1, uid);
                if (sqlite3_step(st) == SQLITE_ROW) cur_credits = sqlite3_column_int64(st, 0);
                sqlite3_finalize(st);
            }
            if (cur_credits < 0 || cost > cur_credits) {
                if (in_tx) sqlite3_exec(core->db, "ROLLBACK;", NULL, NULL, NULL);
                http_code = 400; http_status = "Bad Request";
                buf_appendf(&out, "answer=nocredits&message=Insufficient+credits&credits=%lld", (long long)(cur_credits > 0 ? cur_credits : 0));
            } else {
                bool deducted = true;
                if (cost > 0) {
                    deducted = false;
                    if (sqlite3_prepare_v2(core->db,
                            "UPDATE users SET credits = credits - ?1 WHERE id=?2 AND credits >= ?1",
                            -1, &st, NULL) == SQLITE_OK) {
                        sqlite3_bind_int64(st, 1, cost);
                        sqlite3_bind_int64(st, 2, uid);
                        if (sqlite3_step(st) == SQLITE_DONE && sqlite3_changes(core->db) == 1) {
                            deducted = true;
                            cur_credits -= cost;
                        }
                        sqlite3_finalize(st);
                    }
                }
                if (!deducted) {
                    if (in_tx) sqlite3_exec(core->db, "ROLLBACK;", NULL, NULL, NULL);
                    http_code = 400; http_status = "Bad Request";
                    buf_appendf(&out, "answer=nocredits&message=Insufficient+credits&credits=%lld", (long long)cur_credits);
                } else {
                    if (sqlite3_prepare_v2(core->db, "INSERT OR REPLACE INTO items (user_id, item_id, status) VALUES (?1,?2,1)", -1, &st, NULL) == SQLITE_OK) {
                        sqlite3_bind_int64(st, 1, uid);
                        sqlite3_bind_text(st, 2, iid, -1, SQLITE_TRANSIENT);
                        sqlite3_step(st);
                        sqlite3_finalize(st);
                    }
                    db_ledger_record(core->db, uid, -cost, cur_credits, "store_purchase", iid);
                    if (in_tx) sqlite3_exec(core->db, "COMMIT;", NULL, NULL, NULL);
                    buf_appendf(&out, "answer=ok&credits=%lld", (long long)cur_credits);
                }
            }
        }
    } else if (strcmp(ep, "remove_item.php") == 0) {
        const char *iid = param_get(ps, "item_id", "");
        if (uid <= 0) {
            http_code = 401; http_status = "Unauthorized";
            buf_append(&out, "answer=wrongpass&message=Unauthorized");
        } else if (!is_valid_item_id(iid)) {
            http_code = 400; http_status = "Bad Request";
            buf_append(&out, "answer=error&message=Invalid+item_id");
        } else {
            sqlite3_stmt *st = NULL;
            if (sqlite3_prepare_v2(core->db, "DELETE FROM items WHERE user_id=?1 AND item_id=?2", -1, &st, NULL) == SQLITE_OK) {
                sqlite3_bind_int64(st, 1, uid);
                sqlite3_bind_text(st, 2, iid, -1, SQLITE_TRANSIENT);
                sqlite3_step(st);
                sqlite3_finalize(st);
            }
            buf_append(&out, "answer=ok");
        }
    } else if (strcmp(ep, "list_items.php") == 0) {
        if (uid <= 0) {
            http_code = 401; http_status = "Unauthorized";
            buf_append(&out, "answer=wrongpass&message=Unauthorized");
        } else {
            Buf j; buf_init(&j);
            buf_append(&j, "{");
            sqlite3_stmt *st = NULL;
            if (sqlite3_prepare_v2(core->db, "SELECT item_id, status FROM items WHERE user_id=?1", -1, &st, NULL) == SQLITE_OK) {
                sqlite3_bind_int64(st, 1, uid);
                bool first = true;
                while (sqlite3_step(st) == SQLITE_ROW) {
                    if (!first) buf_append(&j, ",");
                    first = false;
                    buf_append_json_str(&j, (const char *)sqlite3_column_text(st, 0));
                    buf_appendf(&j, ":%d", sqlite3_column_int(st, 1));
                }
                sqlite3_finalize(st);
            }
            buf_append(&j, "}");
            buf_append(&out, "answer=ok&json=");
            buf_append_urlenc(&out, j.data);
            buf_free(&j);
        }
    } else if (strcmp(ep, "change_look.php") == 0) {
        const char *look = param_get(ps, "look", "");
        if (uid <= 0) {
            http_code = 401; http_status = "Unauthorized";
            buf_append(&out, "answer=wrongpass&message=Unauthorized");
        } else if (!look[0] || strlen(look) > 512) {
            http_code = 400; http_status = "Bad Request";
            buf_append(&out, "answer=error&message=Invalid+look");
        } else {
            sqlite3_stmt *st = NULL;
            if (sqlite3_prepare_v2(core->db, "UPDATE users SET look=?1 WHERE id=?2", -1, &st, NULL) == SQLITE_OK) {
                sqlite3_bind_text(st, 1, look, -1, SQLITE_TRANSIENT);
                sqlite3_bind_int64(st, 2, uid);
                sqlite3_step(st);
                sqlite3_finalize(st);
            }
            buf_append(&out, "answer=ok");
        }
    } else if (strcmp(ep, "updateuser.php") == 0) {
        const char *action = param_get(ps, "action", "");
        if (uid <= 0) {
            http_code = 401; http_status = "Unauthorized";
            buf_append(&out, "answer=wrongpass&message=Unauthorized");
        } else {
            sqlite3_stmt *st = NULL;
            if (strcmp(action, "delete") == 0) {
                if (sqlite3_prepare_v2(core->db, "DELETE FROM users WHERE id=?1", -1, &st, NULL) == SQLITE_OK) {
                    sqlite3_bind_int64(st, 1, uid);
                    sqlite3_step(st);
                    sqlite3_finalize(st);
                }
            } else {
                const char *fn = param_get(ps, "fname", "");
                const char *ln = param_get(ps, "lname", "");
                if ((fn[0] || ln[0]) && strlen(fn) <= 64 && strlen(ln) <= 64) {
                    if (sqlite3_prepare_v2(core->db, "UPDATE users SET fname=?1, lname=?2 WHERE id=?3", -1, &st, NULL) == SQLITE_OK) {
                        sqlite3_bind_text(st, 1, fn, -1, SQLITE_TRANSIENT);
                        sqlite3_bind_text(st, 2, ln, -1, SQLITE_TRANSIENT);
                        sqlite3_bind_int64(st, 3, uid);
                        sqlite3_step(st);
                        sqlite3_finalize(st);
                    }
                }
            }
            buf_append(&out, "answer=ok");
        }
    } else if (strcmp(ep, "change_password.php") == 0) {
        const char *nh = param_get(ps, "pass_hash_new", "");
        if (uid <= 0) {
            http_code = 401; http_status = "Unauthorized";
            buf_append(&out, "answer=wrongpass&message=Unauthorized");
        } else if (!nh[0] || strlen(nh) > 128) {
            http_code = 400; http_status = "Bad Request";
            buf_append(&out, "answer=error&message=Invalid+pass_hash_new");
        } else {
            sqlite3_stmt *st = NULL;
            if (sqlite3_prepare_v2(core->db, "UPDATE users SET pass_hash=?1 WHERE id=?2", -1, &st, NULL) == SQLITE_OK) {
                sqlite3_bind_text(st, 1, nh, -1, SQLITE_TRANSIENT);
                sqlite3_bind_int64(st, 2, uid);
                sqlite3_step(st);
                sqlite3_finalize(st);
            }
            buf_append(&out, "answer=ok");
        }
    } else if (strcmp(ep, "visit_scene.php") == 0) {
        const char *isl = param_get(ps, "island", "Hub");
        const char *room = param_get(ps, "lastRoom", "Town");
        int lx = atoi(param_get(ps, "lastx", "0"));
        int ly = atoi(param_get(ps, "lasty", "0"));
        if (uid <= 0) {
            http_code = 401; http_status = "Unauthorized";
            buf_append(&out, "answer=wrongpass&message=Unauthorized");
        } else {
            sqlite3_stmt *st = NULL;
            if (sqlite3_prepare_v2(core->db,
                    "INSERT OR REPLACE INTO scenes (user_id,island,room,x,y,updated_at) "
                    "VALUES (?1,?2,?3,?4,?5,strftime('%s','now'))",
                    -1, &st, NULL) == SQLITE_OK) {
                sqlite3_bind_int64(st, 1, uid);
                sqlite3_bind_text(st, 2, isl, -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(st, 3, room, -1, SQLITE_TRANSIENT);
                sqlite3_bind_int(st, 4, lx);
                sqlite3_bind_int(st, 5, ly);
                sqlite3_step(st);
                sqlite3_finalize(st);
            }
            if (sqlite3_prepare_v2(core->db,
                    "UPDATE users SET last_island=?1, last_room=?2, last_x=?3, last_y=?4 WHERE id=?5",
                    -1, &st, NULL) == SQLITE_OK) {
                sqlite3_bind_text(st, 1, isl, -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(st, 2, room, -1, SQLITE_TRANSIENT);
                sqlite3_bind_int(st, 3, lx);
                sqlite3_bind_int(st, 4, ly);
                sqlite3_bind_int64(st, 5, uid);
                sqlite3_step(st);
                sqlite3_finalize(st);
            }
            buf_append(&out, "answer=ok");
        }
    } else if (strcmp(ep, "started_islands.php") == 0 || strcmp(ep, "finished_islands.php") == 0) {
        bool is_fin = (strcmp(ep, "finished_islands.php") == 0);
        if (uid <= 0) {
            http_code = 401; http_status = "Unauthorized";
            buf_append(&out, "answer=wrongpass&message=Unauthorized");
        } else {
            for (int i = 0; i < ps->count; i++) {
                if (ps->items[i].key && strncmp(ps->items[i].key, "islands[", 8) == 0) {
                    const char *start = ps->items[i].key + 8;
                    const char *end = strchr(start, ']');
                    if (end && end > start) {
                        char iname[64];
                        size_t n = (size_t)(end - start);
                        if (n >= sizeof(iname)) n = sizeof(iname) - 1;
                        memcpy(iname, start, n);
                        iname[n] = '\0';
                        int64_t ts = ps->items[i].val ? atoll(ps->items[i].val) : 0;
                        if (ts <= 0) ts = (int64_t)time(NULL);
                        sqlite3_stmt *st = NULL;
                        const char *sql = is_fin
                            ? "INSERT INTO islands (user_id,island,finished_at) VALUES (?1,?2,?3) "
                              "ON CONFLICT(user_id,island) DO UPDATE SET finished_at=excluded.finished_at"
                            : "INSERT INTO islands (user_id,island,started_at) VALUES (?1,?2,?3) "
                              "ON CONFLICT(user_id,island) DO UPDATE SET started_at=excluded.started_at";
                        if (sqlite3_prepare_v2(core->db, sql, -1, &st, NULL) == SQLITE_OK) {
                            sqlite3_bind_int64(st, 1, uid);
                            sqlite3_bind_text(st, 2, iname, -1, SQLITE_TRANSIENT);
                            sqlite3_bind_int64(st, 3, ts);
                            sqlite3_step(st);
                            sqlite3_finalize(st);
                        }
                    }
                }
            }
            buf_append(&out, "answer=ok");
        }
    } else if (strcmp(ep, "reset_island.php") == 0) {
        const char *isl = param_get(ps, "island", "");
        if (uid <= 0) {
            http_code = 401; http_status = "Unauthorized";
            buf_append(&out, "answer=wrongpass&message=Unauthorized");
        } else if (!is_valid_ident(isl)) {
            http_code = 400; http_status = "Bad Request";
            buf_append(&out, "answer=error&message=Invalid+island");
        } else {
            char pat[128];
            snprintf(pat, sizeof(pat), "%s_%%", isl);
            sqlite3_stmt *st = NULL;
            if (sqlite3_prepare_v2(core->db, "DELETE FROM events WHERE user_id=?1 AND event_name LIKE ?2", -1, &st, NULL) == SQLITE_OK) {
                sqlite3_bind_int64(st, 1, uid);
                sqlite3_bind_text(st, 2, pat, -1, SQLITE_TRANSIENT);
                sqlite3_step(st);
                sqlite3_finalize(st);
            }
            buf_append(&out, "answer=ok");
        }
    } else if (strcmp(ep, "set_user_field.php") == 0) {
        const char *field = param_get(ps, "field", "");
        const char *val = param_get(ps, "value", "");
        if (uid <= 0) {
            http_code = 401; http_status = "Unauthorized";
            buf_append(&out, "answer=wrongpass&message=Unauthorized");
        } else if (!field[0] || strlen(field) > 128 || strlen(val) > 4096) {
            http_code = 400; http_status = "Bad Request";
            buf_append(&out, "answer=error&message=Invalid+field");
        } else {
            sqlite3_stmt *st = NULL;
            if (sqlite3_prepare_v2(core->db, "INSERT OR REPLACE INTO user_fields (user_id,field,val) VALUES (?1,?2,?3)", -1, &st, NULL) == SQLITE_OK) {
                sqlite3_bind_int64(st, 1, uid);
                sqlite3_bind_text(st, 2, field, -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(st, 3, val, -1, SQLITE_TRANSIENT);
                sqlite3_step(st);
                sqlite3_finalize(st);
            }
            buf_append(&out, "answer=ok");
        }
    } else if (strcmp(ep, "interface/PopUserField/getFields") == 0) {
        if (uid <= 0) {
            pthread_mutex_unlock(&core->db_mu);
            emit_resp(writer, 401, "Unauthorized", "application/json", origin,
                          "{\"answer\":\"wrongpass\",\"message\":\"Unauthorized\"}", 47);
            buf_free(&out);
            return;
        }
        buf_append(&out, "{\"answer\":\"ok\",\"fields\":{");
        sqlite3_stmt *st = NULL;
        if (sqlite3_prepare_v2(core->db, "SELECT field, val FROM user_fields WHERE user_id=?1", -1, &st, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(st, 1, uid);
            bool first = true;
            while (sqlite3_step(st) == SQLITE_ROW) {
                if (!first) buf_append(&out, ",");
                first = false;
                buf_append_json_str(&out, (const char *)sqlite3_column_text(st, 0));
                buf_append(&out, ":");
                buf_append_json_str(&out, (const char *)sqlite3_column_text(st, 1));
            }
            sqlite3_finalize(st);
        }
        buf_append(&out, "}}");
        pthread_mutex_unlock(&core->db_mu);
        emit_resp(writer, 200, "OK", "application/json", origin, out.data, out.len);
        buf_free(&out);
        return;
    } else if (strcmp(ep, "interface/PopScene/getLastVisitedScenes") == 0) {
        if (uid <= 0) {
            pthread_mutex_unlock(&core->db_mu);
            emit_resp(writer, 401, "Unauthorized", "application/json", origin,
                          "{\"answer\":\"wrongpass\",\"message\":\"Unauthorized\"}", 47);
            buf_free(&out);
            return;
        }
        buf_append(&out, "{\"answer\":\"ok\",\"scenes\":{");
        sqlite3_stmt *st = NULL;
        if (sqlite3_prepare_v2(core->db, "SELECT island,room,x,y FROM scenes WHERE user_id=?1", -1, &st, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(st, 1, uid);
            bool first = true;
            while (sqlite3_step(st) == SQLITE_ROW) {
                if (!first) buf_append(&out, ",");
                first = false;
                buf_append_json_str(&out, (const char *)sqlite3_column_text(st, 0));
                buf_append(&out, ":{\"room\":");
                buf_append_json_str(&out, (const char *)sqlite3_column_text(st, 1));
                buf_appendf(&out, ",\"x\":%d,\"y\":%d}", sqlite3_column_int(st, 2), sqlite3_column_int(st, 3));
            }
            sqlite3_finalize(st);
        }
        buf_append(&out, "}}");
        pthread_mutex_unlock(&core->db_mu);
        emit_resp(writer, 200, "OK", "application/json", origin, out.data, out.len);
        buf_free(&out);
        return;
    } else if (strcmp(ep, "lookCloset/save_user_look.php") == 0) {
        const char *look = param_get(ps, "look", "");
        int lt = atoi(param_get(ps, "look_type", "5020"));
        int64_t lid = 0;
        if (uid <= 0) {
            http_code = 401; http_status = "Unauthorized";
            buf_append(&out, "answer=wrongpass&message=Unauthorized");
        } else if (!look[0] || strlen(look) > 512) {
            http_code = 400; http_status = "Bad Request";
            buf_append(&out, "answer=error&message=Invalid+look");
        } else {
            sqlite3_stmt *st = NULL;
            if (sqlite3_prepare_v2(core->db, "INSERT INTO closet_looks (user_id,look,look_type) VALUES (?1,?2,?3)", -1, &st, NULL) == SQLITE_OK) {
                sqlite3_bind_int64(st, 1, uid);
                sqlite3_bind_text(st, 2, look, -1, SQLITE_TRANSIENT);
                sqlite3_bind_int(st, 3, lt);
                if (sqlite3_step(st) == SQLITE_DONE) lid = sqlite3_last_insert_rowid(core->db);
                sqlite3_finalize(st);
            }
            buf_appendf(&out, "answer=ok&look_item_id=%lld", (long long)lid);
        }
    } else if (strcmp(ep, "lookCloset/delete_user_look.php") == 0) {
        int64_t lid = atoll(param_get(ps, "look_item_id", "0"));
        if (uid <= 0) {
            http_code = 401; http_status = "Unauthorized";
            buf_append(&out, "answer=wrongpass&message=Unauthorized");
        } else {
            if (lid > 0) {
                sqlite3_stmt *st = NULL;
                if (sqlite3_prepare_v2(core->db, "DELETE FROM closet_looks WHERE id=?1 AND user_id=?2", -1, &st, NULL) == SQLITE_OK) {
                    sqlite3_bind_int64(st, 1, lid);
                    sqlite3_bind_int64(st, 2, uid);
                    sqlite3_step(st);
                    sqlite3_finalize(st);
                }
            }
            buf_append(&out, "answer=ok");
        }
    } else if (strcmp(ep, "lookCloset/get_look_closet.php") == 0) {
        if (uid <= 0) {
            http_code = 401; http_status = "Unauthorized";
            buf_append(&out, "answer=wrongpass&message=Unauthorized");
        } else {
            Buf j; buf_init(&j);
            buf_append(&j, "[");
            sqlite3_stmt *st = NULL;
            if (sqlite3_prepare_v2(core->db, "SELECT id, look, look_type FROM closet_looks WHERE user_id=?1 ORDER BY id DESC LIMIT 30", -1, &st, NULL) == SQLITE_OK) {
                sqlite3_bind_int64(st, 1, uid);
                bool first = true;
                while (sqlite3_step(st) == SQLITE_ROW) {
                    if (!first) buf_append(&j, ",");
                    first = false;
                    buf_appendf(&j, "{\"look_item_id\":%lld,\"look\":", (long long)sqlite3_column_int64(st, 0));
                    buf_append_json_str(&j, (const char *)sqlite3_column_text(st, 1));
                    buf_appendf(&j, ",\"look_type\":%d}", sqlite3_column_int(st, 2));
                }
                sqlite3_finalize(st);
            }
            buf_append(&j, "]");
            buf_append(&out, "answer=ok&json=");
            buf_append_urlenc(&out, j.data);
            buf_free(&j);
        }
    } else if (strcmp(ep, "interface/Decorations/save") == 0) {
        const char *sid = param_get(ps, "scene_id", "");
        const char *stk = param_get(ps, "stickers", "[]");
        if (uid <= 0) {
            pthread_mutex_unlock(&core->db_mu);
            emit_resp(writer, 401, "Unauthorized", "application/json", origin,
                          "{\"answer\":\"wrongpass\",\"message\":\"Unauthorized\"}", 47);
            buf_free(&out);
            return;
        }
        if (sid[0] && strlen(sid) <= 128 && strlen(stk) <= 65536) {
            sqlite3_stmt *st = NULL;
            if (sqlite3_prepare_v2(core->db, "INSERT OR REPLACE INTO decorations (user_id,scene_id,stickers) VALUES (?1,?2,?3)", -1, &st, NULL) == SQLITE_OK) {
                sqlite3_bind_int64(st, 1, uid);
                sqlite3_bind_text(st, 2, sid, -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(st, 3, stk, -1, SQLITE_TRANSIENT);
                sqlite3_step(st);
                sqlite3_finalize(st);
            }
        }
        pthread_mutex_unlock(&core->db_mu);
        emit_resp(writer, 200, "OK", "application/json", origin, "{\"answer\":\"ok\"}", 15);
        buf_free(&out);
        return;
    } else if (strcmp(ep, "interface/Decorations/get") == 0) {
        const char *sid = param_get(ps, "scene_id", "");
        if (uid <= 0) {
            pthread_mutex_unlock(&core->db_mu);
            emit_resp(writer, 401, "Unauthorized", "application/json", origin,
                          "{\"answer\":\"wrongpass\",\"message\":\"Unauthorized\"}", 47);
            buf_free(&out);
            return;
        }
        Buf stk; buf_init(&stk);
        buf_append(&stk, "[]");
        if (sid[0]) {
            sqlite3_stmt *st = NULL;
            if (sqlite3_prepare_v2(core->db, "SELECT stickers FROM decorations WHERE user_id=?1 AND scene_id=?2", -1, &st, NULL) == SQLITE_OK) {
                sqlite3_bind_int64(st, 1, uid);
                sqlite3_bind_text(st, 2, sid, -1, SQLITE_TRANSIENT);
                if (sqlite3_step(st) == SQLITE_ROW) {
                    if (stk.data) {
                        stk.len = 0;
                        stk.data[0] = '\0';
                    }
                    buf_append(&stk, (const char *)sqlite3_column_text(st, 0));
                }
                sqlite3_finalize(st);
            }
        }
        buf_append(&out, "{\"answer\":\"ok\",\"stickers\":");
        buf_append_json_str(&out, stk.data);
        buf_append(&out, "}");
        buf_free(&stk);
        pthread_mutex_unlock(&core->db_mu);
        emit_resp(writer, 200, "OK", "application/json", origin, out.data, out.len);
        buf_free(&out);
        return;
    } else if (strcmp(ep, "games/interface/submit_game.php") == 0) {
        const char *gn = param_get(ps, "gamename", "");
        const char *sc_s = param_get(ps, "score", "0");
        int64_t sc = 0;
        if (uid <= 0) {
            http_code = 401; http_status = "Unauthorized";
            buf_append(&out, "answer=wrongpass&message=Unauthorized");
        } else if (!is_valid_ident(gn)) {
            http_code = 400; http_status = "Bad Request";
            buf_append(&out, "answer=error&message=Invalid+gamename");
        } else if (!parse_i64_strict(sc_s, &sc) || sc < 0 || sc > MAX_GAME_SCORE) {
            http_code = 400; http_status = "Bad Request";
            buf_append(&out, "answer=error&message=Invalid+score");
        } else {
            int64_t now = (int64_t)time(NULL);
            int64_t last_ts = 0;
            sqlite3_stmt *st = NULL;
            if (sqlite3_prepare_v2(core->db,
                    "SELECT COALESCE(MAX(created_at), 0) FROM highscores WHERE user_id=?1",
                    -1, &st, NULL) == SQLITE_OK) {
                sqlite3_bind_int64(st, 1, uid);
                if (sqlite3_step(st) == SQLITE_ROW) last_ts = sqlite3_column_int64(st, 0);
                sqlite3_finalize(st);
            }
            int award = (now - last_ts >= GAME_REWARD_COOLDOWN_SEC) ? GAME_CREDIT_REWARD : 0;
            if (sqlite3_prepare_v2(core->db,
                    "INSERT INTO highscores (user_id,gamename,score,created_at) VALUES (?1,?2,?3,?4)",
                    -1, &st, NULL) == SQLITE_OK) {
                sqlite3_bind_int64(st, 1, uid);
                sqlite3_bind_text(st, 2, gn, -1, SQLITE_TRANSIENT);
                sqlite3_bind_int64(st, 3, sc);
                sqlite3_bind_int64(st, 4, now);
                sqlite3_step(st);
                sqlite3_finalize(st);
            }
            if (award > 0) {
                int64_t old_credits = 0;
                int64_t new_credits = 0;
                if (sqlite3_prepare_v2(core->db, "SELECT credits FROM users WHERE id=?1", -1, &st, NULL) == SQLITE_OK) {
                    sqlite3_bind_int64(st, 1, uid);
                    if (sqlite3_step(st) == SQLITE_ROW) old_credits = sqlite3_column_int64(st, 0);
                    sqlite3_finalize(st);
                }
                if (sqlite3_prepare_v2(core->db,
                        "UPDATE users SET credits = MIN(credits + ?1, ?2) WHERE id=?3",
                        -1, &st, NULL) == SQLITE_OK) {
                    sqlite3_bind_int(st, 1, award);
                    sqlite3_bind_int(st, 2, MAX_USER_CREDITS);
                    sqlite3_bind_int64(st, 3, uid);
                    sqlite3_step(st);
                    sqlite3_finalize(st);
                }
                if (sqlite3_prepare_v2(core->db, "SELECT credits FROM users WHERE id=?1", -1, &st, NULL) == SQLITE_OK) {
                    sqlite3_bind_int64(st, 1, uid);
                    if (sqlite3_step(st) == SQLITE_ROW) new_credits = sqlite3_column_int64(st, 0);
                    sqlite3_finalize(st);
                }
                int64_t delta = new_credits - old_credits;
                if (delta > 0) {
                    db_ledger_record(core->db, uid, delta, new_credits, "arcade_reward", "");
                }
            }
            buf_appendf(&out, "answer=ok&credits=%d", award);
        }
    } else if (strcmp(ep, "games/interface/get_highscores.php") == 0) {
        const char *gn = param_get(ps, "gamename", "");
        Buf j; buf_init(&j);
        buf_append(&j, "[");
        sqlite3_stmt *st = NULL;
        if (sqlite3_prepare_v2(core->db,
                "SELECT u.login, h.score FROM highscores h JOIN users u ON u.id=h.user_id "
                "WHERE h.gamename=?1 ORDER BY h.score DESC LIMIT 20",
                -1, &st, NULL) == SQLITE_OK) {
            sqlite3_bind_text(st, 1, gn, -1, SQLITE_TRANSIENT);
            bool first = true;
            while (sqlite3_step(st) == SQLITE_ROW) {
                if (!first) buf_append(&j, ",");
                first = false;
                buf_append(&j, "{\"login\":");
                buf_append_json_str(&j, (const char *)sqlite3_column_text(st, 0));
                buf_appendf(&j, ",\"score\":%d}", sqlite3_column_int(st, 1));
            }
            sqlite3_finalize(st);
        }
        buf_append(&j, "]");
        buf_append(&out, "answer=ok&json=");
        buf_append_urlenc(&out, j.data);
        buf_free(&j);
    } else if (strcmp(ep, "friends/add_friend.php") == 0) {
        const char *fl = param_get(ps, "friend_login", "");
        if (uid <= 0) {
            http_code = 401; http_status = "Unauthorized";
            buf_append(&out, "answer=wrongpass&message=Unauthorized");
        } else if (!is_valid_login(fl)) {
            http_code = 400; http_status = "Bad Request";
            buf_append(&out, "answer=error&message=Invalid+friend_login");
        } else {
            sqlite3_stmt *st = NULL;
            if (sqlite3_prepare_v2(core->db, "INSERT OR IGNORE INTO friends (user_id,friend_login) VALUES (?1,?2)", -1, &st, NULL) == SQLITE_OK) {
                sqlite3_bind_int64(st, 1, uid);
                sqlite3_bind_text(st, 2, fl, -1, SQLITE_TRANSIENT);
                sqlite3_step(st);
                sqlite3_finalize(st);
            }
            buf_append(&out, "answer=ok");
        }
    } else if (strcmp(ep, "friends/remove_friend.php") == 0) {
        const char *fl = param_get(ps, "friend_login", "");
        if (uid <= 0) {
            http_code = 401; http_status = "Unauthorized";
            buf_append(&out, "answer=wrongpass&message=Unauthorized");
        } else if (!is_valid_login(fl)) {
            http_code = 400; http_status = "Bad Request";
            buf_append(&out, "answer=error&message=Invalid+friend_login");
        } else {
            sqlite3_stmt *st = NULL;
            if (sqlite3_prepare_v2(core->db, "DELETE FROM friends WHERE user_id=?1 AND friend_login=?2", -1, &st, NULL) == SQLITE_OK) {
                sqlite3_bind_int64(st, 1, uid);
                sqlite3_bind_text(st, 2, fl, -1, SQLITE_TRANSIENT);
                sqlite3_step(st);
                sqlite3_finalize(st);
            }
            buf_append(&out, "answer=ok");
        }
    } else {
        buf_append(&out, "answer=ok");
    }

    pthread_mutex_unlock(&core->db_mu);
    emit_resp(writer, http_code, http_status, "application/x-www-form-urlencoded", origin,
              out.data ? out.data : "", out.len);
    buf_free(&out);
}

#ifndef POPPYTROPPY_HW_MODULE
static void *client_thread(void *arg) {
    int fd = (int)(intptr_t)arg;
    struct timeval tv = { .tv_sec = 10, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    char *req = malloc(MAX_REQ_BYTES + 1);
    if (!req) goto done;

    size_t total = 0;
    size_t header_end = 0;
    size_t content_length = 0;
    bool has_cl = false;

    while (total < MAX_REQ_BYTES) {
        ssize_t n = recv(fd, req + total, MAX_REQ_BYTES - total, 0);
        if (n <= 0) break;
        total += (size_t)n;
        req[total] = '\0';
        if (!header_end) {
            char *eoh = strstr(req, "\r\n\r\n");
            if (eoh) {
                header_end = (size_t)(eoh - req) + 4;
                /* Strictly parse Content-Length */
                const char *cl = req;
                while ((cl = strstr(cl, "\r\n")) != NULL && (size_t)(cl - req) < header_end) {
                    cl += 2;
                    if ((size_t)(cl - req) >= header_end) break;
                    if (strncasecmp(cl, "Content-Length:", 15) == 0) {
                        const char *v = cl + 15;
                        while (*v == ' ' || *v == '\t') v++;
                        const char *eol = strstr(v, "\r\n");
                        if (!eol || eol == v) {
                            send_response(fd, 400, "Bad Request", "text/plain", "", "Bad Content-Length", 18);
                            goto done;
                        }
                        char clbuf[32];
                        size_t cllen = (size_t)(eol - v);
                        while (cllen > 0 && (v[cllen - 1] == ' ' || v[cllen - 1] == '\t')) cllen--;
                        if (cllen == 0 || cllen >= sizeof(clbuf)) {
                            send_response(fd, 400, "Bad Request", "text/plain", "", "Bad Content-Length", 18);
                            goto done;
                        }
                        memcpy(clbuf, v, cllen);
                        clbuf[cllen] = '\0';
                        int64_t parsed_cl = -1;
                        if (!parse_i64_strict(clbuf, &parsed_cl) || parsed_cl < 0) {
                            send_response(fd, 400, "Bad Request", "text/plain", "", "Bad Content-Length", 18);
                            goto done;
                        }
                        if ((uint64_t)parsed_cl > MAX_REQ_BYTES ||
                            header_end > MAX_REQ_BYTES - (size_t)parsed_cl) {
                            send_response(fd, 413, "Payload Too Large", "text/plain", "", "Payload Too Large", 17);
                            goto done;
                        }
                        if (has_cl && content_length != (size_t)parsed_cl) {
                            send_response(fd, 400, "Bad Request", "text/plain", "", "Conflicting Content-Length", 26);
                            goto done;
                        }
                        content_length = (size_t)parsed_cl;
                        has_cl = true;
                    }
                }
            }
        }
        if (header_end && total >= header_end + content_length) break;
    }

    if (total == 0) goto done;
    if (!header_end) {
        if (total >= MAX_REQ_BYTES) {
            send_response(fd, 413, "Payload Too Large", "text/plain", "", "Headers Too Large", 17);
        }
        goto done;
    }
    if (content_length > MAX_REQ_BYTES || header_end > MAX_REQ_BYTES - content_length) {
        send_response(fd, 413, "Payload Too Large", "text/plain", "", "Payload Too Large", 17);
        goto done;
    }

    /* Parse request line */
    char method[16] = "", target[1024] = "";
    if (sscanf(req, "%15s %1023s", method, target) != 2) {
        send_response(fd, 400, "Bad Request", "text/plain", "", "Bad Request", 11);
        goto done;
    }

    /* Extract Origin and WebSocket Upgrade headers */
    char origin[256] = "";
    char ws_key[128] = "";
    bool is_ws_upgrade = false;
    const char *p = req;
    while ((p = strstr(p, "\r\n")) != NULL && (size_t)(p - req) < header_end) {
        p += 2;
        if (strncasecmp(p, "Origin:", 7) == 0) {
            const char *v = p + 7;
            while (*v == ' ' || *v == '\t') v++;
            const char *eol = strstr(v, "\r\n");
            if (eol) {
                size_t olen = (size_t)(eol - v);
                if (olen > 0 && olen < sizeof(origin)) {
                    memcpy(origin, v, olen);
                    origin[olen] = '\0';
                    if (!origin_is_safe(origin, sizeof(origin))) origin[0] = '\0';
                }
            }
        } else if (strncasecmp(p, "Upgrade:", 8) == 0) {
            const char *v = p + 8;
            while (*v == ' ' || *v == '\t') v++;
            if (strncasecmp(v, "websocket", 9) == 0) is_ws_upgrade = true;
        } else if (strncasecmp(p, "Sec-WebSocket-Key:", 18) == 0) {
            const char *v = p + 18;
            while (*v == ' ' || *v == '\t') v++;
            const char *eol = strstr(v, "\r\n");
            if (eol) {
                size_t klen = (size_t)(eol - v);
                if (klen >= sizeof(ws_key)) klen = sizeof(ws_key) - 1;
                memcpy(ws_key, v, klen);
                ws_key[klen] = '\0';
            }
        }
    }

    if (is_ws_upgrade && ws_key[0]) {
        /* Idle receive timeout (300s) and bounded send timeout (5s) to prevent slow-reader stalls */
        struct timeval ws_rcv_tv = { .tv_sec = 300, .tv_usec = 0 };
        struct timeval ws_snd_tv = { .tv_sec = 5, .tv_usec = 0 };
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &ws_rcv_tv, sizeof(ws_rcv_tv));
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &ws_snd_tv, sizeof(ws_snd_tv));
        free(req);
        req = NULL;
        sfs2x_handle_ws(fd, ws_key, "client");
        goto done;
    }

    if (strcmp(method, "OPTIONS") == 0) {
        send_response(fd, 204, "No Content", "text/plain", origin, "", 0);
        goto done;
    }

    /* NetworkMonitor.check() sends unauthenticated HEAD /status.php to verify connectivity */
    if (strcmp(method, "HEAD") == 0) {
        send_response(fd, 200, "OK", "text/plain", origin, "", 0);
        goto done;
    }

    /* Split path and query */
    char path[1024];
    const char *qmark = strchr(target, '?');
    if (qmark) {
        size_t plen = (size_t)(qmark - target);
        if (plen >= sizeof(path)) plen = sizeof(path) - 1;
        memcpy(path, target, plen);
        path[plen] = '\0';
    } else {
        snprintf(path, sizeof(path), "%s", target);
    }

    /* Serve static file if --static is enabled and it's a GET to a non-API path */
    if (g_static_real[0] && strcmp(method, "GET") == 0 &&
        path[0] == '/' &&
        strstr(path, ".php") == NULL &&
        strncmp(path, "/interface/", 11) != 0 &&
        strncmp(path, "/wallet/", 8) != 0 &&
        strncmp(path, "/pop/api/", 9) != 0 &&
        strncmp(path, "/api/", 5) != 0 &&
        strcmp(path, "/healthz") != 0) {
        if (strstr(path, "..") == NULL && strchr(path, '\\') == NULL) {
            char fp[PATH_MAX];
            int nfp = 0;
            if (strcmp(path, "/") == 0) {
                nfp = snprintf(fp, sizeof(fp), "%s/index.html", g_static_real);
            } else {
                nfp = snprintf(fp, sizeof(fp), "%s%s", g_static_real, path);
            }
            if (nfp > 0 && (size_t)nfp < sizeof(fp)) {
                char resolved[PATH_MAX];
                if (realpath(fp, resolved) != NULL) {
                    if (strncmp(resolved, g_static_real, g_static_real_len) != 0 ||
                        (resolved[g_static_real_len] != '/' && resolved[g_static_real_len] != '\0')) {
                        send_response(fd, 403, "Forbidden", "text/plain", origin, "Forbidden", 9);
                        goto done;
                    }
                    struct stat st;
                    if (stat(resolved, &st) == 0 && S_ISREG(st.st_mode)) {
                        send_file_contents(fd, resolved, guess_mime(resolved), origin);
                        goto done;
                    }
                }
            }
        }
    }

    Params ps;
    memset(&ps, 0, sizeof(ps));
    if (qmark) pt_params_parse(&ps, qmark + 1);
    if (total > header_end) pt_params_parse(&ps, req + header_end);

    PtRespWriter writer = { standalone_write_response, &fd };
    pt_core_handle_api(g_core, path, &ps, origin, &writer);

    pt_params_free(&ps);

done:
    free(req);
    close(fd);
    atomic_fetch_sub_explicit(&g_active_conns, 1, memory_order_acq_rel);
    return NULL;
}

static void on_sig(int sig) {
    (void)sig;
    g_running = 0;
    if (g_listen_fd >= 0) close(g_listen_fd);
}

int main(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--listen") == 0 && i + 1 < argc) {
            char *arg = argv[++i];
            char *colon = strrchr(arg, ':');
            if (colon) {
                size_t hlen = (size_t)(colon - arg);
                if (hlen >= sizeof(g_bind_host)) hlen = sizeof(g_bind_host) - 1;
                memcpy(g_bind_host, arg, hlen);
                g_bind_host[hlen] = '\0';
                g_bind_port = atoi(colon + 1);
            } else {
                g_bind_port = atoi(arg);
            }
        } else if (strcmp(argv[i], "--db") == 0 && i + 1 < argc) {
            snprintf(g_db_path, sizeof(g_db_path), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--snapshots") == 0 && i + 1 < argc) {
            snprintf(g_snap_dir, sizeof(g_snap_dir), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--static") == 0 && i + 1 < argc) {
            snprintf(g_static_dir, sizeof(g_static_dir), "%s", argv[++i]);
        }
    }

    if (g_static_dir[0]) {
        if (!realpath(g_static_dir, g_static_real)) {
            fprintf(stderr, "Invalid --static directory %s: %s\n", g_static_dir, strerror(errno));
            return 1;
        }
        g_static_real_len = strlen(g_static_real);
        while (g_static_real_len > 1 && g_static_real[g_static_real_len - 1] == '/') {
            g_static_real[--g_static_real_len] = '\0';
        }
    }

    char init_err[256] = "";
    g_core = pt_core_create(g_db_path, g_snap_dir, init_err, sizeof(init_err));
    if (!g_core) {
        fprintf(stderr, "Failed to initialize core: %s\n", init_err[0] ? init_err : "unknown");
        return 1;
    }

    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    signal(SIGPIPE, SIG_IGN);

    g_listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (g_listen_fd < 0) { perror("socket"); pt_core_destroy(g_core); return 1; }
    int one = 1;
    setsockopt(g_listen_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)g_bind_port);
    if (inet_pton(AF_INET, g_bind_host, &addr.sin_addr) != 1) {
        fprintf(stderr, "Invalid bind address: %s\n", g_bind_host);
        pt_core_destroy(g_core);
        return 1;
    }

    if (bind(g_listen_fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        perror("bind");
        pt_core_destroy(g_core);
        return 1;
    }
    if (listen(g_listen_fd, 128) != 0) {
        perror("listen");
        pt_core_destroy(g_core);
        return 1;
    }

    fprintf(stderr,
            "[poppytroppy-server] listening on %s:%d (db=%s, snapshots=%s, max_conns=%d, cached_snaps=%zu+%zu+%zu, store_items=%zu)\n",
            g_bind_host, g_bind_port, g_db_path, g_snap_dir, MAX_CONCURRENT_CONNS,
            g_core->snap_avatar_parts.len, g_core->snap_redeemable.len, g_core->snap_npcs.len, g_core->store_item_count);

    while (g_running) {
        struct sockaddr_in cli;
        socklen_t clen = sizeof(cli);
        int cfd = accept(g_listen_fd, (struct sockaddr *)&cli, &clen);
        if (cfd < 0) {
            if (errno == EINTR) continue;
            break;
        }
        int cur = atomic_fetch_add_explicit(&g_active_conns, 1, memory_order_acq_rel);
        if (cur >= MAX_CONCURRENT_CONNS) {
            atomic_fetch_sub_explicit(&g_active_conns, 1, memory_order_acq_rel);
            const char *busy =
                "HTTP/1.1 503 Service Unavailable\r\n"
                "Content-Type: text/plain\r\n"
                "Content-Length: 19\r\n"
                "Connection: close\r\n"
                "\r\n"
                "Service Unavailable";
            send_all(cfd, busy, strlen(busy));
            close(cfd);
            continue;
        }
        pthread_t th;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&th, &attr, client_thread, (void *)(intptr_t)cfd) != 0) {
            atomic_fetch_sub_explicit(&g_active_conns, 1, memory_order_acq_rel);
            close(cfd);
        }
        pthread_attr_destroy(&attr);
    }

    sfs2x_shutdown();
    pt_core_destroy(g_core);
    g_core = NULL;
    return 0;
}
#endif /* POPPYTROPPY_HW_MODULE */
