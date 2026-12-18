/*
 * test_hw_poppytroppy.c: C11 verification suite for libhw_poppytroppy.so
 * (holyWisp hw_app_module_v1 ABI, HTTP/SQLite endpoints, concurrency, and
 * SFS2X binary WebSocket sessions).
 */
#define _XOPEN_SOURCE 700

#include "holywisp/app.h"
#include "src/sfs2x.h"

#include <assert.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_checks = 0;

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
        exit(1); \
    } \
    g_checks++; \
} while (0)

static void resp_init(hw_app_http_resp *resp) {
    memset(resp, 0, sizeof(*resp));
    resp->status = 200;
    snprintf(resp->content_type, sizeof(resp->content_type), "application/octet-stream");
    resp->body = resp->inline_body;
    resp->body_cap = HW_APP_INLINE_BODY - 1;
}

static void resp_free(hw_app_http_resp *resp) {
    if (resp->body && resp->body != resp->inline_body) free(resp->body);
    resp->body = NULL;
    resp->body_len = 0;
    resp->body_cap = 0;
}

static int resp_has_header_substr(const hw_app_http_resp *resp, const char *needle) {
    for (size_t i = 0; i < resp->extra_header_count; i++) {
        if (strstr(resp->extra_headers[i], needle) != NULL) return 1;
    }
    return 0;
}

static void do_http(const hw_app_module *mod, void *state,
                    const char *method, const char *path, const char *query,
                    const char *body, const char *origin, hw_app_http_resp *resp) {
    resp_init(resp);
    hw_app_header hdrs[1];
    size_t hcount = 0;
    if (origin && origin[0]) {
        hdrs[0].name = "Origin";
        hdrs[0].value = origin;
        hcount = 1;
    }
    hw_app_http_req req;
    memset(&req, 0, sizeof(req));
    req.method = method;
    req.path = path;
    req.query = query ? query : "";
    req.host = "pages.eli.gift";
    req.client_ip = "127.0.0.1";
    req.headers = hcount ? hdrs : NULL;
    req.header_count = hcount;
    req.body = (const uint8_t *)body;
    req.body_len = body ? strlen(body) : 0;

    int rc = mod->on_http(state, &req, resp);
    CHECK(rc == 1, "on_http returned 1");
}

/* ---- Concurrent HTTP test worker --------------------------------------- */

typedef struct {
    const hw_app_module *mod;
    void *state;
    int tid;
} worker_ctx;

static void *http_worker_fn(void *arg) {
    worker_ctx *ctx = (worker_ctx *)arg;
    for (int i = 0; i < 25; i++) {
        hw_app_http_resp resp;
        if ((i % 4) == 0) {
            do_http(ctx->mod, ctx->state, "GET", "/pop/api/healthz", "", NULL, NULL, &resp);
            CHECK(resp.status == 200 && strstr((const char *)resp.body, "\"ok\":true") != NULL,
                  "concurrent healthz ok");
        } else if ((i % 4) == 1) {
            do_http(ctx->mod, ctx->state, "POST", "/pop/api/wallet/balance", "",
                    "login=alice&pass_hash=hash_alice_123", NULL, &resp);
            CHECK(resp.status == 200 && strstr((const char *)resp.body, "\"answer\":\"ok\"") != NULL,
                  "concurrent wallet/balance ok");
        } else if ((i % 4) == 2) {
            char body[128];
            snprintf(body, sizeof(body),
                     "login=alice&pass_hash=hash_alice_123&event_name=ev_t%d_%d", ctx->tid, i);
            do_http(ctx->mod, ctx->state, "POST", "/pop/api/save_event.php", "", body, NULL, &resp);
            CHECK(resp.status == 200 && strstr((const char *)resp.body, "answer=ok") != NULL,
                  "concurrent save_event ok");
        } else {
            do_http(ctx->mod, ctx->state, "GET", "/pop/api/get_avatar_parts.php", "", NULL, NULL, &resp);
            CHECK(resp.status == 200 && resp.body_len > 0, "concurrent snapshot ok");
        }
        resp_free(&resp);
    }
    return NULL;
}

/* ---- Mock WebSocket transport for SFS2X testing ------------------------ */

#define MAX_CAPTURED_FRAMES 32

typedef struct {
    enum hw_app_ws_opcode opcode;
    uint8_t *data;
    size_t len;
} captured_frame;

typedef struct {
    pthread_mutex_t mu;
    captured_frame frames[MAX_CAPTURED_FRAMES];
    size_t count;
    int closed;
    uint16_t close_code;
} ws_sink;

static void ws_sink_init(ws_sink *s) {
    memset(s, 0, sizeof(*s));
    pthread_mutex_init(&s->mu, NULL);
}

static void ws_sink_clear(ws_sink *s) {
    pthread_mutex_lock(&s->mu);
    for (size_t i = 0; i < s->count; i++) {
        free(s->frames[i].data);
        s->frames[i].data = NULL;
    }
    s->count = 0;
    pthread_mutex_unlock(&s->mu);
}

static void ws_sink_destroy(ws_sink *s) {
    ws_sink_clear(s);
    pthread_mutex_destroy(&s->mu);
}

static int mock_ws_send(hw_app_ws_conn *conn, enum hw_app_ws_opcode opcode,
                        const uint8_t *data, size_t len) {
    ws_sink *s = (ws_sink *)conn->transport_ud;
    pthread_mutex_lock(&s->mu);
    if (s->count < MAX_CAPTURED_FRAMES) {
        captured_frame *f = &s->frames[s->count++];
        f->opcode = opcode;
        f->len = len;
        f->data = len ? malloc(len) : NULL;
        if (len && f->data) memcpy(f->data, data, len);
    }
    pthread_mutex_unlock(&s->mu);
    return 0;
}

static void mock_ws_close(hw_app_ws_conn *conn, uint16_t code, const char *reason) {
    (void)reason;
    ws_sink *s = (ws_sink *)conn->transport_ud;
    pthread_mutex_lock(&s->mu);
    s->closed = 1;
    s->close_code = code;
    pthread_mutex_unlock(&s->mu);
}

static void send_sfs(const hw_app_module *mod, void *state, hw_app_ws_conn *conn,
                     uint8_t ctrl, int16_t action, const sfs_val *params) {
    sfs_buf pkt;
    sfs_buf_init(&pkt);
    CHECK(sfs_encode_packet(&pkt, ctrl, action, params) == 0, "encode SFS2X packet");
    hw_app_ws_frame fr = { HW_APP_WS_BINARY, pkt.data, pkt.len };
    CHECK(mod->on_ws(state, conn, &fr) == 1, "on_ws binary handled");
    sfs_buf_free(&pkt);
}

typedef struct {
    const hw_app_module *mod;
    void *state;
    int close_triggered;
} reentrant_ctx;

static int reentrant_ws_send(hw_app_ws_conn *conn, enum hw_app_ws_opcode opcode,
                             const uint8_t *data, size_t len) {
    (void)opcode;
    (void)data;
    (void)len;
    reentrant_ctx *rctx = (reentrant_ctx *)conn->transport_ud;
    if (rctx && !rctx->close_triggered) {
        rctx->close_triggered = 1;
        hw_app_ws_frame f_close = { HW_APP_WS_CLOSE, NULL, 0 };
        (void)rctx->mod->on_ws(rctx->state, conn, &f_close);
    }
    return -1;
}

static int write_file_str(const char *path, const char *content) {
    FILE *fp = fopen(path, "wb");
    if (!fp) return -1;
    size_t n = strlen(content);
    int rc = (fwrite(content, 1, n, fp) == n) ? 0 : -1;
    fclose(fp);
    return rc;
}

int main(void) {
    char db_path[256];
    char snap_dir[256];
    char snap_file[320];
    snprintf(db_path, sizeof(db_path), "/tmp/test-hw-poppytroppy-%d.db", (int)getpid());
    snprintf(snap_dir, sizeof(snap_dir), "/tmp/test-hw-snaps-%d", (int)getpid());
    unlink(db_path);
    mkdir(snap_dir, 0755);
    snprintf(snap_file, sizeof(snap_file), "%s/npcs.php", snap_dir);
    CHECK(write_file_str(snap_file, "[{\"name\":\"initial_npc\"}]") == 0, "write initial snapshot");

    /* 1. dlopen with RTLD_NOW | RTLD_LOCAL to verify zero unresolved symbols */
    void *dl = dlopen("./libhw_poppytroppy.so", RTLD_NOW | RTLD_LOCAL);
    if (!dl) {
        fprintf(stderr, "dlopen failed: %s\n", dlerror());
        return 1;
    }
    void *sym = dlsym(dl, "hw_app_module_v1");
    CHECK(sym != NULL, "dlsym hw_app_module_v1 found");

    hw_app_module_entry_fn entry;
    memcpy(&entry, &sym, sizeof(entry));
    const hw_app_module *mod = entry();
    CHECK(mod != NULL, "hw_app_module_v1 non-null");
    CHECK(mod->abi_version == HW_APP_ABI_VERSION, "ABI version == 1");
    CHECK(mod->name && strcmp(mod->name, "poppytroppy") == 0, "module name == poppytroppy");
    CHECK(mod->default_mount_count == 4, "default_mount_count == 4");
    CHECK(strcmp(mod->default_mounts[0], "/pop/api") == 0, "mount 0 == /pop/api");
    CHECK(strcmp(mod->default_mounts[1], "/pop/BlueBox/websocket") == 0, "mount 1 == /pop/BlueBox/websocket");
    CHECK(strcmp(mod->default_mounts[2], "/BlueBox/websocket") == 0, "mount 2 == /BlueBox/websocket");
    CHECK(strcmp(mod->default_mounts[3], "/api") == 0, "mount 3 == /api");
    CHECK(mod->init && mod->on_http && mod->on_ws && mod->on_reload && mod->destroy,
          "module function pointers set");

    /* 2. init with db=...;snapshots=... */
    char arg_buf[600];
    snprintf(arg_buf, sizeof(arg_buf), "db=%s;snapshots=%s", db_path, snap_dir);
    hw_app_host_ctx host;
    memset(&host, 0, sizeof(host));
    host.abi_version = HW_APP_ABI_VERSION;
    host.arg = arg_buf;

    char err[256] = "";
    void *state = mod->init(&host, err, sizeof(err));
    CHECK(state != NULL, "mod->init succeeded");

    hw_app_http_resp resp;

    /* 3. HTTP endpoint checks */
    do_http(mod, state, "GET", "/pop/api/healthz", "", NULL, "https://pages.eli.gift", &resp);
    CHECK(resp.status == 200, "healthz 200");
    CHECK(strstr((const char *)resp.body, "\"ok\":true") != NULL, "healthz body");
    CHECK(resp_has_header_substr(&resp, "Cache-Control: no-store"), "Cache-Control header");
    CHECK(resp_has_header_substr(&resp, "Access-Control-Allow-Origin: https://pages.eli.gift"), "CORS Origin header");
    resp_free(&resp);

    do_http(mod, state, "OPTIONS", "/pop/api/login.php", "", NULL, "https://pages.eli.gift", &resp);
    CHECK(resp.status == 204 && resp.body_len == 0, "OPTIONS 204");
    resp_free(&resp);

    do_http(mod, state, "HEAD", "/pop/api/status.php", "", NULL, NULL, &resp);
    CHECK(resp.status == 200 && resp.body_len == 0, "HEAD /status.php 200");
    resp_free(&resp);

    do_http(mod, state, "HEAD", "/pop/api/healthz", "", NULL, NULL, &resp);
    CHECK(resp.status == 200 && resp.body_len == 0, "HEAD /healthz 200");
    resp_free(&resp);

    do_http(mod, state, "POST", "/pop/api/reguser.php", "",
            "login=alice&pass_hash=hash_alice_123&fname=Alice&lname=Hero&age=12&gender=0", NULL, &resp);
    CHECK(resp.status == 200 && strstr((const char *)resp.body, "answer=ok") != NULL, "reguser.php ok");
    resp_free(&resp);

    do_http(mod, state, "POST", "/pop/api/login.php", "",
            "login=alice&pass_hash=hash_alice_123", NULL, &resp);
    CHECK(resp.status == 200 && strstr((const char *)resp.body, "answer=ok") != NULL, "login.php ok");
    resp_free(&resp);

    /* Empty and wrong pass_hash -> 401 on authenticated endpoints */
    do_http(mod, state, "POST", "/pop/api/status.php", "", "login=alice&pass_hash=", NULL, &resp);
    CHECK(resp.status == 401, "status.php empty pass_hash -> 401");
    resp_free(&resp);

    do_http(mod, state, "POST", "/pop/api/status.php", "", "login=alice&pass_hash=wrong", NULL, &resp);
    CHECK(resp.status == 401, "status.php wrong pass_hash -> 401");
    resp_free(&resp);

    do_http(mod, state, "POST", "/pop/api/wallet/balance", "", "login=alice&pass_hash=wrong", NULL, &resp);
    CHECK(resp.status == 401, "wallet/balance wrong pass_hash -> 401");
    resp_free(&resp);

    /* Wallet balance + daily bonus + duplicate daily claim rejected */
    do_http(mod, state, "POST", "/pop/api/wallet/balance", "",
            "login=alice&pass_hash=hash_alice_123", NULL, &resp);
    CHECK(resp.status == 200 && strstr((const char *)resp.body, "\"credits\":1000") != NULL,
          "wallet/balance initial 1000");
    resp_free(&resp);

    do_http(mod, state, "POST", "/pop/api/wallet/daily", "",
            "login=alice&pass_hash=hash_alice_123", NULL, &resp);
    CHECK(resp.status == 200 && strstr((const char *)resp.body, "\"granted\":500") != NULL &&
          strstr((const char *)resp.body, "\"credits\":1500") != NULL,
          "wallet/daily grants 500");
    resp_free(&resp);

    do_http(mod, state, "POST", "/pop/api/wallet/daily", "",
            "login=alice&pass_hash=hash_alice_123", NULL, &resp);
    CHECK(resp.status == 200 && strstr((const char *)resp.body, "\"granted\":0") != NULL &&
          strstr((const char *)resp.body, "\"credits\":1500") != NULL,
          "duplicate wallet/daily rejected (granted:0)");
    resp_free(&resp);

    /* redeem_credits.php */
    do_http(mod, state, "POST", "/pop/api/redeem_credits.php", "",
            "login=alice&pass_hash=hash_alice_123&item_id=item_cape_1&cost=100", NULL, &resp);
    CHECK(resp.status == 200 && strstr((const char *)resp.body, "answer=ok&credits=1400") != NULL,
          "redeem_credits.php deducts 100 -> 1400");
    resp_free(&resp);

    /* Campaign list and Features/getStatus */
    do_http(mod, state, "GET", "/pop/api/get_campaign_list_game.php", "", NULL, NULL, &resp);
    CHECK(resp.status == 200 && strstr((const char *)resp.body, "on_main_json=[]") != NULL,
          "get_campaign_list_game.php on_main_json=[]");
    resp_free(&resp);

    do_http(mod, state, "GET", "/pop/api/interface/Features/getStatus", "", NULL, NULL, &resp);
    CHECK(resp.status == 200 && strstr((const char *)resp.body, "\"feature_status\":\"on\"") != NULL,
          "interface/Features/getStatus feature_status:on");
    resp_free(&resp);

    /* save_event.php + interface/PopUser/getIslandInfo */
    do_http(mod, state, "POST", "/pop/api/save_event.php", "",
            "login=alice&pass_hash=hash_alice_123&event_name=started_hub", NULL, &resp);
    CHECK(resp.status == 200 && strstr((const char *)resp.body, "answer=ok") != NULL, "save_event.php ok");
    resp_free(&resp);

    do_http(mod, state, "POST", "/pop/api/interface/PopUser/getIslandInfo", "",
            "login=alice&pass_hash=hash_alice_123", NULL, &resp);
    CHECK(resp.status == 200 && strstr((const char *)resp.body, "\"answer\":\"ok\"") != NULL,
          "interface/PopUser/getIslandInfo ok");
    resp_free(&resp);

    /* Path traversal rejection */
    do_http(mod, state, "GET", "/pop/api/../../etc/passwd", "", NULL, NULL, &resp);
    CHECK(resp.status == 400, "path traversal rejected 400");
    resp_free(&resp);

    do_http(mod, state, "GET", "/pop/api/foo\\bar", "", NULL, NULL, &resp);
    CHECK(resp.status == 400, "backslash path rejected 400");
    resp_free(&resp);

    /* Oversized body -> 413 */
    {
        size_t big_len = (256 * 1024) + 1;
        uint8_t *big = malloc(big_len);
        CHECK(big != NULL, "alloc oversized body");
        memset(big, 'a', big_len);
        resp_init(&resp);
        hw_app_http_req req;
        memset(&req, 0, sizeof(req));
        req.method = "POST";
        req.path = "/pop/api/save_event.php";
        req.body = big;
        req.body_len = big_len;
        CHECK(mod->on_http(state, &req, &resp) == 1, "oversized body handled");
        CHECK(resp.status == 413, "oversized body -> 413");
        resp_free(&resp);
        free(big);
    }

    /* 4. Concurrent multi-threaded HTTP requests + reload */
    {
        pthread_t threads[8];
        worker_ctx wctx[8];
        for (int i = 0; i < 8; i++) {
            wctx[i].mod = mod;
            wctx[i].state = state;
            wctx[i].tid = i;
            CHECK(pthread_create(&threads[i], NULL, http_worker_fn, &wctx[i]) == 0, "spawn worker");
        }
        /* Trigger snapshot reload concurrently with HTTP traffic */
        CHECK(write_file_str(snap_file, "[{\"name\":\"reloaded_npc\"}]") == 0, "update snapshot file");
        CHECK(mod->on_reload(state, err, sizeof(err)) == 0, "on_reload succeeded");
        for (int i = 0; i < 8; i++) {
            pthread_join(threads[i], NULL);
        }
        do_http(mod, state, "GET", "/pop/api/npcs.php", "", NULL, NULL, &resp);
        CHECK(resp.status == 200 && strstr((const char *)resp.body, "reloaded_npc") != NULL,
              "npcs.php reflects reloaded snapshot");
        resp_free(&resp);
    }

    /* 5. WebSocket SFS2X tests (2 sessions, broadcast, ping/pong, malformed, oversized) */
    {
        ws_sink sink1, sink2;
        ws_sink_init(&sink1);
        ws_sink_init(&sink2);

        hw_app_ws_conn c1, c2;
        memset(&c1, 0, sizeof(c1));
        memset(&c2, 0, sizeof(c2));
        c1.conn_id = 1; c1.path = "/pop/BlueBox/websocket"; c1.client_ip = "127.0.0.1";
        c1.send = mock_ws_send; c1.close = mock_ws_close; c1.transport_ud = &sink1;
        c2.conn_id = 2; c2.path = "/pop/BlueBox/websocket"; c2.client_ip = "127.0.0.2";
        c2.send = mock_ws_send; c2.close = mock_ws_close; c2.transport_ud = &sink2;

        hw_app_ws_frame f_open = { HW_APP_WS_OPEN, NULL, 0 };
        CHECK(mod->on_ws(state, &c1, &f_open) == 1 && c1.app_ud != NULL, "ws c1 OPEN");
        CHECK(mod->on_ws(state, &c2, &f_open) == 1 && c2.app_ud != NULL, "ws c2 OPEN");

        /* HANDSHAKE */
        sfs_val *hs = sfs_val_new_object();
        sfs_obj_put(hs, "api", sfs_val_new_utf8("1.7.15"));
        send_sfs(mod, state, &c1, SFS_CTRL_SYSTEM, SFS_ACT_HANDSHAKE, hs);
        send_sfs(mod, state, &c2, SFS_CTRL_SYSTEM, SFS_ACT_HANDSHAKE, hs);
        sfs_val_free(hs);

        CHECK(sink1.count == 1 && sink1.frames[0].opcode == HW_APP_WS_BINARY, "c1 handshake reply");
        uint8_t ctrl = 0; int16_t act = 0; sfs_val *p = NULL;
        CHECK(sfs_decode_packet(sink1.frames[0].data, sink1.frames[0].len, &ctrl, &act, &p) == 0,
              "decode c1 handshake");
        CHECK(ctrl == SFS_CTRL_SYSTEM && act == SFS_ACT_HANDSHAKE && sfs_obj_get_str(p, "tk") != NULL,
              "c1 handshake token present");
        sfs_val_free(p);
        ws_sink_clear(&sink1);
        ws_sink_clear(&sink2);

        /* LOGIN */
        sfs_val *lg1 = sfs_val_new_object();
        sfs_obj_put(lg1, "zn", sfs_val_new_utf8("Poptropica_20200323"));
        sfs_obj_put(lg1, "un", sfs_val_new_utf8("Alice"));
        send_sfs(mod, state, &c1, SFS_CTRL_SYSTEM, SFS_ACT_LOGIN, lg1);
        sfs_val_free(lg1);

        sfs_val *lg2 = sfs_val_new_object();
        sfs_obj_put(lg2, "zn", sfs_val_new_utf8("Poptropica_20200323"));
        sfs_obj_put(lg2, "un", sfs_val_new_utf8("Bob"));
        send_sfs(mod, state, &c2, SFS_CTRL_SYSTEM, SFS_ACT_LOGIN, lg2);
        sfs_val_free(lg2);

        CHECK(sink1.count == 1 && sink2.count == 1, "login replies received");
        CHECK(sfs_decode_packet(sink1.frames[0].data, sink1.frames[0].len, &ctrl, &act, &p) == 0 &&
              act == SFS_ACT_LOGIN && strcmp(sfs_obj_get_str(p, "un"), "Alice") == 0,
              "c1 login username Alice");
        sfs_val_free(p);
        ws_sink_clear(&sink1);
        ws_sink_clear(&sink2);

        /* JOIN_ROOM */
        sfs_val *jr = sfs_val_new_object();
        sfs_obj_put(jr, "n", sfs_val_new_utf8("Hub_Common"));
        send_sfs(mod, state, &c1, SFS_CTRL_SYSTEM, SFS_ACT_JOIN_ROOM, jr);
        send_sfs(mod, state, &c2, SFS_CTRL_SYSTEM, SFS_ACT_JOIN_ROOM, jr);
        sfs_val_free(jr);

        CHECK(sink1.count == 2, "c1 got JOIN_ROOM + USER_ENTER_ROOM for c2");
        CHECK(sink2.count == 1, "c2 got JOIN_ROOM");
        ws_sink_clear(&sink1);
        ws_sink_clear(&sink2);

        /* PUBLIC_MESSAGE broadcast between 2 sessions */
        sfs_val *pm = sfs_val_new_object();
        sfs_obj_put(pm, "t", sfs_val_new_byte(SFS_MSG_PUBLIC));
        sfs_obj_put(pm, "m", sfs_val_new_utf8("hello_hub_world"));
        send_sfs(mod, state, &c1, SFS_CTRL_SYSTEM, SFS_ACT_GENERIC_MESSAGE, pm);
        sfs_val_free(pm);

        CHECK(sink1.count == 1 && sink2.count == 1, "both sessions received PUBLIC_MESSAGE");
        CHECK(sfs_decode_packet(sink2.frames[0].data, sink2.frames[0].len, &ctrl, &act, &p) == 0 &&
              act == SFS_ACT_GENERIC_MESSAGE &&
              strcmp(sfs_obj_get_str(p, "m"), "hello_hub_world") == 0,
              "c2 received c1 PUBLIC_MESSAGE text");
        sfs_val_free(p);
        ws_sink_clear(&sink1);
        ws_sink_clear(&sink2);

        /* WS PING -> PONG + SFS2X PING_PONG */
        const uint8_t ping_payload[4] = { 'p', 'i', 'n', 'g' };
        hw_app_ws_frame f_ping = { HW_APP_WS_PING, ping_payload, sizeof(ping_payload) };
        CHECK(mod->on_ws(state, &c1, &f_ping) == 1, "ws PING handled");
        CHECK(sink1.count == 1 && sink1.frames[0].opcode == HW_APP_WS_PONG &&
              sink1.frames[0].len == 4 && memcmp(sink1.frames[0].data, ping_payload, 4) == 0,
              "ws PONG payload matched");
        ws_sink_clear(&sink1);

        send_sfs(mod, state, &c1, SFS_CTRL_SYSTEM, SFS_ACT_PING_PONG, NULL);
        CHECK(sink1.count == 1 &&
              sfs_decode_packet(sink1.frames[0].data, sink1.frames[0].len, &ctrl, &act, &p) == 0 &&
              act == SFS_ACT_PING_PONG,
              "SFS2X PING_PONG reply");
        sfs_val_free(p);
        ws_sink_clear(&sink1);

        /* Malformed and truncated binary frames must not crash or emit replies */
        const uint8_t bad1[2] = { 0x80, 0x00 };
        const uint8_t bad2[6] = { 0x80, 0x00, 0x20, 0x12, 0x00, 0x01 };
        const uint8_t bad3[4] = { 0x00, 0x01, 0x02, 0x03 };
        hw_app_ws_frame fb1 = { HW_APP_WS_BINARY, bad1, sizeof(bad1) };
        hw_app_ws_frame fb2 = { HW_APP_WS_BINARY, bad2, sizeof(bad2) };
        hw_app_ws_frame fb3 = { HW_APP_WS_BINARY, bad3, sizeof(bad3) };
        CHECK(mod->on_ws(state, &c1, &fb1) == 1, "truncated frame handled safely");
        CHECK(mod->on_ws(state, &c1, &fb2) == 1, "malformed length frame handled safely");
        CHECK(mod->on_ws(state, &c1, &fb3) == 1, "invalid flags frame handled safely");
        CHECK(sink1.count == 0, "no reply emitted for malformed frames");

        /* Oversized binary frame (> 64 KB) rejected with close 1009 */
        uint8_t *oversized = calloc(1, SFS2X_MAX_FRAME_LEN + 1);
        CHECK(oversized != NULL, "alloc oversized ws frame");
        hw_app_ws_frame f_big = { HW_APP_WS_BINARY, oversized, SFS2X_MAX_FRAME_LEN + 1 };
        CHECK(mod->on_ws(state, &c2, &f_big) == 1, "oversized ws frame handled");
        CHECK(sink2.closed == 1 && sink2.close_code == 1009, "oversized ws frame closed with 1009");
        free(oversized);

        /* CLOSE + double CLOSE */
        hw_app_ws_frame f_close = { HW_APP_WS_CLOSE, NULL, 0 };
        CHECK(mod->on_ws(state, &c1, &f_close) == 1 && c1.app_ud == NULL, "c1 CLOSE cleared app_ud");
        CHECK(mod->on_ws(state, &c1, &f_close) == 1 && c1.app_ud == NULL, "c1 double CLOSE safe");
        CHECK(mod->on_ws(state, &c2, &f_close) == 1 && c2.app_ud == NULL, "c2 CLOSE cleared app_ud");

        ws_sink_destroy(&sink1);
        ws_sink_destroy(&sink2);
    }

    /* 6. Red-team regression tests */
    {
        /* 6a. CRLF / control-char / oversized Origin header injection rejected */
        do_http(mod, state, "GET", "/pop/api/healthz", "", NULL,
                "https://evil.example\r\nX-Injected: 1", &resp);
        CHECK(resp.status == 200, "CRLF Origin healthz 200");
        CHECK(resp_has_header_substr(&resp, "Access-Control-Allow-Origin: *"),
              "CRLF Origin falls back to wildcard");
        CHECK(!resp_has_header_substr(&resp, "X-Injected"), "CRLF Origin did not inject header");
        CHECK(!resp_has_header_substr(&resp, "Access-Control-Allow-Credentials: true"),
              "CRLF Origin does not emit credentials header");
        for (size_t i = 0; i < resp.extra_header_count; i++) {
            CHECK(strpbrk(resp.extra_headers[i], "\r\n") == NULL, "no CR/LF in response headers");
        }
        resp_free(&resp);

        do_http(mod, state, "GET", "/pop/api/healthz", "", NULL,
                "https://evil.example\nSet-Cookie: pwn=1", &resp);
        CHECK(resp_has_header_substr(&resp, "Access-Control-Allow-Origin: *"),
              "LF Origin falls back to wildcard");
        resp_free(&resp);

        char long_origin[300];
        memset(long_origin, 'a', sizeof(long_origin) - 1);
        memcpy(long_origin, "https://", 8);
        long_origin[sizeof(long_origin) - 1] = '\0';
        do_http(mod, state, "GET", "/pop/api/healthz", "", NULL, long_origin, &resp);
        CHECK(resp_has_header_substr(&resp, "Access-Control-Allow-Origin: *"),
              "oversized Origin falls back to wildcard");
        resp_free(&resp);

        /* 6b. Wallet red-team: disabled /wallet/grant, negative/overflow cost, catalog price enforcement */
        unsetenv("POPPYTROPPY_ADMIN_TOKEN");
        do_http(mod, state, "POST", "/pop/api/wallet/grant", "",
                "target_login=alice&amount=5000&admin_token=anything", NULL, &resp);
        CHECK(resp.status == 403, "wallet/grant disabled without POPPYTROPPY_ADMIN_TOKEN -> 403");
        resp_free(&resp);

        do_http(mod, state, "POST", "/pop/api/redeem_credits.php", "",
                "login=alice&pass_hash=hash_alice_123&item_id=item_neg&cost=-500", NULL, &resp);
        CHECK(resp.status == 400, "redeem_credits negative cost -> 400");
        resp_free(&resp);

        do_http(mod, state, "POST", "/pop/api/redeem_credits.php", "",
                "login=alice&pass_hash=hash_alice_123&item_id=item_ovf&cost=999999999999999999999999",
                NULL, &resp);
        CHECK(resp.status == 400, "redeem_credits overflow cost -> 400");
        resp_free(&resp);

        do_http(mod, state, "POST", "/pop/api/redeem_credits.php", "",
                "login=alice&pass_hash=hash_alice_123&item_id=item_too_much&cost=999999", NULL, &resp);
        CHECK(resp.status == 400 && strstr((const char *)resp.body, "answer=nocredits") != NULL,
              "redeem_credits insufficient credits -> 400 nocredits");
        resp_free(&resp);

        /* Catalog price tampering check: client sends cost=0 for catalog item priced at 300 */
        char redeem_snap[320];
        snprintf(redeem_snap, sizeof(redeem_snap), "%s/list_redeemable_items.php", snap_dir);
        CHECK(write_file_str(redeem_snap, "items_info=[{\"id\":\"item_gold_crown\",\"price\":300}]") == 0,
              "write redeemable catalog snapshot");
        CHECK(mod->on_reload(state, err, sizeof(err)) == 0, "reload with catalog item");
        do_http(mod, state, "POST", "/pop/api/redeem_credits.php", "",
                "login=alice&pass_hash=hash_alice_123&item_id=item_gold_crown&cost=0", NULL, &resp);
        CHECK(resp.status == 200 && strstr((const char *)resp.body, "answer=ok&credits=1100") != NULL,
              "catalog price enforced (1400 - 300 = 1100)");
        resp_free(&resp);
        unlink(redeem_snap);

        /* 6c. NULL and malformed hw_app_http_req edge cases */
        {
            hw_app_http_req req;
            memset(&req, 0, sizeof(req));
            req.method = "GET";
            req.path = NULL;
            resp_init(&resp);
            CHECK(mod->on_http(state, &req, &resp) == 1 && resp.status == 400,
                  "NULL req->path -> 400");
            resp_free(&resp);

            memset(&req, 0, sizeof(req));
            req.method = NULL;
            req.path = "/pop/api/healthz";
            resp_init(&resp);
            CHECK(mod->on_http(state, &req, &resp) == 1 && resp.status == 200,
                  "NULL req->method defaults to GET -> 200");
            resp_free(&resp);

            memset(&req, 0, sizeof(req));
            req.method = "POST";
            req.path = "/pop/api/save_event.php";
            req.body = NULL;
            req.body_len = 32;
            resp_init(&resp);
            CHECK(mod->on_http(state, &req, &resp) == 1 && resp.status == 400,
                  "NULL req->body with body_len > 0 -> 400");
            resp_free(&resp);

            memset(&req, 0, sizeof(req));
            req.method = "GET";
            req.path = "/pop/api/healthz";
            req.headers = NULL;
            req.header_count = 4;
            resp_init(&resp);
            CHECK(mod->on_http(state, &req, &resp) == 1 && resp.status == 200,
                  "NULL req->headers with header_count > 0 handled safely");
            resp_free(&resp);
        }

        /* 6d. NULL/edge WS frames, no-OPEN calls, SFS2X depth bomb, allocation bomb, re-entrant close */
        {
            ws_sink sink;
            ws_sink_init(&sink);
            hw_app_ws_conn conn;
            memset(&conn, 0, sizeof(conn));
            conn.conn_id = 99;
            conn.path = "/pop/BlueBox/websocket";
            conn.client_ip = "127.0.0.1";
            conn.send = mock_ws_send;
            conn.close = mock_ws_close;
            conn.transport_ud = &sink;

            /* on_ws without HW_APP_WS_OPEN */
            const uint8_t dummy[4] = { 0x80, 0x00, 0x01, 0x00 };
            hw_app_ws_frame f_bin = { HW_APP_WS_BINARY, dummy, sizeof(dummy) };
            hw_app_ws_frame f_close = { HW_APP_WS_CLOSE, NULL, 0 };
            CHECK(mod->on_ws(state, &conn, &f_bin) == 1, "BINARY without OPEN safe");
            CHECK(mod->on_ws(state, &conn, &f_close) == 1, "CLOSE without OPEN safe");

            /* Open session for decoder bomb and NULL frame tests */
            hw_app_ws_frame f_open = { HW_APP_WS_OPEN, NULL, 0 };
            CHECK(mod->on_ws(state, &conn, &f_open) == 1 && conn.app_ud != NULL, "red-team ws OPEN");

            hw_app_ws_frame f_null_bin = { HW_APP_WS_BINARY, NULL, 16 };
            CHECK(mod->on_ws(state, &conn, &f_null_bin) == 1, "NULL data BINARY frame safe");

            hw_app_ws_frame f_null_ping = { HW_APP_WS_PING, NULL, 16 };
            CHECK(mod->on_ws(state, &conn, &f_null_ping) == 1, "NULL data PING frame safe");
            CHECK(sink.count == 1 && sink.frames[0].opcode == HW_APP_WS_PONG && sink.frames[0].len == 0,
                  "NULL data PING emits empty PONG");
            ws_sink_clear(&sink);

            /* SFS2X nesting depth bomb (64 nested SFS_TYPE_SFS_ARRAY inside packet) */
            {
                const int nest = 64;
                size_t payload_len = (size_t)nest * 3 + 1;
                uint8_t *bomb = malloc(3 + payload_len);
                CHECK(bomb != NULL, "alloc depth bomb");
                bomb[0] = 0x80;
                bomb[1] = (uint8_t)(payload_len >> 8);
                bomb[2] = (uint8_t)(payload_len & 0xFFu);
                size_t off = 3;
                for (int i = 0; i < nest; i++) {
                    bomb[off++] = SFS_TYPE_SFS_ARRAY;
                    bomb[off++] = 0x00;
                    bomb[off++] = 0x01;
                }
                bomb[off++] = SFS_TYPE_NULL;
                uint8_t ctrl = 0; int16_t act = 0; sfs_val *p = NULL;
                CHECK(sfs_decode_packet(bomb, off, &ctrl, &act, &p) == -1 && p == NULL,
                      "SFS2X depth bomb (64 levels) rejected");
                hw_app_ws_frame f_bomb = { HW_APP_WS_BINARY, bomb, off };
                CHECK(mod->on_ws(state, &conn, &f_bomb) == 1 && sink.count == 0,
                      "on_ws rejects depth bomb cleanly");
                free(bomb);
            }

            /* SFS2X allocation bombs (huge declared counts in tiny packets) */
            {
                /* SFS_TYPE_DOUBLE_ARRAY claiming 65535 elements */
                const uint8_t abomb1[] = { 0x80, 0x00, 0x03, SFS_TYPE_DOUBLE_ARRAY, 0xFF, 0xFF };
                /* SFS_TYPE_SFS_ARRAY claiming 32767 elements */
                const uint8_t abomb2[] = { 0x80, 0x00, 0x03, SFS_TYPE_SFS_ARRAY, 0x7F, 0xFF };
                /* SFS_TYPE_SFS_OBJECT claiming 32767 entries */
                const uint8_t abomb3[] = { 0x80, 0x00, 0x03, SFS_TYPE_SFS_OBJECT, 0x7F, 0xFF };
                uint8_t ctrl = 0; int16_t act = 0; sfs_val *p = NULL;
                CHECK(sfs_decode_packet(abomb1, sizeof(abomb1), &ctrl, &act, &p) == -1,
                      "SFS2X double-array allocation bomb rejected");
                CHECK(sfs_decode_packet(abomb2, sizeof(abomb2), &ctrl, &act, &p) == -1,
                      "SFS2X sfs-array allocation bomb rejected");
                CHECK(sfs_decode_packet(abomb3, sizeof(abomb3), &ctrl, &act, &p) == -1,
                      "SFS2X sfs-object allocation bomb rejected");
                hw_app_ws_frame fa1 = { HW_APP_WS_BINARY, abomb1, sizeof(abomb1) };
                hw_app_ws_frame fa2 = { HW_APP_WS_BINARY, abomb2, sizeof(abomb2) };
                hw_app_ws_frame fa3 = { HW_APP_WS_BINARY, abomb3, sizeof(abomb3) };
                CHECK(mod->on_ws(state, &conn, &fa1) == 1 &&
                      mod->on_ws(state, &conn, &fa2) == 1 &&
                      mod->on_ws(state, &conn, &fa3) == 1 && sink.count == 0,
                      "on_ws rejects allocation bombs cleanly");
            }

            CHECK(mod->on_ws(state, &conn, &f_close) == 1 && conn.app_ud == NULL, "red-team ws CLOSE");
            ws_sink_destroy(&sink);
        }

        /* 6e. Re-entrant close from inside send_cb during room broadcast must not deadlock */
        {
            ws_sink sink_sender;
            ws_sink_init(&sink_sender);
            reentrant_ctx rctx = { mod, state, 0 };

            hw_app_ws_conn sender, peer;
            memset(&sender, 0, sizeof(sender));
            memset(&peer, 0, sizeof(peer));
            sender.conn_id = 101; sender.path = "/pop/BlueBox/websocket"; sender.client_ip = "127.0.0.1";
            sender.send = mock_ws_send; sender.close = mock_ws_close; sender.transport_ud = &sink_sender;
            peer.conn_id = 102; peer.path = "/pop/BlueBox/websocket"; peer.client_ip = "127.0.0.2";
            peer.send = reentrant_ws_send; peer.close = mock_ws_close; peer.transport_ud = &rctx;

            hw_app_ws_frame f_open = { HW_APP_WS_OPEN, NULL, 0 };
            hw_app_ws_frame f_close = { HW_APP_WS_CLOSE, NULL, 0 };
            CHECK(mod->on_ws(state, &sender, &f_open) == 1, "reentrant sender OPEN");
            CHECK(mod->on_ws(state, &peer, &f_open) == 1, "reentrant peer OPEN");

            sfs_val *jr = sfs_val_new_object();
            sfs_obj_put(jr, "n", sfs_val_new_utf8("Hub_Common"));
            send_sfs(mod, state, &sender, SFS_CTRL_SYSTEM, SFS_ACT_JOIN_ROOM, jr);
            /* peer's join triggers send_cb -> re-entrantly closes peer without deadlocking */
            send_sfs(mod, state, &peer, SFS_CTRL_SYSTEM, SFS_ACT_JOIN_ROOM, jr);
            sfs_val_free(jr);

            CHECK(rctx.close_triggered == 1 && peer.app_ud == NULL,
                  "re-entrant close inside send_cb completed without deadlock");

            CHECK(mod->on_ws(state, &sender, &f_close) == 1 && sender.app_ud == NULL,
                  "reentrant sender CLOSE");
            ws_sink_destroy(&sink_sender);
        }
    }

    /* 2b. Optional holyWisp deep health probe (hw_app_health_v1) */
    {
        void *hsym = dlsym(dl, "hw_app_health_v1");
        CHECK(hsym != NULL, "dlsym hw_app_health_v1 found");
        hw_app_health_fn hfn;
        memcpy(&hfn, &hsym, sizeof(hfn));
        char detail[256] = "";
        CHECK(hfn(NULL, detail, sizeof(detail)) == -1 && strstr(detail, "null state") != NULL,
              "hw_app_health_v1(NULL) -> -1 unhealthy");
        memset(detail, 0, sizeof(detail));
        CHECK(hfn(state, detail, sizeof(detail)) == 0 && strstr(detail, "db=ok") != NULL &&
              strstr(detail, "snaps=ok") != NULL,
              "hw_app_health_v1(state) -> 0 healthy");
    }

    /* 7. destroy + dlclose */
    mod->destroy(state);
    CHECK(dlclose(dl) == 0, "dlclose succeeded");

    /* Cleanup temp files */
    char wal_path[280], shm_path[280];
    snprintf(wal_path, sizeof(wal_path), "%s-wal", db_path);
    snprintf(shm_path, sizeof(shm_path), "%s-shm", db_path);
    unlink(db_path);
    unlink(wal_path);
    unlink(shm_path);
    unlink(snap_file);
    rmdir(snap_dir);

    printf("PASS: test_hw_poppytroppy (%d checks passed)\n", g_checks);
    return 0;
}
