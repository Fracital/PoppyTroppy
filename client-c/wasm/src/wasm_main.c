#include "pop_arena.h"
#include "pop_engine.h"
#include "pop_scene.h"
#include "pop_xml.h"

#include <emscripten/emscripten.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define POPC_ARENA_BYTES (4u * 1024u * 1024u)
#define POPC_MAX_HITS    64
#define POPC_MAX_DOORS   32
#define POPC_STR_CAP     128

typedef enum {
    POPC_HIT_PLATFORM = 0,
    POPC_HIT_CLIMB    = 1,
    POPC_HIT_WALL     = 2,
    POPC_HIT_CEILING  = 3,
    POPC_HIT_OTHER    = 4
} popc_hit_kind_t;

typedef struct {
    float x;
    float y;
    float w;
    float h;
    uint32_t color;
    popc_hit_kind_t kind;
    char id[48];
    char type[24];
} popc_hit_rect_t;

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
    pop_arena_t arena;
    bool arena_ready;

    pop_scene_t scene;
    bool scene_loaded;
    pop_engine_t eng;
    pop_render_state_t render;

    char island[64];
    char scene_name[64];

    int view_w;
    int view_h;

    /* Synthesized interactive hit geometry derived from parsed scene.hits. */
    popc_hit_rect_t hits[POPC_MAX_HITS];
    size_t hit_count;

    /* Normalized door positions and parsed target island/scene names. */
    popc_door_view_t doors[POPC_MAX_DOORS];
    size_t door_count;
    int nearest_door;
    int hovered_door;

    /* Input state. */
    bool key_left;
    bool key_right;
    bool key_up;
    bool key_down;
    bool key_jump;
    bool jump_queued;
    bool on_climb;
    float drop_through_timer;

    /* Pointer and click-to-move state. */
    float pointer_canvas_x;
    float pointer_canvas_y;
    bool click_move_active;
    float click_target_x;
    float click_target_y;

    /* Animation and FPS telemetry. */
    float walk_phase;
    float sim_elapsed;
    double fps_accum_time;
    uint32_t fps_accum_frames;
    float fps_display;
} popc_state_t;

static popc_state_t g;

/* =========================================================================
 * EM_JS Canvas2D Bridge and Scene Transition Callback
 * ========================================================================= */

EM_JS(void, js_request_scene, (const char *island_ptr, const char *scene_ptr), {
    if (typeof window !== 'undefined' && typeof window.popcRequestScene === 'function') {
        window.popcRequestScene(UTF8ToString(island_ptr), UTF8ToString(scene_ptr));
    }
});

EM_JS(void, js_begin_frame, (int w, int h, int theme_id, float cam_x, float sim_t), {
    var canvas = document.getElementById('popcCanvas');
    if (!canvas) return;
    var ctx = canvas.getContext('2d');
    if (!ctx) return;
    window.__popcCtx = ctx;

    var palettes = [
        ['#0f2b5c', '#2c6fb8', '#8ad0f5'], /* 0: hub */
        ['#26143b', '#5d2b6c', '#e68c5c'], /* 1: carrot */
        ['#1b355e', '#4c7fb8', '#f5dfa6'], /* 2: myth */
        ['#0b1026', '#1e2c5c', '#5b72b5'], /* 3: time */
        ['#122e2d', '#28645d', '#98d6a8'], /* 4: fairytale */
        ['#233b6e', '#5694d6', '#ffcb80'], /* 5: goofball */
        ['#141920', '#2b3440', '#637180'], /* 6: prison */
        ['#3b2410', '#965d24', '#f2cf7e']  /* 7: jadeScarab */
    ];
    var p = palettes[theme_id % palettes.length];
    var grad = ctx.createLinearGradient(0, 0, 0, h);
    grad.addColorStop(0, p[0]);
    grad.addColorStop(0.58, p[1]);
    grad.addColorStop(1, p[2]);
    ctx.fillStyle = grad;
    ctx.fillRect(0, 0, w, h);

    /* Distant drifting clouds / atmospheric bands. */
    ctx.fillStyle = 'rgba(255, 255, 255, 0.08)';
    for (var i = 0; i < 6; i++) {
        var cx = ((i * 290 - cam_x * 0.08 + sim_t * (6 + i)) % (w + 320)) - 160;
        if (cx < -160) cx += w + 320;
        var cy = 58 + (i % 3) * 44;
        ctx.beginPath();
        ctx.ellipse(cx, cy, 88 + (i % 2) * 28, 22, 0, 0, Math.PI * 2);
        ctx.fill();
    }

    /* Distant rolling horizon silhouette. */
    ctx.fillStyle = 'rgba(10, 14, 24, 0.28)';
    ctx.beginPath();
    ctx.moveTo(0, h);
    for (var x = 0; x <= w + 40; x += 40) {
        var wx = x + cam_x * 0.14;
        var hy = h * 0.72 + Math.sin(wx * 0.004) * 28 + Math.cos(wx * 0.009) * 16;
        ctx.lineTo(x, hy);
    }
    ctx.lineTo(w, h);
    ctx.closePath();
    ctx.fill();
});

EM_JS(void, js_draw_layer_card, (float sx, float sy, float sw, float sh,
                                 const char *asset_ptr, const char *meta_ptr,
                                 int is_hit, int idx), {
    var ctx = window.__popcCtx;
    if (!ctx) return;
    var asset = UTF8ToString(asset_ptr);
    var meta = UTF8ToString(meta_ptr);

    ctx.save();
    ctx.fillStyle = is_hit ? 'rgba(232, 237, 88, 0.08)' : 'rgba(12, 18, 30, 0.34)';
    ctx.strokeStyle = is_hit ? 'rgba(232, 237, 88, 0.38)' : 'rgba(154, 209, 245, 0.25)';
    ctx.lineWidth = 1;
    ctx.beginPath();
    ctx.roundRect(sx, sy, sw, sh, 6);
    ctx.fill();
    ctx.stroke();

    ctx.fillStyle = is_hit ? '#e8ed58' : '#9ad1f5';
    ctx.font = '600 11px ui-monospace, SFMono-Regular, Menlo, monospace';
    ctx.fillText('L' + idx + ' ' + asset, sx + 8, sy + 16);
    if (meta.length > 0) {
        ctx.fillStyle = 'rgba(255, 255, 255, 0.62)';
        ctx.font = '500 10px ui-monospace, SFMono-Regular, Menlo, monospace';
        ctx.fillText(meta, sx + 8, sy + 30);
    }
    ctx.restore();
});

EM_JS(void, js_draw_ground, (float sx, float sy, float sw, float sh), {
    var ctx = window.__popcCtx;
    if (!ctx) return;

    ctx.save();
    var grad = ctx.createLinearGradient(0, sy, 0, sy + sh);
    grad.addColorStop(0, '#2a3748');
    grad.addColorStop(1, '#121821');
    ctx.fillStyle = grad;
    ctx.fillRect(sx, sy, sw, sh);

    ctx.fillStyle = '#4ca9fb';
    ctx.fillRect(sx, sy, sw, 3);

    /* Subtle ground distance ticks every 200 world px. */
    ctx.fillStyle = 'rgba(255, 255, 255, 0.14)';
    var step = 200;
    for (var x = sx; x < sx + sw; x += step) {
        ctx.fillRect(x, sy + 3, 2, 12);
    }
    ctx.restore();
});

EM_JS(void, js_draw_hit, (float sx, float sy, float sw, float sh,
                          int kind, int rgb, const char *label_ptr), {
    var ctx = window.__popcCtx;
    if (!ctx) return;
    var label = UTF8ToString(label_ptr);
    var r = (rgb >> 16) & 255;
    var g = (rgb >> 8) & 255;
    var b = rgb & 255;

    ctx.save();
    if (kind === 1) {
        /* Climb ladder. */
        ctx.strokeStyle = 'rgba(' + r + ',' + g + ',' + b + ',0.92)';
        ctx.fillStyle = 'rgba(' + r + ',' + g + ',' + b + ',0.16)';
        ctx.fillRect(sx, sy, sw, sh);
        ctx.lineWidth = 3;
        ctx.beginPath();
        ctx.moveTo(sx + 4, sy);
        ctx.lineTo(sx + 4, sy + sh);
        ctx.moveTo(sx + sw - 4, sy);
        ctx.lineTo(sx + sw - 4, sy + sh);
        for (var ry = sy + 14; ry < sy + sh - 6; ry += 18) {
            ctx.moveTo(sx + 4, ry);
            ctx.lineTo(sx + sw - 4, ry);
        }
        ctx.stroke();
    } else if (kind === 2) {
        /* Wall hit. */
        ctx.fillStyle = 'rgba(' + r + ',' + g + ',' + b + ',0.32)';
        ctx.strokeStyle = 'rgba(' + r + ',' + g + ',' + b + ',0.9)';
        ctx.lineWidth = 2;
        ctx.fillRect(sx, sy, sw, sh);
        ctx.strokeRect(sx, sy, sw, sh);
    } else if (kind === 3) {
        /* Ceiling hit. */
        ctx.fillStyle = 'rgba(' + r + ',' + g + ',' + b + ',0.28)';
        ctx.strokeStyle = 'rgba(' + r + ',' + g + ',' + b + ',0.85)';
        ctx.lineWidth = 2;
        ctx.fillRect(sx, sy, sw, sh);
        ctx.strokeRect(sx, sy, sw, sh);
    } else {
        /* Platform hit. */
        ctx.fillStyle = 'rgba(' + r + ',' + g + ',' + b + ',0.42)';
        ctx.beginPath();
        ctx.roundRect(sx, sy, sw, sh, 4);
        ctx.fill();
        ctx.fillStyle = 'rgb(' + r + ',' + g + ',' + b + ')';
        ctx.fillRect(sx + 2, sy, sw - 4, 4);
        ctx.strokeStyle = 'rgba(255, 255, 255, 0.35)';
        ctx.lineWidth = 1;
        ctx.strokeRect(sx, sy, sw, sh);
    }

    ctx.fillStyle = '#ffffff';
    ctx.font = '600 10px ui-monospace, SFMono-Regular, Menlo, monospace';
    ctx.fillText(label, sx + 6, sy - 5);
    ctx.restore();
});

EM_JS(void, js_draw_door, (float sx, float sy, const char *label_ptr,
                           const char *target_ptr, int highlighted, int valid_target), {
    var ctx = window.__popcCtx;
    if (!ctx) return;
    var label = UTF8ToString(label_ptr);
    var target = UTF8ToString(target_ptr);
    var dw = 54;
    var dh = 82;
    var left = sx - dw * 0.5;
    var top = sy - dh;

    ctx.save();
    if (highlighted) {
        ctx.shadowColor = '#e8ed58';
        ctx.shadowBlur = 16;
    }

    /* Archway door frame. */
    ctx.fillStyle = highlighted ? 'rgba(232, 237, 88, 0.25)' : 'rgba(18, 28, 44, 0.82)';
    ctx.strokeStyle = highlighted ? '#e8ed58' : (valid_target ? '#4ca9fb' : '#888888');
    ctx.lineWidth = highlighted ? 2.5 : 2;
    ctx.beginPath();
    ctx.moveTo(left, sy);
    ctx.lineTo(left, top + 24);
    ctx.arc(sx, top + 24, dw * 0.5, Math.PI, 0, false);
    ctx.lineTo(left + dw, sy);
    ctx.closePath();
    ctx.fill();
    ctx.stroke();
    ctx.shadowBlur = 0;

    /* Door knob. */
    ctx.fillStyle = '#e8ed58';
    ctx.beginPath();
    ctx.arc(left + dw - 12, top + dh * 0.58, 3.5, 0, Math.PI * 2);
    ctx.fill();

    /* Sign above door. */
    ctx.font = '700 11px system-ui, -apple-system, sans-serif';
    var tw = Math.max(ctx.measureText(label).width, ctx.measureText(target).width) + 16;
    ctx.fillStyle = 'rgba(0, 0, 0, 0.78)';
    ctx.strokeStyle = highlighted ? '#e8ed58' : 'rgba(255, 255, 255, 0.35)';
    ctx.lineWidth = 1;
    ctx.beginPath();
    ctx.roundRect(sx - tw * 0.5, top - 34, tw, 28, 4);
    ctx.fill();
    ctx.stroke();

    ctx.textAlign = 'center';
    ctx.fillStyle = highlighted ? '#e8ed58' : '#ffffff';
    ctx.fillText(label, sx, top - 21);
    ctx.fillStyle = '#9ad1f5';
    ctx.font = '500 9px ui-monospace, SFMono-Regular, Menlo, monospace';
    ctx.fillText(target, sx, top - 10);

    if (highlighted && valid_target) {
        ctx.fillStyle = '#e8ed58';
        ctx.font = '700 10px ui-monospace, SFMono-Regular, Menlo, monospace';
        ctx.fillText('[E] or Click', sx, top - 40);
    }
    ctx.restore();
});

EM_JS(void, js_draw_poptropican, (float sx, float sy, int facing_left,
                                  float walk_phase, int grounded, int is_player,
                                  int skin_rgb, int hair_rgb, const char *name_ptr), {
    var ctx = window.__popcCtx;
    if (!ctx) return;
    var name = UTF8ToString(name_ptr);
    var dir = facing_left ? -1 : 1;

    var sr = (skin_rgb >> 16) & 255;
    var sg = (skin_rgb >> 8) & 255;
    var sb = skin_rgb & 255;
    var hr = (hair_rgb >> 16) & 255;
    var hg = (hair_rgb >> 8) & 255;
    var hb = hair_rgb & 255;

    var skinCol = 'rgb(' + sr + ',' + sg + ',' + sb + ')';
    var hairCol = 'rgb(' + hr + ',' + hg + ',' + hb + ')';
    var shirtCol = is_player ? '#4ca9fb' : '#6c7a96';
    var pantsCol = is_player ? '#1f2937' : '#2a303c';

    var stride = grounded ? Math.sin(walk_phase) * 9 : 7;
    var armSwing = grounded ? Math.sin(walk_phase + Math.PI) * 7 : -10;
    var bob = grounded ? Math.abs(Math.sin(walk_phase)) * 2.5 : 0;

    ctx.save();
    /* Ground shadow. */
    ctx.fillStyle = 'rgba(0, 0, 0, 0.32)';
    ctx.beginPath();
    ctx.ellipse(sx, sy + 2, 16, 4.5, 0, 0, Math.PI * 2);
    ctx.fill();

    var y = sy - bob;

    /* Legs. */
    ctx.strokeStyle = pantsCol;
    ctx.lineWidth = 5;
    ctx.lineCap = 'round';
    ctx.beginPath();
    ctx.moveTo(sx - 4, y - 20);
    ctx.lineTo(sx - 4 - stride, y - 2);
    ctx.moveTo(sx + 4, y - 20);
    ctx.lineTo(sx + 4 + stride, y - 2);
    ctx.stroke();

    /* Torso. */
    ctx.fillStyle = shirtCol;
    ctx.strokeStyle = '#0b1018';
    ctx.lineWidth = 1.8;
    ctx.beginPath();
    ctx.roundRect(sx - 10, y - 40, 20, 22, 7);
    ctx.fill();
    ctx.stroke();

    /* Arms. */
    ctx.strokeStyle = skinCol;
    ctx.lineWidth = 4;
    ctx.beginPath();
    ctx.moveTo(sx - 9, y - 35);
    ctx.lineTo(sx - 12 - armSwing * 0.7, y - 22);
    ctx.moveTo(sx + 9, y - 35);
    ctx.lineTo(sx + 12 + armSwing * 0.7, y - 22);
    ctx.stroke();

    /* Head (classic oversized Poptropican head). */
    ctx.fillStyle = skinCol;
    ctx.strokeStyle = '#0b1018';
    ctx.lineWidth = 2;
    ctx.beginPath();
    ctx.arc(sx, y - 54, 15, 0, Math.PI * 2);
    ctx.fill();
    ctx.stroke();

    /* Hair cap + tuft. */
    ctx.fillStyle = hairCol;
    ctx.beginPath();
    ctx.arc(sx, y - 57, 15.2, Math.PI * 1.05, Math.PI * 1.95);
    ctx.quadraticCurveTo(sx + dir * 6, y - 78, sx - dir * 4, y - 70);
    ctx.closePath();
    ctx.fill();

    /* Expressive eyes looking in facing direction. */
    var eyeX = sx + dir * 5;
    ctx.fillStyle = '#ffffff';
    ctx.beginPath();
    ctx.ellipse(eyeX - 3, y - 54, 3.2, 4.2, 0, 0, Math.PI * 2);
    ctx.ellipse(eyeX + 3.5, y - 54, 3.2, 4.2, 0, 0, Math.PI * 2);
    ctx.fill();

    ctx.fillStyle = '#111111';
    ctx.beginPath();
    ctx.arc(eyeX - 3 + dir * 1.2, y - 54, 1.6, 0, Math.PI * 2);
    ctx.arc(eyeX + 3.5 + dir * 1.2, y - 54, 1.6, 0, Math.PI * 2);
    ctx.fill();

    /* Smile. */
    ctx.strokeStyle = '#111111';
    ctx.lineWidth = 1.5;
    ctx.beginPath();
    ctx.arc(sx + dir * 4, y - 48, 3.5, 0.15 * Math.PI, 0.85 * Math.PI);
    ctx.stroke();

    /* Name tag. */
    if (name.length > 0) {
        ctx.font = is_player
            ? '700 11px system-ui, -apple-system, sans-serif'
            : '600 10px system-ui, -apple-system, sans-serif';
        var nw = ctx.measureText(name).width + 12;
        ctx.fillStyle = is_player ? 'rgba(232, 237, 88, 0.92)' : 'rgba(0, 0, 0, 0.72)';
        ctx.beginPath();
        ctx.roundRect(sx - nw * 0.5, y - 92, nw, 17, 4);
        ctx.fill();
        ctx.textAlign = 'center';
        ctx.fillStyle = is_player ? '#000000' : '#ffffff';
        ctx.fillText(name, sx, y - 80);
    }
    ctx.restore();
});

EM_JS(void, js_draw_click_target, (float sx, float sy, float pulse), {
    var ctx = window.__popcCtx;
    if (!ctx) return;
    var r = 8 + Math.sin(pulse * 8.0) * 3;
    ctx.save();
    ctx.strokeStyle = 'rgba(232, 237, 88, 0.85)';
    ctx.lineWidth = 2;
    ctx.beginPath();
    ctx.arc(sx, sy, r, 0, Math.PI * 2);
    ctx.stroke();
    ctx.restore();
});

EM_JS(void, js_draw_hud, (int w, int h, float fps, int ticks, int xml_nodes,
                          int arena_used, int arena_cap, float px, float py,
                          const char *scene_ptr, const char *counts_ptr), {
    var ctx = window.__popcCtx;
    if (!ctx) return;
    var sceneStr = UTF8ToString(scene_ptr);
    var countsStr = UTF8ToString(counts_ptr);

    ctx.save();
    /* Top-left telemetry card. */
    var bx = 12;
    var by = 12;
    var bw = 316;
    var bh = 104;
    ctx.fillStyle = 'rgba(0, 0, 0, 0.78)';
    ctx.strokeStyle = 'rgba(182, 182, 182, 0.65)';
    ctx.lineWidth = 1;
    ctx.beginPath();
    ctx.roundRect(bx, by, bw, bh, 6);
    ctx.fill();
    ctx.stroke();

    /* C11+WASM badge. */
    ctx.fillStyle = '#e8ed58';
    ctx.beginPath();
    ctx.roundRect(bx + 10, by + 10, 82, 18, 4);
    ctx.fill();
    ctx.fillStyle = '#000000';
    ctx.font = '800 10px ui-monospace, SFMono-Regular, Menlo, monospace';
    ctx.fillText('C11 + WASM', bx + 18, by + 22);

    /* FPS + Sim rate. */
    ctx.fillStyle = '#9ad1f5';
    ctx.font = '700 11px ui-monospace, SFMono-Regular, Menlo, monospace';
    ctx.fillText(fps.toFixed(0) + ' FPS  |  SIM 60 Hz  |  T=' + ticks, bx + 102, by + 22);

    /* Scene line. */
    ctx.fillStyle = '#ffffff';
    ctx.font = '700 12px ui-monospace, SFMono-Regular, Menlo, monospace';
    ctx.fillText('SCENE: ' + sceneStr, bx + 10, by + 44);

    /* XML + Arena line. */
    var kbUsed = (arena_used / 1024).toFixed(1);
    var kbCap = (arena_cap / 1024).toFixed(0);
    ctx.fillStyle = '#d4d4d4';
    ctx.font = '500 11px ui-monospace, SFMono-Regular, Menlo, monospace';
    ctx.fillText('XML: ' + xml_nodes + ' nodes  |  ARENA: ' + kbUsed + '/' + kbCap + ' KB', bx + 10, by + 62);

    /* Position line. */
    ctx.fillText('POS: (' + px.toFixed(0) + ', ' + py.toFixed(0) + ')  |  ' + countsStr, bx + 10, by + 80);

    /* Subtle subtitle. */
    ctx.fillStyle = '#9a9a9a';
    ctx.font = '500 10px ui-monospace, SFMono-Regular, Menlo, monospace';
    ctx.fillText('pop_arena + pop_xml + pop_scene + pop_engine', bx + 10, by + 95);

    /* Bottom controls bar. */
    var hint = 'WASD / Arrows: Move  |  Space: Jump  |  S/Down: Drop  |  E / Click Door: Travel  |  Click: Walk';
    ctx.font = '600 11px ui-monospace, SFMono-Regular, Menlo, monospace';
    var hw = ctx.measureText(hint).width + 24;
    var hx = Math.max(12, (w - hw) * 0.5);
    var hy = h - 34;
    ctx.fillStyle = 'rgba(0, 0, 0, 0.72)';
    ctx.strokeStyle = 'rgba(182, 182, 182, 0.4)';
    ctx.beginPath();
    ctx.roundRect(hx, hy, hw, 24, 4);
    ctx.fill();
    ctx.stroke();
    ctx.fillStyle = '#e5e5e5';
    ctx.fillText(hint, hx + 12, hy + 16);
    ctx.restore();
});

/* =========================================================================
 * Helpers
 * ========================================================================= */

static void copy_pop_str(pop_str_t s, char *dst, size_t cap) {
    if (!dst || cap == 0) {
        return;
    }
    if (!s.data || s.len == 0) {
        dst[0] = '\0';
        return;
    }
    size_t n = s.len < (cap - 1) ? s.len : (cap - 1);
    memcpy(dst, s.data, n);
    dst[n] = '\0';
}

static int island_theme_id(const char *island) {
    if (strcmp(island, "hub") == 0) return 0;
    if (strcmp(island, "carrot") == 0) return 1;
    if (strcmp(island, "myth") == 0) return 2;
    if (strcmp(island, "time") == 0) return 3;
    if (strcmp(island, "fairytale") == 0) return 4;
    if (strcmp(island, "goofball") == 0) return 5;
    if (strcmp(island, "prison") == 0) return 6;
    if (strcmp(island, "jadeScarab") == 0) return 7;
    return 0;
}

static bool parse_door_target(const char *raw, char *out_island, size_t island_cap,
                              char *out_scene, size_t scene_cap) {
    if (!raw || !raw[0]) {
        return false;
    }
    /* Split dot-separated class name, e.g. game.scenes.carrot.diner.Diner or clubhouse.clubhouse. */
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

    if (isl_len == 0 || scn_len == 0) {
        return false;
    }
    size_t n1 = isl_len < (island_cap - 1) ? isl_len : (island_cap - 1);
    size_t n2 = scn_len < (scene_cap - 1) ? scn_len : (scene_cap - 1);
    memcpy(out_island, isl, n1);
    out_island[n1] = '\0';
    memcpy(out_scene, scn, n2);
    out_scene[n2] = '\0';
    return true;
}

static uint32_t default_hit_color(popc_hit_kind_t kind) {
    switch (kind) {
        case POPC_HIT_PLATFORM: return 0x4CA9FBu;
        case POPC_HIT_CLIMB:    return 0xFACC15u;
        case POPC_HIT_WALL:     return 0xFB923Cu;
        case POPC_HIT_CEILING:  return 0xE8ED58u;
        default:                return 0x94A3B8u;
    }
}

static void build_scene_geometry(void) {
    g.hit_count = 0;
    g.door_count = 0;
    g.nearest_door = -1;
    g.hovered_door = -1;

    float left = g.scene.bounds.left;
    float right = g.scene.bounds.right;
    float top = g.scene.bounds.top;
    float bottom = g.scene.bounds.bottom;
    float span_w = right - left;
    if (span_w < 600.0f) {
        span_w = 1200.0f;
        right = left + span_w;
    }
    if (bottom <= top + 200.0f) {
        bottom = top + 720.0f;
    }

    /* Synthesize reachable interactive geometry from parsed hits.xml entries. */
    size_t n_hits = g.scene.hit_count;
    if (n_hits > POPC_MAX_HITS) {
        n_hits = POPC_MAX_HITS;
    }

    size_t plat_idx = 0;
    size_t climb_idx = 0;
    size_t wall_idx = 0;
    size_t ceil_idx = 0;

    for (size_t i = 0; i < n_hits; i++) {
        const pop_hit_t *H = &g.scene.hits[i];
        popc_hit_rect_t *R = &g.hits[g.hit_count];
        memset(R, 0, sizeof(*R));
        copy_pop_str(H->id, R->id, sizeof(R->id));
        copy_pop_str(H->type, R->type, sizeof(R->type));

        if (pop_str_eq(H->type, "climb")) {
            R->kind = POPC_HIT_CLIMB;
        } else if (pop_str_eq(H->type, "wall")) {
            R->kind = POPC_HIT_WALL;
        } else if (pop_str_eq(H->type, "ceiling")) {
            R->kind = POPC_HIT_CEILING;
        } else if (H->is_platform || pop_str_eq(H->type, "platform")) {
            R->kind = POPC_HIT_PLATFORM;
        } else {
            R->kind = POPC_HIT_OTHER;
        }

        R->color = (H->has_color && H->color != 0u) ? H->color : default_hit_color(R->kind);

        /* Skip baseGround since bounds.bottom already forms the continuous floor. */
        if (pop_str_eq(H->id, "baseGround")) {
            continue;
        }

        if (R->kind == POPC_HIT_PLATFORM || R->kind == POPC_HIT_OTHER) {
            float frac = (float)(plat_idx + 1) / (float)(n_hits + 2);
            float tier = (float)((plat_idx % 3) + 1);
            R->w = 210.0f + (float)((plat_idx * 47) % 110);
            R->h = 16.0f;
            R->x = left + 160.0f + frac * (span_w - 420.0f);
            R->y = bottom - tier * 96.0f;
            plat_idx++;
        } else if (R->kind == POPC_HIT_CLIMB) {
            float frac = (float)(climb_idx + 1) / (float)(n_hits + 2);
            R->w = 34.0f;
            R->h = 260.0f;
            R->x = left + 260.0f + frac * (span_w - 520.0f);
            R->y = bottom - R->h;
            climb_idx++;
        } else if (R->kind == POPC_HIT_WALL) {
            float frac = (float)(wall_idx + 1) / (float)(n_hits + 2);
            R->w = 24.0f;
            R->h = 92.0f;
            R->x = left + 300.0f + frac * (span_w - 600.0f);
            R->y = bottom - R->h;
            wall_idx++;
        } else {
            float frac = (float)(ceil_idx + 1) / (float)(n_hits + 2);
            R->w = 190.0f;
            R->h = 16.0f;
            R->x = left + 220.0f + frac * (span_w - 440.0f);
            R->y = bottom - 320.0f;
            ceil_idx++;
        }

        g.hit_count++;
    }

    /* Normalize parsed doors into navigable world coordinates. */
    size_t n_doors = g.scene.door_count;
    if (n_doors > POPC_MAX_DOORS) {
        n_doors = POPC_MAX_DOORS;
    }
    int edge_door_idx = 0;
    for (size_t i = 0; i < n_doors; i++) {
        const pop_door_t *D = &g.scene.doors[i];
        popc_door_view_t *V = &g.doors[g.door_count];
        memset(V, 0, sizeof(*V));

        copy_pop_str(D->id, V->id, sizeof(V->id));
        copy_pop_str(D->label_text, V->label, sizeof(V->label));
        if (V->label[0] == '\0') {
            snprintf(V->label, sizeof(V->label), "%s", V->id[0] ? V->id : "Door");
        }
        copy_pop_str(D->target_scene, V->target_raw, sizeof(V->target_raw));
        V->has_target = parse_door_target(
            V->target_raw,
            V->target_island, sizeof(V->target_island),
            V->target_scene, sizeof(V->target_scene)
        );

        float dx = D->x;
        float dy = D->y;
        /* Doors at (0,0) like exitToMap are placed on the scene left/right edges. */
        if (fabsf(dx) < 1.0f && fabsf(dy) < 1.0f) {
            dx = (edge_door_idx % 2 == 0) ? (left + 110.0f) : (right - 110.0f);
            dy = bottom;
            edge_door_idx++;
        } else {
            if (dx < left + 60.0f) dx = left + 60.0f;
            if (dx > right - 60.0f) dx = right - 60.0f;
            if (dy > bottom || dy < top + 120.0f) {
                dy = bottom;
            }
        }
        V->x = dx;
        V->y = dy;

        /* Ensure elevated doors have a landing platform beneath them. */
        if (dy < bottom - 30.0f && g.hit_count < POPC_MAX_HITS) {
            popc_hit_rect_t *P = &g.hits[g.hit_count++];
            memset(P, 0, sizeof(*P));
            P->x = dx - 75.0f;
            P->y = dy;
            P->w = 150.0f;
            P->h = 14.0f;
            P->color = 0x4CA9FBu;
            P->kind = POPC_HIT_PLATFORM;
            snprintf(P->id, sizeof(P->id), "%s_ledge", V->id);
            snprintf(P->type, sizeof(P->type), "platform");
        }

        g.door_count++;
    }
}

static void resolve_post_tick_collisions(float prev_y) {
    pop_body_t *pl = &g.eng.player;
    g.on_climb = false;

    /* Check climbable hits first. */
    for (size_t i = 0; i < g.hit_count; i++) {
        const popc_hit_rect_t *H = &g.hits[i];
        if (H->kind != POPC_HIT_CLIMB) {
            continue;
        }
        if (pl->x >= H->x - 10.0f && pl->x <= H->x + H->w + 10.0f &&
            pl->y >= H->y && pl->y <= H->y + H->h + 12.0f) {
            if (g.key_up || g.key_jump) {
                g.on_climb = true;
                pl->vy = -240.0f;
                pl->y += pl->vy * (float)g.eng.fixed_dt;
                pl->grounded = true;
                break;
            }
        }
    }

    if (g.on_climb || g.drop_through_timer > 0.0f) {
        return;
    }

    /* One-way platform landing on parsed platform hits. */
    if (pl->vy >= 0.0f) {
        for (size_t i = 0; i < g.hit_count; i++) {
            const popc_hit_rect_t *H = &g.hits[i];
            if (H->kind != POPC_HIT_PLATFORM) {
                continue;
            }
            if (pl->x >= H->x - 10.0f && pl->x <= H->x + H->w + 10.0f) {
                if (prev_y <= H->y + 4.0f && pl->y >= H->y) {
                    pl->y = H->y;
                    pl->vy = 0.0f;
                    pl->grounded = true;
                    break;
                }
            }
        }
    }
}

static void activate_door(int idx) {
    if (idx < 0 || (size_t)idx >= g.door_count) {
        return;
    }
    const popc_door_view_t *D = &g.doors[idx];
    if (D->has_target) {
        js_request_scene(D->target_island, D->target_scene);
    }
}

/* =========================================================================
 * Exported WASM API
 * ========================================================================= */

EMSCRIPTEN_KEEPALIVE
int popc_init(int view_w, int view_h) {
    if (!g.arena_ready) {
        if (!pop_arena_init(&g.arena, POPC_ARENA_BYTES)) {
            return 0;
        }
        g.arena_ready = true;
    } else {
        pop_arena_reset(&g.arena);
    }

    g.view_w = view_w > 0 ? view_w : 960;
    g.view_h = view_h > 0 ? view_h : 540;
    g.scene_loaded = false;
    g.hit_count = 0;
    g.door_count = 0;
    g.nearest_door = -1;
    g.hovered_door = -1;
    g.fps_display = 60.0f;
    g.fps_accum_time = 0.0;
    g.fps_accum_frames = 0;
    return 1;
}

EMSCRIPTEN_KEEPALIVE
void popc_resize(int view_w, int view_h) {
    if (view_w <= 0 || view_h <= 0) {
        return;
    }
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
    if (!g.arena_ready || !xml_bytes || xml_len <= 0) {
        return 0;
    }

    snprintf(g.island, sizeof(g.island), "%s", (island && island[0]) ? island : "hub");
    snprintf(g.scene_name, sizeof(g.scene_name), "%s",
             (scene_name && scene_name[0]) ? scene_name : "homeHub");

    /* Stage XML bytes in Emscripten MEMFS so pop_scene_load_bundle parses verbatim. */
    FILE *fp = fopen("/scene.bundle.xml", "wb");
    if (!fp) {
        return 0;
    }
    size_t written = fwrite(xml_bytes, 1, (size_t)xml_len, fp);
    fclose(fp);
    if (written != (size_t)xml_len) {
        return 0;
    }

    pop_arena_reset(&g.arena);
    memset(&g.scene, 0, sizeof(g.scene));
    if (!pop_scene_load_bundle(&g.arena, "/scene.bundle.xml", &g.scene)) {
        g.scene_loaded = false;
        return 0;
    }

    pop_engine_init(&g.eng, &g.scene, (float)g.view_w, (float)g.view_h);
    build_scene_geometry();

    g.scene_loaded = true;
    g.click_move_active = false;
    g.drop_through_timer = 0.0f;
    g.walk_phase = 0.0f;
    pop_engine_sample_render(&g.eng, &g.render);
    return 1;
}

EMSCRIPTEN_KEEPALIVE
void popc_key(int key_code, int down) {
    bool is_down = (down != 0);
    switch (key_code) {
        case 37: /* ArrowLeft */
        case 65: /* KeyA */
            g.key_left = is_down;
            if (is_down) g.click_move_active = false;
            break;
        case 39: /* ArrowRight */
        case 68: /* KeyD */
            g.key_right = is_down;
            if (is_down) g.click_move_active = false;
            break;
        case 38: /* ArrowUp */
        case 87: /* KeyW */
            g.key_up = is_down;
            if (is_down) g.jump_queued = true;
            break;
        case 32: /* Space */
            g.key_jump = is_down;
            if (is_down) g.jump_queued = true;
            break;
        case 40: /* ArrowDown */
        case 83: /* KeyS */
            g.key_down = is_down;
            if (is_down) g.drop_through_timer = 0.22f;
            break;
        case 69: /* KeyE */
        case 13: /* Enter */
            if (is_down && g.nearest_door >= 0) {
                activate_door(g.nearest_door);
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
    if (!g.scene_loaded) {
        return;
    }

    float world_x = canvas_x + g.render.camera_x;
    float world_y = canvas_y + g.render.camera_y;

    /* Update hovered door. */
    g.hovered_door = -1;
    for (size_t i = 0; i < g.door_count; i++) {
        const popc_door_view_t *D = &g.doors[i];
        if (world_x >= D->x - 32.0f && world_x <= D->x + 32.0f &&
            world_y >= D->y - 96.0f && world_y <= D->y + 8.0f) {
            g.hovered_door = (int)i;
            break;
        }
    }

    if (event_type == 1) {
        if (g.hovered_door >= 0 && g.doors[g.hovered_door].has_target) {
            activate_door(g.hovered_door);
            return;
        }
        g.click_move_active = true;
        g.click_target_x = world_x;
        g.click_target_y = world_y;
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

    if (!g.scene_loaded) {
        js_begin_frame(g.view_w, g.view_h, 0, 0.0f, g.sim_elapsed);
        return;
    }

    if (g.drop_through_timer > 0.0f) {
        g.drop_through_timer -= (float)raw_dt;
        if (g.drop_through_timer < 0.0f) g.drop_through_timer = 0.0f;
    }

    /* Build pop_input_t from keyboard + click-to-move. */
    pop_input_t input;
    input.move_x = 0.0f;
    input.jump = g.jump_queued || g.key_jump || g.key_up;
    g.jump_queued = false;

    if (g.key_left) input.move_x -= 1.0f;
    if (g.key_right) input.move_x += 1.0f;

    if (g.click_move_active && fabsf(input.move_x) < 0.01f) {
        float dx = g.click_target_x - g.eng.player.x;
        if (fabsf(dx) < 14.0f) {
            g.click_move_active = false;
        } else {
            input.move_x = (dx > 0.0f) ? 1.0f : -1.0f;
            if (g.click_target_y < g.eng.player.y - 68.0f && g.eng.player.grounded) {
                input.jump = true;
            }
        }
    }

    /* Step pop_engine in slices <= POP_FIXED_DT so platform hits resolve every tick. */
    double rem = raw_dt;
    while (rem > 0.0) {
        double slice = rem > POP_FIXED_DT ? POP_FIXED_DT : rem;
        float prev_y = g.eng.player.y;
        uint32_t ticks = pop_engine_step(&g.eng, slice, &input);
        if (ticks > 0) {
            resolve_post_tick_collisions(prev_y);
            if (fabsf(g.eng.player.vx) > 5.0f && g.eng.player.grounded) {
                g.walk_phase += 0.28f;
            } else {
                g.walk_phase *= 0.85f;
            }
            /* Only consume jump on the first tick of a frame. */
            input.jump = false;
        }
        rem -= slice;
    }

    pop_engine_sample_render(&g.eng, &g.render);

    float cam_x = g.render.camera_x;
    float cam_y = g.render.camera_y;

    /* Find closest interactable door. */
    g.nearest_door = -1;
    float best_dist = 92.0f;
    for (size_t i = 0; i < g.door_count; i++) {
        float dx = g.render.player_x - g.doors[i].x;
        float dy = g.render.player_y - g.doors[i].y;
        float dist = sqrtf(dx * dx + dy * dy);
        if (dist < best_dist) {
            best_dist = dist;
            g.nearest_door = (int)i;
        }
    }

    /* 1. Sky and backdrop. */
    js_begin_frame(g.view_w, g.view_h, island_theme_id(g.island), cam_x, g.sim_elapsed);

    /* 2. Parallax layer cards labeled with parsed scene.layers assets. */
    for (size_t i = 0; i < g.scene.layer_count && i < 10; i++) {
        const pop_layer_t *L = &g.scene.layers[i];
        char asset_buf[64];
        char id_buf[32];
        char ev_buf[32];
        char meta_buf[80];
        copy_pop_str(L->asset, asset_buf, sizeof(asset_buf));
        copy_pop_str(L->id, id_buf, sizeof(id_buf));
        copy_pop_str(L->event, ev_buf, sizeof(ev_buf));
        if (id_buf[0] && ev_buf[0]) {
            snprintf(meta_buf, sizeof(meta_buf), "id=%s ev=%s", id_buf, ev_buf);
        } else if (id_buf[0]) {
            snprintf(meta_buf, sizeof(meta_buf), "id=%s%s", id_buf, L->is_hit ? " [hit]" : "");
        } else if (L->is_hit) {
            snprintf(meta_buf, sizeof(meta_buf), "collision layer");
        } else {
            meta_buf[0] = '\0';
        }

        float depth = 0.16f + (float)i * 0.08f;
        float sx = 180.0f + (float)i * 235.0f - cam_x * depth;
        float sy = 128.0f + (float)(i % 2) * 52.0f - cam_y * 0.06f;
        if (sx + 210.0f >= -40.0f && sx <= (float)g.view_w + 40.0f) {
            js_draw_layer_card(sx, sy, 200.0f, 40.0f, asset_buf, meta_buf, L->is_hit ? 1 : 0, (int)i);
        }
    }

    /* 3. Ground plane along parsed scene.bounds.bottom. */
    float gx = g.scene.bounds.left - cam_x;
    float gy = g.scene.bounds.bottom - cam_y;
    float gw = g.scene.bounds.right - g.scene.bounds.left;
    js_draw_ground(gx, gy, gw, (float)g.view_h - gy + 240.0f);

    /* 4. Parsed platform/climb/wall/ceiling hits. */
    for (size_t i = 0; i < g.hit_count; i++) {
        const popc_hit_rect_t *H = &g.hits[i];
        float sx = H->x - cam_x;
        float sy = H->y - cam_y;
        if (sx + H->w < -40.0f || sx > (float)g.view_w + 40.0f) {
            continue;
        }
        char lbl[80];
        snprintf(lbl, sizeof(lbl), "%s (%s)", H->id[0] ? H->id : "hit",
                 H->type[0] ? H->type : "platform");
        js_draw_hit(sx, sy, H->w, H->h, (int)H->kind, (int)(H->color & 0xFFFFFFu), lbl);
    }

    /* 5. Parsed doors. */
    for (size_t i = 0; i < g.door_count; i++) {
        const popc_door_view_t *D = &g.doors[i];
        float sx = D->x - cam_x;
        float sy = D->y - cam_y;
        if (sx < -100.0f || sx > (float)g.view_w + 100.0f) {
            continue;
        }
        char target_disp[96];
        if (D->has_target) {
            snprintf(target_disp, sizeof(target_disp), "%s/%s", D->target_island, D->target_scene);
        } else {
            snprintf(target_disp, sizeof(target_disp), "%s", D->id);
        }
        int hi = ((int)i == g.nearest_door || (int)i == g.hovered_door) ? 1 : 0;
        js_draw_door(sx, sy, D->label, target_disp, hi, D->has_target ? 1 : 0);
    }

    /* 6. Parsed NPCs from pop_engine (with Poptropican silhouette + name tags). */
    for (size_t i = 0; i < g.render.npc_count && i < g.scene.npc_count; i++) {
        const pop_npc_t *N = &g.scene.npcs[i];
        /* Skip zero-origin event-hidden NPCs. */
        if (fabsf(g.render.npc_x[i]) < 1.0f && fabsf(g.render.npc_y[i]) < 1.0f) {
            continue;
        }
        /* Skip duplicate event overrides sharing the exact same coordinates as an earlier NPC. */
        bool dup = false;
        for (size_t j = 0; j < i; j++) {
            if (pop_str_eq_slice(N->id, g.scene.npcs[j].id) &&
                fabsf(g.render.npc_x[i] - g.render.npc_x[j]) < 4.0f &&
                fabsf(g.render.npc_y[i] - g.render.npc_y[j]) < 4.0f) {
                dup = true;
                break;
            }
        }
        if (dup) {
            continue;
        }

        float sx = g.render.npc_x[i] - cam_x;
        float sy = g.render.npc_y[i] - cam_y;
        if (sx < -60.0f || sx > (float)g.view_w + 60.0f) {
            continue;
        }
        char npc_name[48];
        copy_pop_str(N->id, npc_name, sizeof(npc_name));
        uint32_t skin = N->skin_color != 0u ? (N->skin_color & 0xFFFFFFu) : 0xF5CFA0u;
        uint32_t hair = N->hair_color != 0u ? (N->hair_color & 0xFFFFFFu) : 0x4A3123u;
        float npc_phase = (g.eng.npcs[i].range_x > 0.0f) ? (g.sim_elapsed * 6.5f) : 0.0f;
        js_draw_poptropican(sx, sy, g.eng.npcs[i].body.facing_left ? 1 : 0,
                            npc_phase, 1, 0, (int)skin, (int)hair, npc_name);
    }

    /* 7. Click-to-move target marker + playable Poptropican character. */
    if (g.click_move_active) {
        js_draw_click_target(g.click_target_x - cam_x, g.click_target_y - cam_y, g.sim_elapsed);
    }

    js_draw_poptropican(g.render.player_x - cam_x, g.render.player_y - cam_y,
                        g.eng.player.facing_left ? 1 : 0, g.walk_phase,
                        g.eng.player.grounded ? 1 : 0, 1,
                        0xFAD7B0, 0x3B2314, "Player");

    /* 8. Live HUD overlay. */
    char scene_buf[140];
    char counts_buf[96];
    snprintf(scene_buf, sizeof(scene_buf), "%s/%s", g.island, g.scene_name);
    snprintf(counts_buf, sizeof(counts_buf), "L:%zu H:%zu D:%zu N:%zu",
             g.scene.layer_count, g.hit_count, g.door_count, g.render.npc_count);

    js_draw_hud(g.view_w, g.view_h, g.fps_display, (int)g.eng.tick_count,
                (int)g.scene.xml_nodes_parsed, (int)g.arena.offset, (int)g.arena.capacity,
                g.render.player_x, g.render.player_y, scene_buf, counts_buf);
}

EMSCRIPTEN_KEEPALIVE
int popc_get_stats(char *out_buf, int buf_len) {
    if (!out_buf || buf_len <= 0) {
        return 0;
    }
    int n = snprintf(
        out_buf, (size_t)buf_len,
        "{\"fps\":%.1f,\"simHz\":60,\"ticks\":%llu,\"frames\":%llu,"
        "\"xmlNodes\":%zu,\"arenaUsed\":%zu,\"arenaCapacity\":%zu,"
        "\"playerX\":%.1f,\"playerY\":%.1f,\"cameraX\":%.1f,\"cameraY\":%.1f,"
        "\"island\":\"%s\",\"scene\":\"%s\","
        "\"layers\":%zu,\"hits\":%zu,\"doors\":%zu,\"npcs\":%zu}",
        g.fps_display,
        (unsigned long long)g.eng.tick_count,
        (unsigned long long)g.eng.frame_count,
        g.scene.xml_nodes_parsed,
        g.arena.offset,
        g.arena.capacity,
        g.render.player_x,
        g.render.player_y,
        g.render.camera_x,
        g.render.camera_y,
        g.island,
        g.scene_name,
        g.scene.layer_count,
        g.hit_count,
        g.door_count,
        g.render.npc_count
    );
    return n > 0 ? n : 0;
}
