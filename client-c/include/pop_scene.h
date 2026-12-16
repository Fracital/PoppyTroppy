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
    float rate;
    bool is_hit;
} pop_layer_t;

typedef struct pop_hit {
    pop_str_t id;
    pop_str_t type;
    uint32_t color;
    float bounce_vx;
    float bounce_vy;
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
    pop_str_t quest_marker;
    pop_str_t movie_clip;
    float x;
    float y;
    float range_x;
    float range_y;
    uint32_t skin_color;
    uint32_t hair_color;
    bool facing_left;
} pop_npc_t;

typedef struct pop_item {
    pop_str_t id;
    pop_str_t asset;
    pop_str_t label;
    float x;
    float y;
} pop_item_t;

typedef struct pop_dialog_exchange {
    pop_str_t question;
    pop_str_t question_link;
    pop_str_t question_link_entity;
    pop_str_t question_trigger_event;
    pop_str_t question_trigger_args;

    pop_str_t answer;
    pop_str_t answer_link;
    pop_str_t answer_link_entity;
    pop_str_t answer_trigger_event;
    pop_str_t answer_trigger_args;
} pop_dialog_exchange_t;

typedef struct pop_dialog_entry {
    pop_str_t character_id;
    pop_str_t id;
    pop_str_t event;
    pop_str_t triggered_by_event;
    pop_str_t link;
    pop_str_t link_entity_id;
    pop_str_t trigger_event;
    pop_str_t trigger_event_args;
    pop_str_t text;
    bool is_conversation;
    pop_dialog_exchange_t *exchanges;
    size_t exchange_count;
} pop_dialog_entry_t;

typedef pop_dialog_exchange_t PopDialogExchange;
typedef pop_dialog_entry_t PopDialogEntry;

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

    pop_item_t *items;
    size_t item_count;

    pop_dialog_entry_t *dialogs;
    size_t dialog_count;

    size_t xml_nodes_parsed;
} pop_scene_t;

/*
 * Load a Poptropica .bundle.xml file into scene using arena for all allocations.
 * The raw file buffer is also copied into arena so all pop_str_t slices remain
 * valid until pop_arena_reset() or pop_arena_destroy().
 */
bool pop_scene_load_bundle(pop_arena_t *arena, const char *path, pop_scene_t *out_scene);

#endif
