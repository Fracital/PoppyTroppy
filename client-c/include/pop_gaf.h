#ifndef POP_GAF_H
#define POP_GAF_H

#include "pop_arena.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct PopGafAtlasElement {
    uint32_t id;        /* elementAtlasIndex from TagDefineAtlas */
    uint32_t atlas_id;  /* atlasIndex (1-based atlas texture id) */
    float x;            /* origin.x in atlas PNG */
    float y;            /* origin.y in atlas PNG */
    float w;            /* width in atlas PNG */
    float h;            /* height in atlas PNG */
    float pivot_x;      /* registration pivot X */
    float pivot_y;      /* registration pivot Y */
    float scale;        /* combined element scale * atlas tag scale */
    bool is_rotated;    /* TagDefineAtlas3 (id=15) -90 deg packed sprite */
} PopGafAtlasElement;

typedef struct PopGafPlacement {
    uint32_t object_id;
    uint32_t element_id;
    int32_t element_index; /* index into PopGafScene.elements (-1 if unresolved) */
    float a;
    float b;
    float c;
    float d;
    float tx;
    float ty;
    float alpha;
    int32_t depth;
} PopGafPlacement;

typedef struct PopGafTrigger {
    char name[48];
    float left;
    float top;
    float right;
    float bottom;
} PopGafTrigger;

typedef struct PopGafScene {
    uint8_t fps;
    uint16_t stage_w;
    uint16_t stage_h;
    float root_rect_x;
    float root_rect_y;
    float root_rect_w;
    float root_rect_h;
    float root_pivot_x;
    float root_pivot_y;

    PopGafAtlasElement *elements;
    size_t element_count;

    PopGafPlacement *placements;
    size_t placement_count;

    PopGafTrigger *triggers;
    size_t trigger_count;
} PopGafScene;

/*
 * Parse an already-inflated GAF v4/v5 binary payload (starting immediately
 * after the 10-byte "CAG\0"/"GAF\0" header) into arena-allocated atlas
 * elements and flattened, depth-sorted frame-1 placements.
 */
bool pop_gaf_parse(pop_arena_t *arena, const uint8_t *payload, size_t payload_len,
                   PopGafScene *out_scene);

#endif
