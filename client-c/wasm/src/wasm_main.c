#include "pop_arena.h"
#include "pop_dom.h"
#include "pop_engine.h"
#include "pop_gaf.h"
#include "pop_scene.h"
#include "pop_xml.h"

#include <emscripten/emscripten.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define POPC_SCENE_ARENA_BYTES (2u * 1024u * 1024u)
#define POPC_GAF_ARENA_BYTES   (4u * 1024u * 1024u)
#define POPC_MAX_DOORS         32
#define POPC_MAX_GAF_LAYERS    7

/* Layer draw order: 0..5 behind characters, 6 (foreground) in front. */
enum {
    POPC_LAYER_BACKDROP     = 0,
    POPC_LAYER_CLOUDS       = 1,
    POPC_LAYER_BACKGROUND   = 2,
    POPC_LAYER_INTERACTIVE  = 3,
    POPC_LAYER_INTERACTIVE2 = 4,
    POPC_LAYER_INTERACTIVE3 = 5,
    POPC_LAYER_FOREGROUND   = 6
};

typedef struct {
    const char *name;
    uint32_t skin_rgb;
    uint32_t hair_rgb;
    uint32_t shirt_rgb;
    uint32_t pants_rgb;
} popc_char_preset_t;

static const popc_char_preset_t k_char_presets[6] = {
    { "Blue Comet",   0xFAD7B0u, 0x3B2314u, 0x2493E0u, 0x1F2D45u },
    { "Sunny Hopper", 0xF3C598u, 0xE6A832u, 0x67B314u, 0x2D3748u },
    { "Violet Spark", 0xD99B6Cu, 0x1E1B2Eu, 0x7C4DFFu, 0x1E293Bu },
    { "Coral Dash",   0xFDE0C6u, 0xB83B1Eu, 0xF05252u, 0x283548u },
    { "Mint Breeze",  0x8D5524u, 0x181512u, 0x14B8A6u, 0x1F2937u },
    { "Gold Pilot",   0xEAC096u, 0x5A3825u, 0xF59E0Bu, 0x2B3648u }
};

typedef struct {
    float x;
    float y;
    char id[48];
    char label[48];
    char target_island[48];
    char target_scene[48];
    char target_raw[96];
    bool has_target;
} popc_door_view_t;

typedef struct {
    PopElem title_screen;
    PopElem login_modal;
    PopElem login_user;
    PopElem login_pass;
    PopElem login_err;
    PopElem loading_overlay;
    PopElem loading_label;
    PopElem world_hud;
    PopElem hud_location;
    PopElem map_modal;
    PopElem backpack_modal;
    PopElem menu_modal;
    PopElem menu_player_name;
    PopElem char_name_label;
} popc_dom_refs_t;

typedef struct {
    pop_arena_t scene_arena;
    pop_arena_t gaf_arena;
    bool arenas_ready;

    pop_scene_t scene;
    bool scene_loaded;
    pop_engine_t eng;
    pop_render_state_t render;

    PopGafScene gaf_layers[POPC_MAX_GAF_LAYERS];
    bool gaf_loaded[POPC_MAX_GAF_LAYERS];

    char island[64];
    char scene_name[64];
    char player_name[64];
    int selected_char;

    PopScreenState screen;
    int active_modal; /* 0 = none, 1 = map, 2 = backpack, 3 = menu */
    PopCursorMode cursor_mode;
    popc_dom_refs_t dom;

    int view_w;
    int view_h;

    popc_door_view_t doors[POPC_MAX_DOORS];
    size_t door_count;
    int nearest_door;
    int hovered_door;

    bool key_left;
    bool key_right;
    bool key_up;
    bool key_down;
    bool key_jump;
    bool jump_queued;

    float pointer_canvas_x;
    float pointer_canvas_y;
    bool click_move_active;
    float click_target_x;
    float click_target_y;

    float walk_phase;
    float sim_elapsed;
    double fps_accum_time;
    uint32_t fps_accum_frames;
    float fps_display;
} popc_state_t;

static popc_state_t g;

/* =========================================================================
 * EM_JS Canvas2D Bridge and Host Asset / Auth Requests
 * ========================================================================= */

EM_JS(void, js_request_scene, (const char *island_ptr, const char *scene_ptr), {
    if (typeof window !== 'undefined' && typeof window.popcRequestScene === 'function') {
        window.popcRequestScene(UTF8ToString(island_ptr), UTF8ToString(scene_ptr));
    }
});

EM_JS(void, js_submit_login, (const char *user_ptr, const char *pass_ptr), {
    if (typeof window !== 'undefined' && typeof window.popcSubmitLogin === 'function') {
        window.popcSubmitLogin(UTF8ToString(user_ptr), UTF8ToString(pass_ptr));
    }
});

EM_JS(void, js_render_char_carousel, (int center_idx), {
    if (typeof window !== 'undefined' && typeof window.popcRenderCharSlots === 'function') {
        window.popcRenderCharSlots(center_idx);
    }
});

EM_JS(void, js_begin_frame, (int w, int h, int is_world), {
    var canvas = typeof document !== 'undefined' ? document.getElementById('popcCanvas') : null;
    if (!canvas) return;
    var ctx = canvas.getContext('2d');
    if (!ctx) return;
    window.__popcCtx = ctx;
    ctx.setTransform(1, 0, 0, 1, 0, 0);
    ctx.globalAlpha = 1.0;

    var grad = ctx.createLinearGradient(0, 0, 0, h);
    if (is_world) {
        grad.addColorStop(0, '#29A8FA');
        grad.addColorStop(1, '#A5E8FF');
    } else {
        grad.addColorStop(0, '#29A8FA');
        grad.addColorStop(1, '#A5E8FF');
    }
    ctx.fillStyle = grad;
    ctx.fillRect(0, 0, w, h);
});

EM_JS(void, js_draw_gaf_sprite, (float a, float b, float c, float d, float tx, float ty,
                                 float alpha, float sx, float sy, float sw, float sh,
                                 float px, float py, float elem_scale, int is_rotated), {
    if (typeof window === 'undefined') return;
    var ctx = window.__popcCtx;
    var atlas = window.__popcAtlas;
    if (!ctx || !atlas || sw <= 0 || sh <= 0) return;

    var inv = (elem_scale > 0.0001) ? (1.0 / elem_scale) : 1.0;
    ctx.save();
    ctx.globalAlpha = alpha < 0 ? 0 : (alpha > 1 ? 1 : alpha);
    ctx.setTransform(a, b, c, d, tx, ty);
    if (is_rotated) {
        ctx.translate(-px * inv, -py * inv);
        ctx.scale(inv, inv);
        ctx.translate(0, sw);
        ctx.rotate(-Math.PI * 0.5);
        ctx.drawImage(atlas, sx, sy, sw, sh, 0, 0, sw, sh);
    } else {
        ctx.drawImage(atlas, sx, sy, sw, sh, -px * inv, -py * inv, sw * inv, sh * inv);
    }
    ctx.restore();
});

EM_JS(void, js_draw_door_label, (float sx, float sy, const char *label_ptr), {
    if (typeof window === 'undefined') return;
    var ctx = window.__popcCtx;
    if (!ctx) return;
    var label = UTF8ToString(label_ptr);
    if (!label) return;

    ctx.save();
    ctx.setTransform(1, 0, 0, 1, 0, 0);
    ctx.font = '700 13px "CreativeBlock BB", "BillyBold", sans-serif';
    var tw = ctx.measureText(label).width + 22;
    var bx = sx - tw * 0.5;
    var by = sy - 118;

    ctx.fillStyle = '#ffffff';
    ctx.strokeStyle = '#1b75e8';
    ctx.lineWidth = 3;
    ctx.beginPath();
    ctx.roundRect(bx, by, tw, 28, 12);
    ctx.fill();
    ctx.stroke();

    ctx.textAlign = 'center';
    ctx.textBaseline = 'middle';
    ctx.fillStyle = '#0f4a9c';
    ctx.fillText(label, sx, by + 14);
    ctx.restore();
});

EM_JS(void, js_draw_poptropican, (float sx, float sy, int facing_left,
                                  float walk_phase, int grounded, int is_player,
                                  int skin_rgb, int hair_rgb, int shirt_rgb, int pants_rgb,
                                  const char *name_ptr), {
    if (typeof window === 'undefined') return;
    var ctx = window.__popcCtx;
    if (!ctx) return;
    var name = UTF8ToString(name_ptr);
    var dir = facing_left ? -1 : 1;

    function hex(rgb) {
        return '#' + ((rgb >>> 0) & 0xFFFFFF).toString(16).padStart(6, '0');
    }
    var skinCol = hex(skin_rgb);
    var hairCol = hex(hair_rgb);
    var shirtCol = hex(shirt_rgb);
    var pantsCol = hex(pants_rgb);

    var stride = grounded ? Math.sin(walk_phase) * 9 : 7;
    var armSwing = grounded ? Math.sin(walk_phase + Math.PI) * 7 : -10;
    var bob = grounded ? Math.abs(Math.sin(walk_phase)) * 2.5 : 0;

    ctx.save();
    ctx.setTransform(1, 0, 0, 1, 0, 0);

    /* Soft ground shadow. */
    ctx.fillStyle = 'rgba(0, 0, 0, 0.28)';
    ctx.beginPath();
    ctx.ellipse(sx, sy + 2, 17, 5, 0, 0, Math.PI * 2);
    ctx.fill();

    var y = sy - bob;

    /* Legs. */
    ctx.strokeStyle = pantsCol;
    ctx.lineWidth = 5.5;
    ctx.lineCap = 'round';
    ctx.beginPath();
    ctx.moveTo(sx - 4, y - 20);
    ctx.lineTo(sx - 4 - stride, y - 2);
    ctx.moveTo(sx + 4, y - 20);
    ctx.lineTo(sx + 4 + stride, y - 2);
    ctx.stroke();

    /* Torso. */
    ctx.fillStyle = shirtCol;
    ctx.strokeStyle = '#101828';
    ctx.lineWidth = 2;
    ctx.beginPath();
    ctx.roundRect(sx - 11, y - 42, 22, 24, 8);
    ctx.fill();
    ctx.stroke();

    /* Arms. */
    ctx.strokeStyle = skinCol;
    ctx.lineWidth = 4.5;
    ctx.beginPath();
    ctx.moveTo(sx - 10, y - 36);
    ctx.lineTo(sx - 13 - armSwing * 0.7, y - 22);
    ctx.moveTo(sx + 10, y - 36);
    ctx.lineTo(sx + 13 + armSwing * 0.7, y - 22);
    ctx.stroke();

    /* Classic oversized Poptropican head. */
    ctx.fillStyle = skinCol;
    ctx.strokeStyle = '#101828';
    ctx.lineWidth = 2.2;
    ctx.beginPath();
    ctx.arc(sx, y - 57, 16, 0, Math.PI * 2);
    ctx.fill();
    ctx.stroke();

    /* Hair cap. */
    ctx.fillStyle = hairCol;
    ctx.beginPath();
    ctx.arc(sx, y - 60, 16.4, Math.PI * 1.02, Math.PI * 1.98);
    ctx.quadraticCurveTo(sx + dir * 7, y - 82, sx - dir * 5, y - 73);
    ctx.closePath();
    ctx.fill();

    /* Eyes looking in facing direction. */
    var eyeX = sx + dir * 5;
    ctx.fillStyle = '#ffffff';
    ctx.beginPath();
    ctx.ellipse(eyeX - 3.5, y - 57, 3.4, 4.4, 0, 0, Math.PI * 2);
    ctx.ellipse(eyeX + 3.8, y - 57, 3.4, 4.4, 0, 0, Math.PI * 2);
    ctx.fill();

    ctx.fillStyle = '#111111';
    ctx.beginPath();
    ctx.arc(eyeX - 3.5 + dir * 1.3, y - 57, 1.7, 0, Math.PI * 2);
    ctx.arc(eyeX + 3.8 + dir * 1.3, y - 57, 1.7, 0, Math.PI * 2);
    ctx.fill();

    /* Smile. */
    ctx.strokeStyle = '#111111';
    ctx.lineWidth = 1.6;
    ctx.beginPath();
    ctx.arc(sx + dir * 4, y - 50, 3.8, 0.15 * Math.PI, 0.85 * Math.PI);
    ctx.stroke();

    if (is_player && name.length > 0) {
        ctx.font = '700 11px "BillyBold", "Montserrat", sans-serif';
        var nw = ctx.measureText(name).width + 14;
        ctx.fillStyle = 'rgba(15, 74, 156, 0.86)';
        ctx.strokeStyle = '#ffffff';
        ctx.lineWidth = 1.5;
        ctx.beginPath();
        ctx.roundRect(sx - nw * 0.5, y - 96, nw, 18, 9);
        ctx.fill();
        ctx.stroke();
        ctx.textAlign = 'center';
        ctx.fillStyle = '#ffffff';
        ctx.fillText(name, sx, y - 83);
    }
    ctx.restore();
});

/* =========================================================================
 * Helpers
 * ========================================================================= */

static void copy_pop_str(pop_str_t s, char *dst, size_t cap) {
    if (!dst || cap == 0) return;
    if (!s.data || s.len == 0) {
        dst[0] = '\0';
        return;
    }
    size_t n = s.len < (cap - 1) ? s.len : (cap - 1);
    memcpy(dst, s.data, n);
    dst[n] = '\0';
}

static bool parse_door_target(const char *raw, char *out_island, size_t island_cap,
                              char *out_scene, size_t scene_cap) {
    if (!raw || !raw[0]) return false;

    const char *parts[8];
    size_t lens[8];
    int count = 0;
    const char *p = raw;
    while (*p && count < 8) {
        const char *dot = strchr(p, '.');
        parts[count] = p;
        if (dot) {
            lens[count] = (size_t)(dot - p);
            p = dot + 1;
        } else {
            lens[count] = strlen(p);
            p += lens[count];
        }
        count++;
    }

    const char *isl = NULL;
    size_t isl_len = 0;
    const char *scn = NULL;
    size_t scn_len = 0;

    if (count >= 4 && lens[0] == 4 && memcmp(parts[0], "game", 4) == 0 &&
        lens[1] == 6 && memcmp(parts[1], "scenes", 6) == 0) {
        isl = parts[2];
        isl_len = lens[2];
        scn = parts[3];
        scn_len = lens[3];
    } else if (count == 2) {
        isl = parts[0];
        isl_len = lens[0];
        scn = parts[1];
        scn_len = lens[1];
    } else {
        return false;
    }

    if (isl_len == 0 || scn_len == 0) return false;
    size_t n1 = isl_len < (island_cap - 1) ? isl_len : (island_cap - 1);
    size_t n2 = scn_len < (scene_cap - 1) ? scn_len : (scene_cap - 1);
    memcpy(out_island, isl, n1);
    out_island[n1] = '\0';
    memcpy(out_scene, scn, n2);
    out_scene[n2] = '\0';
    return true;
}

static void bind_dom_handles(void) {
    g.dom.title_screen     = pop_dom_by_id("popTitleScreen");
    g.dom.login_modal      = pop_dom_by_id("popLoginModal");
    g.dom.login_user       = pop_dom_by_id("popLoginUser");
    g.dom.login_pass       = pop_dom_by_id("popLoginPass");
    g.dom.login_err        = pop_dom_by_id("popLoginErr");
    g.dom.loading_overlay  = pop_dom_by_id("popLoadingOverlay");
    g.dom.loading_label    = pop_dom_by_id("popLoadingLabel");
    g.dom.world_hud        = pop_dom_by_id("popWorldHud");
    g.dom.hud_location     = pop_dom_by_id("popHudLocation");
    g.dom.map_modal        = pop_dom_by_id("popMapModal");
    g.dom.backpack_modal   = pop_dom_by_id("popBackpackModal");
    g.dom.menu_modal       = pop_dom_by_id("popMenuModal");
    g.dom.menu_player_name = pop_dom_by_id("popMenuPlayerName");
    g.dom.char_name_label  = pop_dom_by_id("popCharNameLabel");
}

static void set_cursor_if_changed(PopCursorMode mode) {
    if (g.cursor_mode != mode) {
        g.cursor_mode = mode;
        pop_dom_set_cursor(mode);
    }
}

static void sync_ui_dom(void) {
    bool show_title = (g.screen == POP_SCREEN_TITLE || g.screen == POP_SCREEN_LOGIN);
    pop_dom_set_display(g.dom.title_screen,    show_title ? "flex" : "none");
    pop_dom_set_display(g.dom.login_modal,     g.screen == POP_SCREEN_LOGIN ? "flex" : "none");
    pop_dom_set_display(g.dom.loading_overlay, g.screen == POP_SCREEN_LOADING ? "flex" : "none");
    pop_dom_set_display(g.dom.world_hud,       g.screen == POP_SCREEN_WORLD ? "flex" : "none");

    pop_dom_set_display(g.dom.map_modal,      (g.screen == POP_SCREEN_WORLD && g.active_modal == 1) ? "flex" : "none");
    pop_dom_set_display(g.dom.backpack_modal, (g.screen == POP_SCREEN_WORLD && g.active_modal == 2) ? "flex" : "none");
    pop_dom_set_display(g.dom.menu_modal,     (g.screen == POP_SCREEN_WORLD && g.active_modal == 3) ? "flex" : "none");

    if (g.screen == POP_SCREEN_LOADING) {
        set_cursor_if_changed(POP_CURSOR_LOADING);
    } else if (g.screen != POP_SCREEN_WORLD) {
        set_cursor_if_changed(POP_CURSOR_DEFAULT);
    }

    char loc[140];
    snprintf(loc, sizeof(loc), "%s / %s", g.island, g.scene_name);
    pop_dom_set_text(g.dom.hud_location, loc);
    pop_dom_set_text(g.dom.menu_player_name, g.player_name);
    pop_dom_set_text(g.dom.char_name_label, k_char_presets[g.selected_char].name);
}

static void begin_scene_travel(const char *island, const char *scene_name) {
    snprintf(g.island, sizeof(g.island), "%s", (island && island[0]) ? island : "hub");
    snprintf(g.scene_name, sizeof(g.scene_name), "%s",
             (scene_name && scene_name[0]) ? scene_name : "homeHub");
    g.active_modal = 0;
    g.screen = POP_SCREEN_LOADING;

    char msg[160];
    snprintf(msg, sizeof(msg), "Traveling to %s / %s...", g.island, g.scene_name);
    pop_dom_set_text(g.dom.loading_label, msg);
    sync_ui_dom();

    js_request_scene(g.island, g.scene_name);
}

static void build_scene_doors(void) {
    g.door_count = 0;
    g.nearest_door = -1;
    g.hovered_door = -1;

    float left = g.scene.bounds.left;
    float right = g.scene.bounds.right;
    float top = g.scene.bounds.top;
    float bottom = g.scene.bounds.bottom;

    size_t n_doors = g.scene.door_count;
    if (n_doors > POPC_MAX_DOORS) n_doors = POPC_MAX_DOORS;

    int edge_door_idx = 0;
    for (size_t i = 0; i < n_doors; i++) {
        const pop_door_t *D = &g.scene.doors[i];
        popc_door_view_t *V = &g.doors[g.door_count];
        memset(V, 0, sizeof(*V));

        copy_pop_str(D->id, V->id, sizeof(V->id));
        copy_pop_str(D->label_text, V->label, sizeof(V->label));
        if (V->label[0] == '\0') {
            snprintf(V->label, sizeof(V->label), "%s", V->id[0] ? V->id : "ENTER");
        }
        copy_pop_str(D->target_scene, V->target_raw, sizeof(V->target_raw));
        V->has_target = parse_door_target(
            V->target_raw,
            V->target_island, sizeof(V->target_island),
            V->target_scene, sizeof(V->target_scene)
        );

        float dx = D->x;
        float dy = D->y;
        if (fabsf(dx) < 1.0f && fabsf(dy) < 1.0f) {
            dx = (edge_door_idx % 2 == 0) ? (left + 110.0f) : (right - 110.0f);
            dy = bottom;
            edge_door_idx++;
        } else {
            if (dx < left + 40.0f) dx = left + 40.0f;
            if (dx > right - 40.0f) dx = right - 40.0f;
            if (dy > bottom || dy < top + 80.0f) dy = bottom;
        }
        V->x = dx;
        V->y = dy;
        g.door_count++;
    }
}

static void draw_gaf_layer(int slot, float cam_x, float cam_y) {
    if (slot < 0 || slot >= POPC_MAX_GAF_LAYERS || !g.gaf_loaded[slot]) {
        return;
    }
    const PopGafScene *L = &g.gaf_layers[slot];
    for (size_t i = 0; i < L->placement_count; i++) {
        const PopGafPlacement *p = &L->placements[i];
        if (p->element_index < 0 || (size_t)p->element_index >= L->element_count) {
            continue;
        }
        const PopGafAtlasElement *el = &L->elements[p->element_index];
        js_draw_gaf_sprite(
            p->a, p->b, p->c, p->d,
            p->tx - cam_x, p->ty - cam_y,
            p->alpha,
            el->x, el->y, el->w, el->h,
            el->pivot_x, el->pivot_y,
            el->scale,
            el->is_rotated ? 1 : 0
        );
    }
}

/* =========================================================================
 * Exported WASM API
 * ========================================================================= */

EMSCRIPTEN_KEEPALIVE
int popc_init(int view_w, int view_h) {
    if (!g.arenas_ready) {
        if (!pop_arena_init(&g.scene_arena, POPC_SCENE_ARENA_BYTES) ||
            !pop_arena_init(&g.gaf_arena, POPC_GAF_ARENA_BYTES)) {
            return 0;
        }
        g.arenas_ready = true;
    } else {
        pop_arena_reset(&g.scene_arena);
        pop_arena_reset(&g.gaf_arena);
    }

    g.view_w = view_w > 0 ? view_w : 960;
    g.view_h = view_h > 0 ? view_h : 540;
    g.scene_loaded = false;
    memset(g.gaf_loaded, 0, sizeof(g.gaf_loaded));
    g.door_count = 0;
    g.nearest_door = -1;
    g.hovered_door = -1;
    g.selected_char = 0;
    snprintf(g.island, sizeof(g.island), "hub");
    snprintf(g.scene_name, sizeof(g.scene_name), "homeHub");
    snprintf(g.player_name, sizeof(g.player_name), "%s", k_char_presets[0].name);
    g.screen = POP_SCREEN_TITLE;
    g.active_modal = 0;
    g.cursor_mode = POP_CURSOR_DEFAULT;
    g.fps_display = 60.0f;
    g.fps_accum_time = 0.0;
    g.fps_accum_frames = 0;

    bind_dom_handles();
    js_render_char_carousel(g.selected_char);
    sync_ui_dom();
    pop_dom_set_cursor(POP_CURSOR_DEFAULT);
    return 1;
}

EMSCRIPTEN_KEEPALIVE
void popc_resize(int view_w, int view_h) {
    if (view_w <= 0 || view_h <= 0) return;
    g.view_w = view_w;
    g.view_h = view_h;
    if (g.scene_loaded) {
        g.eng.camera.view_w = (float)view_w;
        g.eng.camera.view_h = (float)view_h;
    }
}

EMSCRIPTEN_KEEPALIVE
int popc_load_bundle(const char *island, const char *scene_name,
                     const uint8_t *xml_bytes, int xml_len) {
    if (!g.arenas_ready || !xml_bytes || xml_len <= 0) {
        return 0;
    }

    snprintf(g.island, sizeof(g.island), "%s", (island && island[0]) ? island : "hub");
    snprintf(g.scene_name, sizeof(g.scene_name), "%s",
             (scene_name && scene_name[0]) ? scene_name : "homeHub");

    FILE *fp = fopen("/scene.bundle.xml", "wb");
    if (!fp) return 0;
    size_t written = fwrite(xml_bytes, 1, (size_t)xml_len, fp);
    fclose(fp);
    if (written != (size_t)xml_len) return 0;

    pop_arena_reset(&g.scene_arena);
    pop_arena_reset(&g.gaf_arena);
    memset(&g.scene, 0, sizeof(g.scene));
    memset(g.gaf_layers, 0, sizeof(g.gaf_layers));
    memset(g.gaf_loaded, 0, sizeof(g.gaf_loaded));

    if (!pop_scene_load_bundle(&g.scene_arena, "/scene.bundle.xml", &g.scene)) {
        g.scene_loaded = false;
        return 0;
    }

    pop_engine_init(&g.eng, &g.scene, (float)g.view_w, (float)g.view_h);
    build_scene_doors();

    g.scene_loaded = true;
    g.click_move_active = false;
    g.walk_phase = 0.0f;
    pop_engine_sample_render(&g.eng, &g.render);
    return 1;
}

EMSCRIPTEN_KEEPALIVE
int popc_load_gaf_layer(int layer_slot, const uint8_t *payload, int payload_len) {
    if (!g.arenas_ready || layer_slot < 0 || layer_slot >= POPC_MAX_GAF_LAYERS ||
        !payload || payload_len <= 0) {
        return -1;
    }
    PopGafScene parsed;
    if (!pop_gaf_parse(&g.gaf_arena, payload, (size_t)payload_len, &parsed)) {
        return -1;
    }
    g.gaf_layers[layer_slot] = parsed;
    g.gaf_loaded[layer_slot] = true;
    return (int)parsed.placement_count;
}

EMSCRIPTEN_KEEPALIVE
void popc_scene_ready(void) {
    if (!g.scene_loaded) return;
    g.screen = POP_SCREEN_WORLD;
    g.active_modal = 0;
    sync_ui_dom();
    set_cursor_if_changed(POP_CURSOR_DEFAULT);
}

EMSCRIPTEN_KEEPALIVE
void popc_login_result(int ok, const char *username, const char *island,
                       const char *scene_name, const char *err_msg) {
    if (!ok) {
        pop_dom_set_text(g.dom.login_err,
                         (err_msg && err_msg[0]) ? err_msg : "Invalid username or password.");
        g.screen = POP_SCREEN_LOGIN;
        sync_ui_dom();
        return;
    }
    pop_dom_set_text(g.dom.login_err, "");
    if (username && username[0]) {
        snprintf(g.player_name, sizeof(g.player_name), "%s", username);
    }
    const char *dst_isl = (island && island[0]) ? island : "hub";
    const char *dst_scn = (scene_name && scene_name[0]) ? scene_name : "homeHub";
    begin_scene_travel(dst_isl, dst_scn);
}

EMSCRIPTEN_KEEPALIVE
void popc_ui_event(int event_id) {
    switch ((PopUiEvent)event_id) {
        case POP_UI_PLAY_NOW:
            snprintf(g.player_name, sizeof(g.player_name), "%s",
                     k_char_presets[g.selected_char].name);
            begin_scene_travel("hub", "homeHub");
            break;

        case POP_UI_OPEN_LOGIN:
            pop_dom_set_text(g.dom.login_err, "");
            g.screen = POP_SCREEN_LOGIN;
            sync_ui_dom();
            pop_dom_focus(g.dom.login_user);
            break;

        case POP_UI_CLOSE_LOGIN:
            g.screen = POP_SCREEN_TITLE;
            sync_ui_dom();
            break;

        case POP_UI_SUBMIT_LOGIN: {
            char user[96];
            char pass[96];
            pop_dom_get_value(g.dom.login_user, user, sizeof(user));
            pop_dom_get_value(g.dom.login_pass, pass, sizeof(pass));
            if (user[0] == '\0' || pass[0] == '\0') {
                pop_dom_set_text(g.dom.login_err, "Enter both username and password.");
                return;
            }
            pop_dom_set_text(g.dom.login_err, "Signing in...");
            set_cursor_if_changed(POP_CURSOR_LOADING);
            js_submit_login(user, pass);
            break;
        }

        case POP_UI_CHAR_PREV:
            g.selected_char = (g.selected_char + 5) % 6;
            js_render_char_carousel(g.selected_char);
            sync_ui_dom();
            break;

        case POP_UI_CHAR_NEXT:
            g.selected_char = (g.selected_char + 1) % 6;
            js_render_char_carousel(g.selected_char);
            sync_ui_dom();
            break;

        case POP_UI_CHAR_PICK_0:
            g.selected_char = (g.selected_char + 5) % 6;
            js_render_char_carousel(g.selected_char);
            sync_ui_dom();
            break;

        case POP_UI_CHAR_PICK_1:
            /* Center character already selected. */
            break;

        case POP_UI_CHAR_PICK_2:
            g.selected_char = (g.selected_char + 1) % 6;
            js_render_char_carousel(g.selected_char);
            sync_ui_dom();
            break;

        case POP_UI_HUD_MAP:
            g.active_modal = (g.active_modal == 1) ? 0 : 1;
            sync_ui_dom();
            break;

        case POP_UI_HUD_BACKPACK:
            g.active_modal = (g.active_modal == 2) ? 0 : 2;
            sync_ui_dom();
            break;

        case POP_UI_HUD_MENU:
            g.active_modal = (g.active_modal == 3) ? 0 : 3;
            sync_ui_dom();
            break;

        case POP_UI_CLOSE_MODAL:
            g.active_modal = 0;
            sync_ui_dom();
            break;

        case POP_UI_TRAVEL_HUB:       begin_scene_travel("hub", "homeHub"); break;
        case POP_UI_TRAVEL_CARROT:    begin_scene_travel("carrot", "mainStreet"); break;
        case POP_UI_TRAVEL_MYTH:      begin_scene_travel("myth", "mainStreet"); break;
        case POP_UI_TRAVEL_TIME:      begin_scene_travel("time", "mainStreet"); break;
        case POP_UI_TRAVEL_FAIRYTALE: begin_scene_travel("fairytale", "mainStreet"); break;
        case POP_UI_TRAVEL_GOOFBALL:  begin_scene_travel("goofball", "mainStreet"); break;
        case POP_UI_TRAVEL_PRISON:    begin_scene_travel("prison", "mainStreet"); break;
        case POP_UI_TRAVEL_JADE:      begin_scene_travel("jadeScarab", "mainStreet"); break;

        case POP_UI_BACK_TO_TITLE:
            g.active_modal = 0;
            g.screen = POP_SCREEN_TITLE;
            sync_ui_dom();
            break;

        default:
            break;
    }
}

EMSCRIPTEN_KEEPALIVE
void popc_key(int key_code, int down) {
    if (g.screen != POP_SCREEN_WORLD || g.active_modal != 0) {
        if (down && key_code == 27 && g.active_modal != 0) {
            g.active_modal = 0;
            sync_ui_dom();
        }
        return;
    }

    bool is_down = (down != 0);
    switch (key_code) {
        case 37:
        case 65:
            g.key_left = is_down;
            if (is_down) g.click_move_active = false;
            break;
        case 39:
        case 68:
            g.key_right = is_down;
            if (is_down) g.click_move_active = false;
            break;
        case 38:
        case 87:
            g.key_up = is_down;
            if (is_down) g.jump_queued = true;
            break;
        case 32:
            g.key_jump = is_down;
            if (is_down) g.jump_queued = true;
            break;
        case 40:
        case 83:
            g.key_down = is_down;
            break;
        case 69:
        case 13:
            if (is_down && g.nearest_door >= 0 && g.doors[g.nearest_door].has_target) {
                begin_scene_travel(g.doors[g.nearest_door].target_island,
                                   g.doors[g.nearest_door].target_scene);
            }
            break;
        default:
            break;
    }
}

EMSCRIPTEN_KEEPALIVE
void popc_pointer(float canvas_x, float canvas_y, int event_type) {
    g.pointer_canvas_x = canvas_x;
    g.pointer_canvas_y = canvas_y;
    if (g.screen != POP_SCREEN_WORLD || !g.scene_loaded || g.active_modal != 0) {
        return;
    }

    float world_x = canvas_x + g.render.camera_x;
    float world_y = canvas_y + g.render.camera_y;

    g.hovered_door = -1;
    for (size_t i = 0; i < g.door_count; i++) {
        const popc_door_view_t *D = &g.doors[i];
        if (world_x >= D->x - 44.0f && world_x <= D->x + 44.0f &&
            world_y >= D->y - 110.0f && world_y <= D->y + 16.0f) {
            g.hovered_door = (int)i;
            break;
        }
    }

    if (g.hovered_door >= 0) {
        set_cursor_if_changed(POP_CURSOR_HAND);
    } else if (g.click_move_active) {
        set_cursor_if_changed(POP_CURSOR_TARGET);
    } else {
        set_cursor_if_changed(POP_CURSOR_DEFAULT);
    }

    if (event_type == 1) {
        if (g.hovered_door >= 0 && g.doors[g.hovered_door].has_target) {
            begin_scene_travel(g.doors[g.hovered_door].target_island,
                               g.doors[g.hovered_door].target_scene);
            return;
        }
        g.click_move_active = true;
        g.click_target_x = world_x;
        g.click_target_y = world_y;
        set_cursor_if_changed(POP_CURSOR_TARGET);
    }
}

EMSCRIPTEN_KEEPALIVE
void popc_frame(double raw_dt) {
    if (raw_dt < 0.0) raw_dt = 0.0;
    if (raw_dt > POP_MAX_FRAME_DT) raw_dt = POP_MAX_FRAME_DT;

    g.fps_accum_time += raw_dt;
    g.fps_accum_frames++;
    if (g.fps_accum_time >= 0.25) {
        float inst = (float)((double)g.fps_accum_frames / g.fps_accum_time);
        g.fps_display = g.fps_display * 0.35f + inst * 0.65f;
        g.fps_accum_time = 0.0;
        g.fps_accum_frames = 0;
    }
    g.sim_elapsed += (float)raw_dt;

    if (g.screen != POP_SCREEN_WORLD || !g.scene_loaded) {
        js_begin_frame(g.view_w, g.view_h, 0);
        return;
    }

    pop_input_t input;
    input.move_x = 0.0f;
    input.jump = g.jump_queued || g.key_jump || g.key_up;
    g.jump_queued = false;

    if (g.active_modal == 0) {
        if (g.key_left) input.move_x -= 1.0f;
        if (g.key_right) input.move_x += 1.0f;

        if (g.click_move_active && fabsf(input.move_x) < 0.01f) {
            float dx = g.click_target_x - g.eng.player.x;
            if (fabsf(dx) < 16.0f) {
                g.click_move_active = false;
                if (g.hovered_door < 0) set_cursor_if_changed(POP_CURSOR_DEFAULT);
            } else {
                input.move_x = (dx > 0.0f) ? 1.0f : -1.0f;
                if (g.click_target_y < g.eng.player.y - 72.0f && g.eng.player.grounded) {
                    input.jump = true;
                }
            }
        }
    }

    double rem = raw_dt;
    while (rem > 0.0) {
        double slice = rem > POP_FIXED_DT ? POP_FIXED_DT : rem;
        uint32_t ticks = pop_engine_step(&g.eng, slice, &input);
        if (ticks > 0) {
            if (fabsf(g.eng.player.vx) > 5.0f && g.eng.player.grounded) {
                g.walk_phase += 0.28f;
            } else {
                g.walk_phase *= 0.85f;
            }
            input.jump = false;
        }
        rem -= slice;
    }

    pop_engine_sample_render(&g.eng, &g.render);

    float cam_x = g.render.camera_x;
    float cam_y = g.render.camera_y;

    g.nearest_door = -1;
    float best_dist = 96.0f;
    for (size_t i = 0; i < g.door_count; i++) {
        float dx = g.render.player_x - g.doors[i].x;
        float dy = g.render.player_y - g.doors[i].y;
        float dist = sqrtf(dx * dx + dy * dy);
        if (dist < best_dist) {
            best_dist = dist;
            g.nearest_door = (int)i;
        }
    }

    js_begin_frame(g.view_w, g.view_h, 1);

    /* Real Poptropica GAF scene layers behind characters. */
    draw_gaf_layer(POPC_LAYER_BACKDROP, cam_x, cam_y);
    draw_gaf_layer(POPC_LAYER_CLOUDS, cam_x, cam_y);
    draw_gaf_layer(POPC_LAYER_BACKGROUND, cam_x, cam_y);
    draw_gaf_layer(POPC_LAYER_INTERACTIVE, cam_x, cam_y);
    draw_gaf_layer(POPC_LAYER_INTERACTIVE2, cam_x, cam_y);
    draw_gaf_layer(POPC_LAYER_INTERACTIVE3, cam_x, cam_y);

    /* Scene NPCs. */
    for (size_t i = 0; i < g.render.npc_count && i < g.scene.npc_count; i++) {
        const pop_npc_t *N = &g.scene.npcs[i];
        if (fabsf(g.render.npc_x[i]) < 1.0f && fabsf(g.render.npc_y[i]) < 1.0f) continue;

        bool dup = false;
        for (size_t j = 0; j < i; j++) {
            if (pop_str_eq_slice(N->id, g.scene.npcs[j].id) &&
                fabsf(g.render.npc_x[i] - g.render.npc_x[j]) < 4.0f &&
                fabsf(g.render.npc_y[i] - g.render.npc_y[j]) < 4.0f) {
                dup = true;
                break;
            }
        }
        if (dup) continue;

        float sx = g.render.npc_x[i] - cam_x;
        float sy = g.render.npc_y[i] - cam_y;
        if (sx < -80.0f || sx > (float)g.view_w + 80.0f) continue;

        uint32_t skin = N->skin_color != 0u ? (N->skin_color & 0xFFFFFFu) : 0xF5CFA0u;
        uint32_t hair = N->hair_color != 0u ? (N->hair_color & 0xFFFFFFu) : 0x4A3123u;
        float npc_phase = (g.eng.npcs[i].range_x > 0.0f) ? (g.sim_elapsed * 6.5f) : 0.0f;
        js_draw_poptropican(sx, sy, g.eng.npcs[i].body.facing_left ? 1 : 0,
                            npc_phase, 1, 0, (int)skin, (int)hair, 0x64748B, 0x283244, "");
    }

    /* Playable Poptropican character. */
    const popc_char_preset_t *preset = &k_char_presets[g.selected_char];
    js_draw_poptropican(
        g.render.player_x - cam_x, g.render.player_y - cam_y,
        g.eng.player.facing_left ? 1 : 0, g.walk_phase,
        g.eng.player.grounded ? 1 : 0, 1,
        (int)preset->skin_rgb, (int)preset->hair_rgb,
        (int)preset->shirt_rgb, (int)preset->pants_rgb,
        g.player_name
    );

    /* Real Poptropica foreground GAF layer on top of characters. */
    draw_gaf_layer(POPC_LAYER_FOREGROUND, cam_x, cam_y);

    /* Contextual door sign only when hovering or standing at a door. */
    int active_door = g.hovered_door >= 0 ? g.hovered_door : g.nearest_door;
    if (active_door >= 0 && (size_t)active_door < g.door_count) {
        const popc_door_view_t *D = &g.doors[active_door];
        js_draw_door_label(D->x - cam_x, D->y - cam_y, D->label);
    }
}

EMSCRIPTEN_KEEPALIVE
int popc_get_stats(char *out_buf, int buf_len) {
    if (!out_buf || buf_len <= 0) return 0;

    size_t gaf_layers = 0;
    size_t gaf_elements = 0;
    size_t gaf_placements = 0;
    for (int i = 0; i < POPC_MAX_GAF_LAYERS; i++) {
        if (g.gaf_loaded[i]) {
            gaf_layers++;
            gaf_elements += g.gaf_layers[i].element_count;
            gaf_placements += g.gaf_layers[i].placement_count;
        }
    }

    int n = snprintf(
        out_buf, (size_t)buf_len,
        "{\"fps\":%.1f,\"screen\":%d,\"ticks\":%llu,\"xmlNodes\":%zu,"
        "\"gafLayers\":%zu,\"gafElements\":%zu,\"gafPlacements\":%zu,"
        "\"island\":\"%s\",\"scene\":\"%s\",\"playerX\":%.1f,\"playerY\":%.1f}",
        g.fps_display,
        (int)g.screen,
        (unsigned long long)g.eng.tick_count,
        g.scene.xml_nodes_parsed,
        gaf_layers,
        gaf_elements,
        gaf_placements,
        g.island,
        g.scene_name,
        g.render.player_x,
        g.render.player_y
    );
    return n > 0 ? n : 0;
}
