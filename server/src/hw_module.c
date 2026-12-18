/*
 * hw_module.c: holyWisp hw_app_module_v1 C-ABI plugin for PoppyTroppy.
 *
 * Exports hw_app_module_v1() so holyWisp can load libhw_poppytroppy.so with
 * dlopen(..., RTLD_NOW | RTLD_LOCAL) via `use poppytroppy;`. Shares 100% of
 * the HTTP/SQLite core (main.c) and SFS2X multiplayer protocol (sfs2x.c) with
 * standalone poppytroppy-server.
 */
#include "holywisp/app.h"
#include "pt_core.h"
#include "sfs2x.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define PT_DEFAULT_DB_PATH   "/var/lib/poppytroppy/poppytroppy.db"
#define PT_DEFAULT_SNAP_DIR  "/opt/poppytroppy/snapshots"

/* Self-contained body setter matching holyWisp app_registry.c inline_body/realloc ABI. */
static int pt_hw_resp_set_body(hw_app_http_resp *resp, const void *data, size_t len) {
    if (!resp || (!data && len > 0)) return -1;
    if (len < HW_APP_INLINE_BODY && (!resp->body || resp->body == resp->inline_body)) {
        resp->body = resp->inline_body;
        resp->body_cap = HW_APP_INLINE_BODY - 1;
        if (len > 0) memcpy(resp->body, data, len);
        resp->body[len] = '\0';
        resp->body_len = len;
        return 0;
    }
    if (len > resp->body_cap || resp->body == resp->inline_body) {
        uint8_t *old_heap = (resp->body && resp->body != resp->inline_body) ? resp->body : NULL;
        uint8_t *nb = realloc(old_heap, len + 1);
        if (!nb) return -1;
        resp->body = nb;
        resp->body_cap = len;
    }
    if (len > 0) memcpy(resp->body, data, len);
    if (resp->body) resp->body[len] = '\0';
    resp->body_len = len;
    return 0;
}

static void pt_hw_add_header(hw_app_http_resp *resp, const char *line) {
    if (!resp || !line || !line[0]) return;
    if (resp->extra_header_count >= HW_APP_MAX_HEADERS) return;
    snprintf(resp->extra_headers[resp->extra_header_count++], HW_APP_MAX_HDR_LINE, "%s", line);
}

static int pt_origin_is_safe(const char *s, size_t max_len) {
    if (!s || !s[0]) return 0;
    size_t len = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p < 0x20u || *p == 0x7Fu) return 0;
        if (++len >= max_len) return 0;
    }
    return len > 0;
}

static void pt_hw_write_response(void *ud, int code, const char *status, const char *ctype,
                                 const char *origin, const char *body, size_t body_len) {
    (void)status;
    hw_app_http_resp *resp = (hw_app_http_resp *)ud;
    if (!resp) return;

    resp->status = code;
    snprintf(resp->content_type, sizeof(resp->content_type), "%s",
             (ctype && ctype[0]) ? ctype : "application/octet-stream");
    resp->extra_header_count = 0;

    pt_hw_add_header(resp, "Cache-Control: no-store");
    if (origin && pt_origin_is_safe(origin, 256)) {
        char hbuf[HW_APP_MAX_HDR_LINE];
        snprintf(hbuf, sizeof(hbuf), "Access-Control-Allow-Origin: %s", origin);
        pt_hw_add_header(resp, hbuf);
        pt_hw_add_header(resp, "Access-Control-Allow-Credentials: true");
        pt_hw_add_header(resp, "Vary: Origin");
    } else {
        pt_hw_add_header(resp, "Access-Control-Allow-Origin: *");
    }
    pt_hw_add_header(resp, "Access-Control-Allow-Methods: GET, POST, OPTIONS");
    pt_hw_add_header(resp, "Access-Control-Allow-Headers: Content-Type, X-Requested-With");

    if (pt_hw_resp_set_body(resp, body ? body : "", body_len) != 0) {
        resp->status = 500;
        snprintf(resp->content_type, sizeof(resp->content_type), "text/plain");
        (void)pt_hw_resp_set_body(resp, "Internal Server Error", 21);
    }
}

static void pt_extract_origin(const hw_app_http_req *req, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!req || !req->headers || req->header_count == 0) return;

    for (size_t i = 0; i < req->header_count; i++) {
        const char *name = req->headers[i].name;
        const char *val  = req->headers[i].value;
        if (!name || !val) continue;
        if (strcasecmp(name, "Origin") == 0) {
            /* Reject control chars (including CR/LF) or oversized values to prevent header injection. */
            if (!pt_origin_is_safe(val, cap)) {
                out[0] = '\0';
                return;
            }
            size_t vlen = strlen(val);
            memcpy(out, val, vlen + 1);
            return;
        }
    }
}

static const char *pt_trim_copy(const char *s, size_t len, char *out, size_t cap) {
    while (len > 0 && isspace((unsigned char)s[0])) {
        s++;
        len--;
    }
    while (len > 0 && isspace((unsigned char)s[len - 1])) {
        len--;
    }
    if (len >= cap) len = cap - 1;
    memcpy(out, s, len);
    out[len] = '\0';
    return out;
}

static void pt_parse_init_arg(const char *arg, char *db_path, size_t db_cap,
                              char *snap_dir, size_t snap_cap) {
    if (!arg || !arg[0]) return;

    if (strchr(arg, '=') == NULL && strchr(arg, ';') == NULL) {
        char trimmed[512];
        pt_trim_copy(arg, strlen(arg), trimmed, sizeof(trimmed));
        if (trimmed[0]) snprintf(db_path, db_cap, "%s", trimmed);
        return;
    }

    const char *p = arg;
    while (*p) {
        const char *semi = strchr(p, ';');
        size_t seg_len = semi ? (size_t)(semi - p) : strlen(p);
        if (seg_len > 0) {
            const char *eq = memchr(p, '=', seg_len);
            if (eq) {
                char key[64];
                char val[512];
                pt_trim_copy(p, (size_t)(eq - p), key, sizeof(key));
                pt_trim_copy(eq + 1, seg_len - (size_t)(eq - p) - 1, val, sizeof(val));
                if (strcmp(key, "db") == 0 && val[0]) {
                    snprintf(db_path, db_cap, "%s", val);
                } else if (strcmp(key, "snapshots") == 0 && val[0]) {
                    snprintf(snap_dir, snap_cap, "%s", val);
                }
            }
        }
        if (!semi) break;
        p = semi + 1;
    }
}

static void *pt_hw_init(const hw_app_host_ctx *host, char *err, size_t err_cap) {
    char db_path[512];
    char snap_dir[512];
    snprintf(db_path, sizeof(db_path), "%s", PT_DEFAULT_DB_PATH);
    snprintf(snap_dir, sizeof(snap_dir), "%s", PT_DEFAULT_SNAP_DIR);

    const char *env_db = getenv("POPPYTROPPY_DB");
    if (env_db && env_db[0]) snprintf(db_path, sizeof(db_path), "%s", env_db);

    const char *env_snap = getenv("POPPYTROPPY_SNAPSHOTS");
    if (env_snap && env_snap[0]) snprintf(snap_dir, sizeof(snap_dir), "%s", env_snap);

    if (host && host->arg && host->arg[0]) {
        pt_parse_init_arg(host->arg, db_path, sizeof(db_path), snap_dir, sizeof(snap_dir));
    }

    return pt_core_create(db_path, snap_dir, err, err_cap);
}

static const char *pt_strip_api_prefix(const char *path) {
    const char *ep = path ? path : "/";
    if (strncmp(ep, "/pop/api/", 9) == 0) ep += 8;
    else if (strncmp(ep, "/api/", 5) == 0) ep += 4;
    while (*ep == '/') ep++;
    return ep;
}

static int pt_hw_on_http(void *state, const hw_app_http_req *req, hw_app_http_resp *resp) {
    PtCore *core = (PtCore *)state;
    if (!core || !req || !resp) return -1;

    char origin[256];
    pt_extract_origin(req, origin, sizeof(origin));

    const char *method = req->method ? req->method : "GET";
    const char *raw_path = req->path ? req->path : "";

    if (raw_path[0] != '/' || strstr(raw_path, "..") != NULL || strchr(raw_path, '\\') != NULL) {
        pt_hw_write_response(resp, 400, "Bad Request", "text/plain", origin, "Bad Request", 11);
        return 1;
    }

    if (req->body_len > MAX_REQ_BYTES) {
        pt_hw_write_response(resp, 413, "Payload Too Large", "text/plain", origin,
                             "Payload Too Large", 17);
        return 1;
    }

    if (!req->body && req->body_len > 0) {
        pt_hw_write_response(resp, 400, "Bad Request", "text/plain", origin, "Bad Request", 11);
        return 1;
    }

    /* Split optional embedded query from path */
    char path_buf[1024];
    const char *path_query = NULL;
    const char *qmark = strchr(raw_path, '?');
    if (qmark) {
        size_t plen = (size_t)(qmark - raw_path);
        if (plen >= sizeof(path_buf)) {
            pt_hw_write_response(resp, 414, "URI Too Long", "text/plain", origin, "URI Too Long", 12);
            return 1;
        }
        memcpy(path_buf, raw_path, plen);
        path_buf[plen] = '\0';
        path_query = qmark + 1;
    } else {
        if (strlen(raw_path) >= sizeof(path_buf)) {
            pt_hw_write_response(resp, 414, "URI Too Long", "text/plain", origin, "URI Too Long", 12);
            return 1;
        }
        snprintf(path_buf, sizeof(path_buf), "%s", raw_path);
    }

    if (strcmp(method, "OPTIONS") == 0) {
        pt_hw_write_response(resp, 204, "No Content", "text/plain", origin, "", 0);
        return 1;
    }

    if (strcmp(method, "HEAD") == 0) {
        const char *ep = pt_strip_api_prefix(path_buf);
        if (strcmp(ep, "status.php") == 0 || strcmp(ep, "healthz") == 0) {
            pt_hw_write_response(resp, 200, "OK", "text/plain", origin, "", 0);
        } else {
            pt_hw_write_response(resp, 405, "Method Not Allowed", "text/plain", origin, "", 0);
        }
        return 1;
    }

    if (strcmp(method, "GET") != 0 && strcmp(method, "POST") != 0) {
        pt_hw_write_response(resp, 405, "Method Not Allowed", "text/plain", origin,
                             "Method Not Allowed", 18);
        return 1;
    }

    Params ps;
    memset(&ps, 0, sizeof(ps));
    if (path_query && path_query[0]) pt_params_parse(&ps, path_query);
    if (req->query && req->query[0]) pt_params_parse(&ps, req->query);

    if (strcmp(method, "POST") == 0 && req->body && req->body_len > 0) {
        char *body_copy = malloc(req->body_len + 1);
        if (!body_copy) {
            pt_params_free(&ps);
            pt_hw_write_response(resp, 500, "Internal Server Error", "text/plain", origin,
                                 "Internal Server Error", 21);
            return 1;
        }
        memcpy(body_copy, req->body, req->body_len);
        body_copy[req->body_len] = '\0';
        pt_params_parse(&ps, body_copy);
        free(body_copy);
    }

    PtRespWriter writer = { pt_hw_write_response, resp };
    pt_core_handle_api(core, path_buf, &ps, origin, &writer);
    pt_params_free(&ps);
    return 1;
}

static int pt_hw_ws_send_cb(void *ud, const uint8_t *data, size_t len) {
    hw_app_ws_conn *conn = (hw_app_ws_conn *)ud;
    if (!conn || !conn->send) return -1;
    return conn->send(conn, HW_APP_WS_BINARY, data, len);
}

static int pt_hw_on_ws(void *state, hw_app_ws_conn *conn, const hw_app_ws_frame *frame) {
    (void)state;
    if (!conn || !frame) return -1;

    switch (frame->opcode) {
        case HW_APP_WS_OPEN: {
            if (conn->app_ud) {
                sfs2x_session_destroy((sfs2x_session *)conn->app_ud);
                conn->app_ud = NULL;
            }
            sfs2x_session *sess = sfs2x_session_create(conn->client_ip, pt_hw_ws_send_cb, conn);
            if (!sess) {
                if (conn->close) conn->close(conn, 1013, "server busy");
                return 1;
            }
            conn->app_ud = sess;
            return 1;
        }
        case HW_APP_WS_BINARY: {
            if (frame->len > SFS2X_MAX_FRAME_LEN) {
                if (conn->close) conn->close(conn, 1009, "message too big");
                return 1;
            }
            if (conn->app_ud && frame->data && frame->len > 0) {
                (void)sfs2x_session_on_binary((sfs2x_session *)conn->app_ud, frame->data, frame->len);
            }
            return 1;
        }
        case HW_APP_WS_PING: {
            if (conn->send) {
                size_t plen = (frame->data && frame->len > 0)
                                  ? (frame->len <= 125 ? frame->len : 125)
                                  : 0;
                (void)conn->send(conn, HW_APP_WS_PONG, plen ? frame->data : NULL, plen);
            }
            return 1;
        }
        case HW_APP_WS_CLOSE: {
            if (conn->app_ud) {
                sfs2x_session_destroy((sfs2x_session *)conn->app_ud);
                conn->app_ud = NULL;
            }
            return 1;
        }
        case HW_APP_WS_TEXT:
        case HW_APP_WS_PONG:
        default:
            return 1;
    }
}

static int pt_hw_on_reload(void *state, char *err, size_t err_cap) {
    return pt_core_reload((PtCore *)state, err, err_cap);
}

static void pt_hw_destroy(void *state) {
    sfs2x_shutdown();
    pt_core_destroy((PtCore *)state);
}

static const hw_app_module g_poppytroppy_module = {
    .abi_version         = HW_APP_ABI_VERSION,
    .name                = "poppytroppy",
    .default_mounts      = {
        "/pop/api",
        "/pop/BlueBox/websocket",
        "/BlueBox/websocket",
        "/api"
    },
    .default_mount_count = 4,
    .init                = pt_hw_init,
    .on_http             = pt_hw_on_http,
    .on_ws               = pt_hw_on_ws,
    .allow_domain        = NULL,
    .on_reload           = pt_hw_on_reload,
    .destroy             = pt_hw_destroy
};

const hw_app_module *hw_app_module_v1(void) {
    return &g_poppytroppy_module;
}

int hw_app_health_v1(void *state, char *detail, size_t detail_cap) {
    return pt_core_health((PtCore *)state, detail, detail_cap);
}
