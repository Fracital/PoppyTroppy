#ifndef POP_SCENE_H
#define POP_SCENE_H

#include "pop_arena.h"

typedef struct pop_rect {
    float left;
    float top;
    float right;
    float bottom;
} pop_rect_t;

typedef struct pop_layer {
    pop_str_t id;
    pop_str_t asset;
    pop_str_t event;
    float offset_x;
    float offset_y;
    bool is_hit;
} pop_layer_t;

typedef struct pop_hit {
    pop_str_t id;
    pop_str_t type;
    uint32_t color;
    bool has_color;
    bool is_platform;
} pop_hit_t;

typedef struct pop_door {
    pop_str_t id;
    pop_str_t target_scene;
    pop_str_t direction;
    pop_str_t label_text;
    pop_str_t label_type;
    float x;
    float y;
} pop_door_t;

typedef struct pop_npc {
    pop_str_t id;
    pop_str_t event;
    pop_str_t variant;
    float x;
    float y;
    float range_x;
    float range_y;
    uint32_t skin_color;
    uint32_t hair_color;
    bool facing_left;
} pop_npc_t;

typedef struct pop_scene {
    pop_str_t source_path;
    pop_str_t scene_type;

    pop_rect_t bounds;
    pop_rect_t camera_limits;

    float player_spawn_x;
    float player_spawn_y;
    bool player_facing_left;

    pop_str_t *assets;
    size_t asset_count;

    pop_layer_t *layers;
    size_t layer_count;

    pop_hit_t *hits;
    size_t hit_count;

    pop_door_t *doors;
    size_t door_count;

    pop_npc_t *npcs;
    size_t npc_count;

    size_t xml_nodes_parsed;
} pop_scene_t;

/*
 * Load a Poptropica .bundle.xml file into scene using arena for all allocations.
 * The raw file buffer is also copied into arena so all pop_str_t slices remain
 * valid until pop_arena_reset() or pop_arena_destroy().
 */
bool pop_scene_load_bundle(pop_arena_t *arena, const char *path, pop_scene_t *out_scene);

#endif
