#ifndef POP_ARENA_H
#define POP_ARENA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct pop_arena {
    uint8_t *base;
    size_t capacity;
    size_t offset;
    size_t peak;
    bool owned;
} pop_arena_t;

typedef struct pop_str {
    const char *data;
    size_t len;
} pop_str_t;

bool pop_arena_init(pop_arena_t *arena, size_t capacity);
void pop_arena_init_buffer(pop_arena_t *arena, void *buffer, size_t capacity);
void pop_arena_destroy(pop_arena_t *arena);
void pop_arena_reset(pop_arena_t *arena);

void *pop_arena_alloc(pop_arena_t *arena, size_t size, size_t align);
char *pop_arena_strdup_slice(pop_arena_t *arena, pop_str_t s);

pop_str_t pop_str_from_cstr(const char *s);
pop_str_t pop_str_trim(pop_str_t s);
bool pop_str_eq(pop_str_t a, const char *b);
bool pop_str_eq_slice(pop_str_t a, pop_str_t b);
bool pop_str_to_f32(pop_str_t s, float *out);
bool pop_str_to_u32(pop_str_t s, uint32_t *out);

#endif
