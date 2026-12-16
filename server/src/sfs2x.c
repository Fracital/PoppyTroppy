/*
 * sfs2x.c: Standalone C11 SmartFoxServer 2X binary codec + RFC 6455 WebSocket
 * server for Poptropica HTML5 (/BlueBox/websocket).
 */
#define _POSIX_C_SOURCE 200809L

#include "sfs2x.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define SFS_MAX_PEERS      256
#define SFS_MAX_ROOMS      64
#define SFS_MAX_USER_VARS  64
#define SFS_MAX_ROOM_VARS  32
#define SFS_MAX_FRAME_LEN    (64 * 1024)
#define SFS_MAX_DECODE_DEPTH 16
#define SFS_MAX_DECODE_NODES 4096
#define SFS_DEFAULT_ZONE     "Poptropica_20200323"

/* =========================================================================
 * Internal helpers
 * ========================================================================= */

static char *sfs_strdup(const char *s) {
    if (!s) s = "";
    size_t n = strlen(s);
    char *p = malloc(n + 1);
    if (!p) return NULL;
    memcpy(p, s, n + 1);
    return p;
}

static int64_t sfs_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) {
        return (int64_t)time(NULL) * 1000;
    }
    return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000);
}

static int write_all(int fd, const uint8_t *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = send(fd, buf + off, len - off,
#ifdef MSG_NOSIGNAL
                         MSG_NOSIGNAL
#else
                         0
#endif
        );
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        off += (size_t)n;
    }
    return 0;
}

static int read_all(int fd, uint8_t *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = recv(fd, buf + off, len - off, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        off += (size_t)n;
    }
    return 0;
}

/* =========================================================================
 * Self-contained SHA-1 (FIPS 180-4) and Base64 for RFC 6455 handshake
 * ========================================================================= */

static uint32_t sha1_rol(uint32_t v, unsigned int bits) {
    return (v << bits) | (v >> (32u - bits));
}

static void sha1_transform(uint32_t state[5], const uint8_t block[64]) {
    uint32_t w[80];
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)block[i * 4] << 24) |
               ((uint32_t)block[i * 4 + 1] << 16) |
               ((uint32_t)block[i * 4 + 2] << 8) |
               ((uint32_t)block[i * 4 + 3]);
    }
    for (int i = 16; i < 80; i++) {
        w[i] = sha1_rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    }

    uint32_t a = state[0];
    uint32_t b = state[1];
    uint32_t c = state[2];
    uint32_t d = state[3];
    uint32_t e = state[4];

    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) {
            f = (b & c) | ((~b) & d);
            k = 0x5A827999u;
        } else if (i < 40) {
            f = b ^ c ^ d;
            k = 0x6ED9EBA1u;
        } else if (i < 60) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8F1BBCDCu;
        } else {
            f = b ^ c ^ d;
            k = 0xCA62C1D6u;
        }
        uint32_t temp = sha1_rol(a, 5) + f + e + k + w[i];
        e = d;
        d = c;
        c = sha1_rol(b, 30);
        b = a;
        a = temp;
    }

    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
}

void sfs_sha1(const uint8_t *data, size_t len, uint8_t digest[20]) {
    uint32_t state[5] = {
        0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u
    };

    size_t i = 0;
    while (i + 64 <= len) {
        sha1_transform(state, data + i);
        i += 64;
    }

    uint8_t tail[128];
    memset(tail, 0, sizeof(tail));
    size_t rem = len - i;
    if (rem > 0) memcpy(tail, data + i, rem);
    tail[rem] = 0x80u;

    size_t pad_len = (rem < 56) ? 64 : 128;
    uint64_t bit_len = (uint64_t)len * 8u;
    for (int j = 0; j < 8; j++) {
        tail[pad_len - 1 - (size_t)j] = (uint8_t)(bit_len >> (j * 8));
    }

    sha1_transform(state, tail);
    if (pad_len == 128) sha1_transform(state, tail + 64);

    for (int j = 0; j < 5; j++) {
        digest[j * 4]     = (uint8_t)(state[j] >> 24);
        digest[j * 4 + 1] = (uint8_t)(state[j] >> 16);
        digest[j * 4 + 2] = (uint8_t)(state[j] >> 8);
        digest[j * 4 + 3] = (uint8_t)(state[j]);
    }
}

static void base64_encode(const uint8_t *in, size_t len, char *out) {
    static const char tbl[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t j = 0;
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = ((uint32_t)in[i]) << 16;
        if (i + 1 < len) v |= ((uint32_t)in[i + 1]) << 8;
        if (i + 2 < len) v |= ((uint32_t)in[i + 2]);
        out[j++] = tbl[(v >> 18) & 0x3Fu];
        out[j++] = tbl[(v >> 12) & 0x3Fu];
        out[j++] = (i + 1 < len) ? tbl[(v >> 6) & 0x3Fu] : '=';
        out[j++] = (i + 2 < len) ? tbl[v & 0x3Fu] : '=';
    }
    out[j] = '\0';
}

void sfs_ws_accept_key(const char *sec_ws_key, char out_b64[32]) {
    static const char guid[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    char combined[256];
    size_t klen = sec_ws_key ? strlen(sec_ws_key) : 0;
    while (klen > 0 && (sec_ws_key[klen - 1] == ' ' || sec_ws_key[klen - 1] == '\r' ||
                        sec_ws_key[klen - 1] == '\n' || sec_ws_key[klen - 1] == '\t')) {
        klen--;
    }
    if (klen > sizeof(combined) - sizeof(guid) - 1) {
        klen = sizeof(combined) - sizeof(guid) - 1;
    }
    memcpy(combined, sec_ws_key, klen);
    memcpy(combined + klen, guid, sizeof(guid) - 1);
    uint8_t digest[20];
    sfs_sha1((const uint8_t *)combined, klen + sizeof(guid) - 1, digest);
    base64_encode(digest, 20, out_b64);
}

/* =========================================================================
 * Binary buffer primitives
 * ========================================================================= */

void sfs_buf_init(sfs_buf *b) {
    memset(b, 0, sizeof(*b));
}

void sfs_buf_init_view(sfs_buf *b, const uint8_t *data, size_t len) {
    memset(b, 0, sizeof(*b));
    /* Safe read-only view; callers must not write to a view buffer. */
    b->data = (uint8_t *)(uintptr_t)data;
    b->len = len;
    b->cap = 0;
    b->pos = 0;
}

void sfs_buf_free(sfs_buf *b) {
    if (b->cap > 0) free(b->data);
    memset(b, 0, sizeof(*b));
}

int sfs_buf_reserve(sfs_buf *b, size_t extra) {
    if (b->err) return -1;
    if (b->len + extra <= b->cap) return 0;
    size_t ncap = b->cap ? b->cap * 2 : 256;
    while (ncap < b->len + extra) {
        if (ncap > (size_t)1 << 28) {
            b->err = 1;
            return -1;
        }
        ncap *= 2;
    }
    uint8_t *nd = realloc(b->data, ncap);
    if (!nd) {
        b->err = 1;
        return -1;
    }
    b->data = nd;
    b->cap = ncap;
    return 0;
}

int sfs_buf_write_u8(sfs_buf *b, uint8_t v) {
    if (sfs_buf_reserve(b, 1) != 0) return -1;
    b->data[b->len++] = v;
    return 0;
}

int sfs_buf_write_u16(sfs_buf *b, uint16_t v) {
    if (sfs_buf_reserve(b, 2) != 0) return -1;
    b->data[b->len++] = (uint8_t)(v >> 8);
    b->data[b->len++] = (uint8_t)(v);
    return 0;
}

int sfs_buf_write_i16(sfs_buf *b, int16_t v) {
    return sfs_buf_write_u16(b, (uint16_t)v);
}

int sfs_buf_write_u32(sfs_buf *b, uint32_t v) {
    if (sfs_buf_reserve(b, 4) != 0) return -1;
    b->data[b->len++] = (uint8_t)(v >> 24);
    b->data[b->len++] = (uint8_t)(v >> 16);
    b->data[b->len++] = (uint8_t)(v >> 8);
    b->data[b->len++] = (uint8_t)(v);
    return 0;
}

int sfs_buf_write_i32(sfs_buf *b, int32_t v) {
    return sfs_buf_write_u32(b, (uint32_t)v);
}

int sfs_buf_write_i64(sfs_buf *b, int64_t v) {
    uint64_t u = (uint64_t)v;
    if (sfs_buf_reserve(b, 8) != 0) return -1;
    for (int i = 7; i >= 0; i--) {
        b->data[b->len++] = (uint8_t)(u >> (i * 8));
    }
    return 0;
}

int sfs_buf_write_f32(sfs_buf *b, float v) {
    uint32_t bits = 0;
    memcpy(&bits, &v, sizeof(bits));
    return sfs_buf_write_u32(b, bits);
}

int sfs_buf_write_f64(sfs_buf *b, double v) {
    uint64_t bits = 0;
    memcpy(&bits, &v, sizeof(bits));
    return sfs_buf_write_i64(b, (int64_t)bits);
}

int sfs_buf_write_bytes(sfs_buf *b, const void *src, size_t n) {
    if (n == 0) return 0;
    if (sfs_buf_reserve(b, n) != 0) return -1;
    memcpy(b->data + b->len, src, n);
    b->len += n;
    return 0;
}

int sfs_buf_write_utf8(sfs_buf *b, const char *s) {
    if (!s) s = "";
    size_t n = strlen(s);
    if (n > 0xFFFFu) n = 0xFFFFu;
    if (sfs_buf_write_u16(b, (uint16_t)n) != 0) return -1;
    return sfs_buf_write_bytes(b, s, n);
}

int sfs_buf_read_u8(sfs_buf *b, uint8_t *out) {
    if (b->pos + 1 > b->len) {
        b->err = 1;
        return -1;
    }
    *out = b->data[b->pos++];
    return 0;
}

int sfs_buf_read_u16(sfs_buf *b, uint16_t *out) {
    if (b->pos + 2 > b->len) {
        b->err = 1;
        return -1;
    }
    *out = ((uint16_t)b->data[b->pos] << 8) | (uint16_t)b->data[b->pos + 1];
    b->pos += 2;
    return 0;
}

int sfs_buf_read_i16(sfs_buf *b, int16_t *out) {
    uint16_t u = 0;
    if (sfs_buf_read_u16(b, &u) != 0) return -1;
    *out = (int16_t)u;
    return 0;
}

int sfs_buf_read_u32(sfs_buf *b, uint32_t *out) {
    if (b->pos + 4 > b->len) {
        b->err = 1;
        return -1;
    }
    *out = ((uint32_t)b->data[b->pos] << 24) |
           ((uint32_t)b->data[b->pos + 1] << 16) |
           ((uint32_t)b->data[b->pos + 2] << 8) |
           ((uint32_t)b->data[b->pos + 3]);
    b->pos += 4;
    return 0;
}

int sfs_buf_read_i32(sfs_buf *b, int32_t *out) {
    uint32_t u = 0;
    if (sfs_buf_read_u32(b, &u) != 0) return -1;
    *out = (int32_t)u;
    return 0;
}

int sfs_buf_read_i64(sfs_buf *b, int64_t *out) {
    if (b->pos + 8 > b->len) {
        b->err = 1;
        return -1;
    }
    uint64_t u = 0;
    for (int i = 0; i < 8; i++) {
        u = (u << 8) | (uint64_t)b->data[b->pos++];
    }
    *out = (int64_t)u;
    return 0;
}

int sfs_buf_read_f32(sfs_buf *b, float *out) {
    uint32_t bits = 0;
    if (sfs_buf_read_u32(b, &bits) != 0) return -1;
    memcpy(out, &bits, sizeof(*out));
    return 0;
}

int sfs_buf_read_f64(sfs_buf *b, double *out) {
    int64_t bits = 0;
    if (sfs_buf_read_i64(b, &bits) != 0) return -1;
    memcpy(out, &bits, sizeof(*out));
    return 0;
}

int sfs_buf_read_bytes(sfs_buf *b, void *dst, size_t n) {
    if (n > b->len - b->pos) {
        b->err = 1;
        return -1;
    }
    if (n > 0) memcpy(dst, b->data + b->pos, n);
    b->pos += n;
    return 0;
}

/* =========================================================================
 * SFSValue / SFSObject / SFSArray constructors and helpers
 * ========================================================================= */

static sfs_val *sfs_val_alloc(sfs_data_type t) {
    sfs_val *v = calloc(1, sizeof(*v));
    if (v) v->type = t;
    return v;
}

sfs_val *sfs_val_new_null(void) { return sfs_val_alloc(SFS_TYPE_NULL); }

sfs_val *sfs_val_new_bool(bool v) {
    sfs_val *x = sfs_val_alloc(SFS_TYPE_BOOL);
    if (x) x->u.b = v;
    return x;
}

sfs_val *sfs_val_new_byte(uint8_t v) {
    sfs_val *x = sfs_val_alloc(SFS_TYPE_BYTE);
    if (x) x->u.u8 = v;
    return x;
}

sfs_val *sfs_val_new_short(int16_t v) {
    sfs_val *x = sfs_val_alloc(SFS_TYPE_SHORT);
    if (x) x->u.i16 = v;
    return x;
}

sfs_val *sfs_val_new_int(int32_t v) {
    sfs_val *x = sfs_val_alloc(SFS_TYPE_INT);
    if (x) x->u.i32 = v;
    return x;
}

sfs_val *sfs_val_new_long(int64_t v) {
    sfs_val *x = sfs_val_alloc(SFS_TYPE_LONG);
    if (x) x->u.i64 = v;
    return x;
}

sfs_val *sfs_val_new_float(float v) {
    sfs_val *x = sfs_val_alloc(SFS_TYPE_FLOAT);
    if (x) x->u.f32 = v;
    return x;
}

sfs_val *sfs_val_new_double(double v) {
    sfs_val *x = sfs_val_alloc(SFS_TYPE_DOUBLE);
    if (x) x->u.f64 = v;
    return x;
}

sfs_val *sfs_val_new_utf8(const char *s) {
    sfs_val *x = sfs_val_alloc(SFS_TYPE_UTF_STRING);
    if (!x) return NULL;
    x->u.str = sfs_strdup(s);
    if (!x->u.str) {
        free(x);
        return NULL;
    }
    return x;
}

sfs_val *sfs_val_new_bytes(const uint8_t *data, size_t len) {
    sfs_val *x = sfs_val_alloc(SFS_TYPE_BYTE_ARRAY);
    if (!x) return NULL;
    if (len > 0) {
        x->u.bin.bytes = malloc(len);
        if (!x->u.bin.bytes) {
            free(x);
            return NULL;
        }
        memcpy(x->u.bin.bytes, data, len);
        x->u.bin.len = len;
    }
    return x;
}

sfs_val *sfs_val_new_array(void) { return sfs_val_alloc(SFS_TYPE_SFS_ARRAY); }
sfs_val *sfs_val_new_object(void) { return sfs_val_alloc(SFS_TYPE_SFS_OBJECT); }

static bool is_array_container(sfs_data_type t) {
    return t == SFS_TYPE_SFS_ARRAY ||
           t == SFS_TYPE_BOOL_ARRAY ||
           t == SFS_TYPE_SHORT_ARRAY ||
           t == SFS_TYPE_INT_ARRAY ||
           t == SFS_TYPE_LONG_ARRAY ||
           t == SFS_TYPE_FLOAT_ARRAY ||
           t == SFS_TYPE_DOUBLE_ARRAY ||
           t == SFS_TYPE_UTF_STRING_ARRAY;
}

void sfs_val_free(sfs_val *v) {
    if (!v) return;
    if (v->type == SFS_TYPE_UTF_STRING || v->type == SFS_TYPE_TEXT) {
        free(v->u.str);
    } else if (v->type == SFS_TYPE_BYTE_ARRAY) {
        free(v->u.bin.bytes);
    } else if (is_array_container(v->type)) {
        for (size_t i = 0; i < v->u.arr.len; i++) {
            sfs_val_free(v->u.arr.items[i]);
        }
        free(v->u.arr.items);
    } else if (v->type == SFS_TYPE_SFS_OBJECT) {
        for (size_t i = 0; i < v->u.obj.len; i++) {
            free(v->u.obj.entries[i].key);
            sfs_val_free(v->u.obj.entries[i].val);
        }
        free(v->u.obj.entries);
    }
    free(v);
}

sfs_val *sfs_val_clone(const sfs_val *v) {
    if (!v) return NULL;
    sfs_val *c = sfs_val_alloc(v->type);
    if (!c) return NULL;
    switch (v->type) {
        case SFS_TYPE_NULL:   break;
        case SFS_TYPE_BOOL:   c->u.b = v->u.b; break;
        case SFS_TYPE_BYTE:   c->u.u8 = v->u.u8; break;
        case SFS_TYPE_SHORT:  c->u.i16 = v->u.i16; break;
        case SFS_TYPE_INT:    c->u.i32 = v->u.i32; break;
        case SFS_TYPE_LONG:   c->u.i64 = v->u.i64; break;
        case SFS_TYPE_FLOAT:  c->u.f32 = v->u.f32; break;
        case SFS_TYPE_DOUBLE: c->u.f64 = v->u.f64; break;
        case SFS_TYPE_UTF_STRING:
        case SFS_TYPE_TEXT:
            c->u.str = sfs_strdup(v->u.str);
            if (!c->u.str) { free(c); return NULL; }
            break;
        case SFS_TYPE_BYTE_ARRAY:
            if (v->u.bin.len > 0) {
                c->u.bin.bytes = malloc(v->u.bin.len);
                if (!c->u.bin.bytes) { free(c); return NULL; }
                memcpy(c->u.bin.bytes, v->u.bin.bytes, v->u.bin.len);
                c->u.bin.len = v->u.bin.len;
            }
            break;
        case SFS_TYPE_SFS_OBJECT:
            for (size_t i = 0; i < v->u.obj.len; i++) {
                sfs_val *cv = sfs_val_clone(v->u.obj.entries[i].val);
                if (!cv || sfs_obj_put(c, v->u.obj.entries[i].key, cv) != 0) {
                    sfs_val_free(cv);
                    sfs_val_free(c);
                    return NULL;
                }
            }
            break;
        default:
            if (is_array_container(v->type)) {
                for (size_t i = 0; i < v->u.arr.len; i++) {
                    sfs_val *ci = sfs_val_clone(v->u.arr.items[i]);
                    if (!ci || sfs_arr_add(c, ci) != 0) {
                        sfs_val_free(ci);
                        sfs_val_free(c);
                        return NULL;
                    }
                }
            }
            break;
    }
    return c;
}

int sfs_obj_put(sfs_val *obj, const char *key, sfs_val *val) {
    if (!obj || obj->type != SFS_TYPE_SFS_OBJECT || !key || !val) return -1;
    for (size_t i = 0; i < obj->u.obj.len; i++) {
        if (strcmp(obj->u.obj.entries[i].key, key) == 0) {
            sfs_val_free(obj->u.obj.entries[i].val);
            obj->u.obj.entries[i].val = val;
            return 0;
        }
    }
    if (obj->u.obj.len == obj->u.obj.cap) {
        size_t ncap = obj->u.obj.cap ? obj->u.obj.cap * 2 : 8;
        sfs_kv *ne = realloc(obj->u.obj.entries, ncap * sizeof(*ne));
        if (!ne) return -1;
        obj->u.obj.entries = ne;
        obj->u.obj.cap = ncap;
    }
    char *kcopy = sfs_strdup(key);
    if (!kcopy) return -1;
    obj->u.obj.entries[obj->u.obj.len].key = kcopy;
    obj->u.obj.entries[obj->u.obj.len].val = val;
    obj->u.obj.len++;
    return 0;
}

sfs_val *sfs_obj_get(const sfs_val *obj, const char *key) {
    if (!obj || obj->type != SFS_TYPE_SFS_OBJECT || !key) return NULL;
    for (size_t i = 0; i < obj->u.obj.len; i++) {
        if (strcmp(obj->u.obj.entries[i].key, key) == 0) {
            return obj->u.obj.entries[i].val;
        }
    }
    return NULL;
}

bool sfs_obj_get_bool(const sfs_val *obj, const char *key, bool def) {
    sfs_val *v = sfs_obj_get(obj, key);
    if (!v || v->type != SFS_TYPE_BOOL) return def;
    return v->u.b;
}

int32_t sfs_obj_get_int(const sfs_val *obj, const char *key, int32_t def) {
    sfs_val *v = sfs_obj_get(obj, key);
    if (!v) return def;
    if (v->type == SFS_TYPE_INT) return v->u.i32;
    if (v->type == SFS_TYPE_SHORT) return v->u.i16;
    if (v->type == SFS_TYPE_BYTE) return v->u.u8;
    return def;
}

int64_t sfs_obj_get_long(const sfs_val *obj, const char *key, int64_t def) {
    sfs_val *v = sfs_obj_get(obj, key);
    if (!v) return def;
    if (v->type == SFS_TYPE_LONG) return v->u.i64;
    if (v->type == SFS_TYPE_INT) return v->u.i32;
    return def;
}

const char *sfs_obj_get_str(const sfs_val *obj, const char *key) {
    sfs_val *v = sfs_obj_get(obj, key);
    if (!v) return NULL;
    if (v->type == SFS_TYPE_UTF_STRING || v->type == SFS_TYPE_TEXT) return v->u.str;
    return NULL;
}

int sfs_arr_add(sfs_val *arr, sfs_val *val) {
    if (!arr || !is_array_container(arr->type) || !val) return -1;
    if (arr->u.arr.len == arr->u.arr.cap) {
        size_t ncap = arr->u.arr.cap ? arr->u.arr.cap * 2 : 8;
        sfs_val **ni = realloc(arr->u.arr.items, ncap * sizeof(*ni));
        if (!ni) return -1;
        arr->u.arr.items = ni;
        arr->u.arr.cap = ncap;
    }
    arr->u.arr.items[arr->u.arr.len++] = val;
    return 0;
}

sfs_val *sfs_arr_get(const sfs_val *arr, size_t idx) {
    if (!arr || !is_array_container(arr->type) || idx >= arr->u.arr.len) return NULL;
    return arr->u.arr.items[idx];
}

/* =========================================================================
 * SFS2X binary codec (SFSDataType 0..18 and 20)
 * ========================================================================= */

int sfs_encode_val(sfs_buf *out, const sfs_val *v) {
    if (!v) return sfs_buf_write_u8(out, SFS_TYPE_NULL);
    if (sfs_buf_write_u8(out, (uint8_t)v->type) != 0) return -1;

    switch (v->type) {
        case SFS_TYPE_NULL:
            return 0;
        case SFS_TYPE_BOOL:
            return sfs_buf_write_u8(out, v->u.b ? 1 : 0);
        case SFS_TYPE_BYTE:
            return sfs_buf_write_u8(out, v->u.u8);
        case SFS_TYPE_SHORT:
            return sfs_buf_write_i16(out, v->u.i16);
        case SFS_TYPE_INT:
            return sfs_buf_write_i32(out, v->u.i32);
        case SFS_TYPE_LONG:
            return sfs_buf_write_i64(out, v->u.i64);
        case SFS_TYPE_FLOAT:
            return sfs_buf_write_f32(out, v->u.f32);
        case SFS_TYPE_DOUBLE:
            return sfs_buf_write_f64(out, v->u.f64);
        case SFS_TYPE_UTF_STRING:
            return sfs_buf_write_utf8(out, v->u.str);
        case SFS_TYPE_TEXT: {
            const char *s = v->u.str ? v->u.str : "";
            size_t n = strlen(s);
            if (sfs_buf_write_i32(out, (int32_t)n) != 0) return -1;
            return sfs_buf_write_bytes(out, s, n);
        }
        case SFS_TYPE_BYTE_ARRAY:
            if (sfs_buf_write_i32(out, (int32_t)v->u.bin.len) != 0) return -1;
            return sfs_buf_write_bytes(out, v->u.bin.bytes, v->u.bin.len);
        case SFS_TYPE_BOOL_ARRAY:
            if (sfs_buf_write_u16(out, (uint16_t)v->u.arr.len) != 0) return -1;
            for (size_t i = 0; i < v->u.arr.len; i++) {
                if (sfs_buf_write_u8(out, v->u.arr.items[i]->u.b ? 1 : 0) != 0) return -1;
            }
            return 0;
        case SFS_TYPE_SHORT_ARRAY:
            if (sfs_buf_write_u16(out, (uint16_t)v->u.arr.len) != 0) return -1;
            for (size_t i = 0; i < v->u.arr.len; i++) {
                if (sfs_buf_write_i16(out, v->u.arr.items[i]->u.i16) != 0) return -1;
            }
            return 0;
        case SFS_TYPE_INT_ARRAY:
            if (sfs_buf_write_u16(out, (uint16_t)v->u.arr.len) != 0) return -1;
            for (size_t i = 0; i < v->u.arr.len; i++) {
                if (sfs_buf_write_i32(out, v->u.arr.items[i]->u.i32) != 0) return -1;
            }
            return 0;
        case SFS_TYPE_LONG_ARRAY:
            if (sfs_buf_write_u16(out, (uint16_t)v->u.arr.len) != 0) return -1;
            for (size_t i = 0; i < v->u.arr.len; i++) {
                if (sfs_buf_write_i64(out, v->u.arr.items[i]->u.i64) != 0) return -1;
            }
            return 0;
        case SFS_TYPE_FLOAT_ARRAY:
            if (sfs_buf_write_u16(out, (uint16_t)v->u.arr.len) != 0) return -1;
            for (size_t i = 0; i < v->u.arr.len; i++) {
                if (sfs_buf_write_f32(out, v->u.arr.items[i]->u.f32) != 0) return -1;
            }
            return 0;
        case SFS_TYPE_DOUBLE_ARRAY:
            if (sfs_buf_write_u16(out, (uint16_t)v->u.arr.len) != 0) return -1;
            for (size_t i = 0; i < v->u.arr.len; i++) {
                if (sfs_buf_write_f64(out, v->u.arr.items[i]->u.f64) != 0) return -1;
            }
            return 0;
        case SFS_TYPE_UTF_STRING_ARRAY:
            if (sfs_buf_write_u16(out, (uint16_t)v->u.arr.len) != 0) return -1;
            for (size_t i = 0; i < v->u.arr.len; i++) {
                if (sfs_buf_write_utf8(out, v->u.arr.items[i]->u.str) != 0) return -1;
            }
            return 0;
        case SFS_TYPE_SFS_ARRAY:
            if (sfs_buf_write_i16(out, (int16_t)v->u.arr.len) != 0) return -1;
            for (size_t i = 0; i < v->u.arr.len; i++) {
                if (sfs_encode_val(out, v->u.arr.items[i]) != 0) return -1;
            }
            return 0;
        case SFS_TYPE_SFS_OBJECT:
            if (sfs_buf_write_i16(out, (int16_t)v->u.obj.len) != 0) return -1;
            for (size_t i = 0; i < v->u.obj.len; i++) {
                if (sfs_buf_write_utf8(out, v->u.obj.entries[i].key) != 0) return -1;
                if (sfs_encode_val(out, v->u.obj.entries[i].val) != 0) return -1;
            }
            return 0;
    }
    return -1;
}

static sfs_val *sfs_decode_val_depth(sfs_buf *in, int depth, int max_depth, int *nodes_left) {
    if (!in || depth >= max_depth || !nodes_left || *nodes_left <= 0) return NULL;
    (*nodes_left)--;
    uint8_t tag = 0;
    if (sfs_buf_read_u8(in, &tag) != 0) return NULL;

    switch ((sfs_data_type)tag) {
        case SFS_TYPE_NULL:
            return sfs_val_new_null();
        case SFS_TYPE_BOOL: {
            uint8_t b = 0;
            if (sfs_buf_read_u8(in, &b) != 0) return NULL;
            return sfs_val_new_bool(b != 0);
        }
        case SFS_TYPE_BYTE: {
            uint8_t u = 0;
            if (sfs_buf_read_u8(in, &u) != 0) return NULL;
            return sfs_val_new_byte(u);
        }
        case SFS_TYPE_SHORT: {
            int16_t v = 0;
            if (sfs_buf_read_i16(in, &v) != 0) return NULL;
            return sfs_val_new_short(v);
        }
        case SFS_TYPE_INT: {
            int32_t v = 0;
            if (sfs_buf_read_i32(in, &v) != 0) return NULL;
            return sfs_val_new_int(v);
        }
        case SFS_TYPE_LONG: {
            int64_t v = 0;
            if (sfs_buf_read_i64(in, &v) != 0) return NULL;
            return sfs_val_new_long(v);
        }
        case SFS_TYPE_FLOAT: {
            float v = 0.0f;
            if (sfs_buf_read_f32(in, &v) != 0) return NULL;
            return sfs_val_new_float(v);
        }
        case SFS_TYPE_DOUBLE: {
            double v = 0.0;
            if (sfs_buf_read_f64(in, &v) != 0) return NULL;
            return sfs_val_new_double(v);
        }
        case SFS_TYPE_UTF_STRING: {
            uint16_t slen = 0;
            if (sfs_buf_read_u16(in, &slen) != 0) return NULL;
            if ((size_t)slen > in->len - in->pos) return NULL;
            char *s = malloc((size_t)slen + 1);
            if (!s) return NULL;
            if (sfs_buf_read_bytes(in, s, slen) != 0) {
                free(s);
                return NULL;
            }
            s[slen] = '\0';
            sfs_val *x = sfs_val_alloc(SFS_TYPE_UTF_STRING);
            if (!x) { free(s); return NULL; }
            x->u.str = s;
            return x;
        }
        case SFS_TYPE_TEXT: {
            int32_t slen = 0;
            if (sfs_buf_read_i32(in, &slen) != 0 || slen < 0 || slen > SFS_MAX_FRAME_LEN ||
                (size_t)slen > in->len - in->pos) {
                return NULL;
            }
            char *s = malloc((size_t)slen + 1);
            if (!s) return NULL;
            if (sfs_buf_read_bytes(in, s, (size_t)slen) != 0) {
                free(s);
                return NULL;
            }
            s[slen] = '\0';
            sfs_val *x = sfs_val_alloc(SFS_TYPE_TEXT);
            if (!x) { free(s); return NULL; }
            x->u.str = s;
            return x;
        }
        case SFS_TYPE_BYTE_ARRAY: {
            int32_t blen = 0;
            if (sfs_buf_read_i32(in, &blen) != 0 || blen < 0 || blen > SFS_MAX_FRAME_LEN ||
                (size_t)blen > in->len - in->pos) {
                return NULL;
            }
            sfs_val *x = sfs_val_alloc(SFS_TYPE_BYTE_ARRAY);
            if (!x) return NULL;
            if (blen > 0) {
                x->u.bin.bytes = malloc((size_t)blen);
                if (!x->u.bin.bytes) { free(x); return NULL; }
                if (sfs_buf_read_bytes(in, x->u.bin.bytes, (size_t)blen) != 0) {
                    sfs_val_free(x);
                    return NULL;
                }
                x->u.bin.len = (size_t)blen;
            }
            return x;
        }
        case SFS_TYPE_BOOL_ARRAY:
        case SFS_TYPE_SHORT_ARRAY:
        case SFS_TYPE_INT_ARRAY:
        case SFS_TYPE_LONG_ARRAY:
        case SFS_TYPE_FLOAT_ARRAY:
        case SFS_TYPE_DOUBLE_ARRAY:
        case SFS_TYPE_UTF_STRING_ARRAY: {
            uint16_t count = 0;
            if (sfs_buf_read_u16(in, &count) != 0) return NULL;
            if ((int)count > *nodes_left) return NULL;
            size_t min_elem = 1;
            if (tag == SFS_TYPE_SHORT_ARRAY || tag == SFS_TYPE_UTF_STRING_ARRAY) min_elem = 2;
            else if (tag == SFS_TYPE_INT_ARRAY || tag == SFS_TYPE_FLOAT_ARRAY) min_elem = 4;
            else if (tag == SFS_TYPE_LONG_ARRAY || tag == SFS_TYPE_DOUBLE_ARRAY) min_elem = 8;
            if ((size_t)count > (in->len - in->pos) / min_elem) return NULL;
            *nodes_left -= (int)count;
            sfs_val *arr = sfs_val_alloc((sfs_data_type)tag);
            if (!arr) return NULL;
            for (uint16_t i = 0; i < count; i++) {
                sfs_val *item = NULL;
                if (tag == SFS_TYPE_BOOL_ARRAY) {
                    uint8_t b = 0;
                    if (sfs_buf_read_u8(in, &b) != 0) { sfs_val_free(arr); return NULL; }
                    item = sfs_val_new_bool(b != 0);
                } else if (tag == SFS_TYPE_SHORT_ARRAY) {
                    int16_t v = 0;
                    if (sfs_buf_read_i16(in, &v) != 0) { sfs_val_free(arr); return NULL; }
                    item = sfs_val_new_short(v);
                } else if (tag == SFS_TYPE_INT_ARRAY) {
                    int32_t v = 0;
                    if (sfs_buf_read_i32(in, &v) != 0) { sfs_val_free(arr); return NULL; }
                    item = sfs_val_new_int(v);
                } else if (tag == SFS_TYPE_LONG_ARRAY) {
                    int64_t v = 0;
                    if (sfs_buf_read_i64(in, &v) != 0) { sfs_val_free(arr); return NULL; }
                    item = sfs_val_new_long(v);
                } else if (tag == SFS_TYPE_FLOAT_ARRAY) {
                    float v = 0.0f;
                    if (sfs_buf_read_f32(in, &v) != 0) { sfs_val_free(arr); return NULL; }
                    item = sfs_val_new_float(v);
                } else if (tag == SFS_TYPE_DOUBLE_ARRAY) {
                    double v = 0.0;
                    if (sfs_buf_read_f64(in, &v) != 0) { sfs_val_free(arr); return NULL; }
                    item = sfs_val_new_double(v);
                } else {
                    uint16_t slen = 0;
                    if (sfs_buf_read_u16(in, &slen) != 0 || (size_t)slen > in->len - in->pos) {
                        sfs_val_free(arr);
                        return NULL;
                    }
                    char *s = malloc((size_t)slen + 1);
                    if (!s) { sfs_val_free(arr); return NULL; }
                    if (sfs_buf_read_bytes(in, s, slen) != 0) {
                        free(s);
                        sfs_val_free(arr);
                        return NULL;
                    }
                    s[slen] = '\0';
                    item = sfs_val_alloc(SFS_TYPE_UTF_STRING);
                    if (!item) { free(s); sfs_val_free(arr); return NULL; }
                    item->u.str = s;
                }
                if (!item || sfs_arr_add(arr, item) != 0) {
                    sfs_val_free(item);
                    sfs_val_free(arr);
                    return NULL;
                }
            }
            return arr;
        }
        case SFS_TYPE_SFS_ARRAY: {
            int16_t count = 0;
            if (sfs_buf_read_i16(in, &count) != 0 || count < 0 || (int)count > *nodes_left) return NULL;
            if ((size_t)count > in->len - in->pos) return NULL;
            sfs_val *arr = sfs_val_new_array();
            if (!arr) return NULL;
            for (int16_t i = 0; i < count; i++) {
                sfs_val *item = sfs_decode_val_depth(in, depth + 1, max_depth, nodes_left);
                if (!item || sfs_arr_add(arr, item) != 0) {
                    sfs_val_free(item);
                    sfs_val_free(arr);
                    return NULL;
                }
            }
            return arr;
        }
        case SFS_TYPE_SFS_OBJECT: {
            int16_t count = 0;
            if (sfs_buf_read_i16(in, &count) != 0 || count < 0 || (int)count > *nodes_left) return NULL;
            /* Each object entry requires at least 2 bytes of key length plus 1 byte of value tag. */
            if ((size_t)count > (in->len - in->pos) / 3u) return NULL;
            sfs_val *obj = sfs_val_new_object();
            if (!obj) return NULL;
            for (int16_t i = 0; i < count; i++) {
                uint16_t klen = 0;
                if (sfs_buf_read_u16(in, &klen) != 0 || (size_t)klen > in->len - in->pos) {
                    sfs_val_free(obj);
                    return NULL;
                }
                char *key = malloc((size_t)klen + 1);
                if (!key) { sfs_val_free(obj); return NULL; }
                if (sfs_buf_read_bytes(in, key, klen) != 0) {
                    free(key);
                    sfs_val_free(obj);
                    return NULL;
                }
                key[klen] = '\0';
                sfs_val *val = sfs_decode_val_depth(in, depth + 1, max_depth, nodes_left);
                if (!val || sfs_obj_put(obj, key, val) != 0) {
                    free(key);
                    sfs_val_free(val);
                    sfs_val_free(obj);
                    return NULL;
                }
                free(key);
            }
            return obj;
        }
    }
    return NULL;
}

sfs_val *sfs_decode_val(sfs_buf *in) {
    int nodes_left = SFS_MAX_DECODE_NODES;
    return sfs_decode_val_depth(in, 0, SFS_MAX_DECODE_DEPTH, &nodes_left);
}

int sfs_encode_packet(sfs_buf *out, uint8_t ctrl, int16_t action, const sfs_val *params) {
    sfs_buf body;
    sfs_buf_init(&body);

    /* Root envelope SFSObject with 3 keys: c (BYTE), a (SHORT), p (SFS_OBJECT) */
    if (sfs_buf_write_u8(&body, SFS_TYPE_SFS_OBJECT) != 0 ||
        sfs_buf_write_i16(&body, 3) != 0 ||
        sfs_buf_write_utf8(&body, "c") != 0 ||
        sfs_buf_write_u8(&body, SFS_TYPE_BYTE) != 0 ||
        sfs_buf_write_u8(&body, ctrl) != 0 ||
        sfs_buf_write_utf8(&body, "a") != 0 ||
        sfs_buf_write_u8(&body, SFS_TYPE_SHORT) != 0 ||
        sfs_buf_write_i16(&body, action) != 0 ||
        sfs_buf_write_utf8(&body, "p") != 0) {
        sfs_buf_free(&body);
        return -1;
    }

    if (params) {
        if (sfs_encode_val(&body, params) != 0) {
            sfs_buf_free(&body);
            return -1;
        }
    } else {
        if (sfs_buf_write_u8(&body, SFS_TYPE_SFS_OBJECT) != 0 ||
            sfs_buf_write_i16(&body, 0) != 0) {
            sfs_buf_free(&body);
            return -1;
        }
    }

    int rc = 0;
    if (body.len > 65335u) {
        rc |= sfs_buf_write_u8(out, 0x88u);
        rc |= sfs_buf_write_u32(out, (uint32_t)body.len);
    } else {
        rc |= sfs_buf_write_u8(out, 0x80u);
        rc |= sfs_buf_write_u16(out, (uint16_t)body.len);
    }
    rc |= sfs_buf_write_bytes(out, body.data, body.len);
    sfs_buf_free(&body);
    return rc ? -1 : 0;
}

int sfs_decode_packet(const uint8_t *packet, size_t len,
                      uint8_t *out_ctrl, int16_t *out_action, sfs_val **out_params) {
    if (!packet || len < 3 || len > SFS_MAX_FRAME_LEN) return -1;
    sfs_buf in;
    sfs_buf_init_view(&in, packet, len);

    uint8_t flags = 0;
    if (sfs_buf_read_u8(&in, &flags) != 0) return -1;
    if ((flags & 0x80u) == 0) return -1;
    /* Compressed packets (bit 5) are not expected when ct=1000000 */
    if ((flags & 0x20u) != 0) return -1;

    uint32_t plen = 0;
    if (flags & 0x08u) {
        if (sfs_buf_read_u32(&in, &plen) != 0) return -1;
    } else {
        uint16_t plen16 = 0;
        if (sfs_buf_read_u16(&in, &plen16) != 0) return -1;
        plen = plen16;
    }
    if (plen > SFS_MAX_FRAME_LEN || (size_t)plen > in.len - in.pos) return -1;
    in.len = in.pos + (size_t)plen;

    sfs_val *root = sfs_decode_val(&in);
    if (!root || root->type != SFS_TYPE_SFS_OBJECT) {
        sfs_val_free(root);
        return -1;
    }

    sfs_val *vc = sfs_obj_get(root, "c");
    sfs_val *va = sfs_obj_get(root, "a");
    if (!vc || !va) {
        sfs_val_free(root);
        return -1;
    }

    if (out_ctrl) {
        *out_ctrl = (vc->type == SFS_TYPE_BYTE) ? vc->u.u8 : (uint8_t)sfs_obj_get_int(root, "c", 0);
    }
    if (out_action) {
        *out_action = (va->type == SFS_TYPE_SHORT) ? va->u.i16 : (int16_t)sfs_obj_get_int(root, "a", 0);
    }
    if (out_params) {
        sfs_val *detached = NULL;
        for (size_t i = 0; i < root->u.obj.len; i++) {
            if (strcmp(root->u.obj.entries[i].key, "p") == 0) {
                detached = root->u.obj.entries[i].val;
                root->u.obj.entries[i].val = NULL;
                break;
            }
        }
        *out_params = detached ? detached : sfs_val_new_object();
        if (!*out_params) {
            sfs_val_free(root);
            return -1;
        }
    }

    sfs_val_free(root);
    return 0;
}

/* =========================================================================
 * RFC 6455 WebSocket frame send/receive
 * ========================================================================= */

int sfs_ws_send_frame(int fd, uint8_t opcode, const uint8_t *payload, size_t len, bool mask) {
    uint8_t hdr[14];
    size_t hlen = 0;
    hdr[hlen++] = (uint8_t)(0x80u | (opcode & 0x0Fu));

    uint8_t mbit = mask ? 0x80u : 0x00u;
    if (len < 126) {
        hdr[hlen++] = (uint8_t)(mbit | (uint8_t)len);
    } else if (len <= 0xFFFFu) {
        hdr[hlen++] = (uint8_t)(mbit | 126u);
        hdr[hlen++] = (uint8_t)(len >> 8);
        hdr[hlen++] = (uint8_t)(len);
    } else {
        hdr[hlen++] = (uint8_t)(mbit | 127u);
        uint64_t l64 = (uint64_t)len;
        for (int i = 7; i >= 0; i--) {
            hdr[hlen++] = (uint8_t)(l64 >> (i * 8));
        }
    }

    uint8_t mkey[4] = {0, 0, 0, 0};
    if (mask) {
        uint32_t seed = (uint32_t)sfs_now_ms() ^ (uint32_t)(uintptr_t)&hdr;
        mkey[0] = (uint8_t)(seed & 0xFFu);
        mkey[1] = (uint8_t)((seed >> 8) & 0xFFu);
        mkey[2] = (uint8_t)((seed >> 16) & 0xFFu);
        mkey[3] = (uint8_t)((seed >> 24) & 0xFFu);
        memcpy(hdr + hlen, mkey, 4);
        hlen += 4;
    }

    if (write_all(fd, hdr, hlen) != 0) return -1;
    if (len == 0) return 0;

    if (!mask) {
        return write_all(fd, payload, len);
    }

    uint8_t *masked = malloc(len);
    if (!masked) return -1;
    for (size_t i = 0; i < len; i++) {
        masked[i] = payload[i] ^ mkey[i & 3u];
    }
    int rc = write_all(fd, masked, len);
    free(masked);
    return rc;
}

int sfs_ws_recv_frame(int fd, uint8_t *out_opcode, uint8_t **out_payload, size_t *out_len, size_t max_len) {
    uint8_t *acc = NULL;
    size_t acc_len = 0;
    uint8_t msg_opcode = 0;
    bool in_frag = false;

    for (;;) {
        uint8_t hdr2[2];
        if (read_all(fd, hdr2, 2) != 0) {
            free(acc);
            return -1;
        }

        bool fin = (hdr2[0] & 0x80u) != 0;
        uint8_t op = (uint8_t)(hdr2[0] & 0x0Fu);
        bool masked = (hdr2[1] & 0x80u) != 0;
        uint64_t plen = (uint64_t)(hdr2[1] & 0x7Fu);

        if (plen == 126) {
            uint8_t ext[2];
            if (read_all(fd, ext, 2) != 0) { free(acc); return -1; }
            plen = ((uint64_t)ext[0] << 8) | (uint64_t)ext[1];
        } else if (plen == 127) {
            uint8_t ext[8];
            if (read_all(fd, ext, 8) != 0) { free(acc); return -1; }
            plen = 0;
            for (int i = 0; i < 8; i++) plen = (plen << 8) | (uint64_t)ext[i];
        }

        /* RFC 6455: control frames must not be fragmented and payload <= 125 bytes */
        if (op >= 0x8u && (!fin || plen > 125u)) {
            free(acc);
            return -1;
        }

        if (plen > max_len || plen > max_len - acc_len) {
            free(acc);
            return -1;
        }

        uint8_t mkey[4] = {0, 0, 0, 0};
        if (masked && read_all(fd, mkey, 4) != 0) {
            free(acc);
            return -1;
        }

        uint8_t *buf = NULL;
        if (plen > 0) {
            buf = malloc((size_t)plen);
            if (!buf) { free(acc); return -1; }
            if (read_all(fd, buf, (size_t)plen) != 0) {
                free(buf);
                free(acc);
                return -1;
            }
            if (masked) {
                for (size_t i = 0; i < (size_t)plen; i++) {
                    buf[i] ^= mkey[i & 3u];
                }
            }
        }

        /* Control frames (0x8..0xA) are never fragmented and may interleave. */
        if (op >= 0x8u) {
            if (!in_frag) {
                *out_opcode = op;
                *out_payload = buf;
                *out_len = (size_t)plen;
                return 0;
            }
            /* Interleaved ping/pong/close during fragmentation */
            if (op == 0x9u) {
                (void)sfs_ws_send_frame(fd, 0xAu, buf, (size_t)plen, false);
                free(buf);
                continue;
            }
            if (op == 0xAu) {
                free(buf);
                continue;
            }
            free(acc);
            *out_opcode = op;
            *out_payload = buf;
            *out_len = (size_t)plen;
            return 0;
        }

        if (!in_frag) {
            if (fin) {
                *out_opcode = op;
                *out_payload = buf;
                *out_len = (size_t)plen;
                return 0;
            }
            msg_opcode = op;
            acc = buf;
            acc_len = (size_t)plen;
            in_frag = true;
        } else {
            if (plen > 0) {
                uint8_t *na = realloc(acc, acc_len + (size_t)plen);
                if (!na) {
                    free(buf);
                    free(acc);
                    return -1;
                }
                memcpy(na + acc_len, buf, (size_t)plen);
                acc = na;
                acc_len += (size_t)plen;
                free(buf);
            }
            if (fin) {
                *out_opcode = msg_opcode;
                *out_payload = acc;
                *out_len = acc_len;
                return 0;
            }
        }
    }
}

/* =========================================================================
 * Server room and user registry
 * ========================================================================= */

typedef struct {
    char         name[64];
    sfs_var_type type;
    sfs_val     *val;
    bool         is_private;
    bool         is_persistent;
} sfs_var;

typedef struct {
    bool            active;
    uint32_t        gen;
    int             fd;
    sfs2x_send_fn   send_cb;
    void           *send_ud;
    pthread_cond_t  send_done_cv;
    bool            sending;
    pthread_t       send_owner;
    int             in_flight;
    int32_t         user_id;
    char            username[128];
    char            zone[64];
    char            client_ip[64];
    int16_t         privilege_id;
    int32_t         room_id; /* -1 when not in a room */
    sfs_var         vars[SFS_MAX_USER_VARS];
    size_t          var_count;
} sfs_peer;

typedef struct {
    bool    active;
    int32_t id;
    char    name[128];
    char    group_id[64];
    bool    is_game;
    bool    is_hidden;
    int16_t max_users;
    sfs_var vars[SFS_MAX_ROOM_VARS];
    size_t  var_count;
} sfs_room;

typedef struct {
    int      slot;
    uint32_t gen;
} sfs_target;

static pthread_mutex_t g_sfs_mu = PTHREAD_MUTEX_INITIALIZER;
static bool            g_sfs_inited = false;
static int32_t         g_next_user_id = 1;
static int32_t         g_next_room_id = 1;
static sfs_peer        g_peers[SFS_MAX_PEERS];
static sfs_room        g_rooms[SFS_MAX_ROOMS];

static sfs_room *room_create_locked(const char *name, const char *group_id, int16_t max_users) {
    for (int i = 0; i < SFS_MAX_ROOMS; i++) {
        if (!g_rooms[i].active) {
            sfs_room *r = &g_rooms[i];
            memset(r, 0, sizeof(*r));
            r->active = true;
            r->id = g_next_room_id++;
            snprintf(r->name, sizeof(r->name), "%s", name ? name : "Room");
            snprintf(r->group_id, sizeof(r->group_id), "%s", group_id ? group_id : "default");
            r->max_users = max_users > 0 ? max_users : 100;
            /* SFSceneGroup.get_inSFScene() checks room.containsVariable("type") */
            snprintf(r->vars[0].name, sizeof(r->vars[0].name), "type");
            r->vars[0].type = SFS_VAR_STRING;
            r->vars[0].val = sfs_val_new_utf8("S_PUB");
            r->vars[0].is_private = false;
            r->vars[0].is_persistent = true;
            r->var_count = 1;
            return r;
        }
    }
    return NULL;
}

static void sfs_init_locked(void) {
    if (g_sfs_inited) return;
    g_sfs_inited = true;
    for (int i = 0; i < SFS_MAX_PEERS; i++) {
        pthread_cond_init(&g_peers[i].send_done_cv, NULL);
        g_peers[i].active = false;
        g_peers[i].sending = false;
        g_peers[i].in_flight = 0;
        g_peers[i].fd = -1;
        g_peers[i].room_id = -1;
    }
    static const char *defaults[] = {
        "Hub_Common",
        "Carrot_Common",
        "Fairytale_Common",
        "Time_Common",
        "Myth_Common"
    };
    for (size_t i = 0; i < sizeof(defaults) / sizeof(defaults[0]); i++) {
        room_create_locked(defaults[i], "default", 100);
    }
}

static sfs_room *room_find_by_id_locked(int32_t room_id) {
    for (int i = 0; i < SFS_MAX_ROOMS; i++) {
        if (g_rooms[i].active && g_rooms[i].id == room_id) return &g_rooms[i];
    }
    return NULL;
}

static sfs_room *room_find_by_name_locked(const char *name) {
    if (!name) return NULL;
    for (int i = 0; i < SFS_MAX_ROOMS; i++) {
        if (g_rooms[i].active && strcmp(g_rooms[i].name, name) == 0) return &g_rooms[i];
    }
    return NULL;
}

static int16_t room_user_count_locked(int32_t room_id) {
    int16_t n = 0;
    for (int i = 0; i < SFS_MAX_PEERS; i++) {
        if (g_peers[i].active && g_peers[i].room_id == room_id) n++;
    }
    return n;
}

static sfs_val *var_to_sfs_array(const sfs_var *v, bool is_room_var) {
    sfs_val *a = sfs_val_new_array();
    if (!a) return NULL;
    sfs_arr_add(a, sfs_val_new_utf8(v->name));
    sfs_arr_add(a, sfs_val_new_byte((uint8_t)v->type));
    sfs_arr_add(a, v->val ? sfs_val_clone(v->val) : sfs_val_new_null());
    sfs_arr_add(a, sfs_val_new_bool(v->is_private));
    if (is_room_var) {
        sfs_arr_add(a, sfs_val_new_bool(v->is_persistent));
    }
    return a;
}

static sfs_val *room_to_sfs_array_locked(const sfs_room *r) {
    sfs_val *a = sfs_val_new_array();
    if (!a) return NULL;
    sfs_arr_add(a, sfs_val_new_int(r->id));
    sfs_arr_add(a, sfs_val_new_utf8(r->name));
    sfs_arr_add(a, sfs_val_new_utf8(r->group_id));
    sfs_arr_add(a, sfs_val_new_bool(r->is_game));
    sfs_arr_add(a, sfs_val_new_bool(r->is_hidden));
    sfs_arr_add(a, sfs_val_new_bool(false)); /* isPasswordProtected */
    sfs_arr_add(a, sfs_val_new_short(room_user_count_locked(r->id)));
    sfs_arr_add(a, sfs_val_new_short(r->max_users));
    sfs_val *rv = sfs_val_new_array();
    for (size_t i = 0; i < r->var_count; i++) {
        sfs_arr_add(rv, var_to_sfs_array(&r->vars[i], true));
    }
    sfs_arr_add(a, rv);
    return a;
}

static sfs_val *user_to_sfs_array_locked(const sfs_peer *p) {
    sfs_val *a = sfs_val_new_array();
    if (!a) return NULL;
    sfs_arr_add(a, sfs_val_new_int(p->user_id));
    sfs_arr_add(a, sfs_val_new_utf8(p->username));
    sfs_arr_add(a, sfs_val_new_short(p->privilege_id));
    sfs_arr_add(a, sfs_val_new_short(0)); /* playerId */
    sfs_val *uv = sfs_val_new_array();
    for (size_t i = 0; i < p->var_count; i++) {
        sfs_arr_add(uv, var_to_sfs_array(&p->vars[i], false));
    }
    sfs_arr_add(a, uv);
    return a;
}

static void peer_set_var_locked(sfs_peer *p, const char *name, sfs_var_type type,
                                const sfs_val *val, bool is_private) {
    if (!name || !name[0]) return;
    for (size_t i = 0; i < p->var_count; i++) {
        if (strcmp(p->vars[i].name, name) == 0) {
            sfs_val_free(p->vars[i].val);
            if (type == SFS_VAR_NULL || !val || val->type == SFS_TYPE_NULL) {
                memmove(&p->vars[i], &p->vars[i + 1], (p->var_count - i - 1) * sizeof(sfs_var));
                p->var_count--;
                return;
            }
            p->vars[i].type = type;
            p->vars[i].val = sfs_val_clone(val);
            p->vars[i].is_private = is_private;
            return;
        }
    }
    if (type == SFS_VAR_NULL || !val || val->type == SFS_TYPE_NULL) return;
    if (p->var_count >= SFS_MAX_USER_VARS) return;
    sfs_var *v = &p->vars[p->var_count++];
    memset(v, 0, sizeof(*v));
    snprintf(v->name, sizeof(v->name), "%s", name);
    v->type = type;
    v->val = sfs_val_clone(val);
    v->is_private = is_private;
}

static void peer_clear_vars_locked(sfs_peer *p) {
    for (size_t i = 0; i < p->var_count; i++) {
        sfs_val_free(p->vars[i].val);
        p->vars[i].val = NULL;
    }
    p->var_count = 0;
}

static int send_frame_to_target(sfs_target t, uint8_t ws_opcode, const uint8_t *pkt, size_t len) {
    sfs_peer *p = &g_peers[t.slot];
    sfs2x_send_fn cb = NULL;
    void *ud = NULL;
    int fd = -1;

    pthread_mutex_lock(&g_sfs_mu);
    while (p->active && p->gen == t.gen && p->sending && !pthread_equal(p->send_owner, pthread_self())) {
        pthread_cond_wait(&p->send_done_cv, &g_sfs_mu);
    }
    if (!p->active || p->gen != t.gen) {
        pthread_mutex_unlock(&g_sfs_mu);
        return -1;
    }
    cb = p->send_cb;
    ud = p->send_ud;
    fd = p->fd;
    p->sending = true;
    p->send_owner = pthread_self();
    p->in_flight++;
    pthread_mutex_unlock(&g_sfs_mu);

    int rc = -1;
    if (cb) {
        rc = cb(ud, pkt, len);
    } else if (fd >= 0) {
        rc = sfs_ws_send_frame(fd, ws_opcode, pkt, len, false);
    }

    pthread_mutex_lock(&g_sfs_mu);
    p->in_flight--;
    if (p->in_flight == 0) {
        p->sending = false;
        pthread_cond_broadcast(&p->send_done_cv);
    }
    pthread_mutex_unlock(&g_sfs_mu);
    return rc;
}

static int send_packet_to_target(sfs_target t, const uint8_t *pkt, size_t len) {
    return send_frame_to_target(t, 0x02u, pkt, len);
}

static void broadcast_packet(const sfs_target *targets, size_t count,
                             uint8_t ctrl, int16_t action, const sfs_val *params) {
    if (count == 0) return;
    sfs_buf out;
    sfs_buf_init(&out);
    if (sfs_encode_packet(&out, ctrl, action, params) == 0) {
        for (size_t i = 0; i < count; i++) {
            (void)send_packet_to_target(targets[i], out.data, out.len);
        }
    }
    sfs_buf_free(&out);
}

static size_t collect_room_targets_locked(int32_t room_id, int exclude_slot,
                                          sfs_target *out, size_t max_out) {
    size_t n = 0;
    if (room_id < 0) return 0;
    for (int i = 0; i < SFS_MAX_PEERS && n < max_out; i++) {
        if (i == exclude_slot) continue;
        if (g_peers[i].active && g_peers[i].room_id == room_id) {
            out[n].slot = i;
            out[n].gen = g_peers[i].gen;
            n++;
        }
    }
    return n;
}

/* =========================================================================
 * Protocol action handlers
 * ========================================================================= */

static void leave_current_room(int slot, uint32_t gen, bool notify_self) {
    sfs_target targets[SFS_MAX_PEERS];
    size_t n_targets = 0;
    int32_t old_room = -1;
    int32_t uid = 0;

    pthread_mutex_lock(&g_sfs_mu);
    sfs_peer *p = &g_peers[slot];
    if (p->active && p->gen == gen && p->room_id >= 0) {
        old_room = p->room_id;
        uid = p->user_id;
        p->room_id = -1;
        n_targets = collect_room_targets_locked(old_room, slot, targets, SFS_MAX_PEERS);
        if (notify_self && n_targets < SFS_MAX_PEERS) {
            targets[n_targets].slot = slot;
            targets[n_targets].gen = gen;
            n_targets++;
        }
    }
    pthread_mutex_unlock(&g_sfs_mu);

    if (old_room >= 0 && n_targets > 0) {
        sfs_val *ev = sfs_val_new_object();
        sfs_obj_put(ev, "r", sfs_val_new_int(old_room));
        sfs_obj_put(ev, "u", sfs_val_new_int(uid));
        broadcast_packet(targets, n_targets, SFS_CTRL_SYSTEM, SFS_ACT_USER_EXIT_ROOM, ev);
        sfs_val_free(ev);
    }
}

static void do_join_room(int slot, uint32_t gen, int32_t req_room_id, const char *req_room_name) {
    /* Leave previous room first if currently in one */
    leave_current_room(slot, gen, false);

    sfs_target self_t = { slot, gen };
    sfs_target peers_t[SFS_MAX_PEERS];
    size_t n_peers = 0;
    sfs_val *join_reply = NULL;
    sfs_val *enter_ev = NULL;

    pthread_mutex_lock(&g_sfs_mu);
    sfs_peer *p = &g_peers[slot];
    if (p->active && p->gen == gen) {
        sfs_room *r = NULL;
        if (req_room_id > 0) {
            r = room_find_by_id_locked(req_room_id);
        }
        if (!r && req_room_name && req_room_name[0]) {
            r = room_find_by_name_locked(req_room_name);
            if (!r) r = room_create_locked(req_room_name, "default", 100);
        }
        if (!r) {
            r = room_find_by_name_locked("Hub_Common");
            if (!r) r = room_create_locked("Hub_Common", "default", 100);
        }

        if (r) {
            p->room_id = r->id;
            join_reply = sfs_val_new_object();
            sfs_obj_put(join_reply, "r", room_to_sfs_array_locked(r));

            sfs_val *ul = sfs_val_new_array();
            for (int i = 0; i < SFS_MAX_PEERS; i++) {
                if (g_peers[i].active && g_peers[i].room_id == r->id) {
                    sfs_arr_add(ul, user_to_sfs_array_locked(&g_peers[i]));
                }
            }
            sfs_obj_put(join_reply, "ul", ul);

            n_peers = collect_room_targets_locked(r->id, slot, peers_t, SFS_MAX_PEERS);
            if (n_peers > 0) {
                enter_ev = sfs_val_new_object();
                sfs_obj_put(enter_ev, "r", sfs_val_new_int(r->id));
                sfs_obj_put(enter_ev, "u", user_to_sfs_array_locked(p));
            }
        }
    }
    pthread_mutex_unlock(&g_sfs_mu);

    if (join_reply) {
        broadcast_packet(&self_t, 1, SFS_CTRL_SYSTEM, SFS_ACT_JOIN_ROOM, join_reply);
        sfs_val_free(join_reply);
    }
    if (enter_ev && n_peers > 0) {
        broadcast_packet(peers_t, n_peers, SFS_CTRL_SYSTEM, SFS_ACT_USER_ENTER_ROOM, enter_ev);
        sfs_val_free(enter_ev);
    }
}

static void handle_handshake(int slot, uint32_t gen) {
    char tok[64];
    snprintf(tok, sizeof(tok), "pt-%d-%u-%lld", slot, gen, (long long)sfs_now_ms());

    sfs_val *res = sfs_val_new_object();
    sfs_obj_put(res, "tk", sfs_val_new_utf8(tok));
    sfs_obj_put(res, "ct", sfs_val_new_int(1000000));
    sfs_obj_put(res, "ms", sfs_val_new_int(SFS_MAX_FRAME_LEN));

    sfs_target t = { slot, gen };
    broadcast_packet(&t, 1, SFS_CTRL_SYSTEM, SFS_ACT_HANDSHAKE, res);
    sfs_val_free(res);
}

static void handle_login(int slot, uint32_t gen, const sfs_val *params) {
    const char *zn = sfs_obj_get_str(params, "zn");
    const char *un = sfs_obj_get_str(params, "un");
    if (!zn || !zn[0]) zn = SFS_DEFAULT_ZONE;

    sfs_val *res = sfs_val_new_object();

    pthread_mutex_lock(&g_sfs_mu);
    sfs_peer *p = &g_peers[slot];
    if (p->active && p->gen == gen) {
        if (p->user_id == 0) p->user_id = g_next_user_id++;
        if (un && un[0]) {
            snprintf(p->username, sizeof(p->username), "%s", un);
        } else {
            snprintf(p->username, sizeof(p->username), "Guest_%d", p->user_id);
        }
        snprintf(p->zone, sizeof(p->zone), "%s", zn);
        p->privilege_id = 1;

        sfs_obj_put(res, "id", sfs_val_new_int(p->user_id));
        sfs_obj_put(res, "un", sfs_val_new_utf8(p->username));
        sfs_obj_put(res, "zn", sfs_val_new_utf8(p->zone));
        sfs_obj_put(res, "pi", sfs_val_new_short(p->privilege_id));
        sfs_obj_put(res, "rs", sfs_val_new_short(0));

        sfs_val *rl = sfs_val_new_array();
        for (int i = 0; i < SFS_MAX_ROOMS; i++) {
            if (g_rooms[i].active) {
                sfs_arr_add(rl, room_to_sfs_array_locked(&g_rooms[i]));
            }
        }
        sfs_obj_put(res, "rl", rl);
    }
    pthread_mutex_unlock(&g_sfs_mu);

    sfs_target t = { slot, gen };
    broadcast_packet(&t, 1, SFS_CTRL_SYSTEM, SFS_ACT_LOGIN, res);
    sfs_val_free(res);
}

static void handle_logout(int slot, uint32_t gen) {
    leave_current_room(slot, gen, false);
    char zn[64] = SFS_DEFAULT_ZONE;

    pthread_mutex_lock(&g_sfs_mu);
    sfs_peer *p = &g_peers[slot];
    if (p->active && p->gen == gen) {
        if (p->zone[0]) snprintf(zn, sizeof(zn), "%s", p->zone);
        peer_clear_vars_locked(p);
        p->user_id = 0;
        p->username[0] = '\0';
        p->zone[0] = '\0';
    }
    pthread_mutex_unlock(&g_sfs_mu);

    sfs_val *res = sfs_val_new_object();
    sfs_obj_put(res, "zn", sfs_val_new_utf8(zn));
    sfs_target t = { slot, gen };
    broadcast_packet(&t, 1, SFS_CTRL_SYSTEM, SFS_ACT_LOGOUT, res);
    sfs_val_free(res);
}

static void handle_set_user_vars(int slot, uint32_t gen, const sfs_val *params) {
    sfs_val *vl = sfs_obj_get(params, "vl");
    if (!vl || vl->type != SFS_TYPE_SFS_ARRAY) return;

    sfs_target targets[SFS_MAX_PEERS];
    size_t n_targets = 0;
    sfs_val *out_vl = sfs_val_new_array();
    int32_t uid = 0;

    pthread_mutex_lock(&g_sfs_mu);
    sfs_peer *p = &g_peers[slot];
    if (p->active && p->gen == gen) {
        uid = p->user_id;
        for (size_t i = 0; i < vl->u.arr.len; i++) {
            sfs_val *entry = sfs_arr_get(vl, i);
            if (!entry || entry->type != SFS_TYPE_SFS_ARRAY || entry->u.arr.len < 3) continue;
            sfs_val *vn = sfs_arr_get(entry, 0);
            sfs_val *vt = sfs_arr_get(entry, 1);
            sfs_val *vv = sfs_arr_get(entry, 2);
            sfs_val *vp = sfs_arr_get(entry, 3);
            if (!vn || vn->type != SFS_TYPE_UTF_STRING || !vt) continue;
            sfs_var_type vtype = (sfs_var_type)(vt->type == SFS_TYPE_BYTE ? vt->u.u8 : (uint8_t)vt->u.i32);
            bool is_priv = (vp && vp->type == SFS_TYPE_BOOL) ? vp->u.b : false;
            peer_set_var_locked(p, vn->u.str, vtype, vv, is_priv);
            sfs_arr_add(out_vl, sfs_val_clone(entry));
        }

        if (p->room_id >= 0) {
            n_targets = collect_room_targets_locked(p->room_id, -1, targets, SFS_MAX_PEERS);
        } else {
            targets[0].slot = slot;
            targets[0].gen = gen;
            n_targets = 1;
        }
    }
    pthread_mutex_unlock(&g_sfs_mu);

    if (n_targets > 0 && out_vl->u.arr.len > 0) {
        sfs_val *ev = sfs_val_new_object();
        sfs_obj_put(ev, "u", sfs_val_new_int(uid));
        sfs_obj_put(ev, "vl", out_vl);
        broadcast_packet(targets, n_targets, SFS_CTRL_SYSTEM, SFS_ACT_SET_USER_VARIABLES, ev);
        sfs_val_free(ev);
    } else {
        sfs_val_free(out_vl);
    }
}

static void handle_generic_message(int slot, uint32_t gen, const sfs_val *params) {
    int32_t mtype = sfs_obj_get_int(params, "t", SFS_MSG_PUBLIC);
    int32_t req_room = sfs_obj_get_int(params, "r", -1);

    sfs_target targets[SFS_MAX_PEERS];
    size_t n_targets = 0;
    int32_t uid = 0;
    int32_t room_id = -1;

    pthread_mutex_lock(&g_sfs_mu);
    sfs_peer *p = &g_peers[slot];
    if (p->active && p->gen == gen) {
        uid = p->user_id;
        room_id = (req_room >= 0) ? req_room : p->room_id;
        if (room_id >= 0) {
            n_targets = collect_room_targets_locked(room_id, -1, targets, SFS_MAX_PEERS);
        }
    }
    pthread_mutex_unlock(&g_sfs_mu);

    if (n_targets == 0 || room_id < 0) return;

    sfs_val *out = sfs_val_new_object();
    sfs_obj_put(out, "t", sfs_val_new_byte((uint8_t)mtype));
    sfs_obj_put(out, "r", sfs_val_new_int(room_id));
    sfs_obj_put(out, "u", sfs_val_new_int(uid));
    if (mtype == SFS_MSG_PUBLIC) {
        const char *msg = sfs_obj_get_str(params, "m");
        sfs_obj_put(out, "m", sfs_val_new_utf8(msg ? msg : ""));
    }
    sfs_val *xtra = sfs_obj_get(params, "p");
    if (xtra) {
        sfs_obj_put(out, "p", sfs_val_clone(xtra));
    }

    broadcast_packet(targets, n_targets, SFS_CTRL_SYSTEM, SFS_ACT_GENERIC_MESSAGE, out);
    sfs_val_free(out);
}

static void handle_extension_request(int slot, uint32_t gen, const sfs_val *params) {
    const char *cmd = sfs_obj_get_str(params, "c");
    sfs_val *ep = sfs_obj_get(params, "p");
    int32_t req_room = sfs_obj_get_int(params, "r", -1);
    if (!cmd || !cmd[0]) return;

    sfs_target self_t = { slot, gen };

    if (strcmp(cmd, "UC") == 0) {
        /* Update character data (char_look, char_name, char_abilities) */
        sfs_val *changed = sfs_val_new_array();
        sfs_target room_t[SFS_MAX_PEERS];
        size_t n_room = 0;
        int32_t uid = 0;

        pthread_mutex_lock(&g_sfs_mu);
        sfs_peer *p = &g_peers[slot];
        if (p->active && p->gen == gen) {
            uid = p->user_id;
            const char *look = sfs_obj_get_str(ep, "char_look");
            const char *cname = sfs_obj_get_str(ep, "char_name");
            sfs_val *abil = sfs_obj_get(ep, "char_abilities");
            if (look) {
                sfs_val *lv = sfs_val_new_utf8(look);
                peer_set_var_locked(p, "char_look", SFS_VAR_STRING, lv, false);
                sfs_val *va = sfs_val_new_array();
                sfs_arr_add(va, sfs_val_new_utf8("char_look"));
                sfs_arr_add(va, sfs_val_new_byte(SFS_VAR_STRING));
                sfs_arr_add(va, lv);
                sfs_arr_add(va, sfs_val_new_bool(false));
                sfs_arr_add(changed, va);
            }
            if (cname) {
                sfs_val *nv = sfs_val_new_utf8(cname);
                peer_set_var_locked(p, "char_name", SFS_VAR_STRING, nv, false);
                sfs_val *va = sfs_val_new_array();
                sfs_arr_add(va, sfs_val_new_utf8("char_name"));
                sfs_arr_add(va, sfs_val_new_byte(SFS_VAR_STRING));
                sfs_arr_add(va, nv);
                sfs_arr_add(va, sfs_val_new_bool(false));
                sfs_arr_add(changed, va);
            }
            if (abil) {
                peer_set_var_locked(p, "char_abilities", SFS_VAR_SFSARRAY, abil, false);
            }
            if (p->room_id >= 0) {
                n_room = collect_room_targets_locked(p->room_id, -1, room_t, SFS_MAX_PEERS);
            } else {
                room_t[0] = self_t;
                n_room = 1;
            }
        }
        pthread_mutex_unlock(&g_sfs_mu);

        if (changed->u.arr.len > 0 && n_room > 0) {
            sfs_val *uv = sfs_val_new_object();
            sfs_obj_put(uv, "u", sfs_val_new_int(uid));
            sfs_obj_put(uv, "vl", changed);
            broadcast_packet(room_t, n_room, SFS_CTRL_SYSTEM, SFS_ACT_SET_USER_VARIABLES, uv);
            sfs_val_free(uv);
        } else {
            sfs_val_free(changed);
        }

        sfs_val *res = sfs_val_new_object();
        sfs_obj_put(res, "c", sfs_val_new_utf8("UC"));
        sfs_obj_put(res, "p", sfs_val_new_object());
        broadcast_packet(&self_t, 1, SFS_CTRL_EXTENSION, SFS_ACT_CALL_EXTENSION, res);
        sfs_val_free(res);
        return;
    }

    if (strcmp(cmd, "GS") == 0) {
        int32_t total_players = 0, total_rooms = 0;
        pthread_mutex_lock(&g_sfs_mu);
        for (int i = 0; i < SFS_MAX_PEERS; i++) {
            if (g_peers[i].active) total_players++;
        }
        for (int i = 0; i < SFS_MAX_ROOMS; i++) {
            if (g_rooms[i].active) total_rooms++;
        }
        pthread_mutex_unlock(&g_sfs_mu);

        sfs_val *gp = sfs_val_new_object();
        sfs_obj_put(gp, "T_P", sfs_val_new_int(total_players));
        sfs_obj_put(gp, "T_R", sfs_val_new_int(total_rooms));
        sfs_obj_put(gp, "T_M", sfs_val_new_int(0));
        sfs_obj_put(gp, "MPS", sfs_val_new_int(0));

        sfs_val *res = sfs_val_new_object();
        sfs_obj_put(res, "c", sfs_val_new_utf8("GS"));
        sfs_obj_put(res, "p", gp);
        broadcast_packet(&self_t, 1, SFS_CTRL_EXTENSION, SFS_ACT_CALL_EXTENSION, res);
        sfs_val_free(res);
        return;
    }

    if (strcmp(cmd, "joinScene") == 0) {
        const char *island = sfs_obj_get_str(ep, "island");
        const char *scene = sfs_obj_get_str(ep, "scene");
        char rname[128];
        if (island && island[0] && scene && scene[0]) {
            snprintf(rname, sizeof(rname), "%s_%s", island, scene);
        } else if (island && island[0]) {
            snprintf(rname, sizeof(rname), "%s_Common", island);
        } else {
            snprintf(rname, sizeof(rname), "Hub_Common");
        }
        do_join_room(slot, gen, -1, rname);
        return;
    }

    if (strcmp(cmd, "F") == 0) {
        sfs_val *tp = sfs_val_new_object();
        sfs_obj_put(tp, "T", sfs_val_new_long(sfs_now_ms()));
        sfs_obj_put(tp, "F", sfs_val_new_int(100));

        sfs_val *res = sfs_val_new_object();
        sfs_obj_put(res, "c", sfs_val_new_utf8("T"));
        sfs_obj_put(res, "p", tp);
        if (req_room >= 0) sfs_obj_put(res, "r", sfs_val_new_int(req_room));
        broadcast_packet(&self_t, 1, SFS_CTRL_EXTENSION, SFS_ACT_CALL_EXTENSION, res);
        sfs_val_free(res);
        return;
    }

    if (strcmp(cmd, "U") == 0 || strcmp(cmd, "A") == 0) {
        sfs_target room_t[SFS_MAX_PEERS];
        size_t n_room = 0;
        int32_t room_id = -1;
        int32_t uid = 0;
        char uname[128] = "";

        pthread_mutex_lock(&g_sfs_mu);
        sfs_peer *p = &g_peers[slot];
        if (p->active && p->gen == gen) {
            uid = p->user_id;
            room_id = (req_room >= 0) ? req_room : p->room_id;
            snprintf(uname, sizeof(uname), "%s", p->username);
            if (room_id >= 0) {
                n_room = collect_room_targets_locked(room_id, -1, room_t, SFS_MAX_PEERS);
            }
        }
        pthread_mutex_unlock(&g_sfs_mu);

        if (n_room > 0) {
            int64_t now = sfs_now_ms();
            sfs_val *outp = NULL;
            if (strcmp(cmd, "U") == 0) {
                outp = sfs_val_new_object();
                sfs_obj_put(outp, "T", sfs_val_new_long(now));
                sfs_obj_put(outp, "F", sfs_val_new_bool(false));
                sfs_val *uobj = ep ? sfs_val_clone(ep) : sfs_val_new_object();
                sfs_obj_put(uobj, "R", sfs_val_new_long(now));
                char ukey[140];
                snprintf(ukey, sizeof(ukey), "U_%s", uname);
                sfs_obj_put(outp, ukey, uobj);
            } else {
                outp = ep ? sfs_val_clone(ep) : sfs_val_new_object();
                sfs_obj_put(outp, "T", sfs_val_new_long(now));
                sfs_obj_put(outp, "U_ID", sfs_val_new_int(uid));
            }
            sfs_val *res = sfs_val_new_object();
            sfs_obj_put(res, "c", sfs_val_new_utf8(cmd));
            sfs_obj_put(res, "p", outp);
            if (room_id >= 0) sfs_obj_put(res, "r", sfs_val_new_int(room_id));
            broadcast_packet(room_t, n_room, SFS_CTRL_EXTENSION, SFS_ACT_CALL_EXTENSION, res);
            sfs_val_free(res);
        }
        return;
    }

    /* Default: echo/acknowledge extension command back to sender */
    sfs_val *res = sfs_val_new_object();
    sfs_obj_put(res, "c", sfs_val_new_utf8(cmd));
    sfs_obj_put(res, "p", ep ? sfs_val_clone(ep) : sfs_val_new_object());
    if (req_room >= 0) sfs_obj_put(res, "r", sfs_val_new_int(req_room));
    broadcast_packet(&self_t, 1, SFS_CTRL_EXTENSION, SFS_ACT_CALL_EXTENSION, res);
    sfs_val_free(res);
}

static int dispatch_sfs_packet(int slot, uint32_t gen, const uint8_t *data, size_t len) {
    uint8_t ctrl = 0;
    int16_t action = 0;
    sfs_val *params = NULL;
    if (sfs_decode_packet(data, len, &ctrl, &action, &params) != 0) {
        return -1;
    }

    if (ctrl == SFS_CTRL_SYSTEM) {
        switch (action) {
            case SFS_ACT_HANDSHAKE:
                handle_handshake(slot, gen);
                break;
            case SFS_ACT_LOGIN:
                handle_login(slot, gen, params);
                break;
            case SFS_ACT_LOGOUT:
                handle_logout(slot, gen);
                break;
            case SFS_ACT_JOIN_ROOM: {
                int32_t rid = sfs_obj_get_int(params, "i", -1);
                const char *rname = sfs_obj_get_str(params, "n");
                do_join_room(slot, gen, rid, rname);
                break;
            }
            case SFS_ACT_LEAVE_ROOM:
                leave_current_room(slot, gen, true);
                break;
            case SFS_ACT_SET_USER_VARIABLES:
                handle_set_user_vars(slot, gen, params);
                break;
            case SFS_ACT_GENERIC_MESSAGE:
                handle_generic_message(slot, gen, params);
                break;
            case SFS_ACT_PING_PONG: {
                sfs_val *empty = sfs_val_new_object();
                sfs_target t = { slot, gen };
                broadcast_packet(&t, 1, SFS_CTRL_SYSTEM, SFS_ACT_PING_PONG, empty);
                sfs_val_free(empty);
                break;
            }
            default:
                break;
        }
    } else if (ctrl == SFS_CTRL_EXTENSION && action == SFS_ACT_CALL_EXTENSION) {
        handle_extension_request(slot, gen, params);
    }

    sfs_val_free(params);
    return 0;
}

/* =========================================================================
 * Peer slot lifecycle helpers (shared by standalone WS and sfs2x_session)
 * ========================================================================= */

static int peer_alloc_slot(int fd, sfs2x_send_fn send_cb, void *send_ud,
                           const char *client_ip, uint32_t *out_gen) {
    int slot = -1;
    uint32_t gen = 0;

    pthread_mutex_lock(&g_sfs_mu);
    sfs_init_locked();
    for (int i = 0; i < SFS_MAX_PEERS; i++) {
        if (!g_peers[i].active && g_peers[i].in_flight == 0) {
            slot = i;
            g_peers[i].gen++;
            gen = g_peers[i].gen;
            g_peers[i].active = true;
            g_peers[i].fd = fd;
            g_peers[i].send_cb = send_cb;
            g_peers[i].send_ud = send_ud;
            g_peers[i].user_id = 0;
            g_peers[i].username[0] = '\0';
            g_peers[i].zone[0] = '\0';
            snprintf(g_peers[i].client_ip, sizeof(g_peers[i].client_ip), "%s",
                     (client_ip && client_ip[0]) ? client_ip : "0.0.0.0");
            g_peers[i].privilege_id = 1;
            g_peers[i].room_id = -1;
            g_peers[i].var_count = 0;
            break;
        }
    }
    pthread_mutex_unlock(&g_sfs_mu);

    if (out_gen) *out_gen = gen;
    return slot;
}

static void peer_release_slot(int slot, uint32_t gen) {
    if (slot < 0 || slot >= SFS_MAX_PEERS) return;
    leave_current_room(slot, gen, false);

    pthread_mutex_lock(&g_sfs_mu);
    sfs_peer *p = &g_peers[slot];
    if (p->active && p->gen == gen) {
        peer_clear_vars_locked(p);
        p->active = false;
        p->fd = -1;
        p->send_cb = NULL;
        p->send_ud = NULL;
        p->room_id = -1;
        pthread_cond_broadcast(&p->send_done_cv);
        /* Wait for another thread's active send_cb/socket write to finish before returning;
         * skip waiting when invoked re-entrantly from inside send_cb on the same thread. */
        while (p->in_flight > 0 && !(p->sending && pthread_equal(p->send_owner, pthread_self()))) {
            pthread_cond_wait(&p->send_done_cv, &g_sfs_mu);
        }
    }
    pthread_mutex_unlock(&g_sfs_mu);
}

/* =========================================================================
 * Transport-agnostic session API
 * ========================================================================= */

struct sfs2x_session {
    int      slot;
    uint32_t gen;
};

sfs2x_session *sfs2x_session_create(const char *client_ip, sfs2x_send_fn send_cb, void *send_ud) {
    if (!send_cb) return NULL;
    sfs2x_session *sess = calloc(1, sizeof(*sess));
    if (!sess) return NULL;
    uint32_t gen = 0;
    int slot = peer_alloc_slot(-1, send_cb, send_ud, client_ip, &gen);
    if (slot < 0) {
        free(sess);
        return NULL;
    }
    sess->slot = slot;
    sess->gen = gen;
    return sess;
}

int sfs2x_session_on_binary(sfs2x_session *sess, const uint8_t *data, size_t len) {
    if (!sess || !data || len == 0 || len > SFS_MAX_FRAME_LEN) return -1;
    if (sess->slot < 0 || sess->slot >= SFS_MAX_PEERS) return -1;
    return dispatch_sfs_packet(sess->slot, sess->gen, data, len);
}

void sfs2x_session_destroy(sfs2x_session *sess) {
    if (!sess) return;
    peer_release_slot(sess->slot, sess->gen);
    free(sess);
}

void sfs2x_shutdown(void) {
    pthread_mutex_lock(&g_sfs_mu);
    if (g_sfs_inited) {
        for (int i = 0; i < SFS_MAX_PEERS; i++) {
            peer_clear_vars_locked(&g_peers[i]);
            g_peers[i].active = false;
            g_peers[i].sending = false;
            g_peers[i].in_flight = 0;
            g_peers[i].fd = -1;
            g_peers[i].send_cb = NULL;
            g_peers[i].send_ud = NULL;
            g_peers[i].room_id = -1;
            pthread_cond_destroy(&g_peers[i].send_done_cv);
        }
        for (int i = 0; i < SFS_MAX_ROOMS; i++) {
            if (g_rooms[i].active) {
                for (size_t j = 0; j < g_rooms[i].var_count; j++) {
                    sfs_val_free(g_rooms[i].vars[j].val);
                    g_rooms[i].vars[j].val = NULL;
                }
                g_rooms[i].var_count = 0;
                g_rooms[i].active = false;
            }
        }
        g_sfs_inited = false;
        g_next_user_id = 1;
        g_next_room_id = 1;
    }
    pthread_mutex_unlock(&g_sfs_mu);
}

/* =========================================================================
 * Public WebSocket server entry point
 * ========================================================================= */

int sfs2x_handle_ws(int fd, const char *sec_ws_key, const char *client_ip) {
    if (fd < 0 || !sec_ws_key || !sec_ws_key[0]) return -1;

    char accept_key[32];
    sfs_ws_accept_key(sec_ws_key, accept_key);

    char resp[256];
    int rlen = snprintf(resp, sizeof(resp),
                        "HTTP/1.1 101 Switching Protocols\r\n"
                        "Upgrade: websocket\r\n"
                        "Connection: Upgrade\r\n"
                        "Sec-WebSocket-Accept: %s\r\n"
                        "\r\n",
                        accept_key);
    if (rlen <= 0 || write_all(fd, (const uint8_t *)resp, (size_t)rlen) != 0) {
        return -1;
    }

    uint32_t gen = 0;
    int slot = peer_alloc_slot(fd, NULL, NULL, client_ip, &gen);
    if (slot < 0) {
        (void)sfs_ws_send_frame(fd, 0x08u, NULL, 0, false);
        return -1;
    }

    for (;;) {
        uint8_t opcode = 0;
        uint8_t *payload = NULL;
        size_t plen = 0;
        if (sfs_ws_recv_frame(fd, &opcode, &payload, &plen, SFS_MAX_FRAME_LEN) != 0) {
            break;
        }

        if (opcode == 0x08u) {
            /* WebSocket Close */
            sfs_target self_t = { slot, gen };
            (void)send_frame_to_target(self_t, 0x08u, payload, plen > 125 ? 125 : plen);
            free(payload);
            break;
        } else if (opcode == 0x09u) {
            /* WebSocket Ping -> Pong */
            sfs_target self_t = { slot, gen };
            (void)send_frame_to_target(self_t, 0x0Au, payload, plen > 125 ? 125 : plen);
        } else if (opcode == 0x02u && payload && plen > 0) {
            /* Binary SFS2X packet */
            (void)dispatch_sfs_packet(slot, gen, payload, plen);
        }

        free(payload);
    }

    peer_release_slot(slot, gen);
    return 0;
}
