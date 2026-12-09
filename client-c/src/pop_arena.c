#include "pop_arena.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

static bool is_pow2(size_t x) {
    return x != 0 && (x & (x - 1)) == 0;
}

bool pop_arena_init(pop_arena_t *arena, size_t capacity) {
    if (!arena || capacity == 0) {
        return false;
    }
    uint8_t *buf = (uint8_t *)malloc(capacity);
    if (!buf) {
        return false;
    }
    arena->base = buf;
    arena->capacity = capacity;
    arena->offset = 0;
    arena->peak = 0;
    arena->owned = true;
    return true;
}

void pop_arena_init_buffer(pop_arena_t *arena, void *buffer, size_t capacity) {
    if (!arena) {
        return;
    }
    arena->base = (uint8_t *)buffer;
    arena->capacity = capacity;
    arena->offset = 0;
    arena->peak = 0;
    arena->owned = false;
}

void pop_arena_destroy(pop_arena_t *arena) {
    if (!arena) {
        return;
    }
    if (arena->owned && arena->base) {
        free(arena->base);
    }
    arena->base = NULL;
    arena->capacity = 0;
    arena->offset = 0;
    arena->owned = false;
}

void pop_arena_reset(pop_arena_t *arena) {
    if (!arena) {
        return;
    }
    arena->offset = 0;
}

void *pop_arena_alloc(pop_arena_t *arena, size_t size, size_t align) {
    if (!arena || !arena->base || size == 0) {
        return NULL;
    }
    if (align == 0) {
        align = sizeof(void *);
    }
    if (!is_pow2(align)) {
        return NULL;
    }

    size_t mask = align - 1;
    size_t aligned = (arena->offset + mask) & ~mask;
    if (aligned < arena->offset || size > arena->capacity - aligned) {
        return NULL;
    }

    void *ptr = arena->base + aligned;
    memset(ptr, 0, size);
    arena->offset = aligned + size;
    if (arena->offset > arena->peak) {
        arena->peak = arena->offset;
    }
    return ptr;
}

char *pop_arena_strdup_slice(pop_arena_t *arena, pop_str_t s) {
    char *dst = (char *)pop_arena_alloc(arena, s.len + 1, 1);
    if (!dst) {
        return NULL;
    }
    if (s.len > 0 && s.data) {
        memcpy(dst, s.data, s.len);
    }
    dst[s.len] = '\0';
    return dst;
}

pop_str_t pop_str_from_cstr(const char *s) {
    pop_str_t r;
    r.data = s;
    r.len = s ? strlen(s) : 0;
    return r;
}

pop_str_t pop_str_trim(pop_str_t s) {
    size_t start = 0;
    size_t end = s.len;
    while (start < end && isspace((unsigned char)s.data[start])) {
        start++;
    }
    while (end > start && isspace((unsigned char)s.data[end - 1])) {
        end--;
    }
    pop_str_t out;
    out.data = s.data ? s.data + start : NULL;
    out.len = end - start;
    return out;
}

bool pop_str_eq(pop_str_t a, const char *b) {
    if (!b) {
        return a.len == 0;
    }
    size_t blen = strlen(b);
    if (a.len != blen) {
        return false;
    }
    if (blen == 0) {
        return true;
    }
    return memcmp(a.data, b, blen) == 0;
}

bool pop_str_eq_slice(pop_str_t a, pop_str_t b) {
    if (a.len != b.len) {
        return false;
    }
    if (a.len == 0) {
        return true;
    }
    return memcmp(a.data, b.data, a.len) == 0;
}

bool pop_str_to_f32(pop_str_t s, float *out) {
    s = pop_str_trim(s);
    if (!out || s.len == 0 || s.len >= 64) {
        return false;
    }
    char buf[64];
    memcpy(buf, s.data, s.len);
    buf[s.len] = '\0';

    char *end = NULL;
    float v = strtof(buf, &end);
    if (end == buf || *end != '\0') {
        return false;
    }
    *out = v;
    return true;
}

bool pop_str_to_u32(pop_str_t s, uint32_t *out) {
    s = pop_str_trim(s);
    if (!out || s.len == 0 || s.len >= 64) {
        return false;
    }
    char buf[64];
    memcpy(buf, s.data, s.len);
    buf[s.len] = '\0';

    char *end = NULL;
    unsigned long v = strtoul(buf, &end, 0);
    if (end == buf || *end != '\0') {
        return false;
    }
    *out = (uint32_t)v;
    return true;
}
