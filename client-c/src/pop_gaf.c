#include "pop_gaf.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define POP_GAF_MAX_RECURSION 8
#define POP_GAF_MAX_BAKED_PLACEMENTS 16384u

typedef struct {
    const uint8_t *data;
    size_t len;
    size_t pos;
} gaf_reader_t;

typedef struct {
    uint32_t object_id;
    uint32_t atlas_id_ref;
    uint16_t type; /* 0 = texture, 1 = textField, 2 = timeline */
} gaf_anim_obj_t;

typedef struct {
    uint32_t object_id_ref;
    int32_t depth;
    float alpha;
    float a, b, c, d, tx, ty;
} gaf_change_t;

typedef struct {
    uint32_t object_id;
    char name[48];
} gaf_named_part_t;

typedef struct {
    gaf_change_t *changes;
    size_t count;
} gaf_tl_frame_t;

typedef struct {
    uint32_t timeline_id;
    bool is_root_link;
    float rect_x, rect_y, rect_w, rect_h;
    float pivot_x, pivot_y;

    size_t elem_start;
    size_t elem_count;

    gaf_anim_obj_t *objs;
    size_t obj_count;
    size_t obj_cap;

    gaf_named_part_t *named_parts;
    size_t named_count;
    size_t named_cap;

    uint32_t *mask_ids;
    size_t mask_count;
    size_t mask_cap;

    gaf_tl_frame_t *frames;
    size_t frame_count;
} gaf_timeline_t;

typedef struct {
    PopGafAtlasElement *elements;
    size_t element_count;
    size_t element_cap;

    gaf_timeline_t *timelines;
    size_t timeline_count;
    size_t timeline_cap;

    PopGafPlacement *placements;
    size_t placement_count;
    size_t placement_cap;

    PopGafTrigger *triggers;
    size_t trigger_count;
    size_t trigger_cap;

    uint8_t fps;
    uint16_t stage_w;
    uint16_t stage_h;
} gaf_parse_ctx_t;

static bool rd_u8(gaf_reader_t *r, uint8_t *out) {
    if (r->pos + 1 > r->len) return false;
    *out = r->data[r->pos++];
    return true;
}

static bool rd_u16(gaf_reader_t *r, uint16_t *out) {
    if (r->pos + 2 > r->len) return false;
    const uint8_t *p = r->data + r->pos;
    *out = (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
    r->pos += 2;
    return true;
}

static bool rd_i16(gaf_reader_t *r, int16_t *out) {
    uint16_t v = 0;
    if (!rd_u16(r, &v)) return false;
    *out = (int16_t)v;
    return true;
}

static bool rd_u32(gaf_reader_t *r, uint32_t *out) {
    if (r->pos + 4 > r->len) return false;
    const uint8_t *p = r->data + r->pos;
    *out = (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
    r->pos += 4;
    return true;
}

static bool rd_i32(gaf_reader_t *r, int32_t *out) {
    uint32_t v = 0;
    if (!rd_u32(r, &v)) return false;
    *out = (int32_t)v;
    return true;
}

static bool rd_f32(gaf_reader_t *r, float *out) {
    uint32_t bits = 0;
    if (!rd_u32(r, &bits)) return false;
    memcpy(out, &bits, sizeof(float));
    return true;
}

static bool rd_skip(gaf_reader_t *r, size_t n) {
    if (n > r->len - r->pos) return false;
    r->pos += n;
    return true;
}

static bool rd_skip_utf(gaf_reader_t *r) {
    uint16_t slen = 0;
    if (!rd_u16(r, &slen)) return false;
    return rd_skip(r, slen);
}

static bool rd_utf_eq(gaf_reader_t *r, const char *lit, bool *out_eq) {
    uint16_t slen = 0;
    if (!rd_u16(r, &slen)) return false;
    if (slen > r->len - r->pos) return false;
    size_t lit_len = strlen(lit);
    *out_eq = (slen == lit_len && memcmp(r->data + r->pos, lit, lit_len) == 0);
    r->pos += slen;
    return true;
}

static bool push_element(gaf_parse_ctx_t *ctx, const PopGafAtlasElement *elem) {
    if (ctx->element_count == ctx->element_cap) {
        size_t ncap = ctx->element_cap ? ctx->element_cap * 2 : 32;
        PopGafAtlasElement *nbuf = realloc(ctx->elements, ncap * sizeof(*nbuf));
        if (!nbuf) return false;
        ctx->elements = nbuf;
        ctx->element_cap = ncap;
    }
    ctx->elements[ctx->element_count++] = *elem;
    return true;
}

static bool push_anim_obj(gaf_timeline_t *tl, const gaf_anim_obj_t *obj) {
    if (tl->obj_count == tl->obj_cap) {
        size_t ncap = tl->obj_cap ? tl->obj_cap * 2 : 16;
        gaf_anim_obj_t *nbuf = realloc(tl->objs, ncap * sizeof(*nbuf));
        if (!nbuf) return false;
        tl->objs = nbuf;
        tl->obj_cap = ncap;
    }
    tl->objs[tl->obj_count++] = *obj;
    return true;
}

static bool push_named_part(gaf_timeline_t *tl, const gaf_named_part_t *np) {
    if (tl->named_count == tl->named_cap) {
        size_t ncap = tl->named_cap ? tl->named_cap * 2 : 8;
        gaf_named_part_t *nbuf = realloc(tl->named_parts, ncap * sizeof(*nbuf));
        if (!nbuf) return false;
        tl->named_parts = nbuf;
        tl->named_cap = ncap;
    }
    tl->named_parts[tl->named_count++] = *np;
    return true;
}

static bool push_mask_id(gaf_timeline_t *tl, uint32_t mask_id) {
    if (mask_id == 0) return true;
    for (size_t i = 0; i < tl->mask_count; i++) {
        if (tl->mask_ids[i] == mask_id) return true;
    }
    if (tl->mask_count == tl->mask_cap) {
        size_t ncap = tl->mask_cap ? tl->mask_cap * 2 : 8;
        uint32_t *nbuf = realloc(tl->mask_ids, ncap * sizeof(*nbuf));
        if (!nbuf) return false;
        tl->mask_ids = nbuf;
        tl->mask_cap = ncap;
    }
    tl->mask_ids[tl->mask_count++] = mask_id;
    return true;
}

static bool is_mask_id(const gaf_timeline_t *tl, uint32_t object_id) {
    for (size_t i = 0; i < tl->mask_count; i++) {
        if (tl->mask_ids[i] == object_id) return true;
    }
    return false;
}

static void free_timeline_frames(gaf_timeline_t *tl) {
    if (!tl->frames) return;
    for (size_t i = 0; i < tl->frame_count; i++) {
        free(tl->frames[i].changes);
    }
    free(tl->frames);
    tl->frames = NULL;
    tl->frame_count = 0;
}

static bool push_placement(gaf_parse_ctx_t *ctx, const PopGafPlacement *pl) {
    if (ctx->placement_count == ctx->placement_cap) {
        size_t ncap = ctx->placement_cap ? ctx->placement_cap * 2 : 32;
        PopGafPlacement *nbuf = realloc(ctx->placements, ncap * sizeof(*nbuf));
        if (!nbuf) return false;
        ctx->placements = nbuf;
        ctx->placement_cap = ncap;
    }
    ctx->placements[ctx->placement_count++] = *pl;
    return true;
}

static bool push_trigger(gaf_parse_ctx_t *ctx, const PopGafTrigger *tr) {
    if (ctx->trigger_count == ctx->trigger_cap) {
        size_t ncap = ctx->trigger_cap ? ctx->trigger_cap * 2 : 8;
        PopGafTrigger *nbuf = realloc(ctx->triggers, ncap * sizeof(*nbuf));
        if (!nbuf) return false;
        ctx->triggers = nbuf;
        ctx->trigger_cap = ncap;
    }
    ctx->triggers[ctx->trigger_count++] = *tr;
    return true;
}

static void transform_rect_aabb(float a, float b, float c, float d, float tx, float ty,
                                float lx0, float ly0, float lx1, float ly1,
                                float *out_left, float *out_top,
                                float *out_right, float *out_bottom) {
    float xs[4] = {
        a * lx0 + c * ly0 + tx,
        a * lx1 + c * ly0 + tx,
        a * lx0 + c * ly1 + tx,
        a * lx1 + c * ly1 + tx
    };
    float ys[4] = {
        b * lx0 + d * ly0 + ty,
        b * lx1 + d * ly0 + ty,
        b * lx0 + d * ly1 + ty,
        b * lx1 + d * ly1 + ty
    };
    float min_x = xs[0], max_x = xs[0];
    float min_y = ys[0], max_y = ys[0];
    for (int i = 1; i < 4; i++) {
        if (xs[i] < min_x) min_x = xs[i];
        if (xs[i] > max_x) max_x = xs[i];
        if (ys[i] < min_y) min_y = ys[i];
        if (ys[i] > max_y) max_y = ys[i];
    }
    *out_left = min_x;
    *out_top = min_y;
    *out_right = max_x;
    *out_bottom = max_y;
}

static bool parse_tag_atlas(gaf_reader_t *tr, int16_t tag_id,
                            gaf_parse_ctx_t *ctx, gaf_timeline_t *tl) {
    float tag_scale = 1.0f;
    uint8_t atlas_count = 0;
    if (!rd_f32(tr, &tag_scale) || !rd_u8(tr, &atlas_count)) return false;
    if (tag_scale <= 0.0f) tag_scale = 1.0f;

    for (uint8_t i = 0; i < atlas_count; i++) {
        uint32_t aid = 0;
        uint8_t src_count = 0;
        if (!rd_u32(tr, &aid) || !rd_u8(tr, &src_count)) return false;
        for (uint8_t j = 0; j < src_count; j++) {
            float csf = 0.0f;
            if (!rd_skip_utf(tr) || !rd_f32(tr, &csf)) return false;
        }
    }

    uint32_t elem_count = 0;
    if (!rd_u32(tr, &elem_count)) return false;

    if (tl->elem_count == 0) {
        tl->elem_start = ctx->element_count;
    }

    for (uint32_t i = 0; i < elem_count; i++) {
        PopGafAtlasElement el;
        memset(&el, 0, sizeof(el));

        float elem_scale = 1.0f;
        if (!rd_f32(tr, &el.pivot_x) || !rd_f32(tr, &el.pivot_y)) return false;
        if (!rd_f32(tr, &el.x) || !rd_f32(tr, &el.y)) return false;
        if (tag_id == 1 || tag_id == 8) {
            if (!rd_f32(tr, &elem_scale)) return false;
        }
        if (elem_scale <= 0.0f) elem_scale = 1.0f;
        el.scale = elem_scale * tag_scale;

        if (!rd_f32(tr, &el.w) || !rd_f32(tr, &el.h)) return false;
        if (!rd_u32(tr, &el.atlas_id) || !rd_u32(tr, &el.id)) return false;

        if (tag_id == 8 || tag_id == 15) {
            uint8_t has_s9 = 0;
            if (!rd_u8(tr, &has_s9)) return false;
            if (has_s9 && !rd_skip(tr, 16)) return false;
        }
        if (tag_id == 15) {
            uint8_t is_rot = 0;
            /* Skip extra scaleX/scaleY floats, read rotation flag, skip linkage string. */
            if (!rd_skip(tr, 8) || !rd_u8(tr, &is_rot) || !rd_skip_utf(tr)) return false;
            el.is_rotated = (is_rot != 0);
        }

        if (!push_element(ctx, &el)) return false;
        tl->elem_count++;
    }
    return true;
}

static bool parse_tag_anim_objects(gaf_reader_t *tr, gaf_timeline_t *tl) {
    uint32_t count = 0;
    if (!rd_u32(tr, &count)) return false;
    for (uint32_t i = 0; i < count; i++) {
        gaf_anim_obj_t obj;
        if (!rd_u32(tr, &obj.object_id) ||
            !rd_u32(tr, &obj.atlas_id_ref) ||
            !rd_u16(tr, &obj.type)) {
            return false;
        }
        if (!push_anim_obj(tl, &obj)) return false;
    }
    return true;
}

static bool parse_tag_anim_masks(gaf_reader_t *tr, int16_t tag_id, gaf_timeline_t *tl) {
    /*
     * TagDefineAnimationMasks (tag 2) and TagDefineAnimationMasks2 (tag 11)
     * declare clipping mask objects that must never be drawn as opaque art.
     */
    uint32_t count = 0;
    if (!rd_u32(tr, &count)) return false;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t object_id = 0;
        uint32_t atlas_id_ref = 0;
        if (!rd_u32(tr, &object_id) || !rd_u32(tr, &atlas_id_ref)) {
            return false;
        }
        (void)atlas_id_ref;
        if (tag_id == 11) {
            uint16_t type = 0;
            if (!rd_u16(tr, &type)) return false;
            (void)type;
        }
        if (!push_mask_id(tl, object_id)) return false;
    }
    return true;
}

static bool parse_tag_named_parts(gaf_reader_t *tr, gaf_timeline_t *tl) {
    /*
     * TagDefineNamedParts (tag ID 5 in GAF v4/v5, per openfl.gafplayer.js):
     * uint32 count, followed by count entries of (uint32 object_id, readUTF name).
     */
    uint32_t count = 0;
    if (!rd_u32(tr, &count)) return false;
    for (uint32_t i = 0; i < count; i++) {
        gaf_named_part_t np;
        memset(&np, 0, sizeof(np));
        uint16_t slen = 0;
        if (!rd_u32(tr, &np.object_id) || !rd_u16(tr, &slen)) {
            return false;
        }
        if (slen > tr->len - tr->pos) {
            return false;
        }
        size_t copy_len = slen < (sizeof(np.name) - 1) ? slen : (sizeof(np.name) - 1);
        if (copy_len > 0) {
            memcpy(np.name, tr->data + tr->pos, copy_len);
        }
        np.name[copy_len] = '\0';
        tr->pos += slen;

        if (!push_named_part(tl, &np)) return false;
    }
    return true;
}

static bool ascii_ieq(const char *a, const char *b) {
    while (*a && *b) {
        char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a + ('a' - 'A')) : *a;
        char cb = (*b >= 'A' && *b <= 'Z') ? (char)(*b + ('a' - 'A')) : *b;
        if (ca != cb) return false;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static bool ascii_starts_with_ci(const char *s, const char *prefix) {
    while (*prefix) {
        if (!*s) return false;
        char ca = (*s >= 'A' && *s <= 'Z') ? (char)(*s + ('a' - 'A')) : *s;
        char cb = (*prefix >= 'A' && *prefix <= 'Z') ? (char)(*prefix + ('a' - 'A')) : *prefix;
        if (ca != cb) return false;
        s++;
        prefix++;
    }
    return true;
}

static bool ascii_ends_with_ci(const char *s, const char *suffix) {
    size_t slen = strlen(s);
    size_t suflen = strlen(suffix);
    if (slen < suflen) return false;
    return ascii_ieq(s + (slen - suflen), suffix);
}

static bool ascii_contains_ci(const char *s, const char *needle) {
    if (!s || !needle || !needle[0]) return false;
    size_t nlen = strlen(needle);
    for (const char *p = s; *p; p++) {
        size_t i = 0;
        while (i < nlen && p[i]) {
            char ca = (p[i] >= 'A' && p[i] <= 'Z') ? (char)(p[i] + ('a' - 'A')) : p[i];
            char cb = (needle[i] >= 'A' && needle[i] <= 'Z') ? (char)(needle[i] + ('a' - 'A')) : needle[i];
            if (ca != cb) break;
            i++;
        }
        if (i == nlen) return true;
    }
    return false;
}

static bool is_trigger_named_part(const char *name) {
    if (!name || !name[0]) return false;
    /* blimpNPC is an NPC spawn marker, not a clickable blimp or door trigger. */
    if (ascii_starts_with_ci(name, "blimpnpc")) return false;
    if (ascii_starts_with_ci(name, "door") ||
        ascii_starts_with_ci(name, "exit") ||
        ascii_starts_with_ci(name, "blimp") ||
        ascii_starts_with_ci(name, "balloon") ||
        ascii_starts_with_ci(name, "portal") ||
        ascii_contains_ci(name, "door") ||
        ascii_ends_with_ci(name, "exit")) {
        return true;
    }
    return false;
}

static bool should_skip_named_part(const char *name) {
    if (!name || !name[0]) return false;

    /* Strip trailing ASCII digits so numbered triggers (door1, climb1, zone2, npc1) match cleanly. */
    char base[48];
    size_t len = strlen(name);
    if (len >= sizeof(base)) len = sizeof(base) - 1;
    memcpy(base, name, len);
    while (len > 0 && base[len - 1] >= '0' && base[len - 1] <= '9') {
        len--;
    }
    base[len] = '\0';

    /* Skip Flash registration crosshairs (pupilGuide, *Guide) and hit/click/bounds helpers. */
    if (ascii_ends_with_ci(name, "guide") || ascii_ends_with_ci(base, "guide")) return true;
    if (ascii_ends_with_ci(name, "click") || ascii_ends_with_ci(base, "click")) return true;
    if (ascii_ieq(base, "hit") || ascii_ieq(base, "bounds") || ascii_ieq(name, "target")) {
        return true;
    }

    /*
     * Poptropica's EyeSystem hides lidLineStatic on open eyes (frame 1 is closed
     * "laugh" arcs) and toggles individual lashes sub-layers (frame 1 stacks all 4).
     */
    if (ascii_ieq(name, "lidlinestatic") || ascii_ieq(name, "lashes")) {
        return true;
    }

    /*
     * Skip invisible Flash scene trigger, hitbox, spawn, and tutorial sub-objects
     * (door*, exit*, climb*, zone*, platform*, wall*, bounce*, blocker*, bitmapHits,
     * blimpNPC, npc1/npc2, *Interaction, *Zone, *Bounds, animHint/animTip/islandBanner).
     */
    if (ascii_starts_with_ci(name, "door") ||
        ascii_starts_with_ci(name, "exit") ||
        ascii_starts_with_ci(name, "climb") ||
        ascii_starts_with_ci(name, "zone") ||
        ascii_starts_with_ci(name, "bounds") ||
        ascii_starts_with_ci(name, "platform") ||
        ascii_starts_with_ci(name, "wall") ||
        ascii_starts_with_ci(name, "bounce") ||
        ascii_starts_with_ci(name, "blocker") ||
        ascii_starts_with_ci(name, "bitmap_hits") ||
        ascii_starts_with_ci(name, "bitmaphits") ||
        ascii_starts_with_ci(name, "dragtomove") ||
        ascii_starts_with_ci(name, "returntogame") ||
        ascii_starts_with_ci(name, "mobile_")) {
        return true;
    }

    if (ascii_ieq(base, "npc") ||
        ascii_ieq(base, "nav") ||
        ascii_ieq(base, "blimpnpc") ||
        ascii_ieq(base, "interaction") ||
        ascii_ieq(base, "customdialog") ||
        ascii_ieq(base, "camtarget") ||
        ascii_ieq(base, "radiusclip") ||
        ascii_ieq(base, "position") ||
        ascii_ieq(base, "animhint") ||
        ascii_ieq(base, "animtip") ||
        ascii_ieq(base, "islandbanner")) {
        return true;
    }

    if (ascii_ends_with_ci(base, "interaction") ||
        ascii_ends_with_ci(base, "zone") ||
        ascii_ends_with_ci(base, "bounds") ||
        ascii_ends_with_ci(base, "hitbox") ||
        ascii_ends_with_ci(base, "hitclip") ||
        ascii_ends_with_ci(base, "trigger") ||
        ascii_ends_with_ci(base, "mask") ||
        ascii_ends_with_ci(base, "billboard")) {
        return true;
    }

    /*
     * Skip Flash mask layers, camera/audio helpers, and blank ad/billboard
     * placeholders without filtering real scene art (such as add_btn,
     * adventureInteraction, or interactive *_poster clips).
     */
    if (ascii_starts_with_ci(name, "mask") ||
        ascii_starts_with_ci(name, "billboard") ||
        ascii_starts_with_ci(name, "ad_") ||
        ascii_starts_with_ci(name, "adclip") ||
        ascii_starts_with_ci(name, "adholder") ||
        ascii_starts_with_ci(name, "adbox") ||
        ascii_ieq(base, "ad") ||
        ascii_ieq(base, "camera") ||
        ascii_ieq(base, "camerafollow") ||
        ascii_ieq(base, "audioholder")) {
        return true;
    }

    return false;
}

static const char *find_named_part(const gaf_timeline_t *tl, uint32_t object_id) {
    for (size_t i = 0; i < tl->named_count; i++) {
        if (tl->named_parts[i].object_id == object_id) {
            return tl->named_parts[i].name;
        }
    }
    return NULL;
}

static bool skip_effect(gaf_reader_t *tr) {
    uint32_t etype = 0;
    if (!rd_u32(tr, &etype)) return false;
    switch (etype) {
        case 0: /* DropShadow: u32 color + 5 floats + 2 bools */
            return rd_skip(tr, 4 + 20 + 2);
        case 1: /* Blur: 2 floats */
            return rd_skip(tr, 8);
        case 2: /* Glow: u32 color + 3 floats + 2 bools */
            return rd_skip(tr, 4 + 12 + 2);
        case 6: /* ColorMatrix: 20 floats */
            return rd_skip(tr, 80);
        default:
            return false;
    }
}

static int cmp_change_depth(const void *pa, const void *pb) {
    const gaf_change_t *a = (const gaf_change_t *)pa;
    const gaf_change_t *b = (const gaf_change_t *)pb;
    if (a->depth < b->depth) return -1;
    if (a->depth > b->depth) return 1;
    return 0;
}

static bool parse_tag_frames2(gaf_reader_t *tr, gaf_timeline_t *tl) {
    uint32_t tag_frame_count = 0;
    if (!rd_u32(tr, &tag_frame_count)) return false;
    if (tag_frame_count == 0) return true;

    free_timeline_frames(tl);
    size_t store_count = tag_frame_count > POP_GAF_MAX_FRAMES
        ? POP_GAF_MAX_FRAMES
        : (size_t)tag_frame_count;
    tl->frames = calloc(store_count, sizeof(*tl->frames));
    if (!tl->frames) return false;

    /*
     * TagDefineAnimationFrames2 encodes per-frame state deltas. Maintain the
     * cumulative display list across frames and snapshot visible entries per
     * frame sorted by depth so runtime sampling needs no sorting.
     */
    gaf_change_t *state = NULL;
    size_t state_count = 0;
    size_t state_cap = 0;

    for (size_t fi = 0; fi < store_count; fi++) {
        uint32_t frame_id = 0;
        uint8_t has_changes = 0;
        uint8_t has_actions = 0;
        if (!rd_u32(tr, &frame_id) || !rd_u8(tr, &has_changes) || !rd_u8(tr, &has_actions)) {
            free(state);
            return false;
        }
        (void)frame_id;
        (void)has_actions;

        if (has_changes) {
            uint32_t change_count = 0;
            if (!rd_u32(tr, &change_count)) {
                free(state);
                return false;
            }
            for (uint32_t i = 0; i < change_count; i++) {
                uint8_t has_ct = 0, has_mask = 0, has_fx = 0;
                gaf_change_t chg;
                memset(&chg, 0, sizeof(chg));

                if (!rd_u8(tr, &has_ct) || !rd_u8(tr, &has_mask) || !rd_u8(tr, &has_fx)) {
                    free(state);
                    return false;
                }
                if (!rd_u32(tr, &chg.object_id_ref) || !rd_i32(tr, &chg.depth) || !rd_f32(tr, &chg.alpha)) {
                    free(state);
                    return false;
                }
                if (!rd_f32(tr, &chg.a) || !rd_f32(tr, &chg.b) ||
                    !rd_f32(tr, &chg.c) || !rd_f32(tr, &chg.d) ||
                    !rd_f32(tr, &chg.tx) || !rd_f32(tr, &chg.ty)) {
                    free(state);
                    return false;
                }
                if (has_ct && !rd_skip(tr, 28)) {
                    free(state);
                    return false;
                }
                if (has_fx) {
                    uint8_t fx_count = 0;
                    if (!rd_u8(tr, &fx_count)) {
                        free(state);
                        return false;
                    }
                    for (uint8_t k = 0; k < fx_count; k++) {
                        if (!skip_effect(tr)) {
                            free(state);
                            return false;
                        }
                    }
                }
                if (has_mask) {
                    uint32_t mask_id = 0;
                    if (!rd_u32(tr, &mask_id)) {
                        free(state);
                        return false;
                    }
                    if (mask_id != 0 && !push_mask_id(tl, mask_id)) {
                        free(state);
                        return false;
                    }
                }

                bool updated = false;
                for (size_t s = 0; s < state_count; s++) {
                    if (state[s].object_id_ref == chg.object_id_ref) {
                        state[s] = chg;
                        updated = true;
                        break;
                    }
                }
                if (!updated) {
                    if (state_count == state_cap) {
                        size_t ncap = state_cap ? state_cap * 2 : 16;
                        gaf_change_t *nbuf = realloc(state, ncap * sizeof(*nbuf));
                        if (!nbuf) {
                            free(state);
                            return false;
                        }
                        state = nbuf;
                        state_cap = ncap;
                    }
                    state[state_count++] = chg;
                }
            }
        }

        size_t vis_count = 0;
        for (size_t s = 0; s < state_count; s++) {
            if (state[s].alpha > 0.001f) {
                vis_count++;
            }
        }
        if (vis_count > 0) {
            gaf_change_t *snap = malloc(vis_count * sizeof(*snap));
            if (!snap) {
                free(state);
                return false;
            }
            size_t out_i = 0;
            for (size_t s = 0; s < state_count; s++) {
                if (state[s].alpha > 0.001f) {
                    snap[out_i++] = state[s];
                }
            }
            qsort(snap, vis_count, sizeof(*snap), cmp_change_depth);
            tl->frames[fi].changes = snap;
            tl->frames[fi].count = vis_count;
        }
        tl->frame_count = fi + 1;
    }

    free(state);
    return true;
}

static bool parse_tag_timeline(gaf_reader_t *tr, gaf_parse_ctx_t *ctx) {
    if (ctx->timeline_count == ctx->timeline_cap) {
        size_t ncap = ctx->timeline_cap ? ctx->timeline_cap * 2 : 8;
        gaf_timeline_t *nbuf = realloc(ctx->timelines, ncap * sizeof(*nbuf));
        if (!nbuf) return false;
        ctx->timelines = nbuf;
        ctx->timeline_cap = ncap;
    }

    size_t tl_idx = ctx->timeline_count++;
    gaf_timeline_t *tl = &ctx->timelines[tl_idx];
    memset(tl, 0, sizeof(*tl));

    uint32_t frame_count = 0;
    uint8_t has_linkage = 0;
    if (!rd_u32(tr, &tl->timeline_id) || !rd_u32(tr, &frame_count)) return false;
    if (!rd_f32(tr, &tl->rect_x) || !rd_f32(tr, &tl->rect_y) ||
        !rd_f32(tr, &tl->rect_w) || !rd_f32(tr, &tl->rect_h)) {
        return false;
    }
    if (!rd_f32(tr, &tl->pivot_x) || !rd_f32(tr, &tl->pivot_y)) return false;
    if (!rd_u8(tr, &has_linkage)) return false;
    if (has_linkage) {
        if (!rd_utf_eq(tr, "rootTimeline", &tl->is_root_link)) return false;
    }

    while (tr->pos + 6 <= tr->len) {
        int16_t tid = 0;
        uint32_t tlen = 0;
        if (!rd_i16(tr, &tid) || !rd_u32(tr, &tlen)) return false;
        if (tid == 0) break;
        if (tlen > tr->len - tr->pos) return false;

        gaf_reader_t sub = { tr->data + tr->pos, tlen, 0 };
        tr->pos += tlen;

        /* Re-fetch pointer in case nested allocation ever grows ctx->timelines. */
        tl = &ctx->timelines[tl_idx];
        if (tid == 1 || tid == 8 || tid == 15) {
            if (!parse_tag_atlas(&sub, tid, ctx, tl)) return false;
        } else if (tid == 2 || tid == 11) {
            if (!parse_tag_anim_masks(&sub, tid, tl)) return false;
        } else if (tid == 3 || tid == 10) {
            if (!parse_tag_anim_objects(&sub, tl)) return false;
        } else if (tid == 5) {
            if (!parse_tag_named_parts(&sub, tl)) return false;
        } else if (tid == 12) {
            if (!parse_tag_frames2(&sub, tl)) return false;
        }
    }
    return true;
}

static int32_t find_element_index(const gaf_parse_ctx_t *ctx, const gaf_timeline_t *tl,
                                  uint32_t element_id) {
    /* Prefer elements defined in the same timeline to avoid cross-timeline ID reuse. */
    for (size_t i = 0; i < tl->elem_count; i++) {
        size_t idx = tl->elem_start + i;
        if (ctx->elements[idx].id == element_id) {
            return (int32_t)idx;
        }
    }
    for (size_t i = 0; i < ctx->element_count; i++) {
        if (ctx->elements[i].id == element_id) {
            return (int32_t)i;
        }
    }
    return -1;
}

static const gaf_timeline_t *find_timeline_by_id(const gaf_parse_ctx_t *ctx, uint32_t tid) {
    for (size_t i = 0; i < ctx->timeline_count; i++) {
        if (ctx->timelines[i].timeline_id == tid) {
            return &ctx->timelines[i];
        }
    }
    return NULL;
}

static size_t compute_max_frames(const gaf_parse_ctx_t *ctx, const gaf_timeline_t *tl,
                                 int depth_level) {
    if (!tl || depth_level > POP_GAF_MAX_RECURSION || tl->frame_count == 0) {
        return 1;
    }
    size_t max_fc = tl->frame_count;
    if (max_fc > POP_GAF_MAX_FRAMES) {
        max_fc = POP_GAF_MAX_FRAMES;
    }

    for (size_t i = 0; i < tl->obj_count; i++) {
        const gaf_anim_obj_t *obj = &tl->objs[i];
        if (obj->type != 2) continue;
        if (is_mask_id(tl, obj->object_id)) continue;
        const char *part_name = find_named_part(tl, obj->object_id);
        if (part_name && should_skip_named_part(part_name)) continue;

        const gaf_timeline_t *sub = find_timeline_by_id(ctx, obj->atlas_id_ref);
        if (sub) {
            size_t sub_fc = compute_max_frames(ctx, sub, depth_level + 1);
            if (sub_fc > max_fc) {
                max_fc = sub_fc;
            }
        }
    }
    return max_fc;
}

static bool flatten_timeline_frame(gaf_parse_ctx_t *ctx, const gaf_timeline_t *tl,
                                   size_t sample_frame,
                                   float pa, float pb, float pc, float pd, float ptx, float pty,
                                   float parent_alpha, int depth_level, bool record_triggers) {
    if (!tl || depth_level > POP_GAF_MAX_RECURSION || tl->frame_count == 0) {
        return true;
    }

    const gaf_tl_frame_t *fr = &tl->frames[sample_frame % tl->frame_count];
    if (fr->count == 0) {
        return true;
    }

    bool ok = true;
    for (size_t i = 0; i < fr->count && ok; i++) {
        const gaf_change_t *ch = &fr->changes[i];
        float eff_alpha = parent_alpha * ch->alpha;
        if (eff_alpha <= 0.001f) continue;

        /* Skip clipping mask objects so they are never drawn as opaque shapes. */
        if (is_mask_id(tl, ch->object_id_ref)) continue;

        const gaf_anim_obj_t *obj = NULL;
        for (size_t j = 0; j < tl->obj_count; j++) {
            if (tl->objs[j].object_id == ch->object_id_ref) {
                obj = &tl->objs[j];
                break;
            }
        }
        if (!obj) continue;

        /* Concatenate parent * child 2D affine matrices (OpenFL/Canvas2D convention). */
        float ma  = pa * ch->a  + pc * ch->b;
        float mb  = pb * ch->a  + pd * ch->b;
        float mc  = pa * ch->c  + pc * ch->d;
        float md  = pb * ch->c  + pd * ch->d;
        float mtx = pa * ch->tx + pc * ch->ty + ptx;
        float mty = pb * ch->tx + pd * ch->ty + pty;

        const char *part_name = find_named_part(tl, obj->object_id);
        if (record_triggers && part_name && is_trigger_named_part(part_name)) {
            /*
             * Record trigger bounds before visibility filtering so visible
             * interactive clips (such as blimp and balloon) remain drawn while
             * still exposing their real world AABB to runtime door matching.
             */
            PopGafTrigger tr;
            memset(&tr, 0, sizeof(tr));
            size_t nlen = strlen(part_name);
            if (nlen >= sizeof(tr.name)) nlen = sizeof(tr.name) - 1;
            memcpy(tr.name, part_name, nlen);
            tr.name[nlen] = '\0';

            bool have_box = false;
            if (obj->type == 0) {
                int32_t eidx = find_element_index(ctx, tl, obj->atlas_id_ref);
                if (eidx >= 0) {
                    const PopGafAtlasElement *el = &ctx->elements[eidx];
                    float inv = (el->scale > 0.0001f) ? (1.0f / el->scale) : 1.0f;
                    float lx0 = -el->pivot_x * inv;
                    float ly0 = -el->pivot_y * inv;
                    float lx1 = lx0 + (el->is_rotated ? el->h : el->w) * inv;
                    float ly1 = ly0 + (el->is_rotated ? el->w : el->h) * inv;
                    transform_rect_aabb(ma, mb, mc, md, mtx, mty,
                                        lx0, ly0, lx1, ly1,
                                        &tr.left, &tr.top, &tr.right, &tr.bottom);
                    have_box = true;
                }
            } else if (obj->type == 2) {
                const gaf_timeline_t *sub = find_timeline_by_id(ctx, obj->atlas_id_ref);
                if (sub && sub->rect_w > 0.0f && sub->rect_h > 0.0f) {
                    transform_rect_aabb(ma, mb, mc, md, mtx, mty,
                                        sub->rect_x, sub->rect_y,
                                        sub->rect_x + sub->rect_w, sub->rect_y + sub->rect_h,
                                        &tr.left, &tr.top, &tr.right, &tr.bottom);
                    have_box = true;
                }
            }
            if (!have_box) {
                tr.left = mtx - 44.0f;
                tr.right = mtx + 44.0f;
                tr.top = mty - 120.0f;
                tr.bottom = mty;
            }
            ok = push_trigger(ctx, &tr);
            if (!ok) break;
        }
        if (part_name && should_skip_named_part(part_name)) {
            continue;
        }

        if (obj->type == 0) {
            int32_t eidx = find_element_index(ctx, tl, obj->atlas_id_ref);
            if (eidx >= 0) {
                PopGafPlacement pl;
                pl.object_id = obj->object_id;
                pl.element_id = obj->atlas_id_ref;
                pl.element_index = eidx;
                pl.a = ma;
                pl.b = mb;
                pl.c = mc;
                pl.d = md;
                pl.tx = mtx;
                pl.ty = mty;
                pl.alpha = eff_alpha;
                pl.depth = (int32_t)ctx->placement_count;
                ok = push_placement(ctx, &pl);
            }
        } else if (obj->type == 2) {
            const gaf_timeline_t *sub = find_timeline_by_id(ctx, obj->atlas_id_ref);
            if (sub) {
                ok = flatten_timeline_frame(ctx, sub, sample_frame,
                                            ma, mb, mc, md, mtx, mty,
                                            eff_alpha, depth_level + 1, record_triggers);
            }
        }
    }

    return ok;
}

static void ctx_free(gaf_parse_ctx_t *ctx) {
    for (size_t i = 0; i < ctx->timeline_count; i++) {
        free(ctx->timelines[i].objs);
        free(ctx->timelines[i].named_parts);
        free(ctx->timelines[i].mask_ids);
        free_timeline_frames(&ctx->timelines[i]);
    }
    free(ctx->timelines);
    free(ctx->elements);
    free(ctx->placements);
    free(ctx->triggers);
}

bool pop_gaf_parse(pop_arena_t *arena, const uint8_t *payload, size_t payload_len,
                   PopGafScene *out_scene) {
    if (!arena || !payload || payload_len < 8 || !out_scene) {
        return false;
    }
    memset(out_scene, 0, sizeof(*out_scene));

    gaf_reader_t r = { payload, payload_len, 0 };

    /* V4/V5 post-header metadata: scaleValues[] and csfValues[]. */
    uint32_t scale_count = 0;
    if (!rd_u32(&r, &scale_count) || !rd_skip(&r, (size_t)scale_count * 4u)) {
        return false;
    }
    uint32_t csf_count = 0;
    if (!rd_u32(&r, &csf_count) || !rd_skip(&r, (size_t)csf_count * 4u)) {
        return false;
    }

    gaf_parse_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));

    while (r.pos + 6 <= r.len) {
        int16_t tid = 0;
        uint32_t tlen = 0;
        if (!rd_i16(&r, &tid) || !rd_u32(&r, &tlen)) {
            ctx_free(&ctx);
            return false;
        }
        if (tid == 0) break;
        if (tlen > r.len - r.pos) {
            ctx_free(&ctx);
            return false;
        }

        gaf_reader_t sub = { r.data + r.pos, tlen, 0 };
        r.pos += tlen;

        if (tid == 9) {
            uint32_t stage_color = 0;
            if (!rd_u8(&sub, &ctx.fps) || !rd_u32(&sub, &stage_color) ||
                !rd_u16(&sub, &ctx.stage_w) || !rd_u16(&sub, &ctx.stage_h)) {
                ctx_free(&ctx);
                return false;
            }
            (void)stage_color;
        } else if (tid == 13) {
            if (!parse_tag_timeline(&sub, &ctx)) {
                ctx_free(&ctx);
                return false;
            }
        }
    }

    /* Locate root timeline (prefer linkage "rootTimeline", then id == 0, else first). */
    const gaf_timeline_t *root = NULL;
    for (size_t i = 0; i < ctx.timeline_count; i++) {
        if (ctx.timelines[i].is_root_link) {
            root = &ctx.timelines[i];
            break;
        }
    }
    if (!root) {
        root = find_timeline_by_id(&ctx, 0);
    }
    if (!root && ctx.timeline_count > 0) {
        root = &ctx.timelines[0];
    }

    if (root) {
        out_scene->root_rect_x = root->rect_x;
        out_scene->root_rect_y = root->rect_y;
        out_scene->root_rect_w = root->rect_w;
        out_scene->root_rect_h = root->rect_h;
        out_scene->root_pivot_x = root->pivot_x;
        out_scene->root_pivot_y = root->pivot_y;
        if (!flatten_timeline_frame(&ctx, root, 0,
                                    1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f,
                                    1.0f, 0, true)) {
            ctx_free(&ctx);
            return false;
        }
    }

    out_scene->fps = ctx.fps ? ctx.fps : 30u;
    out_scene->stage_w = ctx.stage_w;
    out_scene->stage_h = ctx.stage_h;
    out_scene->frame_count = 1;

    if (ctx.element_count > 0) {
        out_scene->elements = pop_arena_alloc(
            arena, ctx.element_count * sizeof(PopGafAtlasElement), _Alignof(PopGafAtlasElement));
        if (!out_scene->elements) {
            ctx_free(&ctx);
            return false;
        }
        memcpy(out_scene->elements, ctx.elements, ctx.element_count * sizeof(PopGafAtlasElement));
        out_scene->element_count = ctx.element_count;
    }

    if (ctx.placement_count > 0) {
        out_scene->placements = pop_arena_alloc(
            arena, ctx.placement_count * sizeof(PopGafPlacement), _Alignof(PopGafPlacement));
        if (!out_scene->placements) {
            ctx_free(&ctx);
            return false;
        }
        memcpy(out_scene->placements, ctx.placements, ctx.placement_count * sizeof(PopGafPlacement));
        out_scene->placement_count = ctx.placement_count;
    }

    if (ctx.trigger_count > 0) {
        out_scene->triggers = pop_arena_alloc(
            arena, ctx.trigger_count * sizeof(PopGafTrigger), _Alignof(PopGafTrigger));
        if (!out_scene->triggers) {
            ctx_free(&ctx);
            return false;
        }
        memcpy(out_scene->triggers, ctx.triggers, ctx.trigger_count * sizeof(PopGafTrigger));
        out_scene->trigger_count = ctx.trigger_count;
    }

    if (root) {
        size_t max_frames = compute_max_frames(&ctx, root, 0);
        if (max_frames > 1) {
            size_t frame_offsets[POP_GAF_MAX_FRAMES];
            size_t frame_counts[POP_GAF_MAX_FRAMES];
            memset(frame_offsets, 0, sizeof(frame_offsets));
            memset(frame_counts, 0, sizeof(frame_counts));

            PopGafPlacement *extra = NULL;
            size_t extra_count = 0;
            size_t extra_cap = 0;
            size_t baked_frames = 1;

            for (size_t fi = 1; fi < max_frames; fi++) {
                ctx.placement_count = 0;
                if (!flatten_timeline_frame(&ctx, root, fi,
                                            1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f,
                                            1.0f, 0, false)) {
                    break;
                }
                if (extra_count + ctx.placement_count > POP_GAF_MAX_BAKED_PLACEMENTS) {
                    break;
                }
                if (ctx.placement_count > 0) {
                    if (extra_count + ctx.placement_count > extra_cap) {
                        size_t ncap = extra_cap ? extra_cap * 2 : 256;
                        while (ncap < extra_count + ctx.placement_count) {
                            ncap *= 2;
                        }
                        PopGafPlacement *nbuf = realloc(extra, ncap * sizeof(*nbuf));
                        if (!nbuf) break;
                        extra = nbuf;
                        extra_cap = ncap;
                    }
                    memcpy(extra + extra_count, ctx.placements,
                           ctx.placement_count * sizeof(PopGafPlacement));
                }
                frame_offsets[fi] = extra_count;
                frame_counts[fi] = ctx.placement_count;
                extra_count += ctx.placement_count;
                baked_frames = fi + 1;
            }

            if (baked_frames > 1) {
                /*
                 * Allocate multi-frame tables only if the arena has room; fall
                 * back cleanly to static frame 1 when arena headroom is tight.
                 */
                PopGafFrame *frames = pop_arena_alloc(
                    arena, baked_frames * sizeof(PopGafFrame), _Alignof(PopGafFrame));
                PopGafPlacement *pool = NULL;
                if (frames && extra_count > 0) {
                    pool = pop_arena_alloc(
                        arena, extra_count * sizeof(PopGafPlacement), _Alignof(PopGafPlacement));
                }
                if (frames && (extra_count == 0 || pool != NULL)) {
                    if (extra_count > 0) {
                        memcpy(pool, extra, extra_count * sizeof(PopGafPlacement));
                    }
                    frames[0].placements = out_scene->placements;
                    frames[0].placement_count = out_scene->placement_count;
                    for (size_t fi = 1; fi < baked_frames; fi++) {
                        frames[fi].placements = frame_counts[fi] > 0
                            ? (pool + frame_offsets[fi])
                            : NULL;
                        frames[fi].placement_count = frame_counts[fi];
                    }
                    out_scene->frames = frames;
                    out_scene->frame_count = baked_frames;
                }
            }
            free(extra);
        }
    }

    ctx_free(&ctx);
    return true;
}

size_t pop_gaf_sample_frame(const PopGafScene *scene, float time_sec,
                            PopGafPlacement *out, size_t max_out) {
    if (!scene || !out || max_out == 0) {
        return 0;
    }

    if (scene->frame_count <= 1 || !scene->frames) {
        size_t n = scene->placement_count < max_out ? scene->placement_count : max_out;
        if (n > 0 && scene->placements) {
            memcpy(out, scene->placements, n * sizeof(PopGafPlacement));
        }
        return n;
    }

    double t = (time_sec > 0.0f) ? (double)time_sec : 0.0;
    double fps = (scene->fps > 0) ? (double)scene->fps : 30.0;
    double raw_idx = floor(t * fps);
    uint32_t frame_idx = (uint32_t)fmod(raw_idx, (double)scene->frame_count);
    const PopGafFrame *fr = &scene->frames[frame_idx];

    size_t n = fr->placement_count < max_out ? fr->placement_count : max_out;
    if (n > 0 && fr->placements) {
        memcpy(out, fr->placements, n * sizeof(PopGafPlacement));
    }
    return n;
}
