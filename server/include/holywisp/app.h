/*
 * holywisp/app.h - First-party one-line App Integration ABI (v1).
 *
 * Fallback header for building libhw_poppytroppy.so when the holyWisp tree is
 * not checked out alongside this repository. Keep struct layouts and constants
 * identical to holyWisp/include/holywisp/app.h.
 */
#ifndef HOLYWISP_APP_H
#define HOLYWISP_APP_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HW_APP_ABI_VERSION  1U
#define HW_APP_MAX_MODULES  32
#define HW_APP_MAX_MOUNTS   16
#define HW_APP_MAX_HEADERS  32
#define HW_APP_MAX_HDR_LINE 1024

typedef void (*hw_app_redis_pubsub_cb)(const char *channel, const char *msg, size_t msg_len, void *ud);

typedef struct hw_app_redis_ops {
	int (*hmget)(void *impl, const char *key, const char *const *fields, size_t field_count, char **vals_out,
	             size_t *lens_out);
	int (*get)(void *impl, const char *key, char **val_out, size_t *len_out);
	int (*set)(void *impl, const char *key, const void *val, size_t len, uint64_t ttl_ms);
	int (*del)(void *impl, const char *key);
	int (*publish)(void *impl, const char *channel, const void *msg, size_t len);
	int (*subscribe)(void *impl, const char *channel, hw_app_redis_pubsub_cb cb, void *ud, void **sub_out);
	void (*unsubscribe)(void *impl, void *sub);
	void (*destroy)(void *impl);
	int (*cmd_json)(void *impl, int argc, const char *const *argv, const size_t *lens, char *out_json, size_t out_cap,
	                size_t *out_len);
} hw_app_redis_ops;

typedef struct hw_app_redis {
	void *impl;
	const hw_app_redis_ops *ops;
	int owns_impl;
} hw_app_redis;

typedef struct hw_app_pg_row {
	char **cols;
	size_t col_count;
} hw_app_pg_row;

typedef struct hw_app_pg_result {
	hw_app_pg_row *rows;
	size_t row_count;
	size_t col_count;
	char err[256];
} hw_app_pg_result;

typedef struct hw_app_pg_ops {
	int (*exec_params)(void *impl, const char *sql, int nparams, const char *const *params, hw_app_pg_result *out);
	void (*stats)(void *impl, size_t *active_out, size_t *idle_out, size_t *max_out);
	void (*destroy)(void *impl);
	void *(*acquire_conn)(void *impl);
	int (*exec_params_conn)(void *impl, void *conn, const char *sql, int nparams, const char *const *params,
	                        hw_app_pg_result *out);
	void (*release_conn)(void *impl, void *conn);
} hw_app_pg_ops;

typedef struct hw_app_pg_pool {
	void *impl;
	const hw_app_pg_ops *ops;
	int owns_impl;
} hw_app_pg_pool;

typedef struct hw_app_header {
	const char *name;
	const char *value;
} hw_app_header;

typedef struct hw_app_http_req {
	const char *method;
	const char *path;
	const char *query;
	const char *host;
	const char *client_ip;
	const hw_app_header *headers;
	size_t header_count;
	const uint8_t *body;
	size_t body_len;
} hw_app_http_req;

#define HW_APP_INLINE_BODY 512

typedef struct hw_app_http_resp {
	int status;
	char content_type[128];
	char extra_headers[HW_APP_MAX_HEADERS][HW_APP_MAX_HDR_LINE];
	size_t extra_header_count;
	uint8_t *body;
	size_t body_len;
	size_t body_cap;
	uint8_t inline_body[HW_APP_INLINE_BODY];
} hw_app_http_resp;

enum hw_app_ws_opcode {
	HW_APP_WS_OPEN = 0,
	HW_APP_WS_TEXT = 1,
	HW_APP_WS_BINARY = 2,
	HW_APP_WS_CLOSE = 8,
	HW_APP_WS_PING = 9,
	HW_APP_WS_PONG = 10
};

typedef struct hw_app_ws_frame {
	enum hw_app_ws_opcode opcode;
	const uint8_t *data;
	size_t len;
} hw_app_ws_frame;

typedef struct hw_app_ws_conn hw_app_ws_conn;

typedef int (*hw_app_ws_send_fn)(hw_app_ws_conn *conn, enum hw_app_ws_opcode opcode, const uint8_t *data, size_t len);
typedef void (*hw_app_ws_close_fn)(hw_app_ws_conn *conn, uint16_t code, const char *reason);

struct hw_app_ws_conn {
	uint64_t conn_id;
	const char *path;
	const char *query;
	const char *client_ip;
	const char *bearer_token;
	const char *license_hdr;
	hw_app_ws_send_fn send;
	hw_app_ws_close_fn close;
	void *transport_ud;
	void *app_ud;
};

typedef struct hw_app_host_ctx {
	uint32_t abi_version;
	hw_app_redis *redis;
	hw_app_pg_pool *pg;
	uint64_t (*now_ms)(void *clock_ud);
	int64_t (*wall_sec)(void *clock_ud);
	void *clock_ud;
	const char *arg;
} hw_app_host_ctx;

typedef struct hw_app_module {
	uint32_t abi_version;
	const char *name;
	const char *default_mounts[HW_APP_MAX_MOUNTS];
	size_t default_mount_count;
	void *(*init)(const hw_app_host_ctx *host, char *err, size_t err_cap);
	int (*on_http)(void *state, const hw_app_http_req *req, hw_app_http_resp *resp);
	int (*on_ws)(void *state, hw_app_ws_conn *conn, const hw_app_ws_frame *frame);
	int (*allow_domain)(void *state, const char *domain);
	int (*on_reload)(void *state, char *err, size_t err_cap);
	void (*destroy)(void *state);
} hw_app_module;

typedef const hw_app_module *(*hw_app_module_entry_fn)(void);
typedef int (*hw_app_health_fn)(void *state, char *detail, size_t detail_cap);

#ifdef __cplusplus
}
#endif

#endif /* HOLYWISP_APP_H */
