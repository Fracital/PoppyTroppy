/*
 * poppytroppy-headless: Standalone C11 Poptropica HTML5 HTTP/1.1 +
 * RFC 6455 WebSocket + SmartFoxServer 2X (SFS2X) binary protocol client.
 *
 * Zero external libraries; standard C11 + POSIX sockets only.
 */

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

/* =========================================================================
 * 1. Dynamic Byte Buffer & Endianness Helpers
 * ========================================================================= */

typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
} ByteBuf;

static void bb_init(ByteBuf *b) {
    b->cap = 256;
    b->len = 0;
    b->data = malloc(b->cap);
    if (b->data) b->data[0] = 0;
}

static void bb_free(ByteBuf *b) {
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

static bool bb_reserve(ByteBuf *b, size_t extra) {
    if (b->len + extra + 1 <= b->cap) return true;
    size_t ncap = b->cap ? b->cap * 2 : 256;
    while (ncap < b->len + extra + 1) ncap *= 2;
    uint8_t *nd = realloc(b->data, ncap);
    if (!nd) return false;
    b->data = nd;
    b->cap = ncap;
    return true;
}

static bool bb_append(ByteBuf *b, const void *src, size_t n) {
    if (!bb_reserve(b, n)) return false;
    if (n > 0) memcpy(b->data + b->len, src, n);
    b->len += n;
    b->data[b->len] = 0;
    return true;
}

static bool bb_append_str(ByteBuf *b, const char *s) {
    return bb_append(b, s, strlen(s));
}

static bool bb_appendf(ByteBuf *b, const char *fmt, ...) {
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int need = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (need < 0) {
        va_end(ap2);
        return false;
    }
    if (!bb_reserve(b, (size_t)need)) {
        va_end(ap2);
        return false;
    }
    vsnprintf((char *)b->data + b->len, (size_t)need + 1, fmt, ap2);
    b->len += (size_t)need;
    va_end(ap2);
    return true;
}

static bool bb_put_u8(ByteBuf *b, uint8_t v) {
    return bb_append(b, &v, 1);
}

static bool bb_put_u16_be(ByteBuf *b, uint16_t v) {
    uint8_t tmp[2] = { (uint8_t)(v >> 8), (uint8_t)(v & 0xFF) };
    return bb_append(b, tmp, 2);
}

static bool bb_put_u32_be(ByteBuf *b, uint32_t v) {
    uint8_t tmp[4] = {
        (uint8_t)((v >> 24) & 0xFF),
        (uint8_t)((v >> 16) & 0xFF),
        (uint8_t)((v >> 8) & 0xFF),
        (uint8_t)(v & 0xFF)
    };
    return bb_append(b, tmp, 4);
}

static bool bb_put_u64_be(ByteBuf *b, uint64_t v) {
    uint8_t tmp[8] = {
        (uint8_t)((v >> 56) & 0xFF),
        (uint8_t)((v >> 48) & 0xFF),
        (uint8_t)((v >> 40) & 0xFF),
        (uint8_t)((v >> 32) & 0xFF),
        (uint8_t)((v >> 24) & 0xFF),
        (uint8_t)((v >> 16) & 0xFF),
        (uint8_t)((v >> 8) & 0xFF),
        (uint8_t)(v & 0xFF)
    };
    return bb_append(b, tmp, 8);
}

static bool bb_put_utf(ByteBuf *b, const char *s) {
    size_t n = s ? strlen(s) : 0;
    if (n > 65535) n = 65535;
    if (!bb_put_u16_be(b, (uint16_t)n)) return false;
    return n > 0 ? bb_append(b, s, n) : true;
}

typedef struct {
    const uint8_t *data;
    size_t len;
    size_t pos;
} ByteReader;

static bool br_u8(ByteReader *r, uint8_t *out) {
    if (r->pos + 1 > r->len) return false;
    *out = r->data[r->pos++];
    return true;
}

static bool br_u16_be(ByteReader *r, uint16_t *out) {
    if (r->pos + 2 > r->len) return false;
    *out = (uint16_t)(((uint16_t)r->data[r->pos] << 8) | r->data[r->pos + 1]);
    r->pos += 2;
    return true;
}

static bool br_u32_be(ByteReader *r, uint32_t *out) {
    if (r->pos + 4 > r->len) return false;
    *out = ((uint32_t)r->data[r->pos] << 24) |
           ((uint32_t)r->data[r->pos + 1] << 16) |
           ((uint32_t)r->data[r->pos + 2] << 8) |
           ((uint32_t)r->data[r->pos + 3]);
    r->pos += 4;
    return true;
}

static bool br_u64_be(ByteReader *r, uint64_t *out) {
    if (r->pos + 8 > r->len) return false;
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) {
        v = (v << 8) | r->data[r->pos + (size_t)i];
    }
    r->pos += 8;
    *out = v;
    return true;
}

static char *br_utf(ByteReader *r) {
    uint16_t n = 0;
    if (!br_u16_be(r, &n)) return NULL;
    if (r->pos + n > r->len) return NULL;
    char *s = malloc((size_t)n + 1);
    if (!s) return NULL;
    if (n > 0) memcpy(s, r->data + r->pos, n);
    s[n] = '\0';
    r->pos += n;
    return s;
}

/* =========================================================================
 * 2. URL Encoding/Decoding, Form Parsing & Simple JSON Field Extraction
 * ========================================================================= */

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void bb_append_urlenc(ByteBuf *b, const char *s) {
    static const char hex[] = "0123456789ABCDEF";
    if (!s) return;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (isalnum(*p) || *p == '-' || *p == '_' || *p == '.' || *p == '~') {
            bb_put_u8(b, *p);
        } else {
            char enc[3] = { '%', hex[*p >> 4], hex[*p & 0x0F] };
            bb_append(b, enc, 3);
        }
    }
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

/* Extract URL-decoded value for key from application/x-www-form-urlencoded body. */
static char *form_get_param(const char *body, const char *key) {
    if (!body || !key) return NULL;
    size_t klen = strlen(key);
    const char *p = body;
    while (*p) {
        const char *amp = strchr(p, '&');
        size_t seg_len = amp ? (size_t)(amp - p) : strlen(p);
        const char *eq = memchr(p, '=', seg_len);
        if (eq) {
            size_t pklen = (size_t)(eq - p);
            if (pklen == klen && memcmp(p, key, klen) == 0) {
                return url_decode(eq + 1, seg_len - pklen - 1);
            }
        }
        if (!amp) break;
        p = amp + 1;
    }
    return NULL;
}

/* Locate a JSON field value after `"key":` (simple non-nested or top-level match). */
static const char *json_find_value(const char *json, const char *key) {
    if (!json || !key) return NULL;
    char pat[128];
    int n = snprintf(pat, sizeof(pat), "\"%s\"", key);
    if (n <= 0 || (size_t)n >= sizeof(pat)) return NULL;
    const char *p = json;
    while ((p = strstr(p, pat)) != NULL) {
        p += n;
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
        if (*p == ':') {
            p++;
            while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
            return p;
        }
    }
    return NULL;
}

static bool json_get_str(const char *json, const char *key, char *out, size_t out_sz) {
    const char *v = json_find_value(json, key);
    if (!v || *v != '"') return false;
    v++;
    size_t j = 0;
    while (*v && *v != '"' && j + 1 < out_sz) {
        if (*v == '\\' && v[1]) {
            v++;
            switch (*v) {
                case 'n': out[j++] = '\n'; break;
                case 'r': out[j++] = '\r'; break;
                case 't': out[j++] = '\t'; break;
                default:  out[j++] = *v; break;
            }
        } else {
            out[j++] = *v;
        }
        v++;
    }
    out[j] = '\0';
    return true;
}

static bool json_get_i64(const char *json, const char *key, int64_t *out) {
    const char *v = json_find_value(json, key);
    if (!v) return false;
    if (*v == '"') v++;
    if (!isdigit((unsigned char)*v) && *v != '-') return false;
    *out = strtoll(v, NULL, 10);
    return true;
}

/* =========================================================================
 * 3. SHA-1 (RFC 3174) & Base64 (RFC 4648) for RFC 6455 Handshake Verification
 * ========================================================================= */

typedef struct {
    uint32_t state[5];
    uint64_t bits;
    uint8_t buf[64];
    size_t idx;
} Sha1Ctx;

static uint32_t sha1_rol(uint32_t v, unsigned int n) {
    return (v << n) | (v >> (32 - n));
}

static void sha1_transform(Sha1Ctx *ctx, const uint8_t block[64]) {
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
    uint32_t a = ctx->state[0];
    uint32_t b = ctx->state[1];
    uint32_t c = ctx->state[2];
    uint32_t d = ctx->state[3];
    uint32_t e = ctx->state[4];

    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) {
            f = (b & c) | ((~b) & d);
            k = 0x5A827999U;
        } else if (i < 40) {
            f = b ^ c ^ d;
            k = 0x6ED9EBA1U;
        } else if (i < 60) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8F1BBCDCU;
        } else {
            f = b ^ c ^ d;
            k = 0xCA62C1D6U;
        }
        uint32_t temp = sha1_rol(a, 5) + f + e + k + w[i];
        e = d;
        d = c;
        c = sha1_rol(b, 30);
        b = a;
        a = temp;
    }
    ctx->state[0] += a;
    ctx->state[1] += b;
    ctx->state[2] += c;
    ctx->state[3] += d;
    ctx->state[4] += e;
}

static void sha1_init(Sha1Ctx *ctx) {
    ctx->state[0] = 0x67452301U;
    ctx->state[1] = 0xEFCDAB89U;
    ctx->state[2] = 0x98BADCFEU;
    ctx->state[3] = 0x10325476U;
    ctx->state[4] = 0xC3D2E1F0U;
    ctx->bits = 0;
    ctx->idx = 0;
}

static void sha1_update(Sha1Ctx *ctx, const uint8_t *data, size_t len) {
    for (size_t i = 0; i < len; i++) {
        ctx->buf[ctx->idx++] = data[i];
        ctx->bits += 8;
        if (ctx->idx == 64) {
            sha1_transform(ctx, ctx->buf);
            ctx->idx = 0;
        }
    }
}

static void sha1_final(Sha1Ctx *ctx, uint8_t digest[20]) {
    uint64_t total_bits = ctx->bits;
    ctx->buf[ctx->idx++] = 0x80;
    if (ctx->idx > 56) {
        while (ctx->idx < 64) ctx->buf[ctx->idx++] = 0;
        sha1_transform(ctx, ctx->buf);
        ctx->idx = 0;
    }
    while (ctx->idx < 56) ctx->buf[ctx->idx++] = 0;
    for (int i = 7; i >= 0; i--) {
        ctx->buf[ctx->idx++] = (uint8_t)((total_bits >> (i * 8)) & 0xFF);
    }
    sha1_transform(ctx, ctx->buf);
    for (int i = 0; i < 5; i++) {
        digest[i * 4]     = (uint8_t)((ctx->state[i] >> 24) & 0xFF);
        digest[i * 4 + 1] = (uint8_t)((ctx->state[i] >> 16) & 0xFF);
        digest[i * 4 + 2] = (uint8_t)((ctx->state[i] >> 8) & 0xFF);
        digest[i * 4 + 3] = (uint8_t)(ctx->state[i] & 0xFF);
    }
}

static size_t base64_encode(const uint8_t *in, size_t len, char *out) {
    static const char tbl[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t j = 0;
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = ((uint32_t)in[i]) << 16;
        if (i + 1 < len) v |= ((uint32_t)in[i + 1]) << 8;
        if (i + 2 < len) v |= (uint32_t)in[i + 2];
        out[j++] = tbl[(v >> 18) & 0x3F];
        out[j++] = tbl[(v >> 12) & 0x3F];
        out[j++] = (i + 1 < len) ? tbl[(v >> 6) & 0x3F] : '=';
        out[j++] = (i + 2 < len) ? tbl[v & 0x3F] : '=';
    }
    out[j] = '\0';
    return j;
}

/* =========================================================================
 * 4. TCP Socket Helpers & HTTP/1.1 Client
 * ========================================================================= */

static int tcp_connect(const char *host, int port) {
    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%d", port);

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    struct addrinfo *res = NULL;
    int gai = getaddrinfo(host, port_str, &hints, &res);
    if (gai != 0) {
        fprintf(stderr, "[net] getaddrinfo(%s:%d): %s\n", host, port, gai_strerror(gai));
        return -1;
    }

    int fd = -1;
    for (struct addrinfo *rp = res; rp != NULL; rp = rp->ai_next) {
        fd = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
        if (fd < 0) continue;
        struct timeval tv = { .tv_sec = 10, .tv_usec = 0 };
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        if (connect(fd, rp->ai_addr, rp->ai_addrlen) == 0) {
            break;
        }
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0) {
        fprintf(stderr, "[net] connect(%s:%d) failed: %s\n", host, port, strerror(errno));
    }
    return fd;
}

static bool send_all(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t off = 0;
    while (off < len) {
        ssize_t n = send(fd, p + off, len - off, MSG_NOSIGNAL);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return false;
        }
        off += (size_t)n;
    }
    return true;
}

static bool recv_exact(int fd, uint8_t *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = recv(fd, buf + off, len - off, 0);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return false;
        }
        off += (size_t)n;
    }
    return true;
}

typedef struct {
    int status_code;
    ByteBuf headers;
    ByteBuf body;
} HttpResponse;

static void http_resp_init(HttpResponse *r) {
    r->status_code = 0;
    bb_init(&r->headers);
    bb_init(&r->body);
}

static void http_resp_free(HttpResponse *r) {
    bb_free(&r->headers);
    bb_free(&r->body);
    r->status_code = 0;
}

static bool http_decode_chunked(const uint8_t *in, size_t in_len, ByteBuf *out) {
    size_t pos = 0;
    while (pos < in_len) {
        const uint8_t *crlf = NULL;
        for (size_t i = pos; i + 1 < in_len; i++) {
            if (in[i] == '\r' && in[i + 1] == '\n') {
                crlf = in + i;
                break;
            }
        }
        if (!crlf) return false;
        size_t chunk_sz = (size_t)strtoull((const char *)(in + pos), NULL, 16);
        pos = (size_t)(crlf - in) + 2;
        if (chunk_sz == 0) return true;
        if (pos + chunk_sz > in_len) return false;
        if (!bb_append(out, in + pos, chunk_sz)) return false;
        pos += chunk_sz;
        if (pos + 2 <= in_len && in[pos] == '\r' && in[pos + 1] == '\n') pos += 2;
    }
    return true;
}

static bool http_request(const char *host, int port, const char *method,
                         const char *path, const char *body, HttpResponse *resp) {
    int fd = tcp_connect(host, port);
    if (fd < 0) return false;

    size_t body_len = body ? strlen(body) : 0;
    ByteBuf req;
    bb_init(&req);
    bb_appendf(&req,
               "%s %s HTTP/1.1\r\n"
               "Host: %s:%d\r\n"
               "User-Agent: Poppytroppy-C-Headless/1.0\r\n"
               "Accept: */*\r\n"
               "Connection: close\r\n",
               method, path, host, port);
    if (strcmp(method, "POST") == 0) {
        bb_appendf(&req,
                   "Content-Type: application/x-www-form-urlencoded\r\n"
                   "Content-Length: %zu\r\n",
                   body_len);
    }
    bb_append_str(&req, "\r\n");
    if (body_len > 0) bb_append(&req, body, body_len);

    bool ok = send_all(fd, req.data, req.len);
    bb_free(&req);
    if (!ok) {
        close(fd);
        return false;
    }

    ByteBuf raw;
    bb_init(&raw);
    uint8_t tmp[4096];
    for (;;) {
        ssize_t n = recv(fd, tmp, sizeof(tmp), 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) break;
        if (!bb_append(&raw, tmp, (size_t)n)) {
            bb_free(&raw);
            close(fd);
            return false;
        }
    }
    close(fd);

    const char *eoh = strstr((const char *)raw.data, "\r\n\r\n");
    if (!eoh) {
        bb_free(&raw);
        return false;
    }
    size_t hdr_len = (size_t)(eoh - (const char *)raw.data);
    bb_append(&resp->headers, raw.data, hdr_len);

    /* Parse status line: HTTP/1.x <code> ... */
    const char *sp = strchr((const char *)resp->headers.data, ' ');
    if (sp) resp->status_code = atoi(sp + 1);

    bool is_chunked = false;
    const char *line = (const char *)resp->headers.data;
    while (line && *line) {
        if (strncasecmp(line, "Transfer-Encoding:", 18) == 0) {
            const char *eol = strstr(line, "\r\n");
            size_t llen = eol ? (size_t)(eol - line) : strlen(line);
            for (size_t i = 18; i + 7 <= llen; i++) {
                if (strncasecmp(line + i, "chunked", 7) == 0) {
                    is_chunked = true;
                    break;
                }
            }
        }
        const char *next = strstr(line, "\r\n");
        line = next ? next + 2 : NULL;
    }

    size_t body_off = hdr_len + 4;
    size_t raw_body_len = raw.len > body_off ? raw.len - body_off : 0;
    if (is_chunked) {
        http_decode_chunked(raw.data + body_off, raw_body_len, &resp->body);
    } else if (raw_body_len > 0) {
        bb_append(&resp->body, raw.data + body_off, raw_body_len);
    }

    bb_free(&raw);
    return resp->status_code > 0;
}

/* =========================================================================
 * 5. RFC 6455 WebSocket Client
 * ========================================================================= */

static int ws_connect(const char *host, int port, const char *path) {
    int fd = tcp_connect(host, port);
    if (fd < 0) return -1;

    uint8_t nonce[16];
    for (int i = 0; i < 16; i++) {
        nonce[i] = (uint8_t)(rand() & 0xFF);
    }
    char ws_key[32];
    base64_encode(nonce, sizeof(nonce), ws_key);

    /* Compute expected Sec-WebSocket-Accept */
    const char *guid = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    char concat[128];
    snprintf(concat, sizeof(concat), "%s%s", ws_key, guid);
    Sha1Ctx sha;
    uint8_t digest[20];
    sha1_init(&sha);
    sha1_update(&sha, (const uint8_t *)concat, strlen(concat));
    sha1_final(&sha, digest);
    char expected_accept[32];
    base64_encode(digest, sizeof(digest), expected_accept);

    ByteBuf req;
    bb_init(&req);
    bb_appendf(&req,
               "GET %s HTTP/1.1\r\n"
               "Host: %s:%d\r\n"
               "Upgrade: websocket\r\n"
               "Connection: Upgrade\r\n"
               "Sec-WebSocket-Key: %s\r\n"
               "Sec-WebSocket-Version: 13\r\n"
               "\r\n",
               path, host, port, ws_key);

    bool sent = send_all(fd, req.data, req.len);
    bb_free(&req);
    if (!sent) {
        close(fd);
        return -1;
    }

    /* Read HTTP upgrade response byte-by-byte until \r\n\r\n so we don't consume WS frames */
    ByteBuf hdr;
    bb_init(&hdr);
    uint8_t ch;
    bool got_eoh = false;
    while (hdr.len < 8192) {
        if (!recv_exact(fd, &ch, 1)) break;
        bb_put_u8(&hdr, ch);
        if (hdr.len >= 4 &&
            hdr.data[hdr.len - 4] == '\r' &&
            hdr.data[hdr.len - 3] == '\n' &&
            hdr.data[hdr.len - 2] == '\r' &&
            hdr.data[hdr.len - 1] == '\n') {
            got_eoh = true;
            break;
        }
    }

    if (!got_eoh) {
        fprintf(stderr, "[ws] incomplete HTTP upgrade response\n");
        bb_free(&hdr);
        close(fd);
        return -1;
    }

    int status = 0;
    const char *sp = strchr((const char *)hdr.data, ' ');
    if (sp) status = atoi(sp + 1);
    if (status != 101) {
        fprintf(stderr, "[ws] expected 101 Switching Protocols, got HTTP %d\n", status);
        fprintf(stderr, "[ws] headers:\n%s\n", (const char *)hdr.data);
        bb_free(&hdr);
        close(fd);
        return -1;
    }

    /* Verify Sec-WebSocket-Accept header */
    bool accept_ok = false;
    const char *line = (const char *)hdr.data;
    while (line && *line) {
        if (strncasecmp(line, "Sec-WebSocket-Accept:", 21) == 0) {
            const char *v = line + 21;
            while (*v == ' ' || *v == '\t') v++;
            const char *eol = strstr(v, "\r\n");
            size_t vlen = eol ? (size_t)(eol - v) : strlen(v);
            while (vlen > 0 && (v[vlen - 1] == ' ' || v[vlen - 1] == '\t')) vlen--;
            if (vlen == strlen(expected_accept) && memcmp(v, expected_accept, vlen) == 0) {
                accept_ok = true;
            }
            break;
        }
        const char *next = strstr(line, "\r\n");
        line = next ? next + 2 : NULL;
    }

    bb_free(&hdr);
    if (!accept_ok) {
        fprintf(stderr, "[ws] Sec-WebSocket-Accept verification failed (expected %s)\n",
                expected_accept);
        close(fd);
        return -1;
    }

    printf("[WS]   101 Switching Protocols verified (Sec-WebSocket-Accept=%s)\n", expected_accept);
    return fd;
}

static bool ws_send_frame(int fd, uint8_t opcode, const uint8_t *payload, size_t len) {
    ByteBuf frame;
    bb_init(&frame);

    /* FIN=1, RSV=0, opcode */
    bb_put_u8(&frame, (uint8_t)(0x80U | (opcode & 0x0FU)));

    /* MASK=1 (required for RFC 6455 client-to-server frames) + payload length */
    if (len < 126) {
        bb_put_u8(&frame, (uint8_t)(0x80U | len));
    } else if (len <= 65535) {
        bb_put_u8(&frame, (uint8_t)(0x80U | 126U));
        bb_put_u16_be(&frame, (uint16_t)len);
    } else {
        bb_put_u8(&frame, (uint8_t)(0x80U | 127U));
        bb_put_u64_be(&frame, (uint64_t)len);
    }

    uint8_t mask[4];
    for (int i = 0; i < 4; i++) mask[i] = (uint8_t)(rand() & 0xFF);
    bb_append(&frame, mask, 4);

    if (len > 0) {
        bb_reserve(&frame, len);
        for (size_t i = 0; i < len; i++) {
            frame.data[frame.len++] = (uint8_t)(payload[i] ^ mask[i & 3]);
        }
        frame.data[frame.len] = 0;
    }

    bool ok = send_all(fd, frame.data, frame.len);
    bb_free(&frame);
    return ok;
}

static bool ws_recv_frame(int fd, uint8_t *opcode_out, ByteBuf *payload_out) {
    payload_out->len = 0;
    if (payload_out->data) payload_out->data[0] = 0;
    uint8_t first_op = 0;
    bool have_first = false;

    for (;;) {
        uint8_t hdr[2];
        if (!recv_exact(fd, hdr, 2)) return false;

        bool fin = (hdr[0] & 0x80U) != 0;
        uint8_t op = (uint8_t)(hdr[0] & 0x0FU);
        bool masked = (hdr[1] & 0x80U) != 0;
        uint64_t plen = (uint64_t)(hdr[1] & 0x7FU);

        if (plen == 126) {
            uint8_t ext[2];
            if (!recv_exact(fd, ext, 2)) return false;
            plen = ((uint64_t)ext[0] << 8) | ext[1];
        } else if (plen == 127) {
            uint8_t ext[8];
            if (!recv_exact(fd, ext, 8)) return false;
            plen = 0;
            for (int i = 0; i < 8; i++) plen = (plen << 8) | ext[i];
        }

        uint8_t mask[4] = {0, 0, 0, 0};
        if (masked && !recv_exact(fd, mask, 4)) return false;

        if (plen > 16U * 1024U * 1024U) {
            fprintf(stderr, "[ws] frame too large: %llu bytes\n", (unsigned long long)plen);
            return false;
        }

        uint8_t *buf = plen > 0 ? malloc((size_t)plen) : NULL;
        if (plen > 0 && (!buf || !recv_exact(fd, buf, (size_t)plen))) {
            free(buf);
            return false;
        }
        if (masked) {
            for (size_t i = 0; i < (size_t)plen; i++) {
                buf[i] = (uint8_t)(buf[i] ^ mask[i & 3]);
            }
        }

        /* Handle control frames inline */
        if (op == 0x09) { /* Ping -> Pong */
            ws_send_frame(fd, 0x0A, buf, (size_t)plen);
            free(buf);
            continue;
        }
        if (op == 0x0A) { /* Pong */
            free(buf);
            continue;
        }
        if (op == 0x08) { /* Close */
            free(buf);
            *opcode_out = 0x08;
            return false;
        }

        if (!have_first) {
            first_op = op;
            have_first = true;
        }
        if (plen > 0) {
            bb_append(payload_out, buf, (size_t)plen);
            free(buf);
        }
        if (fin) {
            *opcode_out = first_op;
            return true;
        }
    }
}

/* =========================================================================
 * 6. SFS2X Binary Protocol Codec (SFSDataType 0..20)
 * ========================================================================= */

typedef enum {
    SFS_NULL             = 0,
    SFS_BOOL             = 1,
    SFS_BYTE             = 2,
    SFS_SHORT            = 3,
    SFS_INT              = 4,
    SFS_LONG             = 5,
    SFS_FLOAT            = 6,
    SFS_DOUBLE           = 7,
    SFS_UTF_STRING       = 8,
    SFS_BOOL_ARRAY       = 9,
    SFS_BYTE_ARRAY       = 10,
    SFS_SHORT_ARRAY      = 11,
    SFS_INT_ARRAY        = 12,
    SFS_LONG_ARRAY       = 13,
    SFS_FLOAT_ARRAY      = 14,
    SFS_DOUBLE_ARRAY     = 15,
    SFS_UTF_STRING_ARRAY = 16,
    SFS_ARRAY            = 17,
    SFS_OBJECT           = 18,
    SFS_CLASS            = 19,
    SFS_TEXT             = 20
} SfsDataType;

typedef struct SfsVal SfsVal;

typedef struct {
    char *key;
    SfsVal *val;
} SfsEntry;

struct SfsVal {
    SfsDataType type;
    union {
        bool b;
        int8_t i8;
        int16_t i16;
        int32_t i32;
        int64_t i64;
        float f32;
        double f64;
        char *str;
        struct {
            uint8_t *bytes;
            size_t len;
        } raw;
        struct {
            SfsVal **items;
            size_t len;
            size_t cap;
        } arr;
        struct {
            SfsEntry *entries;
            size_t len;
            size_t cap;
        } obj;
    } u;
};

static SfsVal *sfs_val_new(SfsDataType type) {
    SfsVal *v = calloc(1, sizeof(SfsVal));
    if (v) v->type = type;
    return v;
}

static void sfs_val_free(SfsVal *v) {
    if (!v) return;
    switch (v->type) {
        case SFS_UTF_STRING:
        case SFS_TEXT:
            free(v->u.str);
            break;
        case SFS_BOOL_ARRAY:
        case SFS_BYTE_ARRAY:
        case SFS_SHORT_ARRAY:
        case SFS_INT_ARRAY:
        case SFS_LONG_ARRAY:
        case SFS_FLOAT_ARRAY:
        case SFS_DOUBLE_ARRAY:
            free(v->u.raw.bytes);
            break;
        case SFS_UTF_STRING_ARRAY:
        case SFS_ARRAY:
            for (size_t i = 0; i < v->u.arr.len; i++) {
                sfs_val_free(v->u.arr.items[i]);
            }
            free(v->u.arr.items);
            break;
        case SFS_OBJECT:
        case SFS_CLASS:
            for (size_t i = 0; i < v->u.obj.len; i++) {
                free(v->u.obj.entries[i].key);
                sfs_val_free(v->u.obj.entries[i].val);
            }
            free(v->u.obj.entries);
            break;
        default:
            break;
    }
    free(v);
}

static SfsVal *sfs_null(void) { return sfs_val_new(SFS_NULL); }
static SfsVal *sfs_bool(bool x) { SfsVal *v = sfs_val_new(SFS_BOOL); if (v) v->u.b = x; return v; }
static SfsVal *sfs_byte(int8_t x) { SfsVal *v = sfs_val_new(SFS_BYTE); if (v) v->u.i8 = x; return v; }
static SfsVal *sfs_short(int16_t x) { SfsVal *v = sfs_val_new(SFS_SHORT); if (v) v->u.i16 = x; return v; }
static SfsVal *sfs_int(int32_t x) { SfsVal *v = sfs_val_new(SFS_INT); if (v) v->u.i32 = x; return v; }
static SfsVal *sfs_str(const char *s) {
    SfsVal *v = sfs_val_new(SFS_UTF_STRING);
    if (v) v->u.str = strdup(s ? s : "");
    return v;
}
static SfsVal *sfs_obj_new(void) { return sfs_val_new(SFS_OBJECT); }
static SfsVal *sfs_arr_new(void) { return sfs_val_new(SFS_ARRAY); }

static bool sfs_obj_put(SfsVal *obj, const char *key, SfsVal *val) {
    if (!obj || obj->type != SFS_OBJECT || !key || !val) return false;
    if (obj->u.obj.len == obj->u.obj.cap) {
        size_t ncap = obj->u.obj.cap ? obj->u.obj.cap * 2 : 8;
        SfsEntry *ne = realloc(obj->u.obj.entries, ncap * sizeof(SfsEntry));
        if (!ne) return false;
        obj->u.obj.entries = ne;
        obj->u.obj.cap = ncap;
    }
    obj->u.obj.entries[obj->u.obj.len].key = strdup(key);
    obj->u.obj.entries[obj->u.obj.len].val = val;
    obj->u.obj.len++;
    return true;
}

static bool sfs_arr_add(SfsVal *arr, SfsVal *val) {
    if (!arr || (arr->type != SFS_ARRAY && arr->type != SFS_UTF_STRING_ARRAY) || !val) return false;
    if (arr->u.arr.len == arr->u.arr.cap) {
        size_t ncap = arr->u.arr.cap ? arr->u.arr.cap * 2 : 8;
        SfsVal **ni = realloc(arr->u.arr.items, ncap * sizeof(SfsVal *));
        if (!ni) return false;
        arr->u.arr.items = ni;
        arr->u.arr.cap = ncap;
    }
    arr->u.arr.items[arr->u.arr.len++] = val;
    return true;
}

static const SfsVal *sfs_obj_get(const SfsVal *obj, const char *key) {
    if (!obj || obj->type != SFS_OBJECT || !key) return NULL;
    for (size_t i = 0; i < obj->u.obj.len; i++) {
        if (strcmp(obj->u.obj.entries[i].key, key) == 0) {
            return obj->u.obj.entries[i].val;
        }
    }
    return NULL;
}

static bool sfs_val_as_i64(const SfsVal *v, int64_t *out) {
    if (!v) return false;
    switch (v->type) {
        case SFS_BYTE:  *out = v->u.i8;  return true;
        case SFS_SHORT: *out = v->u.i16; return true;
        case SFS_INT:   *out = v->u.i32; return true;
        case SFS_LONG:  *out = v->u.i64; return true;
        default: return false;
    }
}

static const char *sfs_val_as_str(const SfsVal *v) {
    if (!v) return NULL;
    if (v->type == SFS_UTF_STRING || v->type == SFS_TEXT) return v->u.str;
    return NULL;
}

static bool sfs_encode_val(ByteBuf *b, const SfsVal *v) {
    if (!v) return bb_put_u8(b, (uint8_t)SFS_NULL);
    if (!bb_put_u8(b, (uint8_t)v->type)) return false;
    switch (v->type) {
        case SFS_NULL:
            return true;
        case SFS_BOOL:
            return bb_put_u8(b, v->u.b ? 1 : 0);
        case SFS_BYTE:
            return bb_put_u8(b, (uint8_t)v->u.i8);
        case SFS_SHORT:
            return bb_put_u16_be(b, (uint16_t)v->u.i16);
        case SFS_INT:
            return bb_put_u32_be(b, (uint32_t)v->u.i32);
        case SFS_LONG:
            return bb_put_u64_be(b, (uint64_t)v->u.i64);
        case SFS_FLOAT: {
            uint32_t bits = 0;
            memcpy(&bits, &v->u.f32, 4);
            return bb_put_u32_be(b, bits);
        }
        case SFS_DOUBLE: {
            uint64_t bits = 0;
            memcpy(&bits, &v->u.f64, 8);
            return bb_put_u64_be(b, bits);
        }
        case SFS_UTF_STRING:
            return bb_put_utf(b, v->u.str);
        case SFS_TEXT: {
            size_t n = v->u.str ? strlen(v->u.str) : 0;
            if (!bb_put_u32_be(b, (uint32_t)n)) return false;
            return n > 0 ? bb_append(b, v->u.str, n) : true;
        }
        case SFS_BYTE_ARRAY:
            if (!bb_put_u32_be(b, (uint32_t)v->u.raw.len)) return false;
            return v->u.raw.len > 0 ? bb_append(b, v->u.raw.bytes, v->u.raw.len) : true;
        case SFS_ARRAY:
            if (!bb_put_u16_be(b, (uint16_t)v->u.arr.len)) return false;
            for (size_t i = 0; i < v->u.arr.len; i++) {
                if (!sfs_encode_val(b, v->u.arr.items[i])) return false;
            }
            return true;
        case SFS_OBJECT:
            if (!bb_put_u16_be(b, (uint16_t)v->u.obj.len)) return false;
            for (size_t i = 0; i < v->u.obj.len; i++) {
                if (!bb_put_utf(b, v->u.obj.entries[i].key)) return false;
                if (!sfs_encode_val(b, v->u.obj.entries[i].val)) return false;
            }
            return true;
        default:
            return false;
    }
}

static SfsVal *sfs_decode_val(ByteReader *r) {
    uint8_t t = 0;
    if (!br_u8(r, &t)) return NULL;

    switch (t) {
        case SFS_NULL:
            return sfs_null();
        case SFS_BOOL: {
            uint8_t b = 0;
            if (!br_u8(r, &b)) return NULL;
            return sfs_bool(b != 0);
        }
        case SFS_BYTE: {
            uint8_t b = 0;
            if (!br_u8(r, &b)) return NULL;
            return sfs_byte((int8_t)b);
        }
        case SFS_SHORT: {
            uint16_t u = 0;
            if (!br_u16_be(r, &u)) return NULL;
            return sfs_short((int16_t)u);
        }
        case SFS_INT: {
            uint32_t u = 0;
            if (!br_u32_be(r, &u)) return NULL;
            return sfs_int((int32_t)u);
        }
        case SFS_LONG: {
            uint64_t u = 0;
            if (!br_u64_be(r, &u)) return NULL;
            SfsVal *v = sfs_val_new(SFS_LONG);
            if (v) v->u.i64 = (int64_t)u;
            return v;
        }
        case SFS_FLOAT: {
            uint32_t u = 0;
            if (!br_u32_be(r, &u)) return NULL;
            SfsVal *v = sfs_val_new(SFS_FLOAT);
            if (v) memcpy(&v->u.f32, &u, 4);
            return v;
        }
        case SFS_DOUBLE: {
            uint64_t u = 0;
            if (!br_u64_be(r, &u)) return NULL;
            SfsVal *v = sfs_val_new(SFS_DOUBLE);
            if (v) memcpy(&v->u.f64, &u, 8);
            return v;
        }
        case SFS_UTF_STRING: {
            char *s = br_utf(r);
            if (!s) return NULL;
            SfsVal *v = sfs_val_new(SFS_UTF_STRING);
            if (!v) { free(s); return NULL; }
            v->u.str = s;
            return v;
        }
        case SFS_TEXT: {
            uint32_t n = 0;
            if (!br_u32_be(r, &n) || r->pos + n > r->len) return NULL;
            char *s = malloc((size_t)n + 1);
            if (!s) return NULL;
            if (n > 0) memcpy(s, r->data + r->pos, n);
            s[n] = '\0';
            r->pos += n;
            SfsVal *v = sfs_val_new(SFS_TEXT);
            if (!v) { free(s); return NULL; }
            v->u.str = s;
            return v;
        }
        case SFS_BYTE_ARRAY: {
            uint32_t n = 0;
            if (!br_u32_be(r, &n) || r->pos + n > r->len) return NULL;
            SfsVal *v = sfs_val_new(SFS_BYTE_ARRAY);
            if (!v) return NULL;
            if (n > 0) {
                v->u.raw.bytes = malloc(n);
                if (!v->u.raw.bytes) { sfs_val_free(v); return NULL; }
                memcpy(v->u.raw.bytes, r->data + r->pos, n);
            }
            v->u.raw.len = n;
            r->pos += n;
            return v;
        }
        case SFS_BOOL_ARRAY:
        case SFS_SHORT_ARRAY:
        case SFS_INT_ARRAY:
        case SFS_LONG_ARRAY:
        case SFS_FLOAT_ARRAY:
        case SFS_DOUBLE_ARRAY: {
            uint16_t cnt = 0;
            if (!br_u16_be(r, &cnt)) return NULL;
            size_t elem_sz = 1;
            if (t == SFS_SHORT_ARRAY) elem_sz = 2;
            else if (t == SFS_INT_ARRAY || t == SFS_FLOAT_ARRAY) elem_sz = 4;
            else if (t == SFS_LONG_ARRAY || t == SFS_DOUBLE_ARRAY) elem_sz = 8;
            size_t total = (size_t)cnt * elem_sz;
            if (r->pos + total > r->len) return NULL;
            SfsVal *v = sfs_val_new((SfsDataType)t);
            if (!v) return NULL;
            if (total > 0) {
                v->u.raw.bytes = malloc(total);
                if (!v->u.raw.bytes) { sfs_val_free(v); return NULL; }
                memcpy(v->u.raw.bytes, r->data + r->pos, total);
            }
            v->u.raw.len = total;
            r->pos += total;
            return v;
        }
        case SFS_UTF_STRING_ARRAY: {
            uint16_t cnt = 0;
            if (!br_u16_be(r, &cnt)) return NULL;
            SfsVal *v = sfs_val_new(SFS_UTF_STRING_ARRAY);
            if (!v) return NULL;
            for (uint16_t i = 0; i < cnt; i++) {
                char *s = br_utf(r);
                if (!s) { sfs_val_free(v); return NULL; }
                SfsVal *sv = sfs_val_new(SFS_UTF_STRING);
                if (!sv) { free(s); sfs_val_free(v); return NULL; }
                sv->u.str = s;
                if (!sfs_arr_add(v, sv)) { sfs_val_free(sv); sfs_val_free(v); return NULL; }
            }
            return v;
        }
        case SFS_ARRAY: {
            uint16_t cnt = 0;
            if (!br_u16_be(r, &cnt)) return NULL;
            SfsVal *arr = sfs_arr_new();
            if (!arr) return NULL;
            for (uint16_t i = 0; i < cnt; i++) {
                SfsVal *item = sfs_decode_val(r);
                if (!item) { sfs_val_free(arr); return NULL; }
                if (!sfs_arr_add(arr, item)) { sfs_val_free(item); sfs_val_free(arr); return NULL; }
            }
            return arr;
        }
        case SFS_OBJECT: {
            uint16_t cnt = 0;
            if (!br_u16_be(r, &cnt)) return NULL;
            SfsVal *obj = sfs_obj_new();
            if (!obj) return NULL;
            for (uint16_t i = 0; i < cnt; i++) {
                char *k = br_utf(r);
                if (!k) { sfs_val_free(obj); return NULL; }
                SfsVal *val = sfs_decode_val(r);
                if (!val) { free(k); sfs_val_free(obj); return NULL; }
                bool ok = sfs_obj_put(obj, k, val);
                free(k);
                if (!ok) { sfs_val_free(val); sfs_val_free(obj); return NULL; }
            }
            return obj;
        }
        default:
            fprintf(stderr, "[sfs] unknown SFSDataType: %u\n", (unsigned)t);
            return NULL;
    }
}

static void sfs_val_print(const SfsVal *v) {
    if (!v) { printf("null"); return; }
    switch (v->type) {
        case SFS_NULL:   printf("null"); break;
        case SFS_BOOL:   printf("%s", v->u.b ? "true" : "false"); break;
        case SFS_BYTE:   printf("%d", (int)v->u.i8); break;
        case SFS_SHORT:  printf("%d", (int)v->u.i16); break;
        case SFS_INT:    printf("%d", (int)v->u.i32); break;
        case SFS_LONG:   printf("%lld", (long long)v->u.i64); break;
        case SFS_FLOAT:  printf("%g", (double)v->u.f32); break;
        case SFS_DOUBLE: printf("%g", v->u.f64); break;
        case SFS_UTF_STRING:
        case SFS_TEXT:
            printf("\"%s\"", v->u.str ? v->u.str : "");
            break;
        case SFS_ARRAY:
        case SFS_UTF_STRING_ARRAY:
            printf("[");
            for (size_t i = 0; i < v->u.arr.len; i++) {
                if (i > 0) printf(", ");
                sfs_val_print(v->u.arr.items[i]);
            }
            printf("]");
            break;
        case SFS_OBJECT:
            printf("{");
            for (size_t i = 0; i < v->u.obj.len; i++) {
                if (i > 0) printf(", ");
                printf("%s:", v->u.obj.entries[i].key);
                sfs_val_print(v->u.obj.entries[i].val);
            }
            printf("}");
            break;
        default:
            printf("<type=%d len=%zu>", (int)v->type, v->u.raw.len);
            break;
    }
}

/* Wrap params SFSObject into {c:byte, a:short, p:params}, prepend SFS2X header, send over WS. */
static bool sfs_send_packet(int ws_fd, int8_t controller, int16_t action, SfsVal *params) {
    SfsVal *env = sfs_obj_new();
    if (!env) {
        sfs_val_free(params);
        return false;
    }
    sfs_obj_put(env, "c", sfs_byte(controller));
    sfs_obj_put(env, "a", sfs_short(action));
    sfs_obj_put(env, "p", params ? params : sfs_obj_new());

    ByteBuf body;
    bb_init(&body);
    bool enc_ok = sfs_encode_val(&body, env);
    sfs_val_free(env);
    if (!enc_ok) {
        bb_free(&body);
        return false;
    }

    ByteBuf pkt;
    bb_init(&pkt);
    if (body.len <= 65535) {
        bb_put_u8(&pkt, 0x80U);
        bb_put_u16_be(&pkt, (uint16_t)body.len);
    } else {
        bb_put_u8(&pkt, 0x88U);
        bb_put_u32_be(&pkt, (uint32_t)body.len);
    }
    bb_append(&pkt, body.data, body.len);
    bb_free(&body);

    bool ok = ws_send_frame(ws_fd, 0x02U, pkt.data, pkt.len);
    bb_free(&pkt);
    return ok;
}

/* Receive one SFS2X binary packet over WS, decode envelope {c, a, p}. */
static bool sfs_recv_packet(int ws_fd, int *controller_out, int *action_out, SfsVal **env_out) {
    uint8_t opcode = 0;
    ByteBuf frame;
    bb_init(&frame);
    if (!ws_recv_frame(ws_fd, &opcode, &frame)) {
        bb_free(&frame);
        return false;
    }
    if (opcode != 0x02U) {
        fprintf(stderr, "[sfs] expected binary WS frame (0x02), got opcode 0x%02x\n", opcode);
        bb_free(&frame);
        return false;
    }
    if (frame.len < 3) {
        fprintf(stderr, "[sfs] packet too short (%zu bytes)\n", frame.len);
        bb_free(&frame);
        return false;
    }

    ByteReader r = { .data = frame.data, .len = frame.len, .pos = 0 };
    uint8_t hdr = 0;
    if (!br_u8(&r, &hdr) || (hdr & 0x80U) == 0) {
        fprintf(stderr, "[sfs] invalid SFS2X header byte: 0x%02x\n", hdr);
        bb_free(&frame);
        return false;
    }
    bool big_sized = (hdr & 0x08U) != 0;
    bool compressed = (hdr & 0x20U) != 0;
    if (compressed) {
        fprintf(stderr, "[sfs] compressed SFS2X packets are not supported in zero-dep mode\n");
        bb_free(&frame);
        return false;
    }

    uint32_t payload_len = 0;
    if (big_sized) {
        if (!br_u32_be(&r, &payload_len)) { bb_free(&frame); return false; }
    } else {
        uint16_t s16 = 0;
        if (!br_u16_be(&r, &s16)) { bb_free(&frame); return false; }
        payload_len = s16;
    }
    if (r.pos + payload_len > r.len) {
        fprintf(stderr, "[sfs] truncated SFS2X payload (need %u, have %zu)\n",
                payload_len, r.len - r.pos);
        bb_free(&frame);
        return false;
    }

    ByteReader pr = { .data = r.data + r.pos, .len = payload_len, .pos = 0 };
    SfsVal *env = sfs_decode_val(&pr);
    bb_free(&frame);
    if (!env || env->type != SFS_OBJECT) {
        fprintf(stderr, "[sfs] failed to decode outer SFSObject\n");
        sfs_val_free(env);
        return false;
    }

    int64_t c = -1, a = -1;
    if (!sfs_val_as_i64(sfs_obj_get(env, "c"), &c) ||
        !sfs_val_as_i64(sfs_obj_get(env, "a"), &a)) {
        fprintf(stderr, "[sfs] outer SFSObject missing c/a fields\n");
        sfs_val_free(env);
        return false;
    }
    *controller_out = (int)c;
    *action_out = (int)a;
    *env_out = env;
    return true;
}

/* Helper to build an SFSUserVariable SFSArray: [name (str), type (byte), value] */
static SfsVal *sfs_user_var_int(const char *name, int32_t val) {
    SfsVal *a = sfs_arr_new();
    sfs_arr_add(a, sfs_str(name));
    sfs_arr_add(a, sfs_byte(2)); /* VariableType.INT = 2 */
    sfs_arr_add(a, sfs_int(val));
    return a;
}

static SfsVal *sfs_user_var_str(const char *name, const char *val) {
    SfsVal *a = sfs_arr_new();
    sfs_arr_add(a, sfs_str(name));
    sfs_arr_add(a, sfs_byte(4)); /* VariableType.STRING = 4 */
    sfs_arr_add(a, sfs_str(val));
    return a;
}

/* =========================================================================
 * 7. Poptropica HTTP/1.1 API Lifecycle
 * ========================================================================= */

typedef struct {
    int64_t dbid;
    char login[128];
    char pass_hash[128];
    char island[64];
    char look[512];
    int64_t credits;
} PopSession;

static bool run_http_lifecycle(const char *host, int port, PopSession *sess) {
    printf("=== Phase 1: Poptropica HTTP/1.1 API Lifecycle (%s:%d) ===\n", host, port);
    HttpResponse resp;

    /* 1. GET /healthz */
    http_resp_init(&resp);
    if (!http_request(host, port, "GET", "/healthz", NULL, &resp) || resp.status_code != 200) {
        fprintf(stderr, "[HTTP] FAIL GET /healthz (status=%d)\n", resp.status_code);
        http_resp_free(&resp);
        return false;
    }
    printf("[HTTP] OK   GET /healthz -> %d (%zu bytes): %s",
           resp.status_code, resp.body.len, (const char *)resp.body.data);
    if (resp.body.len == 0 || resp.body.data[resp.body.len - 1] != '\n') printf("\n");
    http_resp_free(&resp);

    /* 2. POST /get_avatar_parts.php */
    http_resp_init(&resp);
    if (!http_request(host, port, "POST", "/get_avatar_parts.php", "", &resp) || resp.status_code != 200) {
        fprintf(stderr, "[HTTP] FAIL POST /get_avatar_parts.php (status=%d)\n", resp.status_code);
        http_resp_free(&resp);
        return false;
    }
    printf("[HTTP] OK   POST /get_avatar_parts.php -> %d (%zu bytes)\n",
           resp.status_code, resp.body.len);
    http_resp_free(&resp);

    /* 3. POST /list_redeemable_items.php */
    http_resp_init(&resp);
    if (!http_request(host, port, "POST", "/list_redeemable_items.php", "all_active=Y", &resp) ||
        resp.status_code != 200) {
        fprintf(stderr, "[HTTP] FAIL POST /list_redeemable_items.php (status=%d)\n", resp.status_code);
        http_resp_free(&resp);
        return false;
    }
    printf("[HTTP] OK   POST /list_redeemable_items.php -> %d (%zu bytes)\n",
           resp.status_code, resp.body.len);
    http_resp_free(&resp);

    /* 4. POST /generate_names.php */
    http_resp_init(&resp);
    if (!http_request(host, port, "POST", "/generate_names.php", "count=5", &resp) ||
        resp.status_code != 200) {
        fprintf(stderr, "[HTTP] FAIL POST /generate_names.php (status=%d)\n", resp.status_code);
        http_resp_free(&resp);
        return false;
    }
    char *ans = form_get_param((const char *)resp.body.data, "answer");
    char *names = form_get_param((const char *)resp.body.data, "names");
    if (!ans || strcmp(ans, "ok") != 0) {
        fprintf(stderr, "[HTTP] FAIL POST /generate_names.php answer=%s\n", ans ? ans : "(null)");
        free(ans); free(names); http_resp_free(&resp);
        return false;
    }
    printf("[HTTP] OK   POST /generate_names.php -> answer=%s names=%s\n",
           ans, names ? names : "[]");
    free(ans);
    free(names);
    http_resp_free(&resp);

    /* 5. POST /reguser.php (create test account or tolerate answer=exists) */
    ByteBuf form;
    bb_init(&form);
    bb_append_str(&form, "login="); bb_append_urlenc(&form, sess->login);
    bb_append_str(&form, "&pass_hash="); bb_append_urlenc(&form, sess->pass_hash);
    bb_append_str(&form, "&fname=Headless&lname=Hero&age=12&gender=1");
    bb_append_str(&form, "&look="); bb_append_urlenc(&form, sess->look);

    http_resp_init(&resp);
    if (!http_request(host, port, "POST", "/reguser.php", (const char *)form.data, &resp) ||
        resp.status_code != 200) {
        fprintf(stderr, "[HTTP] FAIL POST /reguser.php (status=%d)\n", resp.status_code);
        bb_free(&form);
        http_resp_free(&resp);
        return false;
    }
    bb_free(&form);
    ans = form_get_param((const char *)resp.body.data, "answer");
    if (!ans || (strcmp(ans, "ok") != 0 && strcmp(ans, "exists") != 0)) {
        fprintf(stderr, "[HTTP] FAIL POST /reguser.php -> %s\n", (const char *)resp.body.data);
        free(ans);
        http_resp_free(&resp);
        return false;
    }
    printf("[HTTP] OK   POST /reguser.php -> answer=%s (login=%s)\n", ans, sess->login);
    free(ans);
    http_resp_free(&resp);

    /* 6. POST /login.php */
    bb_init(&form);
    bb_append_str(&form, "login="); bb_append_urlenc(&form, sess->login);
    bb_append_str(&form, "&pass_hash="); bb_append_urlenc(&form, sess->pass_hash);

    http_resp_init(&resp);
    if (!http_request(host, port, "POST", "/login.php", (const char *)form.data, &resp) ||
        resp.status_code != 200) {
        fprintf(stderr, "[HTTP] FAIL POST /login.php (status=%d)\n", resp.status_code);
        bb_free(&form);
        http_resp_free(&resp);
        return false;
    }
    bb_free(&form);

    ans = form_get_param((const char *)resp.body.data, "answer");
    if (!ans || strcmp(ans, "ok") != 0) {
        fprintf(stderr, "[HTTP] FAIL POST /login.php -> %s\n", (const char *)resp.body.data);
        free(ans);
        http_resp_free(&resp);
        return false;
    }
    char *dbid_s = form_get_param((const char *)resp.body.data, "dbid");
    char *json_s = form_get_param((const char *)resp.body.data, "json");
    if (dbid_s) sess->dbid = strtoll(dbid_s, NULL, 10);
    if (json_s) {
        json_get_i64(json_s, "dbid", &sess->dbid);
        json_get_str(json_s, "island", sess->island, sizeof(sess->island));
        json_get_str(json_s, "look", sess->look, sizeof(sess->look));
        json_get_i64(json_s, "credits", &sess->credits);
    }
    printf("[HTTP] OK   POST /login.php -> answer=%s dbid=%lld island=%s credits=%lld look=%s\n",
           ans, (long long)sess->dbid, sess->island, (long long)sess->credits, sess->look);
    free(ans);
    free(dbid_s);
    free(json_s);
    http_resp_free(&resp);

    /* 7. POST /visit_scene.php */
    bb_init(&form);
    bb_appendf(&form, "login="); bb_append_urlenc(&form, sess->login);
    bb_appendf(&form, "&pass_hash="); bb_append_urlenc(&form, sess->pass_hash);
    bb_appendf(&form, "&dbid=%lld&island=Hub&lastRoom=Town&lastx=1650&lasty=780",
               (long long)sess->dbid);

    http_resp_init(&resp);
    if (!http_request(host, port, "POST", "/visit_scene.php", (const char *)form.data, &resp) ||
        resp.status_code != 200) {
        fprintf(stderr, "[HTTP] FAIL POST /visit_scene.php (status=%d)\n", resp.status_code);
        bb_free(&form); http_resp_free(&resp);
        return false;
    }
    bb_free(&form);
    ans = form_get_param((const char *)resp.body.data, "answer");
    if (!ans || strcmp(ans, "ok") != 0) {
        fprintf(stderr, "[HTTP] FAIL POST /visit_scene.php -> %s\n", (const char *)resp.body.data);
        free(ans); http_resp_free(&resp);
        return false;
    }
    printf("[HTTP] OK   POST /visit_scene.php -> answer=%s\n", ans);
    free(ans);
    http_resp_free(&resp);

    /* 8. POST /save_event.php */
    bb_init(&form);
    bb_append_str(&form, "login="); bb_append_urlenc(&form, sess->login);
    bb_append_str(&form, "&pass_hash="); bb_append_urlenc(&form, sess->pass_hash);
    bb_appendf(&form, "&dbid=%lld&event_name=headless_c11_verified", (long long)sess->dbid);

    http_resp_init(&resp);
    if (!http_request(host, port, "POST", "/save_event.php", (const char *)form.data, &resp) ||
        resp.status_code != 200) {
        fprintf(stderr, "[HTTP] FAIL POST /save_event.php (status=%d)\n", resp.status_code);
        bb_free(&form); http_resp_free(&resp);
        return false;
    }
    bb_free(&form);
    ans = form_get_param((const char *)resp.body.data, "answer");
    if (!ans || strcmp(ans, "ok") != 0) {
        fprintf(stderr, "[HTTP] FAIL POST /save_event.php -> %s\n", (const char *)resp.body.data);
        free(ans); http_resp_free(&resp);
        return false;
    }
    printf("[HTTP] OK   POST /save_event.php -> answer=%s\n", ans);
    free(ans);
    http_resp_free(&resp);

    /* 9. POST /add_item.php */
    bb_init(&form);
    bb_append_str(&form, "login="); bb_append_urlenc(&form, sess->login);
    bb_append_str(&form, "&pass_hash="); bb_append_urlenc(&form, sess->pass_hash);
    bb_appendf(&form, "&dbid=%lld&item_id=3001", (long long)sess->dbid);

    http_resp_init(&resp);
    if (!http_request(host, port, "POST", "/add_item.php", (const char *)form.data, &resp) ||
        resp.status_code != 200) {
        fprintf(stderr, "[HTTP] FAIL POST /add_item.php (status=%d)\n", resp.status_code);
        bb_free(&form); http_resp_free(&resp);
        return false;
    }
    bb_free(&form);
    ans = form_get_param((const char *)resp.body.data, "answer");
    if (!ans || strcmp(ans, "ok") != 0) {
        fprintf(stderr, "[HTTP] FAIL POST /add_item.php -> %s\n", (const char *)resp.body.data);
        free(ans); http_resp_free(&resp);
        return false;
    }
    printf("[HTTP] OK   POST /add_item.php -> %s\n", (const char *)resp.body.data);
    free(ans);
    http_resp_free(&resp);

    /* 10. POST /interface/PopScene/getLastVisitedScenes */
    bb_init(&form);
    bb_append_str(&form, "login="); bb_append_urlenc(&form, sess->login);
    bb_append_str(&form, "&pass_hash="); bb_append_urlenc(&form, sess->pass_hash);
    bb_appendf(&form, "&dbid=%lld", (long long)sess->dbid);

    http_resp_init(&resp);
    if (!http_request(host, port, "POST", "/interface/PopScene/getLastVisitedScenes",
                      (const char *)form.data, &resp) || resp.status_code != 200) {
        fprintf(stderr, "[HTTP] FAIL POST /interface/PopScene/getLastVisitedScenes (status=%d)\n",
                resp.status_code);
        bb_free(&form); http_resp_free(&resp);
        return false;
    }
    bb_free(&form);
    char jans[32] = "";
    if (!json_get_str((const char *)resp.body.data, "answer", jans, sizeof(jans)) ||
        strcmp(jans, "ok") != 0) {
        fprintf(stderr, "[HTTP] FAIL POST /interface/PopScene/getLastVisitedScenes -> %s\n",
                (const char *)resp.body.data);
        http_resp_free(&resp);
        return false;
    }
    printf("[HTTP] OK   POST /interface/PopScene/getLastVisitedScenes -> %s\n",
           (const char *)resp.body.data);
    http_resp_free(&resp);

    return true;
}

/* =========================================================================
 * 8. SFS2X Binary Protocol Lifecycle over RFC 6455 WebSocket
 * ========================================================================= */

static bool run_sfs2x_lifecycle(const char *host, int port, const PopSession *sess,
                                const char *room_name) {
    printf("=== Phase 2: SFS2X Binary Protocol over WebSocket (%s:%d/BlueBox/websocket) ===\n",
           host, port);

    int ws_fd = ws_connect(host, port, "/BlueBox/websocket");
    if (ws_fd < 0) return false;

    int c = -1, a = -1;
    SfsVal *env = NULL;
    int32_t user_id = 0;
    int32_t room_id = 0;
    bool ok = false;

    /* 1. Handshake (c=0, a=0) */
    SfsVal *p_hs = sfs_obj_new();
    sfs_obj_put(p_hs, "api", sfs_str("1.7.15"));
    sfs_obj_put(p_hs, "cl", sfs_str("Poppytroppy-C-Headless"));
    if (!sfs_send_packet(ws_fd, 0, 0, p_hs)) {
        fprintf(stderr, "[SFS]  FAIL send Handshake\n");
        goto done;
    }
    if (!sfs_recv_packet(ws_fd, &c, &a, &env) || c != 0 || a != 0) {
        fprintf(stderr, "[SFS]  FAIL recv Handshake (c=%d, a=%d)\n", c, a);
        goto done;
    }
    const SfsVal *hs_p = sfs_obj_get(env, "p");
    const char *tk = sfs_val_as_str(sfs_obj_get(hs_p, "tk"));
    if (!tk || !tk[0]) {
        fprintf(stderr, "[SFS]  FAIL Handshake response missing tk\n");
        goto done;
    }
    printf("[SFS]  OK   Handshake (c=%d, a=%d) -> tk=%s\n", c, a, tk);
    sfs_val_free(env);
    env = NULL;

    /* 2. Login (c=0, a=1) */
    SfsVal *p_login = sfs_obj_new();
    sfs_obj_put(p_login, "zn", sfs_str("Poptropica"));
    sfs_obj_put(p_login, "un", sfs_str(sess->login));
    sfs_obj_put(p_login, "pw", sfs_str(sess->pass_hash));
    if (!sfs_send_packet(ws_fd, 0, 1, p_login)) {
        fprintf(stderr, "[SFS]  FAIL send Login\n");
        goto done;
    }
    if (!sfs_recv_packet(ws_fd, &c, &a, &env) || c != 0 || a != 1) {
        fprintf(stderr, "[SFS]  FAIL recv Login (c=%d, a=%d)\n", c, a);
        goto done;
    }
    const SfsVal *login_p = sfs_obj_get(env, "p");
    if (sfs_obj_get(login_p, "ec") != NULL) {
        fprintf(stderr, "[SFS]  FAIL Login returned error: ");
        sfs_val_print(login_p);
        printf("\n");
        goto done;
    }
    int64_t uid64 = 0;
    if (!sfs_val_as_i64(sfs_obj_get(login_p, "id"), &uid64)) {
        fprintf(stderr, "[SFS]  FAIL Login response missing id\n");
        goto done;
    }
    user_id = (int32_t)uid64;
    const char *un = sfs_val_as_str(sfs_obj_get(login_p, "un"));
    printf("[SFS]  OK   Login (c=%d, a=%d) -> id=%d un=%s",
           c, a, user_id, un ? un : sess->login);
    const SfsVal *rl = sfs_obj_get(login_p, "rl");
    if (rl && rl->type == SFS_ARRAY) {
        printf(" rooms=[");
        for (size_t i = 0; i < rl->u.arr.len; i++) {
            const SfsVal *rm = rl->u.arr.items[i];
            if (i > 0) printf(", ");
            if (rm && rm->type == SFS_ARRAY && rm->u.arr.len >= 2) {
                int64_t rid = 0;
                sfs_val_as_i64(rm->u.arr.items[0], &rid);
                const char *rname = sfs_val_as_str(rm->u.arr.items[1]);
                printf("%lld:%s", (long long)rid, rname ? rname : "?");
            } else {
                sfs_val_print(rm);
            }
        }
        printf("]");
    }
    printf("\n");
    sfs_val_free(env);
    env = NULL;

    /* 3. JoinRoom (c=0, a=4) */
    SfsVal *p_join = sfs_obj_new();
    sfs_obj_put(p_join, "n", sfs_str(room_name));
    sfs_obj_put(p_join, "rl", sfs_int(-1));
    if (!sfs_send_packet(ws_fd, 0, 4, p_join)) {
        fprintf(stderr, "[SFS]  FAIL send JoinRoom\n");
        goto done;
    }
    if (!sfs_recv_packet(ws_fd, &c, &a, &env) || c != 0 || a != 4) {
        fprintf(stderr, "[SFS]  FAIL recv JoinRoom (c=%d, a=%d)\n", c, a);
        goto done;
    }
    const SfsVal *join_p = sfs_obj_get(env, "p");
    if (sfs_obj_get(join_p, "ec") != NULL) {
        fprintf(stderr, "[SFS]  FAIL JoinRoom returned error: ");
        sfs_val_print(join_p);
        printf("\n");
        goto done;
    }
    const SfsVal *r_arr = sfs_obj_get(join_p, "r");
    const char *joined_name = room_name;
    if (r_arr && r_arr->type == SFS_ARRAY && r_arr->u.arr.len >= 2) {
        int64_t rid = 0;
        if (sfs_val_as_i64(r_arr->u.arr.items[0], &rid)) room_id = (int32_t)rid;
        const char *rn = sfs_val_as_str(r_arr->u.arr.items[1]);
        if (rn) joined_name = rn;
    }
    const SfsVal *ul = sfs_obj_get(join_p, "ul");
    size_t ucount = (ul && ul->type == SFS_ARRAY) ? ul->u.arr.len : 0;
    printf("[SFS]  OK   JoinRoom (c=%d, a=%d) -> room_id=%d name=%s users=%zu\n",
           c, a, room_id, joined_name, ucount);
    sfs_val_free(env);
    env = NULL;

    /* 4. SetUserVariables (c=0, a=12) */
    SfsVal *vl = sfs_arr_new();
    sfs_arr_add(vl, sfs_user_var_int("x", 1650));
    sfs_arr_add(vl, sfs_user_var_int("y", 780));
    sfs_arr_add(vl, sfs_user_var_str("look", sess->look));
    sfs_arr_add(vl, sfs_user_var_str("state", "stand"));

    SfsVal *p_uv = sfs_obj_new();
    sfs_obj_put(p_uv, "vl", vl);
    if (!sfs_send_packet(ws_fd, 0, 12, p_uv)) {
        fprintf(stderr, "[SFS]  FAIL send SetUserVariables\n");
        goto done;
    }
    if (!sfs_recv_packet(ws_fd, &c, &a, &env) || c != 0 || a != 12) {
        fprintf(stderr, "[SFS]  FAIL recv SetUserVariables (c=%d, a=%d)\n", c, a);
        goto done;
    }
    printf("[SFS]  OK   SetUserVariables (c=%d, a=%d) -> ", c, a);
    sfs_val_print(sfs_obj_get(env, "p"));
    printf("\n");
    sfs_val_free(env);
    env = NULL;

    /* 5. PublicMessage (c=0, a=7, t=0) */
    const char *chat_msg = "Hello from Poppytroppy-C-Headless!";
    SfsVal *p_msg = sfs_obj_new();
    sfs_obj_put(p_msg, "t", sfs_byte(0));
    sfs_obj_put(p_msg, "r", sfs_int(room_id));
    sfs_obj_put(p_msg, "u", sfs_int(user_id));
    sfs_obj_put(p_msg, "m", sfs_str(chat_msg));
    if (!sfs_send_packet(ws_fd, 0, 7, p_msg)) {
        fprintf(stderr, "[SFS]  FAIL send PublicMessage\n");
        goto done;
    }
    if (!sfs_recv_packet(ws_fd, &c, &a, &env) || c != 0 || a != 7) {
        fprintf(stderr, "[SFS]  FAIL recv PublicMessage (c=%d, a=%d)\n", c, a);
        goto done;
    }
    const SfsVal *msg_p = sfs_obj_get(env, "p");
    const char *echoed = sfs_val_as_str(sfs_obj_get(msg_p, "m"));
    if (!echoed || strcmp(echoed, chat_msg) != 0) {
        fprintf(stderr, "[SFS]  FAIL PublicMessage mismatch (got=%s)\n",
                echoed ? echoed : "(null)");
        goto done;
    }
    printf("[SFS]  OK   PublicMessage (c=%d, a=%d) -> ", c, a);
    sfs_val_print(msg_p);
    printf("\n");
    sfs_val_free(env);
    env = NULL;

    /* Clean WebSocket Close frame (1000 Normal Closure) */
    uint8_t close_body[2] = { 0x03, 0xE8 };
    ws_send_frame(ws_fd, 0x08U, close_body, sizeof(close_body));
    ok = true;

done:
    sfs_val_free(env);
    close(ws_fd);
    return ok;
}

/* =========================================================================
 * 9. CLI Entrypoint
 * ========================================================================= */

static void print_usage(const char *prog) {
    printf("Usage: %s [options]\n"
           "Options:\n"
           "  --host <ip>         Server host/IP (default: 127.0.0.1)\n"
           "  --port <port>       HTTP (and default WS) port (default: 8788)\n"
           "  --ws-port <port>    WebSocket/SFS2X port (default: same as --port)\n"
           "  --user <login>      Test account login (default: headless_c11)\n"
           "  --pass-hash <hash>  Password MD5 hash (default: 5f4dcc3b5aa765d61d8327deb882cf99)\n"
           "  --room <name>       SFS2X room to join (default: Hub_Common)\n"
           "  --http-only         Run only the HTTP/1.1 API lifecycle\n"
           "  --ws-only           Run only the WebSocket/SFS2X lifecycle\n"
           "  --help              Show this help\n",
           prog);
}

int main(int argc, char **argv) {
    const char *host = "127.0.0.1";
    int port = 8788;
    int ws_port = -1;
    const char *room = "Hub_Common";
    bool run_http = true;
    bool run_ws = true;

    PopSession sess;
    memset(&sess, 0, sizeof(sess));
    snprintf(sess.login, sizeof(sess.login), "%s", "headless_c11");
    snprintf(sess.pass_hash, sizeof(sess.pass_hash), "%s", "5f4dcc3b5aa765d61d8327deb882cf99");
    snprintf(sess.island, sizeof(sess.island), "%s", "Hub");
    snprintf(sess.look, sizeof(sess.look), "%s", "1,0xffe271,0x0,squint,1,1,1,1,1,1,1,1,1,1");

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--host") == 0 && i + 1 < argc) {
            host = argv[++i];
        } else if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            port = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--ws-port") == 0 && i + 1 < argc) {
            ws_port = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--user") == 0 && i + 1 < argc) {
            snprintf(sess.login, sizeof(sess.login), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--pass-hash") == 0 && i + 1 < argc) {
            snprintf(sess.pass_hash, sizeof(sess.pass_hash), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--room") == 0 && i + 1 < argc) {
            room = argv[++i];
        } else if (strcmp(argv[i], "--http-only") == 0) {
            run_http = true;
            run_ws = false;
        } else if (strcmp(argv[i], "--ws-only") == 0) {
            run_http = false;
            run_ws = true;
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_usage(argv[0]);
            return 0;
        } else {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            print_usage(argv[0]);
            return 2;
        }
    }

    if (ws_port < 0) ws_port = port;

    signal(SIGPIPE, SIG_IGN);
    srand((unsigned int)time(NULL) ^ (unsigned int)getpid());

    if (run_http && !run_http_lifecycle(host, port, &sess)) {
        fprintf(stderr, "FAIL: HTTP/1.1 API lifecycle failed.\n");
        return 1;
    }

    if (run_ws && !run_sfs2x_lifecycle(host, ws_port, &sess, room)) {
        fprintf(stderr, "FAIL: SFS2X WebSocket lifecycle failed.\n");
        return 1;
    }

    printf("=== ALL CHECKS PASSED ===\n");
    return 0;
}
