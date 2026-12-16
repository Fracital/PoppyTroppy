/*
 * sfs2x.h: Standalone C11 SmartFoxServer 2X binary codec + RFC 6455 WebSocket
 * handler for Poptropica HTML5 (/BlueBox/websocket).
 *
 * Reusable by both poppytroppy-server and client-c.
 */
#ifndef POPPYTROPPY_SFS2X_H
#define POPPYTROPPY_SFS2X_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* SFSDataType wire tags (SFS2X v1.7.15) */
typedef enum {
    SFS_TYPE_NULL             = 0,
    SFS_TYPE_BOOL             = 1,
    SFS_TYPE_BYTE             = 2,
    SFS_TYPE_SHORT            = 3,
    SFS_TYPE_INT              = 4,
    SFS_TYPE_LONG             = 5,
    SFS_TYPE_FLOAT            = 6,
    SFS_TYPE_DOUBLE           = 7,
    SFS_TYPE_UTF_STRING       = 8,
    SFS_TYPE_BOOL_ARRAY       = 9,
    SFS_TYPE_BYTE_ARRAY       = 10,
    SFS_TYPE_SHORT_ARRAY      = 11,
    SFS_TYPE_INT_ARRAY        = 12,
    SFS_TYPE_LONG_ARRAY       = 13,
    SFS_TYPE_FLOAT_ARRAY      = 14,
    SFS_TYPE_DOUBLE_ARRAY     = 15,
    SFS_TYPE_UTF_STRING_ARRAY = 16,
    SFS_TYPE_SFS_ARRAY        = 17,
    SFS_TYPE_SFS_OBJECT       = 18,
    SFS_TYPE_TEXT             = 20
} sfs_data_type;

/* SFSUserVariable / SFSRoomVariable VariableType enum */
typedef enum {
    SFS_VAR_NULL      = 0,
    SFS_VAR_BOOL      = 1,
    SFS_VAR_INT       = 2,
    SFS_VAR_DOUBLE    = 3,
    SFS_VAR_STRING    = 4,
    SFS_VAR_SFSOBJECT = 5,
    SFS_VAR_SFSARRAY  = 6
} sfs_var_type;

/* Controller and action IDs */
#define SFS_CTRL_SYSTEM    0
#define SFS_CTRL_EXTENSION 1

#define SFS_ACT_HANDSHAKE            0
#define SFS_ACT_LOGIN                1
#define SFS_ACT_LOGOUT               2
#define SFS_ACT_JOIN_ROOM            4
#define SFS_ACT_CREATE_ROOM          6
#define SFS_ACT_GENERIC_MESSAGE      7
#define SFS_ACT_SET_ROOM_VARIABLES   11
#define SFS_ACT_SET_USER_VARIABLES   12
#define SFS_ACT_CALL_EXTENSION       13
#define SFS_ACT_LEAVE_ROOM           14
#define SFS_ACT_PING_PONG            29
#define SFS_ACT_USER_ENTER_ROOM      1000
#define SFS_ACT_USER_COUNT_CHANGE    1001
#define SFS_ACT_USER_LOST            1002
#define SFS_ACT_ROOM_LOST            1003
#define SFS_ACT_USER_EXIT_ROOM       1004
#define SFS_ACT_CLIENT_DISCONNECTION 1005

/* GenericMessageType values */
#define SFS_MSG_PUBLIC    0
#define SFS_MSG_PRIVATE   1
#define SFS_MSG_MODERATOR 2
#define SFS_MSG_ADMIN     3
#define SFS_MSG_OBJECT    4
#define SFS_MSG_BUDDY     5

/* Growable binary buffer for SFS2X encoding/decoding */
typedef struct {
    uint8_t *data;
    size_t   len;
    size_t   cap;
    size_t   pos;
    int      err;
} sfs_buf;

/* Dynamic SFS2X value tree */
typedef struct sfs_val sfs_val;

typedef struct {
    char    *key;
    sfs_val *val;
} sfs_kv;

struct sfs_val {
    sfs_data_type type;
    union {
        bool     b;
        uint8_t  u8;
        int16_t  i16;
        int32_t  i32;
        int64_t  i64;
        float    f32;
        double   f64;
        char    *str;
        struct {
            uint8_t *bytes;
            size_t   len;
        } bin;
        struct {
            sfs_val **items;
            size_t    len;
            size_t    cap;
        } arr;
        struct {
            sfs_kv *entries;
            size_t  len;
            size_t  cap;
        } obj;
    } u;
};

/* Buffer primitives */
void sfs_buf_init(sfs_buf *b);
void sfs_buf_init_view(sfs_buf *b, const uint8_t *data, size_t len);
void sfs_buf_free(sfs_buf *b);
int  sfs_buf_reserve(sfs_buf *b, size_t extra);
int  sfs_buf_write_u8(sfs_buf *b, uint8_t v);
int  sfs_buf_write_i16(sfs_buf *b, int16_t v);
int  sfs_buf_write_u16(sfs_buf *b, uint16_t v);
int  sfs_buf_write_i32(sfs_buf *b, int32_t v);
int  sfs_buf_write_u32(sfs_buf *b, uint32_t v);
int  sfs_buf_write_i64(sfs_buf *b, int64_t v);
int  sfs_buf_write_f32(sfs_buf *b, float v);
int  sfs_buf_write_f64(sfs_buf *b, double v);
int  sfs_buf_write_bytes(sfs_buf *b, const void *src, size_t n);
int  sfs_buf_write_utf8(sfs_buf *b, const char *s);

int  sfs_buf_read_u8(sfs_buf *b, uint8_t *out);
int  sfs_buf_read_i16(sfs_buf *b, int16_t *out);
int  sfs_buf_read_u16(sfs_buf *b, uint16_t *out);
int  sfs_buf_read_i32(sfs_buf *b, int32_t *out);
int  sfs_buf_read_u32(sfs_buf *b, uint32_t *out);
int  sfs_buf_read_i64(sfs_buf *b, int64_t *out);
int  sfs_buf_read_f32(sfs_buf *b, float *out);
int  sfs_buf_read_f64(sfs_buf *b, double *out);
int  sfs_buf_read_bytes(sfs_buf *b, void *dst, size_t n);

/* SFSObject / SFSArray value constructors and accessors */
sfs_val *sfs_val_new_null(void);
sfs_val *sfs_val_new_bool(bool v);
sfs_val *sfs_val_new_byte(uint8_t v);
sfs_val *sfs_val_new_short(int16_t v);
sfs_val *sfs_val_new_int(int32_t v);
sfs_val *sfs_val_new_long(int64_t v);
sfs_val *sfs_val_new_float(float v);
sfs_val *sfs_val_new_double(double v);
sfs_val *sfs_val_new_utf8(const char *s);
sfs_val *sfs_val_new_bytes(const uint8_t *data, size_t len);
sfs_val *sfs_val_new_array(void);
sfs_val *sfs_val_new_object(void);
sfs_val *sfs_val_clone(const sfs_val *v);
void     sfs_val_free(sfs_val *v);

int      sfs_obj_put(sfs_val *obj, const char *key, sfs_val *val);
sfs_val *sfs_obj_get(const sfs_val *obj, const char *key);
bool     sfs_obj_get_bool(const sfs_val *obj, const char *key, bool def);
int32_t  sfs_obj_get_int(const sfs_val *obj, const char *key, int32_t def);
int64_t  sfs_obj_get_long(const sfs_val *obj, const char *key, int64_t def);
const char *sfs_obj_get_str(const sfs_val *obj, const char *key);

int      sfs_arr_add(sfs_val *arr, sfs_val *val);
sfs_val *sfs_arr_get(const sfs_val *arr, size_t idx);

/* SFS2X binary serialization (with or without 0x80 packet framing) */
int      sfs_encode_val(sfs_buf *out, const sfs_val *v);
sfs_val *sfs_decode_val(sfs_buf *in);
int      sfs_encode_packet(sfs_buf *out, uint8_t ctrl, int16_t action, const sfs_val *params);
int      sfs_decode_packet(const uint8_t *packet, size_t len,
                           uint8_t *out_ctrl, int16_t *out_action, sfs_val **out_params);

/* Self-contained SHA-1 and Base64 for RFC 6455 Sec-WebSocket-Accept */
void sfs_sha1(const uint8_t *data, size_t len, uint8_t digest[20]);
void sfs_ws_accept_key(const char *sec_ws_key, char out_b64[32]);

/* WebSocket framing helpers (usable by both server and client) */
int sfs_ws_send_frame(int fd, uint8_t opcode, const uint8_t *payload, size_t len, bool mask);
int sfs_ws_recv_frame(int fd, uint8_t *out_opcode, uint8_t **out_payload, size_t *out_len, size_t max_len);

/* Server WebSocket entry point for /BlueBox/websocket */
int sfs2x_handle_ws(int fd, const char *sec_ws_key, const char *client_ip);

/* Transport-agnostic SFS2X session API (for embedded modules such as holyWisp) */
#define SFS2X_MAX_FRAME_LEN (64 * 1024)

typedef struct sfs2x_session sfs2x_session;
typedef int (*sfs2x_send_fn)(void *ud, const uint8_t *data, size_t len);

sfs2x_session *sfs2x_session_create(const char *client_ip, sfs2x_send_fn send_cb, void *send_ud);
int            sfs2x_session_on_binary(sfs2x_session *sess, const uint8_t *data, size_t len);
void           sfs2x_session_destroy(sfs2x_session *sess);
void           sfs2x_shutdown(void);

#ifdef __cplusplus
}
#endif

#endif /* POPPYTROPPY_SFS2X_H */
