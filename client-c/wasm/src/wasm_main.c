#include "pop_arena.h"
#include "pop_avatar.h"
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

#define POPC_SCENE_ARENA_BYTES  (2u * 1024u * 1024u)
#define POPC_GAF_ARENA_BYTES    (4u * 1024u * 1024u)
#define POPC_AVATAR_ARENA_BYTES (2u * 1024u * 1024u)
#define POPC_PART_ARENA_BYTES   (4u * 1024u * 1024u)
#define POPC_MAX_DOORS          32
#define POPC_MAX_GAF_LAYERS     7
#define POPC_MAX_PART_GAFS      256
#define POPC_MAX_QUICKPICK      16
#define POPC_MAX_EVENTS         64
#define POPC_MAX_CHOICES        6
#define POPC_MAX_MP_PEERS       16
#define POPC_MP_PEER_TIMEOUT_S  18.0f

/* Extra UI event IDs handled in popc_ui_event() without modifying pop_dom.h. */
#define POPC_UI_HUD_QUESTS          14
#define POPC_UI_HUD_SOUND           15
#define POPC_UI_HUD_COSTUMIZER      16
#define POPC_UI_COSTUME_PREV        17
#define POPC_UI_COSTUME_NEXT        18
#define POPC_UI_HUD_FRIENDS         19
#define POPC_UI_TRAVEL_CLUBHOUSE    28
#define POPC_UI_TRAVEL_ARCADE       29
#define POPC_UI_HUD_SETTINGS        31
#define POPC_UI_DIALOG_ADVANCE      40
#define POPC_UI_DIALOG_CHOICE_BASE  41

/* Exact Poptropica.js CharacterMotionControl and gravity constants. */
#define POPC_GRAVITY                1700.0f
#define POPC_MAX_FALL               1000.0f
#define POPC_JUMP_VEL               -900.0f
#define POPC_JUMP_ARC_MAX_X         500.0f
#define POPC_MAX_AIR_VEL_X          500.0f
#define POPC_AIR_STEER_SCALE        2.08f
#define POPC_BASE_ACCEL             850.0f
#define POPC_MOVE_FACTOR_X          240.0f
#define POPC_MAX_VEL_X              800.0f
#define POPC_RUN_SPEED              440.0f
#define POPC_MIN_RUN_VEL            200.0f
#define POPC_VEL_DAMPEN             0.6f
#define POPC_WALK_SPEED             10.0f
#define POPC_FRICTION_STOP          5000.0f
#define POPC_FRICTION_ACCEL         1000.0f
#define POPC_DEADZONE_X             19.2f
#define POPC_DEADZONE_Y             75.6f
#define POPC_SPIN_MIN_DX            96.0f
#define POPC_SPIN_DEG_PER_SEC       384.0f
#define POPC_NAV_CURSOR_OFFSET      85.0f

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

/* Collision grid cell values (low 4 bits = kind, high 4 bits = surface material). */
enum {
    POPC_HIT_EMPTY    = 0,
    POPC_HIT_PLATFORM = 1,
    POPC_HIT_CLIMB    = 2,
    POPC_HIT_WALL     = 3,
    POPC_HIT_BOUNCE   = 4,
    POPC_HIT_CEILING  = 5,
    POPC_HIT_WATER    = 6
};

enum {
    POPC_SURF_CONCRETE = 0,
    POPC_SURF_GRASS    = 1,
    POPC_SURF_WOOD     = 2,
    POPC_SURF_METAL    = 3,
    POPC_SURF_SNOW     = 4,
    POPC_SURF_SAND     = 5,
    POPC_SURF_DIRT     = 6
};

typedef struct {
    char key[128];
    PopGafScene scene;
    bool loaded;
} popc_part_gaf_t;

typedef struct {
    float x;
    float y;
    float left;
    float top;
    float right;
    float bottom;
    float dest_x;
    float dest_y;
    char id[48];
    char label[48];
    char target_island[48];
    char target_scene[48];
    char target_raw[96];
    bool has_target;
    bool has_bounds;
    bool is_map_exit;
    bool has_dest_spawn;
    bool has_dest_dir;
    bool dest_facing_left;
} popc_door_view_t;

typedef struct {
    bool active;
    int entry_idx;
    char speaker_id[48];
    char text[384];
    char next_link[64];
    char next_link_entity[48];
    char pending_trigger[64];
    char pending_trigger_args[128];
    bool has_choices;
    int choice_count;
    int choice_exchange_idx[POPC_MAX_CHOICES];
    char choice_labels[POPC_MAX_CHOICES][192];
    bool is_amelia_intro;
    float timer;
    float duration;
} popc_dialog_state_t;

typedef struct {
    bool active;
    int id;
    char name[64];
    float x;
    float y;
    float target_x;
    float target_y;
    bool facing_left;
    float walk_time;
    float last_seen;
    char look_raw[256];
    PopAvatarLook look;
} popc_mp_peer_t;

typedef struct {
    PopElem title_screen;
    PopElem login_modal;
    PopElem login_user;
    PopElem login_pass;
    PopElem login_err;
    PopElem loading_overlay;
    PopElem loading_label;
    PopElem world_hud;
    PopElem save_btn;
    PopElem menu_tray;
    PopElem map_modal;
    PopElem store_modal;
    PopElem quests_modal;
    PopElem costumizer_modal;
    PopElem friends_modal;
    PopElem settings_modal;
    PopElem costume_label;
    PopElem char_name_label;
} popc_dom_refs_t;

typedef struct {
    pop_arena_t scene_arena;
    pop_arena_t gaf_arena;
    pop_arena_t avatar_arena;
    pop_arena_t part_arena;
    bool arenas_ready;

    PopRig rig;
    PopAnimSet anims;
    PopAvatarLook quickpick_looks[POPC_MAX_QUICKPICK];
    size_t quickpick_count;

    PopAvatarLook player_look;
    PopAvatarLook npc_looks[POP_MAX_NPCS];
    size_t npc_look_count;
    popc_mp_peer_t mp_peers[POPC_MAX_MP_PEERS];

    popc_part_gaf_t part_gafs[POPC_MAX_PART_GAFS];
    size_t part_gaf_count;

    pop_scene_t scene;
    bool scene_loaded;
    pop_engine_t eng;
    pop_render_state_t render;

    /* Real bitmap_hits.gaf 1-byte-per-cell collision grid. */
    uint8_t *hit_mask;
    int hit_w;
    int hit_h;
    float hit_scale;
    float scene_floor_y;
    float scene_bounce_vy;
    bool climbing;
    bool in_water;
    float climb_time;

    PopGafScene gaf_layers[POPC_MAX_GAF_LAYERS];
    bool gaf_loaded[POPC_MAX_GAF_LAYERS];

    char island[64];
    char scene_name[64];
    char prev_island[64];
    char prev_scene_name[64];
    bool has_pending_spawn;
    bool spawned_via_door;
    float pending_spawn_x;
    float pending_spawn_y;
    bool has_pending_spawn_dir;
    bool pending_spawn_facing_left;
    char scene_music[96];
    float scene_music_volume;
    bool scene_music_loop;
    char player_name[64];
    bool logged_in;
    int selected_char;

    PopScreenState screen;
    PopScreenState login_return_screen;
    int active_modal; /* 0 = none, 1 = map, 2 = store, 4 = quests, 5 = costumizer, 6 = friends, 7 = settings */
    bool menu_tray_open;
    bool sound_muted;
    PopCursorMode cursor_mode;
    popc_dom_refs_t dom;

    int view_w;
    int view_h;

    popc_door_view_t doors[POPC_MAX_DOORS];
    size_t door_count;
    int nearest_door;
    int hovered_door;
    int hovered_npc;
    int nearest_item;
    int hovered_item;
    int pending_interact_npc;
    int pending_interact_door;
    int pending_interact_item;

    char events[POPC_MAX_EVENTS][64];
    size_t event_count;
    popc_dialog_state_t dialog;

    bool key_left;
    bool key_right;
    bool key_up;
    bool key_down;
    bool key_jump;
    bool jump_queued;

    float pointer_canvas_x;
    float pointer_canvas_y;
    bool pointer_down;
    bool click_move_active;
    float click_target_x;
    float click_target_y;

    float walk_time;
    int footstep_phase;
    float jump_time;
    bool spin_active;
    float spin_angle;
    float npc_anim_time[POP_MAX_NPCS];
    float sim_elapsed;
    double fps_accum_time;
    uint32_t fps_accum_frames;
    float fps_display;
} popc_state_t;

static popc_state_t g;
static char g_hit_table_json[4096];

/* =========================================================================
 * EM_JS Canvas2D Bridge and Host Asset / Audio / Auth Requests
 * ========================================================================= */

EM_JS(void, js_request_scene, (const char *island_ptr, const char *scene_ptr), {
    if (typeof window !== 'undefined' && typeof window.popcRequestScene === 'function') {
        window.popcRequestScene(UTF8ToString(island_ptr), UTF8ToString(scene_ptr));
    }
});

EM_JS(int, js_random_int, (int bound), {
    if (bound <= 1) return 0;
    return Math.floor(Math.random() * bound);
});

EM_JS(void, js_request_avatar_part, (const char *slot_ptr, const char *part_ptr), {
    if (typeof window !== 'undefined' && typeof window.popcRequestAvatarPart === 'function') {
        window.popcRequestAvatarPart(UTF8ToString(slot_ptr), UTF8ToString(part_ptr));
    }
});

EM_JS(void, js_play_music, (const char *rel_path_ptr), {
    if (typeof window !== 'undefined' && typeof window.popcPlayMusic === 'function') {
        window.popcPlayMusic(UTF8ToString(rel_path_ptr));
    }
});

EM_JS(void, js_play_sfx, (const char *rel_path_ptr), {
    if (typeof window !== 'undefined' && typeof window.popcPlaySfx === 'function') {
        window.popcPlaySfx(UTF8ToString(rel_path_ptr));
    }
});

EM_JS(void, js_play_sfx_vol, (const char *rel_path_ptr, float volume), {
    if (typeof window !== 'undefined' && typeof window.popcPlaySfx === 'function') {
        window.popcPlaySfx(UTF8ToString(rel_path_ptr), volume);
    }
});

EM_JS(void, js_submit_login, (const char *user_ptr, const char *pass_ptr), {
    if (typeof window !== 'undefined' && typeof window.popcSubmitLogin === 'function') {
        window.popcSubmitLogin(UTF8ToString(user_ptr), UTF8ToString(pass_ptr));
    }
});

EM_JS(void, js_save_event, (const char *ev_ptr), {
    if (typeof window !== 'undefined' && typeof window.popcSaveEvent === 'function') {
        window.popcSaveEvent(UTF8ToString(ev_ptr));
    }
});

EM_JS(void, js_sync_quests, (const char *json_ptr), {
    if (typeof window !== 'undefined' && typeof window.popcSyncQuests === 'function') {
        window.popcSyncQuests(UTF8ToString(json_ptr));
    }
});

EM_JS(void, js_set_muted, (int muted), {
    if (typeof window !== 'undefined' && typeof window.popcSetMuted === 'function') {
        window.popcSetMuted(muted !== 0);
    }
});

EM_JS(void, js_update_nav_cursor, (int mode, float angle_deg, float dist_scale), {
    if (typeof window !== 'undefined' && typeof window.popcUpdateNavCursor === 'function') {
        window.popcUpdateNavCursor(mode, angle_deg, dist_scale);
    }
});

EM_JS(void, js_update_word_balloon, (int visible, float sx, float sy, const char *text_ptr,
                                     int is_player, const char *choices_json_ptr), {
    if (typeof window !== 'undefined' && typeof window.popcUpdateWordBalloon === 'function') {
        window.popcUpdateWordBalloon(
            visible !== 0, sx, sy,
            UTF8ToString(text_ptr),
            is_player !== 0,
            UTF8ToString(choices_json_ptr)
        );
    }
});

EM_JS(void, js_render_char_carousel, (int center_idx, int total_count), {
    if (typeof window !== 'undefined' && typeof window.popcRenderCharSlots === 'function') {
        window.popcRenderCharSlots(center_idx, total_count);
    }
});

EM_JS(void, js_clear_carousel_slot, (int slot_idx), {
    if (typeof document === 'undefined') return;
    var c = document.getElementById('popCharCanvas' + slot_idx);
    if (!c) return;
    var ctx = c.getContext('2d');
    if (ctx) {
        ctx.setTransform(1, 0, 0, 1, 0, 0);
        ctx.clearRect(0, 0, c.width, c.height);
    }
});

EM_JS(void, js_begin_frame, (int w, int h), {
    var canvas = typeof document !== 'undefined' ? document.getElementById('popcCanvas') : null;
    if (!canvas) return;
    var ctx = canvas.getContext('2d');
    if (!ctx) return;
    window.__popcCtx = ctx;
    ctx.setTransform(1, 0, 0, 1, 0, 0);
    ctx.globalAlpha = 1.0;

    var grad = ctx.createLinearGradient(0, 0, 0, h);
    grad.addColorStop(0, '#29A8FA');
    grad.addColorStop(1, '#A5E8FF');
    ctx.fillStyle = grad;
    ctx.fillRect(0, 0, w, h);
});

EM_JS(void, js_draw_gaf_sprite, (int layer_slot,
                                 float a, float b, float c, float d, float tx, float ty,
                                 float alpha, float sx, float sy, float sw, float sh,
                                 float px, float py, float elem_scale, int is_rotated), {
    if (typeof window === 'undefined') return;
    var ctx = window.__popcCtx;
    var atlas = (window.__popcLayerAtlases && window.__popcLayerAtlases[layer_slot]) || window.__popcAtlas;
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

EM_JS(void, js_draw_hit_gaf_sprite, (float a, float b, float c, float d, float tx, float ty,
                                     float alpha, float sx, float sy, float sw, float sh,
                                     float px, float py, float elem_scale, int is_rotated,
                                     float grid_scale, float bounds_left, float bounds_top), {
    if (typeof window === 'undefined') return;
    var ctx = window.__popcHitCtx;
    var atlas = window.__popcAtlas;
    if (!ctx || !atlas || sw <= 0 || sh <= 0) return;

    var inv = (elem_scale > 0.0001) ? (1.0 / elem_scale) : 1.0;
    ctx.save();
    ctx.globalAlpha = alpha < 0 ? 0 : (alpha > 1 ? 1 : alpha);
    ctx.setTransform(grid_scale, 0, 0, grid_scale, -bounds_left * grid_scale, -bounds_top * grid_scale);
    ctx.transform(a, b, c, d, tx, ty);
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

EM_JS(void, js_draw_avatar_shadow, (int target_slot, float sx, float sy, float scale), {
    if (typeof window === 'undefined') return;
    var ctx = (target_slot < 0)
        ? window.__popcCtx
        : ((typeof document !== 'undefined' && document.getElementById('popCharCanvas' + target_slot))
            ? document.getElementById('popCharCanvas' + target_slot).getContext('2d') : null);
    if (!ctx) return;
    ctx.save();
    ctx.setTransform(1, 0, 0, 1, 0, 0);
    ctx.fillStyle = 'rgba(0, 0, 0, 0.24)';
    ctx.beginPath();
    ctx.ellipse(sx, sy + 2 * scale, 48 * scale, 12 * scale, 0, 0, Math.PI * 2);
    ctx.fill();
    ctx.restore();
});

EM_JS(void, js_draw_avatar_limb, (int target_slot, float ox, float oy, float scale, float flip_x,
                                  float x0, float y0, float cx, float cy, float x1, float y1,
                                  float line_width, int fill_rgb, int outline_rgb), {
    if (typeof window === 'undefined') return;
    var ctx = (target_slot < 0)
        ? window.__popcCtx
        : ((typeof document !== 'undefined' && document.getElementById('popCharCanvas' + target_slot))
            ? document.getElementById('popCharCanvas' + target_slot).getContext('2d') : null);
    if (!ctx) return;

    function hex(rgb) {
        return '#' + ((rgb >>> 0) & 0xFFFFFF).toString(16).padStart(6, '0');
    }

    ctx.save();
    ctx.setTransform(1, 0, 0, 1, 0, 0);
    ctx.translate(ox, oy);
    ctx.scale(flip_x * scale, scale);
    ctx.lineCap = 'round';
    ctx.lineJoin = 'round';

    ctx.beginPath();
    ctx.moveTo(x0, y0);
    ctx.quadraticCurveTo(cx, cy, x1, y1);
    ctx.strokeStyle = hex(outline_rgb);
    ctx.lineWidth = line_width + 4.5;
    ctx.stroke();

    ctx.strokeStyle = hex(fill_rgb);
    ctx.lineWidth = line_width;
    ctx.stroke();
    ctx.restore();
});

EM_JS(void, js_draw_avatar_part_gaf, (int target_slot, const char *part_key_ptr,
                                      float ox, float oy, float scale, float flip_x,
                                      float jx, float jy, float rot_deg,
                                      float a, float b, float c, float d, float tx, float ty,
                                      float alpha, float sx, float sy, float sw, float sh,
                                      float px, float py, float elem_scale, int is_rotated,
                                      int tint_mode, int tint_rgb), {
    if (typeof window === 'undefined' || typeof window.popcDrawAvatarPart !== 'function') return;
    window.popcDrawAvatarPart(
        target_slot, UTF8ToString(part_key_ptr),
        ox, oy, scale, flip_x,
        jx, jy, rot_deg,
        a, b, c, d, tx, ty,
        alpha, sx, sy, sw, sh,
        px, py, elem_scale, is_rotated,
        tint_mode, tint_rgb
    );
});

EM_JS(void, js_draw_door_label, (float sx, float sy, const char *label_ptr), {
    if (typeof window === 'undefined') return;
    var ctx = window.__popcCtx;
    if (!ctx) return;
    var label = UTF8ToString(label_ptr);
    if (!label) return;
    var cw = ctx.canvas ? ctx.canvas.width : 960;
    var ch = ctx.canvas ? ctx.canvas.height : 540;

    ctx.save();
    ctx.setTransform(1, 0, 0, 1, 0, 0);
    ctx.font = '700 13px "CreativeBlock BB", "BillyBold", sans-serif';
    var tw = Math.max(66, ctx.measureText(label).width + 24);
    var th = 28;
    var cx = sx;
    if (cx - tw * 0.5 < 10) cx = 10 + tw * 0.5;
    if (cx + tw * 0.5 > cw - 10) cx = cw - 10 - tw * 0.5;
    var bx = cx - tw * 0.5;
    var by = sy - 16;
    if (by < 14) by = 14;
    if (by + th > ch - 14) by = ch - 14 - th;

    ctx.shadowColor = 'rgba(8, 30, 68, 0.32)';
    ctx.shadowBlur = 6;
    ctx.shadowOffsetY = 2;
    ctx.fillStyle = '#ffffff';
    ctx.strokeStyle = '#1b75e8';
    ctx.lineWidth = 3;
    ctx.beginPath();
    ctx.roundRect(bx, by, tw, th, 13);
    ctx.fill();
    ctx.shadowColor = 'transparent';
    ctx.stroke();

    ctx.textAlign = 'center';
    ctx.textBaseline = 'middle';
    ctx.fillStyle = '#0f4a9c';
    ctx.fillText(label, cx, by + th * 0.5 + 0.5);
    ctx.restore();
});

EM_JS(void, js_draw_peer_nametag, (float sx, float sy, const char *name_ptr), {
    if (typeof window === 'undefined') return;
    var ctx = window.__popcCtx;
    if (!ctx) return;
    var label = UTF8ToString(name_ptr);
    if (!label) return;

    ctx.save();
    ctx.setTransform(1, 0, 0, 1, 0, 0);
    ctx.font = '700 12px "BillyBold", "Montserrat", sans-serif';
    var tw = Math.min(180, Math.max(40, ctx.measureText(label).width + 16));
    var th = 21;
    var bx = sx - tw * 0.5;
    var by = sy - th * 0.5;

    ctx.fillStyle = 'rgba(15, 35, 68, 0.68)';
    ctx.strokeStyle = 'rgba(255, 255, 255, 0.55)';
    ctx.lineWidth = 1.5;
    ctx.beginPath();
    ctx.roundRect(bx, by, tw, th, 10);
    ctx.fill();
    ctx.stroke();

    ctx.textAlign = 'center';
    ctx.textBaseline = 'middle';
    ctx.fillStyle = '#ffffff';
    ctx.fillText(label, sx, sy + 0.5, tw - 10);
    ctx.restore();
});

EM_JS(void, js_draw_quest_marker, (float sx, float sy, float bob_y), {
    if (typeof window === 'undefined') return;
    var ctx = window.__popcCtx;
    if (!ctx) return;

    var cx = sx;
    var cy = sy + bob_y;
    var r = 15.5;

    ctx.save();
    ctx.setTransform(1, 0, 0, 1, 0, 0);

    /* Soft drop shadow under badge. */
    ctx.fillStyle = 'rgba(15, 24, 42, 0.28)';
    ctx.beginPath();
    ctx.ellipse(cx, cy + r + 3.5, 10, 3.2, 0, 0, Math.PI * 2);
    ctx.fill();

    /* Outer white halo and warm amber outline. */
    ctx.beginPath();
    ctx.arc(cx, cy, r + 2.5, 0, Math.PI * 2);
    ctx.fillStyle = '#ffffff';
    ctx.fill();
    ctx.lineWidth = 2.2;
    ctx.strokeStyle = '#8a4b00';
    ctx.stroke();

    /* Glossy golden Poptropica quest disc. */
    var grad = ctx.createLinearGradient(cx, cy - r, cx, cy + r);
    grad.addColorStop(0, '#fff394');
    grad.addColorStop(0.45, '#ffd426');
    grad.addColorStop(1, '#f59e0b');
    ctx.beginPath();
    ctx.arc(cx, cy, r - 0.5, 0, Math.PI * 2);
    ctx.fillStyle = grad;
    ctx.fill();

    /* Top specular highlight. */
    ctx.beginPath();
    ctx.ellipse(cx, cy - r * 0.42, r * 0.56, r * 0.28, 0, 0, Math.PI * 2);
    ctx.fillStyle = 'rgba(255, 255, 255, 0.48)';
    ctx.fill();

    /* Bold exclamation mark glyph. */
    ctx.font = '900 22px "CreativeBlock BB", "BillyBold", sans-serif';
    ctx.textAlign = 'center';
    ctx.textBaseline = 'middle';
    ctx.lineWidth = 3.2;
    ctx.strokeStyle = '#6b3600';
    ctx.strokeText('!', cx, cy + 1.5);
    ctx.fillStyle = '#ffffff';
    ctx.fillText('!', cx, cy + 1.5);

    ctx.restore();
});

EM_JS(void, js_draw_item_pickup, (float sx, float sy, float bob_y, float phase, int hovered), {
    if (typeof window === 'undefined') return;
    var ctx = window.__popcCtx;
    if (!ctx) return;

    var cx = sx;
    var cy = sy + bob_y;
    var pulse = 0.5 + 0.5 * Math.sin(phase * 1.4);
    var r = hovered ? 16.5 : 14.0;

    ctx.save();
    ctx.setTransform(1, 0, 0, 1, 0, 0);

    /* Ground shadow below bobbing collectible. */
    ctx.fillStyle = 'rgba(10, 26, 48, 0.28)';
    ctx.beginPath();
    ctx.ellipse(cx, sy + 18, 12.5 - bob_y * 0.25, 3.8, 0, 0, Math.PI * 2);
    ctx.fill();

    /* Soft pulsing cyan-gold halo ring. */
    var glowR = r + 7.0 + pulse * 4.5;
    var halo = ctx.createRadialGradient(cx, cy, r * 0.4, cx, cy, glowR);
    halo.addColorStop(0, hovered ? 'rgba(125, 249, 255, 0.65)' : 'rgba(56, 226, 255, 0.45)');
    halo.addColorStop(0.55, 'rgba(255, 224, 102, 0.25)');
    halo.addColorStop(1, 'rgba(56, 226, 255, 0)');
    ctx.fillStyle = halo;
    ctx.beginPath();
    ctx.arc(cx, cy, glowR, 0, Math.PI * 2);
    ctx.fill();

    /* Crisp faceted diamond emblem with white border and deep teal/amber outline. */
    ctx.beginPath();
    ctx.moveTo(cx, cy - r - 2);
    ctx.lineTo(cx + r, cy);
    ctx.lineTo(cx, cy + r + 2);
    ctx.lineTo(cx - r, cy);
    ctx.closePath();
    ctx.fillStyle = '#ffffff';
    ctx.fill();
    ctx.lineWidth = 2.6;
    ctx.strokeStyle = hovered ? '#0d6efd' : '#8a4b00';
    ctx.stroke();

    var ir = r - 2.6;
    var gemGrad = ctx.createLinearGradient(cx - ir, cy - ir, cx + ir, cy + ir);
    gemGrad.addColorStop(0, '#fff7b0');
    gemGrad.addColorStop(0.45, '#ffd426');
    gemGrad.addColorStop(0.8, '#22d3ee');
    gemGrad.addColorStop(1, '#0ea5e9');
    ctx.beginPath();
    ctx.moveTo(cx, cy - ir - 1.5);
    ctx.lineTo(cx + ir, cy);
    ctx.lineTo(cx, cy + ir + 1.5);
    ctx.lineTo(cx - ir, cy);
    ctx.closePath();
    ctx.fillStyle = gemGrad;
    ctx.fill();

    /* Inner top-left facet highlight. */
    ctx.beginPath();
    ctx.moveTo(cx, cy - ir - 0.5);
    ctx.lineTo(cx + ir * 0.45, cy - ir * 0.15);
    ctx.lineTo(cx, cy + ir * 0.15);
    ctx.lineTo(cx - ir * 0.65, cy);
    ctx.closePath();
    ctx.fillStyle = 'rgba(255, 255, 255, 0.52)';
    ctx.fill();

    /* Two twinkling 4-point sparkles. */
    for (var k = 0; k < 2; k++) {
        var sp = phase * 1.8 + k * Math.PI;
        var sa = 0.35 + 0.65 * Math.max(0, Math.sin(sp));
        var ox = (k === 0 ? 1 : -1) * (r + 4.0);
        var oy = (k === 0 ? -1 : 1) * (r * 0.55);
        var sr = (3.5 + 2.5 * sa) * (hovered ? 1.15 : 1.0);
        ctx.fillStyle = 'rgba(255, 255, 255, ' + sa.toFixed(2) + ')';
        ctx.beginPath();
        ctx.moveTo(cx + ox, cy + oy - sr);
        ctx.lineTo(cx + ox + sr * 0.32, cy + oy - sr * 0.32);
        ctx.lineTo(cx + ox + sr, cy + oy);
        ctx.lineTo(cx + ox + sr * 0.32, cy + oy + sr * 0.32);
        ctx.lineTo(cx + ox, cy + oy + sr);
        ctx.lineTo(cx + ox - sr * 0.32, cy + oy + sr * 0.32);
        ctx.lineTo(cx + ox - sr, cy + oy);
        ctx.lineTo(cx + ox - sr * 0.32, cy + oy - sr * 0.32);
        ctx.closePath();
        ctx.fill();
    }

    ctx.restore();
});

EM_JS(void, js_draw_item_sparkle, (float sx, float sy, float bob_y, float phase, int hovered), {
    if (typeof window === 'undefined') return;
    var ctx = window.__popcCtx;
    if (!ctx) return;

    var cx = sx;
    var cy = sy + bob_y;
    var pulse = 0.5 + 0.5 * Math.sin(phase * 1.4);
    var r = hovered ? 22.0 : 17.0;

    ctx.save();
    ctx.setTransform(1, 0, 0, 1, 0, 0);

    var glowR = r + 8.0 + pulse * 5.0;
    var halo = ctx.createRadialGradient(cx, cy, r * 0.25, cx, cy, glowR);
    halo.addColorStop(0, hovered ? 'rgba(255, 245, 160, 0.48)' : 'rgba(255, 242, 150, 0.28)');
    halo.addColorStop(1, 'rgba(255, 242, 150, 0)');
    ctx.fillStyle = halo;
    ctx.beginPath();
    ctx.arc(cx, cy, glowR, 0, Math.PI * 2);
    ctx.fill();

    for (var k = 0; k < 2; k++) {
        var sp = phase * 1.8 + k * Math.PI;
        var sa = 0.35 + 0.65 * Math.max(0, Math.sin(sp));
        var ox = (k === 0 ? 1 : -1) * (r + 2.0);
        var oy = (k === 0 ? -1 : 1) * (r * 0.55);
        var sr = (3.0 + 2.2 * sa) * (hovered ? 1.15 : 1.0);
        ctx.fillStyle = 'rgba(255, 255, 255, ' + sa.toFixed(2) + ')';
        ctx.beginPath();
        ctx.moveTo(cx + ox, cy + oy - sr);
        ctx.lineTo(cx + ox + sr * 0.32, cy + oy - sr * 0.32);
        ctx.lineTo(cx + ox + sr, cy + oy);
        ctx.lineTo(cx + ox + sr * 0.32, cy + oy + sr * 0.32);
        ctx.lineTo(cx + ox, cy + oy + sr);
        ctx.lineTo(cx + ox - sr * 0.32, cy + oy + sr * 0.32);
        ctx.lineTo(cx + ox - sr, cy + oy);
        ctx.lineTo(cx + ox - sr * 0.32, cy + oy - sr * 0.32);
        ctx.closePath();
        ctx.fill();
    }

    ctx.restore();
});

/* =========================================================================
 * Helpers
 * ========================================================================= */

static float clampf(float v, float lo, float hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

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

static char ascii_tolower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static bool ascii_ieq_cstr(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (ascii_tolower(*a) != ascii_tolower(*b)) return false;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static bool ascii_ieq_n(const char *a, size_t alen, const char *b) {
    if (!a || !b) return false;
    size_t blen = strlen(b);
    if (alen != blen) return false;
    for (size_t i = 0; i < alen; i++) {
        if (ascii_tolower(a[i]) != ascii_tolower(b[i])) return false;
    }
    return true;
}

/*
 * Normalize get_avatar_parts.php eyeState tokens (open_male, open_female,
 * squint_male, squint_female, casual, angry, happy) to canonical base states.
 */
static bool normalize_eye_state_cstr(const char *raw, char *out_norm, size_t cap) {
    if (!raw || !raw[0]) return false;
    size_t len = strlen(raw);
    if (len > 5 && ascii_ieq_n(raw + len - 5, 5, "_male")) {
        len -= 5;
    } else if (len > 7 && ascii_ieq_n(raw + len - 7, 7, "_female")) {
        len -= 7;
    }
    static const char *const kStates[] = {
        "open", "squint", "casual", "angry", "happy",
        "mean", "cry", "laugh", "blink", "closed"
    };
    for (size_t i = 0; i < sizeof(kStates) / sizeof(kStates[0]); i++) {
        if (ascii_ieq_n(raw, len, kStates[i])) {
            if (out_norm && cap > 0) {
                snprintf(out_norm, cap, "%s", kStates[i]);
            }
            return true;
        }
    }
    return false;
}

static bool ascii_starts_with_ci_cstr(const char *s, const char *prefix) {
    if (!s || !prefix) return false;
    while (*prefix) {
        if (!*s) return false;
        if (ascii_tolower(*s) != ascii_tolower(*prefix)) return false;
        s++;
        prefix++;
    }
    return true;
}

static bool ascii_contains_ci_n(const char *hay, size_t hay_len, const char *needle) {
    if (!hay || !needle || !needle[0]) return false;
    size_t nlen = strlen(needle);
    if (nlen > hay_len) return false;
    for (size_t i = 0; i + nlen <= hay_len; i++) {
        size_t j = 0;
        while (j < nlen && ascii_tolower(hay[i + j]) == ascii_tolower(needle[j])) {
            j++;
        }
        if (j == nlen) return true;
    }
    return false;
}

static bool ascii_ieq_no_underscore(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a || *b) {
        while (*a == '_') a++;
        while (*b == '_') b++;
        if (!*a || !*b) return *a == '\0' && *b == '\0';
        if (ascii_tolower(*a) != ascii_tolower(*b)) return false;
        a++;
        b++;
    }
    return true;
}

/*
 * Match door IDs against suffixed GAF trigger variants such as
 * doorBaron -> doorBaron6 or exitToMapLeft -> exitToMapLeftA.
 */
static bool is_trigger_variant_match(const char *door_id, const char *trig_name) {
    if (!door_id || !door_id[0] || !trig_name || !trig_name[0]) return false;
    const char *a = door_id;
    const char *b = trig_name;
    while (*a) {
        while (*a == '_') a++;
        while (*b == '_') b++;
        if (!*a) break;
        if (!*b || ascii_tolower(*a) != ascii_tolower(*b)) return false;
        a++;
        b++;
    }
    while (*b == '_') b++;
    if (!*b) return true;

    size_t rem_len = strlen(b);
    if (rem_len > 3) return false;

    bool all_digits = true;
    for (size_t i = 0; i < rem_len; i++) {
        if (b[i] < '0' || b[i] > '9') {
            all_digits = false;
            break;
        }
    }
    if (all_digits) return true;

    /* Single trailing letter variant (e.g. exitToMapLeftA) or digits + single letter (doorBaron6A). */
    bool last_is_alpha = ((b[rem_len - 1] >= 'A' && b[rem_len - 1] <= 'Z') ||
                          (b[rem_len - 1] >= 'a' && b[rem_len - 1] <= 'z'));
    if (last_is_alpha) {
        for (size_t i = 0; i + 1 < rem_len; i++) {
            if (b[i] < '0' || b[i] > '9') return false;
        }
        return true;
    }
    return false;
}

static bool parse_door_target(const char *raw, char *out_island, size_t island_cap,
                              char *out_scene, size_t scene_cap) {
    if (!raw || !raw[0]) return false;

    /* adScene placeholder doors ("dest", "previousScene", "return") return to previous scene or Map. */
    if (ascii_ieq_cstr(raw, "dest") ||
        ascii_ieq_cstr(raw, "previous") ||
        ascii_ieq_cstr(raw, "previousScene") ||
        ascii_ieq_cstr(raw, "return")) {
        if (g.prev_island[0] && g.prev_scene_name[0] &&
            (!ascii_ieq_cstr(g.prev_island, g.island) ||
             !ascii_ieq_cstr(g.prev_scene_name, g.scene_name))) {
            snprintf(out_island, island_cap, "%s", g.prev_island);
            snprintf(out_scene, scene_cap, "%s", g.prev_scene_name);
        } else {
            snprintf(out_island, island_cap, "map");
            snprintf(out_scene, scene_cap, "map");
        }
        return true;
    }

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

    /* Any *.map.Map or *.Map target routes to the Island Map modal. */
    if (count >= 1 && lens[count - 1] == 3 &&
        ascii_tolower(parts[count - 1][0]) == 'm' &&
        ascii_tolower(parts[count - 1][1]) == 'a' &&
        ascii_tolower(parts[count - 1][2]) == 'p') {
        snprintf(out_island, island_cap, "map");
        snprintf(out_scene, scene_cap, "map");
        return true;
    }

    const char *isl = NULL;
    size_t isl_len = 0;
    const char *scn = NULL;
    size_t scn_len = 0;

    if (count >= 4 && lens[0] == 4 && memcmp(parts[0], "game", 4) == 0 &&
        lens[1] == 6 && memcmp(parts[1], "scenes", 6) == 0) {
        isl = parts[2];
        isl_len = lens[2];
        if (count >= 5 && lens[count - 1] > 0 &&
            parts[count - 1][0] >= 'A' && parts[count - 1][0] <= 'Z') {
            scn = parts[count - 2];
            scn_len = lens[count - 2];
        } else {
            scn = parts[3];
            scn_len = lens[3];
        }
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

static void init_default_quickpick_looks(void) {
    g.quickpick_count = 1;
    pop_avatar_look_init_defaults(&g.quickpick_looks[0]);
    snprintf(g.quickpick_looks[0].id, sizeof(g.quickpick_looks[0].id), "Poptropican");
    g.player_look = g.quickpick_looks[0];
}

static void request_look_parts(const PopAvatarLook *look) {
    if (!look) return;
    for (int s = 0; s < POP_SLOT_COUNT; s++) {
        const char *part_name = look->parts[s];
        if (!part_name[0]) continue;
        if (ascii_ieq_cstr(part_name, "empty") || ascii_ieq_cstr(part_name, "none")) {
            continue;
        }
        const char *folder = pop_avatar_slot_folder((PopPartSlot)s);
        if (folder && folder[0]) {
            js_request_avatar_part(folder, part_name);
        }
    }
}

static const popc_part_gaf_t *find_part_gaf(const char *key) {
    for (size_t i = 0; i < g.part_gaf_count; i++) {
        if (g.part_gafs[i].loaded && strcmp(g.part_gafs[i].key, key) == 0) {
            return &g.part_gafs[i];
        }
    }
    return NULL;
}

static void draw_avatar_instance(int target_slot, float sx, float sy, float scale,
                                 bool facing_left, PopAnimId anim_id, float anim_time,
                                 bool is_speaking, float spin_deg, const PopAvatarLook *look) {
    if (!look) return;

    PopAnimPose pose;
    pop_anim_sample(&g.rig, &g.anims, anim_id, anim_time, &pose);
    if (is_speaking) {
        /* Subtle speaking head bob and tilt so active dialog speakers look alive. */
        float bob = sinf(anim_time * 14.0f) * 1.6f;
        float tilt = sinf(anim_time * 9.5f) * 3.0f;
        pose.joints[POP_JOINT_HEAD].y += bob;
        pose.joints[POP_JOINT_HEAD].rot_deg += tilt;
        pose.joints[POP_JOINT_HAIR].y += bob;
        pose.joints[POP_JOINT_HAIR].rot_deg += tilt;
    }

    PopAvatarDrawCmd cmds[POP_AVATAR_MAX_CMDS];
    size_t cmd_count = pop_avatar_emit_draw_order(&g.rig, &pose, look, cmds, POP_AVATAR_MAX_CMDS);

    bool do_spin = (fabsf(spin_deg) > 0.01f);
    float spin_rad = spin_deg * (3.14159265f / 180.0f);
    float cos_r = do_spin ? cosf(spin_rad) : 1.0f;
    float sin_r = do_spin ? sinf(spin_rad) : 0.0f;

    if (target_slot < 0 && !do_spin) {
        js_draw_avatar_shadow(target_slot, sx, sy, scale);
    }

    /* Rig y = edge_bottom (100) sits at ground point sy. Default rig faces left (-X). */
    float ox = sx;
    float oy = sy - g.rig.edge_bottom * scale;
    float flip_x = facing_left ? 1.0f : -1.0f;

    for (size_t i = 0; i < cmd_count; i++) {
        const PopAvatarDrawCmd *cmd = &cmds[i];
        if (cmd->kind == POP_DRAW_LIMB) {
            float x0 = cmd->x0, y0 = cmd->y0;
            float cx = cmd->cx, cy = cmd->cy;
            float x1 = cmd->x1, y1 = cmd->y1;
            if (do_spin) {
                float rx0 = x0 * cos_r - y0 * sin_r;
                float ry0 = x0 * sin_r + y0 * cos_r;
                float rcx = cx * cos_r - cy * sin_r;
                float rcy = cx * sin_r + cy * cos_r;
                float rx1 = x1 * cos_r - y1 * sin_r;
                float ry1 = x1 * sin_r + y1 * cos_r;
                x0 = rx0; y0 = ry0;
                cx = rcx; cy = rcy;
                x1 = rx1; y1 = ry1;
            }
            js_draw_avatar_limb(
                target_slot, ox, oy, scale, flip_x,
                x0, y0, cx, cy, x1, y1,
                cmd->line_width, (int)cmd->tint_rgb, (int)cmd->outline_rgb
            );
            continue;
        }

        const char *folder = pop_avatar_slot_folder(cmd->slot);
        if (!folder[0] || !cmd->part_name[0]) continue;

        char key[80];
        snprintf(key, sizeof(key), "%s/%s", folder, cmd->part_name);
        const popc_part_gaf_t *part = find_part_gaf(key);
        if (!part) {
            js_request_avatar_part(folder, cmd->part_name);
            /* If an optional mouth or special eye part failed, try default fallback if cached. */
            if (cmd->slot == POP_SLOT_MOUTH && strcmp(cmd->part_name, "1") != 0) {
                part = find_part_gaf("mouth/1");
                if (part) {
                    snprintf(key, sizeof(key), "mouth/1");
                }
            } else if (cmd->slot == POP_SLOT_EYES && strcmp(cmd->part_name, "eyes") != 0) {
                part = find_part_gaf("eyes/eyes");
                if (part) {
                    snprintf(key, sizeof(key), "eyes/eyes");
                }
            }
            if (!part) continue;
        }

        const PopGafScene *S = &part->scene;
        float draw_jx = cmd->x;
        float draw_jy = cmd->y;
        float draw_rot = cmd->rot_deg;
        if (is_speaking && cmd->slot == POP_SLOT_MOUTH) {
            draw_jy += fabsf(sinf(anim_time * 16.0f)) * 2.2f;
        }
        if (do_spin) {
            float rjx = draw_jx * cos_r - draw_jy * sin_r;
            float rjy = draw_jx * sin_r + draw_jy * cos_r;
            draw_jx = rjx;
            draw_jy = rjy;
            draw_rot += spin_deg;
        }
        for (size_t p_i = 0; p_i < S->placement_count; p_i++) {
            const PopGafPlacement *p = &S->placements[p_i];
            if (p->element_index < 0 || (size_t)p->element_index >= S->element_count) {
                continue;
            }
            const PopGafAtlasElement *el = &S->elements[p->element_index];
            js_draw_avatar_part_gaf(
                target_slot, key,
                ox, oy, scale, flip_x,
                draw_jx, draw_jy, draw_rot,
                p->a, p->b, p->c, p->d, p->tx, p->ty,
                p->alpha, el->x, el->y, el->w, el->h,
                el->pivot_x, el->pivot_y, el->scale,
                el->is_rotated ? 1 : 0,
                (int)cmd->tint_mode, (int)cmd->tint_rgb
            );
        }
    }
}

static void draw_movieclip_npc(const char *part_key, const popc_part_gaf_t *part,
                               float sx, float sy, bool facing_left,
                               float anim_time, bool is_speaking) {
    if (!part || !part->loaded) return;
    const PopGafScene *S = &part->scene;
    if (S->placement_count == 0) return;

    js_draw_avatar_shadow(-1, sx, sy, g.rig.scale);

    /* Align MovieClip bottom edge to ground point sy, matching Poptropica setSpatialFromEdge(). */
    float bottom = (S->root_rect_h > 0.0f) ? (S->root_rect_y + S->root_rect_h) : 0.0f;
    if (bottom < 0.0f) bottom = 0.0f;
    float bob_y = sinf(anim_time * 2.6f) * 1.6f;
    if (is_speaking) {
        bob_y += sinf(anim_time * 12.0f) * 1.4f;
    }

    float ox = sx;
    float oy = sy - bottom + bob_y;
    /* Poptropica movieClip NPCs face left by default (scaleX > 0 for left, < 0 for right). */
    float flip_x = facing_left ? 1.0f : -1.0f;

    for (size_t p_i = 0; p_i < S->placement_count; p_i++) {
        const PopGafPlacement *p = &S->placements[p_i];
        if (p->element_index < 0 || (size_t)p->element_index >= S->element_count) {
            continue;
        }
        const PopGafAtlasElement *el = &S->elements[p->element_index];
        js_draw_avatar_part_gaf(
            -1, part_key,
            ox, oy, 1.0f, flip_x,
            0.0f, 0.0f, 0.0f,
            p->a, p->b, p->c, p->d, p->tx, p->ty,
            p->alpha, el->x, el->y, el->w, el->h,
            el->pivot_x, el->pivot_y, el->scale,
            el->is_rotated ? 1 : 0,
            0, 0
        );
    }
}

static void draw_scene_item_gaf(const char *part_key, const popc_part_gaf_t *part,
                                float sx, float sy, float bob_y, float phase, bool hovered) {
    if (!part || !part->loaded) return;
    const PopGafScene *S = &part->scene;
    if (S->placement_count == 0) return;

    float scale = hovered ? 1.08f : 1.0f;
    float cx_off = (S->root_rect_w > 0.0f) ? (S->root_rect_x + S->root_rect_w * 0.5f) : 0.0f;
    float cy_off = (S->root_rect_h > 0.0f) ? (S->root_rect_y + S->root_rect_h * 0.5f) : 0.0f;
    float ox = sx - cx_off * scale;
    float oy = (sy + bob_y) - cy_off * scale;

    js_draw_item_sparkle(sx, sy, bob_y, phase, hovered ? 1 : 0);

    for (size_t p_i = 0; p_i < S->placement_count; p_i++) {
        const PopGafPlacement *p = &S->placements[p_i];
        if (p->element_index < 0 || (size_t)p->element_index >= S->element_count) {
            continue;
        }
        const PopGafAtlasElement *el = &S->elements[p->element_index];
        js_draw_avatar_part_gaf(
            -1, part_key,
            ox, oy, scale, 1.0f,
            0.0f, 0.0f, 0.0f,
            p->a, p->b, p->c, p->d, p->tx, p->ty,
            p->alpha, el->x, el->y, el->w, el->h,
            el->pivot_x, el->pivot_y, el->scale,
            el->is_rotated ? 1 : 0,
            0, 0
        );
    }
}

/* =========================================================================
 * Collision Grid (bitmap_hits.gaf) and Camera Helpers
 * ========================================================================= */

static uint8_t hit_mask_sample_raw(float wx, float wy) {
    if (!g.hit_mask || g.hit_w <= 0 || g.hit_h <= 0 || g.hit_scale <= 0.0f) {
        return POPC_HIT_EMPTY;
    }
    int gx = (int)floorf((wx - g.scene.bounds.left) * g.hit_scale);
    int gy = (int)floorf((wy - g.scene.bounds.top) * g.hit_scale);
    if (gx < 0 || gy < 0 || gx >= g.hit_w || gy >= g.hit_h) {
        return POPC_HIT_EMPTY;
    }
    return g.hit_mask[(size_t)gy * (size_t)g.hit_w + (size_t)gx];
}

static uint8_t hit_mask_sample(float wx, float wy) {
    return (uint8_t)(hit_mask_sample_raw(wx, wy) & 0x0Fu);
}

static int hit_mask_surface_sample(float wx, float wy) {
    return (int)((hit_mask_sample_raw(wx, wy) >> 4) & 0x0Fu);
}

static int classify_hit_surface(const char *name, size_t len) {
    if (!name || len == 0) return POPC_SURF_CONCRETE;
    if (ascii_contains_ci_n(name, len, "grass") ||
        ascii_contains_ci_n(name, len, "lawn") ||
        ascii_contains_ci_n(name, len, "leaf") ||
        ascii_contains_ci_n(name, len, "leaves") ||
        ascii_contains_ci_n(name, len, "bush") ||
        ascii_contains_ci_n(name, len, "moss") ||
        ascii_contains_ci_n(name, len, "hedge") ||
        ascii_contains_ci_n(name, len, "meadow")) {
        return POPC_SURF_GRASS;
    }
    if (ascii_contains_ci_n(name, len, "snow") ||
        ascii_contains_ci_n(name, len, "ice") ||
        ascii_contains_ci_n(name, len, "frost") ||
        ascii_contains_ci_n(name, len, "winter")) {
        return POPC_SURF_SNOW;
    }
    if (ascii_contains_ci_n(name, len, "sand") ||
        ascii_contains_ci_n(name, len, "beach") ||
        ascii_contains_ci_n(name, len, "dune")) {
        return POPC_SURF_SAND;
    }
    if (ascii_contains_ci_n(name, len, "wood") ||
        ascii_contains_ci_n(name, len, "plank") ||
        ascii_contains_ci_n(name, len, "deck") ||
        ascii_contains_ci_n(name, len, "dock") ||
        ascii_contains_ci_n(name, len, "bridge") ||
        ascii_contains_ci_n(name, len, "tree") ||
        ascii_contains_ci_n(name, len, "branch") ||
        ascii_contains_ci_n(name, len, "crate") ||
        ascii_contains_ci_n(name, len, "barrel") ||
        ascii_contains_ci_n(name, len, "table") ||
        ascii_contains_ci_n(name, len, "porch") ||
        ascii_contains_ci_n(name, len, "ship") ||
        ascii_contains_ci_n(name, len, "boat") ||
        ascii_contains_ci_n(name, len, "fence")) {
        return POPC_SURF_WOOD;
    }
    if (ascii_contains_ci_n(name, len, "metal") ||
        ascii_contains_ci_n(name, len, "steel") ||
        ascii_contains_ci_n(name, len, "iron") ||
        ascii_contains_ci_n(name, len, "pipe") ||
        ascii_contains_ci_n(name, len, "grate") ||
        ascii_contains_ci_n(name, len, "girder") ||
        ascii_contains_ci_n(name, len, "vent") ||
        ascii_contains_ci_n(name, len, "rail") ||
        ascii_contains_ci_n(name, len, "car") ||
        ascii_contains_ci_n(name, len, "truck")) {
        return POPC_SURF_METAL;
    }
    if (ascii_contains_ci_n(name, len, "dirt") ||
        ascii_contains_ci_n(name, len, "mud") ||
        ascii_contains_ci_n(name, len, "soil") ||
        ascii_contains_ci_n(name, len, "earth")) {
        return POPC_SURF_DIRT;
    }
    return POPC_SURF_CONCRETE;
}

static int infer_scene_default_surface(void) {
    char combined[136];
    snprintf(combined, sizeof(combined), "%s/%s", g.island, g.scene_name);
    size_t len = strlen(combined);
    if (ascii_contains_ci_n(combined, len, "winter") ||
        ascii_contains_ci_n(combined, len, "snow") ||
        ascii_contains_ci_n(combined, len, "survival1") ||
        ascii_contains_ci_n(combined, len, "survival2")) {
        return POPC_SURF_SNOW;
    }
    if (ascii_contains_ci_n(combined, len, "arab") ||
        ascii_contains_ci_n(combined, len, "sand") ||
        ascii_contains_ci_n(combined, len, "beach") ||
        ascii_contains_ci_n(combined, len, "desert") ||
        ascii_contains_ci_n(combined, len, "scarab") ||
        ascii_contains_ci_n(combined, len, "tomb")) {
        return POPC_SURF_SAND;
    }
    if (ascii_contains_ci_n(combined, len, "baronDeck") ||
        ascii_contains_ci_n(combined, len, "baronHouse") ||
        ascii_contains_ci_n(combined, len, "baronStore") ||
        ascii_contains_ci_n(combined, len, "clubhouse") ||
        ascii_contains_ci_n(combined, len, "cabin") ||
        ascii_contains_ci_n(combined, len, "shack") ||
        ascii_contains_ci_n(combined, len, "ship") ||
        ascii_contains_ci_n(combined, len, "saloon") ||
        ascii_contains_ci_n(combined, len, "house")) {
        return POPC_SURF_WOOD;
    }
    if (ascii_contains_ci_n(combined, len, "homeHub") ||
        ascii_contains_ci_n(combined, len, "forest") ||
        ascii_contains_ci_n(combined, len, "park") ||
        ascii_contains_ci_n(combined, len, "garden") ||
        ascii_contains_ci_n(combined, len, "farm") ||
        ascii_contains_ci_n(combined, len, "viking") ||
        ascii_contains_ci_n(combined, len, "survival") ||
        ascii_contains_ci_n(combined, len, "fairytale")) {
        return POPC_SURF_GRASS;
    }
    if (ascii_contains_ci_n(combined, len, "space") ||
        ascii_contains_ci_n(combined, len, "moon") ||
        ascii_contains_ci_n(combined, len, "factory") ||
        ascii_contains_ci_n(combined, len, "lab") ||
        ascii_contains_ci_n(combined, len, "tower") ||
        ascii_contains_ci_n(combined, len, "arcade")) {
        return POPC_SURF_METAL;
    }
    return POPC_SURF_CONCRETE;
}

static int sample_player_surface(float wx, float wy) {
    static const float kOffsets[] = { 2.0f, 6.0f, 0.0f, 10.0f };
    for (size_t i = 0; i < sizeof(kOffsets) / sizeof(kOffsets[0]); i++) {
        int s = hit_mask_surface_sample(wx, wy + kOffsets[i]);
        if (s != POPC_SURF_CONCRETE) {
            return s;
        }
    }
    return infer_scene_default_surface();
}

static void play_surface_footstep(int surf, int step_idx) {
    bool odd = (step_idx & 1) != 0;
    const char *sfx = odd ? "effects/fs_concrete_02.mp3" : "effects/fs_concrete_04.mp3";
    switch (surf) {
        case POPC_SURF_GRASS:
            sfx = odd ? "effects/fs_grass_01.mp3" : "effects/fs_grass_02.mp3";
            break;
        case POPC_SURF_WOOD:
            sfx = odd ? "effects/fs_wood_02.mp3" : "effects/fs_wood_04.mp3";
            break;
        case POPC_SURF_METAL:
            sfx = odd ? "effects/fs_general_metal_03.mp3" : "effects/fs_general_metal_04.mp3";
            break;
        case POPC_SURF_SNOW:
            sfx = odd ? "effects/fs_snow_04.mp3" : "effects/fs_crisp_snow_04.mp3";
            break;
        case POPC_SURF_SAND:
            sfx = odd ? "effects/fs_fine_sand_01.mp3" : "effects/fs_fine_sand_02.mp3";
            break;
        case POPC_SURF_DIRT:
            sfx = "effects/fs_dirt_04.mp3";
            break;
        default:
            break;
    }
    js_play_sfx_vol(sfx, 0.34f);
}

static void play_surface_landing(int surf) {
    const char *sfx = "effects/ls_concrete_01.mp3";
    switch (surf) {
        case POPC_SURF_GRASS:
            sfx = "effects/ls_grass_01.mp3";
            break;
        case POPC_SURF_WOOD:
            sfx = "effects/ls_wood_02.mp3";
            break;
        case POPC_SURF_METAL:
            sfx = "effects/ls_metal_02.mp3";
            break;
        case POPC_SURF_SNOW:
            sfx = "effects/ls_snow_02.mp3";
            break;
        case POPC_SURF_SAND:
            sfx = "effects/ls_sand_01.mp3";
            break;
        case POPC_SURF_DIRT:
            sfx = "effects/ls_dirt_02.mp3";
            break;
        default:
            break;
    }
    js_play_sfx(sfx);
}

static bool is_standable_kind(uint8_t k) {
    return k == POPC_HIT_PLATFORM || k == POPC_HIT_BOUNCE;
}

static bool is_on_climb_surface(float wx, float wy) {
    return hit_mask_sample(wx, wy - 30.0f) == POPC_HIT_CLIMB ||
           hit_mask_sample(wx, wy - 52.0f) == POPC_HIT_CLIMB ||
           hit_mask_sample(wx, wy - 10.0f) == POPC_HIT_CLIMB;
}

static bool find_surface_below(float wx, float start_y, float max_y,
                               float *out_y, uint8_t *out_kind) {
    if (!g.hit_mask || g.hit_w <= 0 || g.hit_h <= 0) {
        return false;
    }
    float step = 1.0f / (g.hit_scale > 0.01f ? g.hit_scale : 0.25f);
    if (step < 2.0f) step = 2.0f;
    bool prev_solid = is_standable_kind(hit_mask_sample(wx, start_y - step));
    for (float y = start_y; y <= max_y; y += step) {
        uint8_t cur = hit_mask_sample(wx, y);
        bool cur_solid = is_standable_kind(cur);
        if (cur_solid && !prev_solid) {
            *out_y = y;
            if (out_kind) *out_kind = cur;
            return true;
        }
        prev_solid = cur_solid;
    }
    return false;
}

static bool find_platform_below(float wx, float start_y, float max_y, float *out_y) {
    return find_surface_below(wx, start_y, max_y, out_y, NULL);
}

static bool is_player_inside_wall(float wx, float wy) {
    return hit_mask_sample(wx, wy - 24.0f) == POPC_HIT_WALL ||
           hit_mask_sample(wx, wy - 34.0f) == POPC_HIT_WALL ||
           hit_mask_sample(wx, wy - 52.0f) == POPC_HIT_WALL;
}

static float nudge_player_out_of_wall(float wx, float wy) {
    if (!is_player_inside_wall(wx, wy)) {
        return wx;
    }
    float left = g.scene.bounds.left + 24.0f;
    float right = g.scene.bounds.right - 24.0f;
    for (float dist = 16.0f; dist <= 160.0f; dist += 16.0f) {
        float rx = clampf(wx + dist, left, right);
        if (!is_player_inside_wall(rx, wy)) return rx;
        float lx = clampf(wx - dist, left, right);
        if (!is_player_inside_wall(lx, wy)) return lx;
    }
    return wx;
}

static void clamp_camera_to_scene(pop_camera_t *cam) {
    const pop_rect_t *lim = &g.scene.camera_limits;
    float min_x = lim->left;
    float max_x = lim->right - cam->view_w;
    if (max_x < min_x) max_x = min_x;

    /* Allow camera top up to bounds.top and avoid excess empty margin below bounds.bottom. */
    float min_y = fminf(lim->top, g.scene.bounds.top);
    float eff_bottom = lim->bottom;
    float max_ground_bottom = g.scene.bounds.bottom + 36.0f;
    if (eff_bottom > max_ground_bottom) {
        eff_bottom = max_ground_bottom;
    }
    float max_y = eff_bottom - cam->view_h;
    if (max_y < min_y) max_y = min_y;

    if (cam->x < min_x) cam->x = min_x;
    if (cam->x > max_x) cam->x = max_x;
    if (cam->y < min_y) cam->y = min_y;
    if (cam->y > max_y) cam->y = max_y;
}

static void snap_camera_to_player(void) {
    if (!g.scene_loaded) return;
    pop_camera_t *cam = &g.eng.camera;
    cam->x = g.eng.player.x - cam->view_w * 0.5f;
    cam->y = g.eng.player.y - cam->view_h * 0.78f;
    clamp_camera_to_scene(cam);
    cam->prev_x = cam->x;
    cam->prev_y = cam->y;
}

static void trigger_bounce_pad(pop_body_t *pl, float surface_y) {
    pl->y = surface_y;
    pl->vy = (g.scene_bounce_vy < -400.0f) ? g.scene_bounce_vy : -1000.0f;
    pl->grounded = false;
    g.climbing = false;
    g.spin_active = true;
    g.spin_angle = 0.0f;
    js_play_sfx("effects/ls_bounce_01.mp3");
}

static void resolve_player_hit_mask(float prev_x, float prev_y) {
    pop_body_t *pl = &g.eng.player;
    float left = g.scene.bounds.left + 20.0f;
    float right = g.scene.bounds.right - 20.0f;
    if (right > left) {
        if (pl->x < left) { pl->x = left; pl->vx = 0.0f; }
        if (pl->x > right) { pl->x = right; pl->vx = 0.0f; }
    }

    if (g.hit_mask && g.hit_w > 0 && g.hit_h > 0) {
        /* Solid wall horizontal collision at torso and chest height. */
        float probe_dx = (pl->x >= prev_x) ? 12.0f : -12.0f;
        if (hit_mask_sample(pl->x + probe_dx, pl->y - 24.0f) == POPC_HIT_WALL ||
            hit_mask_sample(pl->x + probe_dx, pl->y - 52.0f) == POPC_HIT_WALL ||
            hit_mask_sample(pl->x, pl->y - 34.0f) == POPC_HIT_WALL) {
            pl->x = prev_x;
            pl->vx = 0.0f;
        }

        /* Head-bonk ceiling and wall underside check while rising. */
        if (pl->vy < 0.0f) {
            uint8_t head_hit = hit_mask_sample(pl->x, pl->y - 74.0f);
            uint8_t upper_hit = hit_mask_sample(pl->x, pl->y - 62.0f);
            if (head_hit == POPC_HIT_CEILING || head_hit == POPC_HIT_WALL ||
                upper_hit == POPC_HIT_CEILING) {
                pl->y = prev_y;
                pl->vy = 40.0f;
            }
        }

        /* Water overlap check for buoyancy, swim drag, and splash SFX. */
        bool now_water = (hit_mask_sample(pl->x, pl->y - 24.0f) == POPC_HIT_WATER ||
                          hit_mask_sample(pl->x, pl->y - 6.0f) == POPC_HIT_WATER);
        if (now_water && !g.in_water) {
            js_play_sfx("effects/ls_water_splash_02.mp3");
        }
        g.in_water = now_water;

        /* Release climb state if player moved off the rope/ladder hit region. */
        if (g.climbing && !is_on_climb_surface(pl->x, pl->y)) {
            g.climbing = false;
        }

        /* One-way platform and bounce pad landing when descending or walking across slopes. */
        if (!g.climbing && pl->vy >= 0.0f) {
            float scan_top = prev_y - 12.0f;
            float scan_bot = pl->y + 6.0f;
            float land_y = 0.0f;
            uint8_t land_kind = POPC_HIT_EMPTY;
            if (find_surface_below(pl->x, scan_top, scan_bot, &land_y, &land_kind)) {
                if (land_kind == POPC_HIT_BOUNCE) {
                    trigger_bounce_pad(pl, land_y);
                } else {
                    pl->y = land_y;
                    pl->vy = 0.0f;
                    pl->grounded = true;
                }
            } else {
                uint8_t foot_hit = hit_mask_sample(pl->x, pl->y);
                uint8_t shin_hit = hit_mask_sample(pl->x, pl->y - 16.0f);
                if (foot_hit == POPC_HIT_BOUNCE && shin_hit != POPC_HIT_BOUNCE) {
                    trigger_bounce_pad(pl, pl->y);
                } else if (foot_hit == POPC_HIT_PLATFORM && shin_hit != POPC_HIT_PLATFORM) {
                    /* Walking along a solid platform top: step smoothly up small slopes. */
                    float sy = pl->y;
                    while (sy > prev_y - 16.0f && hit_mask_sample(pl->x, sy - 2.0f) == POPC_HIT_PLATFORM) {
                        sy -= 2.0f;
                    }
                    pl->y = sy;
                    pl->vy = 0.0f;
                    pl->grounded = true;
                } else {
                    pl->grounded = false;
                }
            }
        }
    }

    /* Safety baseGround floor so the player never drops off the bottom of any map. */
    if (pl->y >= g.scene_floor_y) {
        pl->y = g.scene_floor_y;
        pl->vy = 0.0f;
        pl->grounded = true;
    }
}

static void parse_scene_music_from_xml(const char *xml, size_t len) {
    g.scene_music[0] = '\0';
    g.scene_music_volume = 0.7f;
    g.scene_music_loop = true;
    if (!xml || len == 0) return;

    /* Strip XML comments (<!-- ... -->) before parsing so commented-out tracks cannot leak. */
    char *clean = (char *)pop_arena_alloc(&g.scene_arena, len + 1, 1);
    if (!clean) return;
    size_t r = 0;
    size_t w = 0;
    while (r < len) {
        if (r + 4 <= len && memcmp(xml + r, "<!--", 4) == 0) {
            r += 4;
            while (r + 3 <= len && memcmp(xml + r, "-->", 3) != 0) {
                r++;
            }
            if (r + 3 <= len) {
                r += 3;
            } else {
                r = len;
            }
            continue;
        }
        clean[w++] = xml[r++];
    }
    clean[w] = '\0';

    pop_xml_doc_t doc;
    if (!pop_xml_parse(&g.scene_arena, clean, w, &doc) || !doc.root) {
        return;
    }
    if (!pop_str_eq(doc.root->tag, "merged")) return;

    const pop_xml_node_t *fallback_asset = NULL;
    for (const pop_xml_node_t *f = doc.root->first_child; f; f = f->next_sibling) {
        if (!pop_str_eq(f->tag, "file")) continue;
        pop_str_t fpath = { NULL, 0 };
        if (!pop_xml_get_attr(f, "path", &fpath) || !pop_str_eq(fpath, "/sounds.xml")) {
            continue;
        }
        const pop_xml_node_t *sounds = pop_xml_find_child(f, "sounds");
        if (!sounds) break;
        for (const pop_xml_node_t *snd = sounds->first_child; snd; snd = snd->next_sibling) {
            if (!pop_str_eq(snd->tag, "sound")) continue;
            pop_str_t stype = { NULL, 0 };
            if (!pop_xml_get_attr(snd, "type", &stype) || !pop_str_eq(stype, "music")) {
                continue;
            }
            for (const pop_xml_node_t *a = snd->first_child; a; a = a->next_sibling) {
                if (!pop_str_eq(a->tag, "asset")) continue;
                pop_str_t text = pop_str_trim(a->text);
                if (text.len == 0) continue;

                pop_str_t ev_attr = { NULL, 0 };
                bool is_event_gated =
                    (pop_xml_get_attr(a, "triggeredByEvent", &ev_attr) && ev_attr.len > 0) ||
                    (pop_xml_get_attr(a, "event", &ev_attr) && ev_attr.len > 0);
                if (is_event_gated) {
                    if (!fallback_asset) fallback_asset = a;
                    continue;
                }

                char fname[72];
                copy_pop_str(text, fname, sizeof(fname));
                snprintf(g.scene_music, sizeof(g.scene_music), "music/%s", fname);

                pop_str_t vol_attr = { NULL, 0 };
                if (pop_xml_get_attr(a, "baseVolume", &vol_attr) && vol_attr.len > 0) {
                    float v = 0.7f;
                    if (pop_str_to_f32(vol_attr, &v) && v >= 0.0f && v <= 1.0f) {
                        g.scene_music_volume = v;
                    }
                }
                pop_str_t loop_attr = { NULL, 0 };
                if (pop_xml_get_attr(a, "loop", &loop_attr)) {
                    g.scene_music_loop = !pop_str_eq(loop_attr, "false");
                }
                return;
            }
        }
        break;
    }

    if (fallback_asset) {
        pop_str_t text = pop_str_trim(fallback_asset->text);
        if (text.len > 0) {
            char fname[72];
            copy_pop_str(text, fname, sizeof(fname));
            snprintf(g.scene_music, sizeof(g.scene_music), "music/%s", fname);
        }
    }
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
    g.dom.save_btn         = pop_dom_by_id("popHudSaveBtn");
    g.dom.menu_tray        = pop_dom_by_id("popHudMenuTray");
    g.dom.map_modal        = pop_dom_by_id("popMapModal");
    g.dom.store_modal      = pop_dom_by_id("popStoreModal");
    g.dom.quests_modal     = pop_dom_by_id("popQuestsModal");
    g.dom.costumizer_modal = pop_dom_by_id("popCostumizerModal");
    g.dom.friends_modal    = pop_dom_by_id("popFriendsModal");
    g.dom.settings_modal   = pop_dom_by_id("popSettingsModal");
    g.dom.costume_label    = pop_dom_by_id("popCostumeName");
    g.dom.char_name_label  = pop_dom_by_id("popCharNameLabel");
}

static void set_cursor_if_changed(PopCursorMode mode) {
    if (g.cursor_mode != mode) {
        g.cursor_mode = mode;
        pop_dom_set_cursor(mode);
    }
}

static bool has_event(const char *ev) {
    if (!ev || !ev[0]) return false;
    for (size_t i = 0; i < g.event_count; i++) {
        if (strcmp(g.events[i], ev) == 0) return true;
    }
    return false;
}

static bool is_npc_visible(const pop_npc_t *N) {
    if (!N) return false;
    /* Skip Flash runtime friend-list placeholder slots (npc_friend, npc_friend_bitmap). */
    if (N->id.len >= 10 && strncmp(N->id.data, "npc_friend", 10) == 0) {
        return false;
    }
    if (N->event.len > 0) {
        char ev[64];
        copy_pop_str(N->event, ev, sizeof(ev));
        return has_event(ev);
    }
    /*
     * Match Poptropica NpcGroup override semantics: if an event-gated <npc>
     * with the same id is currently active, hide the base <npc> so updated
     * positions, skins, and quest markers take effect immediately.
     */
    for (size_t i = 0; i < g.scene.npc_count; i++) {
        const pop_npc_t *O = &g.scene.npcs[i];
        if (O == N || O->event.len == 0) continue;
        if (!pop_str_eq_slice(O->id, N->id)) continue;
        char oev[64];
        copy_pop_str(O->event, oev, sizeof(oev));
        if (has_event(oev)) {
            return false;
        }
    }
    return true;
}

static bool is_npc_quest_marker_active(const pop_npc_t *N) {
    if (!N || N->quest_marker.len == 0) return false;
    char buf[160];
    copy_pop_str(N->quest_marker, buf, sizeof(buf));

    char *show_ev = buf;
    char *hide_ev = NULL;
    char *c1 = strchr(buf, ',');
    if (c1) {
        *c1 = '\0';
        hide_ev = c1 + 1;
        char *c2 = strchr(hide_ev, ',');
        if (c2) *c2 = '\0';
    }

    while (*show_ev == ' ' || *show_ev == '\t') show_ev++;
    bool show_ok = (show_ev[0] == '\0' ||
                    strcmp(show_ev, "start") == 0 ||
                    strcmp(show_ev, "started") == 0 ||
                    has_event(show_ev));
    if (!show_ok) return false;

    if (hide_ev) {
        while (*hide_ev == ' ' || *hide_ev == '\t') hide_ev++;
        if (hide_ev[0] != '\0' && strcmp(hide_ev, "none") != 0 && has_event(hide_ev)) {
            return false;
        }
    }
    return true;
}

static void sync_quests_ui(void) {
    static char qbuf[2048];
    int pos = snprintf(
        qbuf, sizeof(qbuf),
        "{\"island\":\"%s\",\"scene\":\"%s\",\"amelia_done\":%d,\"events\":[",
        g.island, g.scene_name, has_event("talk_amelia_done") ? 1 : 0
    );
    for (size_t i = 0; i < g.event_count && pos < (int)sizeof(qbuf) - 80; i++) {
        pos += snprintf(qbuf + pos, sizeof(qbuf) - (size_t)pos, "%s\"%s\"",
                        i == 0 ? "" : ",", g.events[i]);
    }
    snprintf(qbuf + pos, sizeof(qbuf) - (size_t)pos, "]}");
    js_sync_quests(qbuf);
}

static void record_event(const char *ev) {
    if (!ev || !ev[0]) return;
    if (!has_event(ev) && g.event_count < POPC_MAX_EVENTS) {
        snprintf(g.events[g.event_count], sizeof(g.events[0]), "%s", ev);
        g.event_count++;
    }
    if (g.logged_in) {
        js_save_event(ev);
    }
    sync_quests_ui();
}

static bool is_item_collected(const pop_item_t *I) {
    if (!I || I->id.len == 0) return true;
    char id_buf[52];
    copy_pop_str(I->id, id_buf, sizeof(id_buf));
    char ev[64];
    snprintf(ev, sizeof(ev), "gotItem_%s", id_buf);
    return has_event(ev);
}

static void format_item_label(const pop_item_t *I, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (I && I->id.len > 0) {
        size_t w = 0;
        char prev = '\0';
        for (size_t i = 0; i < I->id.len && w + 2 < cap; i++) {
            char c = I->id.data[i];
            if (c == '_' || c == '-') {
                if (w > 0 && out[w - 1] != ' ') {
                    out[w++] = ' ';
                }
                prev = ' ';
                continue;
            }
            if (c >= 'A' && c <= 'Z' && prev >= 'a' && prev <= 'z' && w > 0 && out[w - 1] != ' ') {
                out[w++] = ' ';
            }
            out[w++] = (c >= 'a' && c <= 'z') ? (char)(c - ('a' - 'A')) : c;
            prev = c;
        }
        out[w] = '\0';
        if (w > 0) return;
    }
    if (I && I->label.len > 0) {
        copy_pop_str(I->label, out, cap);
        for (char *p = out; *p; p++) {
            if (*p >= 'a' && *p <= 'z') {
                *p = (char)(*p - ('a' - 'A'));
            }
        }
        if (out[0]) return;
    }
    snprintf(out, cap, "EXAMINE");
}

static void collect_item(size_t idx) {
    if (idx >= g.scene.item_count) return;
    const pop_item_t *I = &g.scene.items[idx];
    if (is_item_collected(I)) return;

    char id_buf[52];
    copy_pop_str(I->id, id_buf, sizeof(id_buf));
    char ev[64];
    snprintf(ev, sizeof(ev), "gotItem_%s", id_buf);
    record_event(ev);
    js_play_sfx("effects/get_gem_13.mp3");

    if (g.hovered_item == (int)idx) g.hovered_item = -1;
    if (g.nearest_item == (int)idx) g.nearest_item = -1;
    if (g.pending_interact_item == (int)idx) g.pending_interact_item = -1;
}

static void dialog_close(void) {
    bool was_amelia = g.dialog.is_amelia_intro;
    memset(&g.dialog, 0, sizeof(g.dialog));
    g.dialog.entry_idx = -1;
    js_update_word_balloon(0, 0.0f, 0.0f, "", 0, "[]");
    if (was_amelia) {
        record_event("talk_amelia");
        record_event("talk_amelia_done");
        if (strcmp(g.island, "hub") == 0 && strcmp(g.scene_name, "homeHub") == 0 &&
            !has_event("gotItem_3767")) {
            record_event("gotItem_3767");
        }
    }
}

static void sync_ui_dom(void) {
    bool show_title = (g.screen == POP_SCREEN_TITLE ||
                       (g.screen == POP_SCREEN_LOGIN && g.login_return_screen == POP_SCREEN_TITLE));
    bool show_world_hud = (g.screen == POP_SCREEN_WORLD ||
                           (g.screen == POP_SCREEN_LOGIN && g.login_return_screen == POP_SCREEN_WORLD));

    pop_dom_set_display(g.dom.title_screen,    show_title ? "flex" : "none");
    pop_dom_set_display(g.dom.login_modal,     g.screen == POP_SCREEN_LOGIN ? "flex" : "none");
    pop_dom_set_display(g.dom.loading_overlay, g.screen == POP_SCREEN_LOADING ? "flex" : "none");
    pop_dom_set_display(g.dom.world_hud,       show_world_hud ? "block" : "none");
    pop_dom_set_display(g.dom.save_btn,        (show_world_hud && !g.logged_in) ? "inline-flex" : "none");
    pop_dom_set_class(g.dom.menu_tray, "is-open", (g.screen == POP_SCREEN_WORLD && g.menu_tray_open) ? 1 : 0);

    pop_dom_set_display(g.dom.map_modal,        (g.screen == POP_SCREEN_WORLD && g.active_modal == 1) ? "flex" : "none");
    pop_dom_set_display(g.dom.store_modal,      (g.screen == POP_SCREEN_WORLD && g.active_modal == 2) ? "flex" : "none");
    pop_dom_set_display(g.dom.quests_modal,     (g.screen == POP_SCREEN_WORLD && g.active_modal == 4) ? "flex" : "none");
    pop_dom_set_display(g.dom.costumizer_modal, (g.screen == POP_SCREEN_WORLD && g.active_modal == 5) ? "flex" : "none");
    pop_dom_set_display(g.dom.friends_modal,    (g.screen == POP_SCREEN_WORLD && g.active_modal == 6) ? "flex" : "none");
    pop_dom_set_display(g.dom.settings_modal,   (g.screen == POP_SCREEN_WORLD && g.active_modal == 7) ? "flex" : "none");

    if (g.screen == POP_SCREEN_LOADING) {
        set_cursor_if_changed(POP_CURSOR_LOADING);
    } else if (g.screen != POP_SCREEN_WORLD || g.active_modal != 0) {
        set_cursor_if_changed(POP_CURSOR_DEFAULT);
    }

    if (g.quickpick_count > 0) {
        int idx = ((g.selected_char % (int)g.quickpick_count) + (int)g.quickpick_count) % (int)g.quickpick_count;
        pop_dom_set_text(g.dom.char_name_label, g.quickpick_looks[idx].id);
        pop_dom_set_text(g.dom.costume_label, g.player_look.id);
    }
}

static void reset_scene_transient_state(void) {
    g.pending_interact_npc = -1;
    g.pending_interact_door = -1;
    g.pending_interact_item = -1;
    g.hovered_npc = -1;
    g.hovered_door = -1;
    g.hovered_item = -1;
    g.nearest_door = -1;
    g.nearest_item = -1;
    g.climbing = false;
    g.in_water = false;
    g.climb_time = 0.0f;
    g.spin_active = false;
    g.spin_angle = 0.0f;
    g.click_move_active = false;
}

static void begin_scene_travel_with_spawn(const char *island, const char *scene_name,
                                          bool has_spawn, float sx, float sy,
                                          bool has_dir, bool facing_left) {
    const char *dst_island = (island && island[0]) ? island : "hub";
    const char *dst_scene = (scene_name && scene_name[0]) ? scene_name : "homeHub";

    if (g.scene_loaded && g.island[0] && g.scene_name[0] &&
        (!ascii_ieq_cstr(g.island, dst_island) || !ascii_ieq_cstr(g.scene_name, dst_scene))) {
        snprintf(g.prev_island, sizeof(g.prev_island), "%s", g.island);
        snprintf(g.prev_scene_name, sizeof(g.prev_scene_name), "%s", g.scene_name);
    }

    dialog_close();
    reset_scene_transient_state();
    memset(g.mp_peers, 0, sizeof(g.mp_peers));
    g.menu_tray_open = false;
    g.has_pending_spawn = has_spawn;
    g.pending_spawn_x = sx;
    g.pending_spawn_y = sy;
    g.has_pending_spawn_dir = has_dir;
    g.pending_spawn_facing_left = facing_left;

    snprintf(g.island, sizeof(g.island), "%s", dst_island);
    snprintf(g.scene_name, sizeof(g.scene_name), "%s", dst_scene);
    g.active_modal = 0;
    g.screen = POP_SCREEN_LOADING;

    char msg[160];
    snprintf(msg, sizeof(msg), "Traveling to %s / %s...", g.island, g.scene_name);
    pop_dom_set_text(g.dom.loading_label, msg);
    sync_ui_dom();

    js_request_scene(g.island, g.scene_name);
}

static void begin_scene_travel(const char *island, const char *scene_name) {
    begin_scene_travel_with_spawn(island, scene_name, false, 0.0f, 0.0f, false, false);
}

/* =========================================================================
 * Real Poptropica Dialog Engine (dialog.xml statements, links, exchanges)
 * ========================================================================= */

static bool fire_dialog_trigger(const char *trig, const char *args) {
    if ((!trig || !trig[0]) && (!args || !args[0])) return false;

    if (args && strncmp(args, "load_island_", 12) == 0) {
        const char *rest = args + 12;
        const char *us = strchr(rest, '_');
        if (us && us > rest && us[1] != '\0') {
            char isl[48], scn[48];
            size_t il = (size_t)(us - rest);
            if (il >= sizeof(isl)) il = sizeof(isl) - 1;
            memcpy(isl, rest, il);
            isl[il] = '\0';
            snprintf(scn, sizeof(scn), "%s", us + 1);
            begin_scene_travel(isl, scn);
            return true;
        }
    }

    if (trig && strcmp(trig, "loadScene") == 0 && args && args[0]) {
        char isl[48], scn[48];
        if (parse_door_target(args, isl, sizeof(isl), scn, sizeof(scn))) {
            begin_scene_travel(isl, scn);
            return true;
        }
    }

    if (args && args[0] && strncmp(args, "setAnim-", 8) != 0 &&
        strncmp(args, "setLabel-", 9) != 0 && strncmp(args, "load_url_", 9) != 0) {
        char ev[64];
        size_t n = 0;
        while (args[n] && args[n] != ',' && args[n] != '|' && n < sizeof(ev) - 1) {
            ev[n] = args[n];
            n++;
        }
        ev[n] = '\0';
        if (ev[0]) {
            record_event(ev);
        }
    } else if (trig && trig[0] && strcmp(trig, "triggerEvent") != 0 &&
               strcmp(trig, "completeEvent") != 0) {
        record_event(trig);
    }
    return false;
}

static int dialog_find_by_id(const char *char_id, const char *dlg_id) {
    if (!dlg_id || !dlg_id[0]) return -1;
    for (size_t i = 0; i < g.scene.dialog_count; i++) {
        const pop_dialog_entry_t *E = &g.scene.dialogs[i];
        if (pop_str_eq(E->id, dlg_id)) {
            if (!char_id || !char_id[0] || pop_str_eq(E->character_id, char_id)) {
                return (int)i;
            }
        }
    }
    /* Fallback ignoring character_id if target entity differs. */
    for (size_t i = 0; i < g.scene.dialog_count; i++) {
        if (pop_str_eq(g.scene.dialogs[i].id, dlg_id)) {
            return (int)i;
        }
    }
    return -1;
}

static int dialog_find_by_trigger(const char *char_id, const char *trig_ev) {
    if (!trig_ev || !trig_ev[0]) return -1;
    for (size_t i = 0; i < g.scene.dialog_count; i++) {
        const pop_dialog_entry_t *E = &g.scene.dialogs[i];
        if (pop_str_eq(E->triggered_by_event, trig_ev)) {
            if (!char_id || !char_id[0] || pop_str_eq(E->character_id, char_id)) {
                return (int)i;
            }
        }
    }
    return -1;
}

static float compute_dialog_duration(const char *text) {
    size_t len = text ? strlen(text) : 0;
    float d = 1.8f + 0.055f * (float)len;
    if (d < 2.2f) d = 2.2f;
    if (d > 6.0f) d = 6.0f;
    return d;
}

static bool is_npc_active_speaker(size_t npc_idx) {
    if (!g.dialog.active || g.dialog.has_choices) return false;
    if (g.dialog.speaker_id[0] == '\0' || strcmp(g.dialog.speaker_id, "player") == 0) return false;
    if (npc_idx >= g.scene.npc_count) return false;
    const pop_str_t nid = g.scene.npcs[npc_idx].id;
    if (pop_str_eq(nid, g.dialog.speaker_id)) return true;
    size_t slen = strlen(g.dialog.speaker_id);
    return (nid.len >= slen && memcmp(nid.data, g.dialog.speaker_id, slen) == 0);
}

static void dialog_show_entry(int idx, bool is_amelia_intro) {
    if (idx < 0 || (size_t)idx >= g.scene.dialog_count) {
        dialog_close();
        return;
    }
    const pop_dialog_entry_t *E = &g.scene.dialogs[idx];
    memset(&g.dialog, 0, sizeof(g.dialog));
    g.dialog.active = true;
    g.dialog.entry_idx = idx;
    g.dialog.is_amelia_intro = is_amelia_intro;
    copy_pop_str(E->character_id, g.dialog.speaker_id, sizeof(g.dialog.speaker_id));
    copy_pop_str(E->link, g.dialog.next_link, sizeof(g.dialog.next_link));
    copy_pop_str(E->link_entity_id, g.dialog.next_link_entity, sizeof(g.dialog.next_link_entity));
    copy_pop_str(E->trigger_event, g.dialog.pending_trigger, sizeof(g.dialog.pending_trigger));
    copy_pop_str(E->trigger_event_args, g.dialog.pending_trigger_args, sizeof(g.dialog.pending_trigger_args));

    g.click_move_active = false;
    g.pointer_down = false;

    if (E->is_conversation && E->exchange_count > 0) {
        g.dialog.has_choices = true;
        g.dialog.choice_count = 0;
        for (size_t k = 0; k < E->exchange_count && g.dialog.choice_count < POPC_MAX_CHOICES; k++) {
            if (E->exchanges[k].question.len == 0) continue;
            int ci = g.dialog.choice_count++;
            g.dialog.choice_exchange_idx[ci] = (int)k;
            copy_pop_str(E->exchanges[k].question, g.dialog.choice_labels[ci], sizeof(g.dialog.choice_labels[ci]));
        }
        if (g.dialog.choice_count == 0) {
            dialog_close();
        }
    } else {
        g.dialog.has_choices = false;
        copy_pop_str(E->text, g.dialog.text, sizeof(g.dialog.text));
        if (g.dialog.text[0] == '\0') {
            dialog_close();
        } else {
            g.dialog.timer = 0.0f;
            g.dialog.duration = compute_dialog_duration(g.dialog.text);
        }
    }
}

static void dialog_start_for_npc(const char *npc_id) {
    if (!npc_id || !npc_id[0] || g.scene.dialog_count == 0) return;

    int best_event = -1;
    int best_default = -1;
    int first_any = -1;

    for (size_t i = 0; i < g.scene.dialog_count; i++) {
        const pop_dialog_entry_t *E = &g.scene.dialogs[i];
        if (!pop_str_eq(E->character_id, npc_id)) continue;
        if (first_any < 0 && E->event.len == 0 && E->triggered_by_event.len == 0) {
            first_any = (int)i;
        }
        if (E->event.len > 0) {
            char ev[64];
            copy_pop_str(E->event, ev, sizeof(ev));
            if (has_event(ev)) {
                best_event = (int)i;
            }
        } else if (E->id.len == 0 && E->triggered_by_event.len == 0 && best_default < 0) {
            best_default = (int)i;
        }
    }

    int chosen = (best_event >= 0) ? best_event : ((best_default >= 0) ? best_default : first_any);
    if (chosen < 0 && strncmp(npc_id, "amelia", 6) == 0) {
        chosen = dialog_find_by_trigger("amelia", "talk_amelia");
    }
    if (chosen >= 0) {
        dialog_show_entry(chosen, false);
    }
}

static void dialog_choose(int choice_idx) {
    if (!g.dialog.active || !g.dialog.has_choices) return;
    if (choice_idx < 0 || choice_idx >= g.dialog.choice_count) return;
    if (g.dialog.entry_idx < 0 || (size_t)g.dialog.entry_idx >= g.scene.dialog_count) {
        dialog_close();
        return;
    }

    const pop_dialog_entry_t *E = &g.scene.dialogs[g.dialog.entry_idx];
    int ex_i = g.dialog.choice_exchange_idx[choice_idx];
    if (ex_i < 0 || (size_t)ex_i >= E->exchange_count) {
        dialog_close();
        return;
    }
    const pop_dialog_exchange_t *X = &E->exchanges[ex_i];

    char conv_trig[64], conv_args[128];
    snprintf(conv_trig, sizeof(conv_trig), "%s", g.dialog.pending_trigger);
    snprintf(conv_args, sizeof(conv_args), "%s", g.dialog.pending_trigger_args);
    if ((conv_trig[0] || conv_args[0]) && fire_dialog_trigger(conv_trig, conv_args)) {
        return;
    }

    char q_trig[64], q_args[128];
    copy_pop_str(X->question_trigger_event, q_trig, sizeof(q_trig));
    copy_pop_str(X->question_trigger_args, q_args, sizeof(q_args));
    if (fire_dialog_trigger(q_trig, q_args)) {
        return;
    }

    if (X->answer.len > 0) {
        bool was_amelia = g.dialog.is_amelia_intro;
        char speaker[48];
        snprintf(speaker, sizeof(speaker), "%s", g.dialog.speaker_id);
        memset(&g.dialog, 0, sizeof(g.dialog));
        g.dialog.active = true;
        g.dialog.entry_idx = -1;
        g.dialog.is_amelia_intro = was_amelia;
        snprintf(g.dialog.speaker_id, sizeof(g.dialog.speaker_id), "%s", speaker);
        copy_pop_str(X->answer, g.dialog.text, sizeof(g.dialog.text));
        copy_pop_str(X->answer_link, g.dialog.next_link, sizeof(g.dialog.next_link));
        copy_pop_str(X->answer_link_entity, g.dialog.next_link_entity, sizeof(g.dialog.next_link_entity));
        copy_pop_str(X->answer_trigger_event, g.dialog.pending_trigger, sizeof(g.dialog.pending_trigger));
        copy_pop_str(X->answer_trigger_args, g.dialog.pending_trigger_args, sizeof(g.dialog.pending_trigger_args));
        g.dialog.timer = 0.0f;
        g.dialog.duration = compute_dialog_duration(g.dialog.text);
        return;
    }

    if (X->question_link.len > 0) {
        char link_id[64], link_ent[48];
        copy_pop_str(X->question_link, link_id, sizeof(link_id));
        copy_pop_str(X->question_link_entity, link_ent, sizeof(link_ent));
        const char *target_char = link_ent[0] ? link_ent : g.dialog.speaker_id;
        int next_idx = dialog_find_by_id(target_char, link_id);
        if (next_idx >= 0) {
            dialog_show_entry(next_idx, g.dialog.is_amelia_intro);
            return;
        }
    }

    dialog_close();
}

static void dialog_advance(void) {
    if (!g.dialog.active) return;
    if (g.dialog.has_choices) {
        if (g.dialog.choice_count == 1) {
            dialog_choose(0);
        }
        return;
    }

    char trig[64], args[128], link_id[64], link_ent[48], speaker[48];
    bool was_amelia = g.dialog.is_amelia_intro;
    snprintf(trig, sizeof(trig), "%s", g.dialog.pending_trigger);
    snprintf(args, sizeof(args), "%s", g.dialog.pending_trigger_args);
    snprintf(link_id, sizeof(link_id), "%s", g.dialog.next_link);
    snprintf(link_ent, sizeof(link_ent), "%s", g.dialog.next_link_entity);
    snprintf(speaker, sizeof(speaker), "%s", g.dialog.speaker_id);

    if (fire_dialog_trigger(trig, args)) {
        return;
    }

    if (link_id[0]) {
        const char *target_char = link_ent[0] ? link_ent : speaker;
        int next_idx = dialog_find_by_id(target_char, link_id);
        if (next_idx >= 0) {
            dialog_show_entry(next_idx, was_amelia);
            return;
        }
    }

    dialog_close();
}

static void find_speaker_world_pos(const char *speaker_id, float *out_x, float *out_y) {
    if (!speaker_id || strcmp(speaker_id, "player") == 0) {
        *out_x = g.render.player_x;
        *out_y = g.render.player_y;
        return;
    }
    for (size_t i = 0; i < g.render.npc_count && i < g.scene.npc_count; i++) {
        if (fabsf(g.render.npc_x[i]) < 1.0f && fabsf(g.render.npc_y[i]) < 1.0f) continue;
        if (pop_str_eq(g.scene.npcs[i].id, speaker_id)) {
            *out_x = g.render.npc_x[i];
            *out_y = g.render.npc_y[i];
            return;
        }
    }
    size_t slen = strlen(speaker_id);
    for (size_t i = 0; i < g.render.npc_count && i < g.scene.npc_count; i++) {
        if (fabsf(g.render.npc_x[i]) < 1.0f && fabsf(g.render.npc_y[i]) < 1.0f) continue;
        if (g.scene.npcs[i].id.len >= slen &&
            memcmp(g.scene.npcs[i].id.data, speaker_id, slen) == 0) {
            *out_x = g.render.npc_x[i];
            *out_y = g.render.npc_y[i];
            return;
        }
    }
    *out_x = g.render.player_x + 80.0f;
    *out_y = g.render.player_y;
}

static void push_word_balloon_to_dom(float cam_x, float cam_y) {
    if (!g.dialog.active || g.screen != POP_SCREEN_WORLD || g.active_modal != 0) {
        js_update_word_balloon(0, 0.0f, 0.0f, "", 0, "[]");
        return;
    }

    float wx = g.render.player_x;
    float wy = g.render.player_y;
    bool is_player = g.dialog.has_choices || (strcmp(g.dialog.speaker_id, "player") == 0);
    find_speaker_world_pos(is_player ? "player" : g.dialog.speaker_id, &wx, &wy);

    float sx = wx - cam_x;
    float sy = wy - cam_y - 108.0f;

    static char cjson[1536];
    if (g.dialog.has_choices && g.dialog.choice_count > 0) {
        int pos = 0;
        cjson[pos++] = '[';
        for (int i = 0; i < g.dialog.choice_count && pos < (int)sizeof(cjson) - 16; i++) {
            if (i > 0) cjson[pos++] = ',';
            cjson[pos++] = '"';
            const char *s = g.dialog.choice_labels[i];
            for (size_t j = 0; s[j] && pos < (int)sizeof(cjson) - 8; j++) {
                if (s[j] == '"' || s[j] == '\\') cjson[pos++] = '\\';
                cjson[pos++] = (s[j] == '\n' || s[j] == '\r') ? ' ' : s[j];
            }
            cjson[pos++] = '"';
        }
        cjson[pos++] = ']';
        cjson[pos] = '\0';
    } else {
        snprintf(cjson, sizeof(cjson), "[]");
    }

    js_update_word_balloon(1, sx, sy, g.dialog.text, is_player ? 1 : 0, cjson);
}

static void uppercase_ascii_in_place(char *s) {
    if (!s) return;
    for (; *s; s++) {
        if (*s >= 'a' && *s <= 'z') {
            *s = (char)(*s - ('a' - 'A'));
        }
    }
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
            bool is_exit = (strncmp(V->id, "exit", 4) == 0 || strncmp(V->id, "Exit", 4) == 0);
            snprintf(V->label, sizeof(V->label), "%s", is_exit ? "EXIT" : "ENTER");
        }
        uppercase_ascii_in_place(V->label);
        copy_pop_str(D->target_scene, V->target_raw, sizeof(V->target_raw));
        V->has_target = parse_door_target(
            V->target_raw,
            V->target_island, sizeof(V->target_island),
            V->target_scene, sizeof(V->target_scene)
        );
        if (!V->has_target &&
            (ascii_starts_with_ci_cstr(V->id, "exit") ||
             ascii_starts_with_ci_cstr(V->id, "doorExit") ||
             ascii_starts_with_ci_cstr(V->id, "return") ||
             ascii_ieq_cstr(V->label, "EXIT"))) {
            /* Unresolved exit doors fall back to previous scene or Map so rooms stay escapable. */
            if (g.prev_island[0] && g.prev_scene_name[0] &&
                (!ascii_ieq_cstr(g.prev_island, g.island) ||
                 !ascii_ieq_cstr(g.prev_scene_name, g.scene_name))) {
                snprintf(V->target_island, sizeof(V->target_island), "%s", g.prev_island);
                snprintf(V->target_scene, sizeof(V->target_scene), "%s", g.prev_scene_name);
            } else {
                snprintf(V->target_island, sizeof(V->target_island), "map");
                snprintf(V->target_scene, sizeof(V->target_scene), "map");
            }
            V->has_target = true;
        }
        V->is_map_exit = (V->has_target && ascii_ieq_cstr(V->target_island, "map"));

        if (fabsf(D->x) >= 1.0f || fabsf(D->y) >= 1.0f) {
            V->dest_x = D->x;
            V->dest_y = D->y;
            V->has_dest_spawn = true;
        }
        if (D->direction.len > 0) {
            char dir_buf[16];
            copy_pop_str(D->direction, dir_buf, sizeof(dir_buf));
            if (ascii_ieq_cstr(dir_buf, "left")) {
                V->has_dest_dir = true;
                V->dest_facing_left = true;
            } else if (ascii_ieq_cstr(dir_buf, "right")) {
                V->has_dest_dir = true;
                V->dest_facing_left = false;
            }
        }

        float dx = D->x;
        float dy = D->y;
        if (fabsf(dx) < 1.0f && fabsf(dy) < 1.0f) {
            dx = (edge_door_idx % 2 == 0) ? (left + 110.0f) : (right - 110.0f);
            dy = g.scene_floor_y;
            edge_door_idx++;
        } else {
            if (dx < left + 40.0f) dx = left + 40.0f;
            if (dx > right - 40.0f) dx = right - 40.0f;
            if (dy > bottom || dy < top + 80.0f) dy = g.scene_floor_y;
        }
        V->x = dx;
        V->y = dy;
        V->left = dx - 44.0f;
        V->right = dx + 44.0f;
        V->top = dy - 110.0f;
        V->bottom = dy + 16.0f;
        V->has_bounds = false;
        g.door_count++;
    }
}

static void apply_trigger_aabb_to_door(popc_door_view_t *V, const PopGafTrigger *T) {
    float sl = g.scene.bounds.left;
    float sr = g.scene.bounds.right;
    float st = g.scene.bounds.top;
    float sb = g.scene.bounds.bottom;
    float l = T->left;
    float r = T->right;
    float t = T->top;
    float b = T->bottom;
    if (r - l < 88.0f) {
        float cx = (l + r) * 0.5f;
        l = cx - 44.0f;
        r = cx + 44.0f;
    }
    if (b - t < 110.0f) {
        t = b - 110.0f;
    }
    if (sr - sl > 88.0f) {
        if (l < sl) {
            r += (sl - l);
            l = sl;
        }
        if (r > sr) {
            l -= (r - sr);
            r = sr;
            if (l < sl) l = sl;
        }
    }
    if (sb - st > 110.0f) {
        if (t < st) {
            b += (st - t);
            t = st;
        }
        if (b > sb) {
            t -= (b - sb);
            b = sb;
            if (t < st) t = st;
        }
    }
    V->left = l;
    V->right = r;
    V->top = t;
    V->bottom = b;
    V->x = (l + r) * 0.5f;
    V->y = b;
    V->has_bounds = true;
}

/* Guarantee every doors.xml door unmatched by a GAF trigger has a reachable hitbox inside scene bounds. */
static void finalize_unmatched_doors(void) {
    float left = g.scene.bounds.left;
    float right = g.scene.bounds.right;
    float top = g.scene.bounds.top;
    float bottom = g.scene.bounds.bottom;
    float min_x = (right - left > 128.0f) ? (left + 64.0f) : ((left + right) * 0.5f);
    float max_x = (right - left > 128.0f) ? (right - 64.0f) : ((left + right) * 0.5f);
    float floor_y = clampf(g.scene_floor_y, top + 120.0f, bottom - 8.0f);

    int unmatched_idx = 0;
    for (size_t i = 0; i < g.door_count; i++) {
        popc_door_view_t *V = &g.doors[i];
        if (!V->has_target || V->has_bounds) continue;

        float dx = clampf(V->x, min_x, max_x);
        if (fabsf(V->x - left) < 1.0f || fabsf(V->x - right) < 1.0f) {
            dx = (unmatched_idx % 2 == 0) ? (min_x + 46.0f) : (max_x - 46.0f);
            dx = clampf(dx, min_x, max_x);
        }
        /* Avoid stacking multiple unmatched doors on top of each other. */
        for (size_t j = 0; j < i; j++) {
            const popc_door_view_t *E = &g.doors[j];
            if (!E->has_target || !E->has_bounds) continue;
            if (fabsf(dx - E->x) < 72.0f && fabsf(floor_y - E->y) < 96.0f) {
                float alt = (dx + 110.0f <= max_x) ? (dx + 110.0f) : (dx - 110.0f);
                dx = clampf(alt, min_x, max_x);
            }
        }

        float dy = floor_y;
        float land_y = 0.0f;
        if (g.hit_mask && find_platform_below(dx, top + 64.0f, bottom, &land_y)) {
            dy = clampf(land_y, top + 120.0f, bottom - 8.0f);
        }

        float l = dx - 44.0f;
        float r = dx + 44.0f;
        float t = dy - 110.0f;
        float b = dy + 12.0f;
        if (l < left) { r += (left - l); l = left; }
        if (r > right) { l -= (r - right); r = right; if (l < left) l = left; }
        if (t < top) { b += (top - t); t = top; }
        if (b > bottom) { t -= (b - bottom); b = bottom; if (t < top) t = top; }

        V->left = l;
        V->right = r;
        V->top = t;
        V->bottom = b;
        V->x = (l + r) * 0.5f;
        V->y = b;
        V->has_bounds = true;
        unmatched_idx++;
    }
}

static void sync_doors_from_gaf_triggers(const PopGafScene *S) {
    if (!S || S->trigger_count == 0) return;

    for (size_t i = 0; i < g.door_count; i++) {
        popc_door_view_t *V = &g.doors[i];
        if (!V->id[0]) continue;

        /*
         * Match declared doors.xml IDs against GAF named triggers in priority order:
         * (a) exact case-insensitive match,
         * (b) underscore-stripped case-insensitive match,
         * (c) prefix + trailing-digit/letter variant (e.g. doorBaron -> doorBaron6),
         * preferring the shortest matching trigger name.
         */
        const PopGafTrigger *best = NULL;
        int best_tier = 99;
        size_t best_len = 0;

        for (size_t j = 0; j < S->trigger_count; j++) {
            const PopGafTrigger *T = &S->triggers[j];
            int tier = 99;
            if (ascii_ieq_cstr(V->id, T->name)) {
                tier = 0;
            } else if (ascii_ieq_no_underscore(V->id, T->name)) {
                tier = 1;
            } else if (is_trigger_variant_match(V->id, T->name)) {
                tier = 2;
            }
            if (tier < 99) {
                size_t tlen = strlen(T->name);
                if (!best || tier < best_tier || (tier == best_tier && tlen < best_len)) {
                    best = T;
                    best_tier = tier;
                    best_len = tlen;
                    if (tier == 0) break;
                }
            }
        }
        if (best) {
            apply_trigger_aabb_to_door(V, best);
        }
    }

    /*
     * Synthesize a clickable Map-exit door for any blimp or balloon trigger in
     * interactive.gaf that is not already covered by a declared door in doors.xml.
     */
    for (size_t j = 0; j < S->trigger_count && g.door_count < POPC_MAX_DOORS; j++) {
        const PopGafTrigger *T = &S->triggers[j];
        if (!ascii_starts_with_ci_cstr(T->name, "blimp") &&
            !ascii_starts_with_ci_cstr(T->name, "balloon")) {
            continue;
        }
        float tcx = (T->left + T->right) * 0.5f;
        float tcy = (T->top + T->bottom) * 0.5f;
        bool covered = false;
        for (size_t i = 0; i < g.door_count; i++) {
            const popc_door_view_t *E = &g.doors[i];
            if (E->has_bounds &&
                tcx >= E->left && tcx <= E->right &&
                tcy >= E->top && tcy <= E->bottom) {
                covered = true;
                break;
            }
        }
        if (covered) continue;

        popc_door_view_t *V = &g.doors[g.door_count++];
        memset(V, 0, sizeof(*V));
        snprintf(V->id, sizeof(V->id), "%s", T->name);
        snprintf(V->label, sizeof(V->label), "TRAVEL");
        snprintf(V->target_island, sizeof(V->target_island), "map");
        snprintf(V->target_scene, sizeof(V->target_scene), "map");
        snprintf(V->target_raw, sizeof(V->target_raw), "game.scenes.map.map.Map");
        V->has_target = true;
        V->is_map_exit = true;
        apply_trigger_aabb_to_door(V, T);
    }
}

static bool is_aerial_map_door(const popc_door_view_t *D) {
    if (!D || !D->is_map_exit) return false;
    return (D->bottom < g.scene_floor_y - 120.0f) ||
           ascii_starts_with_ci_cstr(D->id, "blimp") ||
           ascii_starts_with_ci_cstr(D->id, "balloon");
}

static bool door_contains_point(const popc_door_view_t *D, float wx, float wy) {
    if (!D) return false;
    return wx >= D->left && wx <= D->right && wy >= D->top && wy <= D->bottom;
}

static float door_dist_to_player(const popc_door_view_t *D, float px, float py) {
    float cx = clampf(px, D->left, D->right);
    float cy = clampf(py - 32.0f, D->top, D->bottom);
    float dx = px - cx;
    float dy = (py - 32.0f) - cy;
    return sqrtf(dx * dx + dy * dy);
}

static void activate_door(const popc_door_view_t *D) {
    if (!D || !D->has_target) return;
    if (D->is_map_exit) {
        g.menu_tray_open = false;
        g.active_modal = 1;
        sync_ui_dom();
        return;
    }
    js_play_sfx("effects/door_knob_turn_open_01.mp3");
    begin_scene_travel_with_spawn(
        D->target_island, D->target_scene,
        D->has_dest_spawn, D->dest_x, D->dest_y,
        D->has_dest_dir, D->dest_facing_left
    );
}

static int layer_slot_from_asset(pop_str_t asset) {
    if (!asset.data || asset.len == 0) return -1;
    char name[64];
    copy_pop_str(asset, name, sizeof(name));
    char *slash = strrchr(name, '/');
    const char *base = slash ? (slash + 1) : name;
    if (strncmp(base, "backdrop", 8) == 0) return POPC_LAYER_BACKDROP;
    if (strncmp(base, "clouds", 6) == 0) return POPC_LAYER_CLOUDS;
    if (strncmp(base, "background", 10) == 0) return POPC_LAYER_BACKGROUND;
    if (strncmp(base, "interactive3", 12) == 0) return POPC_LAYER_INTERACTIVE3;
    if (strncmp(base, "interactive2", 12) == 0) return POPC_LAYER_INTERACTIVE2;
    if (strncmp(base, "interactive", 11) == 0) return POPC_LAYER_INTERACTIVE;
    if (strncmp(base, "foreground", 10) == 0) return POPC_LAYER_FOREGROUND;
    return -1;
}

static void draw_gaf_layer(int slot, float cam_x, float cam_y, float rate) {
    if (slot < 0 || slot >= POPC_MAX_GAF_LAYERS || !g.gaf_loaded[slot]) {
        return;
    }
    const PopGafScene *L = &g.gaf_layers[slot];

    /* Use real scene.xml layer rate (1.0 by default so backdrop aligns seamlessly with background). */
    float eff_cam_x = g.scene.bounds.left + (cam_x - g.scene.bounds.left) * rate;
    float eff_cam_y = g.scene.bounds.top + (cam_y - g.scene.bounds.top) * rate;

    float scene_w = g.scene.bounds.right - g.scene.bounds.left;
    if (scene_w < 1600.0f) scene_w = 1600.0f;
    float cloud_span = scene_w + 500.0f;

    static PopGafPlacement anim_buf[1024];
    const PopGafPlacement *plist = L->placements;
    size_t pcount = L->placement_count;
    if (L->frame_count > 1) {
        pcount = pop_gaf_sample_frame(L, g.sim_elapsed, anim_buf, 1024);
        plist = anim_buf;
    }

    for (size_t i = 0; i < pcount; i++) {
        const PopGafPlacement *p = &plist[i];
        if (p->element_index < 0 || (size_t)p->element_index >= L->element_count) {
            continue;
        }
        const PopGafAtlasElement *el = &L->elements[p->element_index];
        float inv_scale = (el->scale > 0.0001f) ? (1.0f / el->scale) : 1.0f;
        float sprite_w = el->w * inv_scale;
        float sprite_h = el->h * inv_scale;

        float tx = p->tx;
        float ty = p->ty;
        float phase = (float)(p->object_id & 0xFFu) * 0.73f + (float)i * 0.41f;

        if (slot == POPC_LAYER_CLOUDS) {
            if (sprite_w < 900.0f) {
                float speed = 10.0f + (float)(i % 3u) * 4.5f;
                float rel = (tx - (g.scene.bounds.left - 250.0f)) + g.sim_elapsed * speed;
                float wrapped = fmodf(rel, cloud_span);
                if (wrapped < 0.0f) wrapped += cloud_span;
                tx = (g.scene.bounds.left - 250.0f) + wrapped;
            } else {
                tx += sinf(g.sim_elapsed * 0.14f + phase) * 26.0f;
            }
            ty += sinf(g.sim_elapsed * 0.72f + phase) * 3.5f;
        } else if (slot == POPC_LAYER_INTERACTIVE) {
            /* Gentle bobbing on floating sky/blimp/flag props well above ground level. */
            if (ty < g.scene_floor_y - 260.0f && sprite_w < 600.0f && sprite_h < 420.0f) {
                ty += sinf(g.sim_elapsed * 1.35f + phase) * 4.5f;
            }
        }

        js_draw_gaf_sprite(
            slot,
            p->a, p->b, p->c, p->d,
            tx - eff_cam_x, ty - eff_cam_y,
            p->alpha,
            el->x, el->y, el->w, el->h,
            el->pivot_x, el->pivot_y,
            el->scale,
            el->is_rotated ? 1 : 0
        );
    }
}

static void draw_scene_layers_pass(bool front_pass, float cam_x, float cam_y) {
    bool drawn[POPC_MAX_GAF_LAYERS];
    memset(drawn, 0, sizeof(drawn));

    bool seen_foreground = false;
    for (size_t i = 0; i < g.scene.layer_count; i++) {
        const pop_layer_t *L = &g.scene.layers[i];
        int slot = layer_slot_from_asset(L->asset);
        if (slot < 0 || slot >= POPC_MAX_GAF_LAYERS) continue;
        if (slot == POPC_LAYER_FOREGROUND) {
            seen_foreground = true;
        }
        bool is_front = seen_foreground || (slot == POPC_LAYER_FOREGROUND);
        if (is_front == front_pass && !drawn[slot]) {
            float rate = (slot == POPC_LAYER_CLOUDS && L->rate == 1.0f) ? 0.55f : L->rate;
            draw_gaf_layer(slot, cam_x, cam_y, rate);
            drawn[slot] = true;
        }
    }

    if (!front_pass) {
        static const int fallback_behind[] = {
            POPC_LAYER_BACKDROP,
            POPC_LAYER_CLOUDS,
            POPC_LAYER_BACKGROUND,
            POPC_LAYER_INTERACTIVE,
            POPC_LAYER_INTERACTIVE2,
            POPC_LAYER_INTERACTIVE3
        };
        for (size_t i = 0; i < sizeof(fallback_behind) / sizeof(fallback_behind[0]); i++) {
            int slot = fallback_behind[i];
            if (!g.gaf_loaded[slot] || drawn[slot]) continue;
            /* Skip slots explicitly scheduled after foreground in scene.xml. */
            bool scheduled_front = false;
            bool fg = false;
            for (size_t j = 0; j < g.scene.layer_count; j++) {
                int s2 = layer_slot_from_asset(g.scene.layers[j].asset);
                if (s2 == POPC_LAYER_FOREGROUND) fg = true;
                if (s2 == slot && fg) {
                    scheduled_front = true;
                    break;
                }
            }
            if (!scheduled_front) {
                float rate = (slot == POPC_LAYER_CLOUDS) ? 0.55f : 1.0f;
                draw_gaf_layer(slot, cam_x, cam_y, rate);
                drawn[slot] = true;
            }
        }
    } else if (g.gaf_loaded[POPC_LAYER_FOREGROUND] && !drawn[POPC_LAYER_FOREGROUND]) {
        draw_gaf_layer(POPC_LAYER_FOREGROUND, cam_x, cam_y, 1.0f);
    }
}

static void render_carousel_avatars(void) {
    if (g.quickpick_count == 0) return;
    int total = (int)g.quickpick_count;
    int center = ((g.selected_char % total) + total) % total;
    int left = (center + total - 1) % total;
    int right = (center + 1) % total;
    int indices[3] = { left, center, right };

    for (int s = 0; s < 3; s++) {
        js_clear_carousel_slot(s);
        float phase_off = (float)s * 0.45f;
        /* Carousel canvas is 260x340: feet at y=285, scale=0.78 leaves ample room for tall hats/hair/feet. */
        draw_avatar_instance(
            s, 130.0f, 285.0f, 0.78f,
            (s == 2), POP_ANIM_STAND, g.sim_elapsed + phase_off,
            false, 0.0f, &g.quickpick_looks[indices[s]]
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
            !pop_arena_init(&g.gaf_arena, POPC_GAF_ARENA_BYTES) ||
            !pop_arena_init(&g.avatar_arena, POPC_AVATAR_ARENA_BYTES) ||
            !pop_arena_init(&g.part_arena, POPC_PART_ARENA_BYTES)) {
            return 0;
        }
        g.arenas_ready = true;
    } else {
        pop_arena_reset(&g.scene_arena);
        pop_arena_reset(&g.gaf_arena);
        pop_arena_reset(&g.avatar_arena);
        pop_arena_reset(&g.part_arena);
    }

    if (g.hit_mask) {
        free(g.hit_mask);
        g.hit_mask = NULL;
    }
    g.hit_w = 0;
    g.hit_h = 0;
    g.hit_scale = 0.25f;

    pop_rig_init_defaults(&g.rig);
    pop_anim_init_defaults(&g.avatar_arena, &g.anims);
    init_default_quickpick_looks();
    memset(g.part_gafs, 0, sizeof(g.part_gafs));
    g.part_gaf_count = 0;

    g.view_w = view_w > 0 ? view_w : 960;
    g.view_h = view_h > 0 ? view_h : 540;
    g.scene_loaded = false;
    memset(g.gaf_loaded, 0, sizeof(g.gaf_loaded));
    g.door_count = 0;
    g.nearest_door = -1;
    g.hovered_door = -1;
    g.hovered_npc = -1;
    g.nearest_item = -1;
    g.hovered_item = -1;
    g.pending_interact_npc = -1;
    g.pending_interact_door = -1;
    g.pending_interact_item = -1;
    g.footstep_phase = 0;
    g.event_count = 0;
    memset(&g.dialog, 0, sizeof(g.dialog));
    g.dialog.entry_idx = -1;
    g.menu_tray_open = false;
    g.sound_muted = false;
    g.selected_char = 0;
    g.logged_in = false;
    snprintf(g.island, sizeof(g.island), "hub");
    snprintf(g.scene_name, sizeof(g.scene_name), "homeHub");
    snprintf(g.player_name, sizeof(g.player_name), "%s", g.quickpick_looks[0].id);
    g.screen = POP_SCREEN_TITLE;
    g.login_return_screen = POP_SCREEN_TITLE;
    g.active_modal = 0;
    g.cursor_mode = POP_CURSOR_DEFAULT;
    g.fps_display = 60.0f;
    g.fps_accum_time = 0.0;
    g.fps_accum_frames = 0;
    g.spin_active = false;
    g.spin_angle = 0.0f;

    bind_dom_handles();
    js_render_char_carousel(g.selected_char, (int)g.quickpick_count);
    sync_ui_dom();
    pop_dom_set_cursor(POP_CURSOR_DEFAULT);
    js_play_music("music/poptropica_menu_theme.mp3");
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
        snap_camera_to_player();
    }
}

EMSCRIPTEN_KEEPALIVE
int popc_load_rig_bundle(const uint8_t *xml_bytes, int xml_len) {
    if (!g.arenas_ready || !xml_bytes || xml_len <= 0) return 0;
    /* Use a temporary arena so avatar_arena keeps only parsed animation tracks. */
    pop_arena_t tmp;
    if (!pop_arena_init(&tmp, 256u * 1024u)) return 0;
    bool ok = pop_rig_parse_bundle(&tmp, (const char *)xml_bytes, (size_t)xml_len, &g.rig);
    pop_arena_destroy(&tmp);
    return ok ? 1 : 0;
}

EMSCRIPTEN_KEEPALIVE
int popc_load_nav_bundle(const uint8_t *xml_bytes, int xml_len) {
    if (!g.arenas_ready || !xml_bytes || xml_len <= 0) return 0;
    pop_arena_reset(&g.avatar_arena);
    pop_anim_init_defaults(&g.avatar_arena, &g.anims);
    bool ok = pop_anim_parse_bundle(&g.avatar_arena, (const char *)xml_bytes, (size_t)xml_len, &g.anims);
    return ok ? 1 : 0;
}

EMSCRIPTEN_KEEPALIVE
int popc_load_quickpick_npcs(const uint8_t *xml_bytes, int xml_len) {
    if (!g.arenas_ready || !xml_bytes || xml_len <= 0) return 0;
    pop_arena_t tmp;
    if (!pop_arena_init(&tmp, 256u * 1024u)) return 0;
    size_t n = pop_avatar_parse_npcs_xml(&tmp, (const char *)xml_bytes, (size_t)xml_len,
                                         g.quickpick_looks, POPC_MAX_QUICKPICK);
    pop_arena_destroy(&tmp);
    if (n == 0) return 0;
    g.quickpick_count = n;
    int rand_idx = js_random_int((int)n);
    g.selected_char = ((rand_idx % (int)n) + (int)n) % (int)n;
    g.player_look = g.quickpick_looks[g.selected_char];
    request_look_parts(&g.player_look);
    if (!g.logged_in) {
        snprintf(g.player_name, sizeof(g.player_name), "%s", g.player_look.id);
    }
    js_render_char_carousel(g.selected_char, (int)g.quickpick_count);
    sync_ui_dom();
    return (int)n;
}

EMSCRIPTEN_KEEPALIVE
int popc_load_part_gaf(const char *slot, const char *part_name,
                       const uint8_t *payload, int payload_len) {
    if (!g.arenas_ready || !slot || !part_name || !payload || payload_len <= 0) {
        return -1;
    }
    char key[128];
    snprintf(key, sizeof(key), "%s/%s", slot, part_name);
    for (size_t i = 0; i < g.part_gaf_count; i++) {
        if (strcmp(g.part_gafs[i].key, key) == 0) {
            return (int)g.part_gafs[i].scene.placement_count;
        }
    }
    if (g.part_gaf_count >= POPC_MAX_PART_GAFS) {
        return -1;
    }

    PopGafScene parsed;
    if (!pop_gaf_parse(&g.part_arena, payload, (size_t)payload_len, &parsed)) {
        return -1;
    }
    popc_part_gaf_t *entry = &g.part_gafs[g.part_gaf_count++];
    snprintf(entry->key, sizeof(entry->key), "%s", key);
    entry->scene = parsed;
    entry->loaded = true;
    return (int)parsed.placement_count;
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
    if (g.hit_mask) {
        free(g.hit_mask);
        g.hit_mask = NULL;
    }
    g.hit_w = 0;
    g.hit_h = 0;

    if (!pop_scene_load_bundle(&g.scene_arena, "/scene.bundle.xml", &g.scene)) {
        g.scene_loaded = false;
        return 0;
    }

    /* Parse full NPC looks and scene background music from the same bundle XML. */
    g.npc_look_count = pop_avatar_parse_npcs_xml(
        &g.scene_arena, (const char *)xml_bytes, (size_t)xml_len,
        g.npc_looks, POP_MAX_NPCS
    );
    parse_scene_music_from_xml((const char *)xml_bytes, (size_t)xml_len);

    /* Apply door destination spawn (x, y, direction) when arriving via a door. */
    float left = g.scene.bounds.left;
    float right = g.scene.bounds.right;
    float top = g.scene.bounds.top;
    float bottom = g.scene.bounds.bottom;
    g.spawned_via_door = g.has_pending_spawn;
    if (g.has_pending_spawn) {
        g.scene.player_spawn_x = clampf(g.pending_spawn_x, left + 24.0f, right - 24.0f);
        g.scene.player_spawn_y = clampf(g.pending_spawn_y, top + 60.0f, bottom);
        g.has_pending_spawn = false;
    }
    if (g.has_pending_spawn_dir) {
        g.scene.player_facing_left = g.pending_spawn_facing_left;
        g.has_pending_spawn_dir = false;
    }

    /* Ensure player spawn is clamped cleanly inside scene bounds (bounds.bottom is baseGround). */
    if (g.scene.player_spawn_x <= left + 1.0f || g.scene.player_spawn_x >= right - 1.0f) {
        g.scene.player_spawn_x = (left + right) * 0.5f;
    }
    if (g.scene.player_spawn_y <= top + 40.0f || g.scene.player_spawn_y > bottom) {
        g.scene.player_spawn_y = bottom;
    }
    g.scene_floor_y = (g.scene.player_spawn_y > top + 80.0f && g.scene.player_spawn_y <= bottom)
        ? g.scene.player_spawn_y
        : bottom;

    /* Hide off-ground tutorial strip below y=870 in homeHub. */
    if (strcmp(g.scene_name, "homeHub") == 0 && g.scene.camera_limits.bottom > 870.0f) {
        g.scene.camera_limits.bottom = 870.0f;
    }

    pop_engine_init(&g.eng, &g.scene, (float)g.view_w, (float)g.view_h);
    build_scene_doors();

    g.scene_loaded = true;
    reset_scene_transient_state();
    g.scene_bounce_vy = -1000.0f;
    for (size_t i = 0; i < g.scene.hit_count; i++) {
        const pop_hit_t *H = &g.scene.hits[i];
        if ((pop_str_eq(H->type, "bounce") || pop_str_eq(H->type, "wireBounce") ||
             pop_str_eq(H->type, "platformRebound")) && H->bounce_vy < -300.0f) {
            g.scene_bounce_vy = clampf(H->bounce_vy, -1350.0f, -850.0f);
            break;
        }
    }
    snap_camera_to_player();
    g.walk_time = 0.0f;
    g.footstep_phase = 0;
    g.jump_time = 0.0f;
    /* Stagger each NPC's initial animation phase so idle NPCs do not move in unison. */
    for (size_t i = 0; i < POP_MAX_NPCS; i++) {
        g.npc_anim_time[i] = (float)i * 0.6180339f * 1.7f;
    }
    pop_engine_sample_render(&g.eng, &g.render);
    return 1;
}

EMSCRIPTEN_KEEPALIVE
const char *popc_get_hit_table_json(void) {
    int pos = snprintf(
        g_hit_table_json, sizeof(g_hit_table_json),
        "{\"left\":%.1f,\"top\":%.1f,\"right\":%.1f,\"bottom\":%.1f,\"hits\":[",
        g.scene.bounds.left, g.scene.bounds.top,
        g.scene.bounds.right, g.scene.bounds.bottom
    );
    bool first = true;
    for (size_t i = 0; i < g.scene.hit_count && pos < (int)sizeof(g_hit_table_json) - 64; i++) {
        const pop_hit_t *H = &g.scene.hits[i];
        if (!H->has_color) continue;
        int kind = POPC_HIT_EMPTY;
        if (pop_str_eq(H->type, "bounce") || pop_str_eq(H->type, "wireBounce") ||
            pop_str_eq(H->type, "platformRebound")) {
            kind = POPC_HIT_BOUNCE;
        } else if (pop_str_eq(H->type, "water")) {
            kind = POPC_HIT_WATER;
        } else if (pop_str_eq(H->type, "ceiling")) {
            kind = POPC_HIT_CEILING;
        } else if (pop_str_eq(H->type, "climb")) {
            kind = POPC_HIT_CLIMB;
        } else if (pop_str_eq(H->type, "wall")) {
            kind = POPC_HIT_WALL;
        } else if (H->is_platform || pop_str_eq(H->type, "platform") ||
                   pop_str_eq(H->type, "movingPlatform") || pop_str_eq(H->type, "platformTop")) {
            kind = POPC_HIT_PLATFORM;
        }
        if (kind == POPC_HIT_EMPTY) continue;
        int cell_val = kind;
        if (kind == POPC_HIT_PLATFORM) {
            int surf = classify_hit_surface(H->id.data, H->id.len);
            cell_val = kind | (surf << 4);
        }
        pos += snprintf(
            g_hit_table_json + pos, sizeof(g_hit_table_json) - (size_t)pos,
            "%s{\"color\":%u,\"kind\":%d}",
            first ? "" : ",", (unsigned)(H->color & 0xFFFFFFu), cell_val
        );
        first = false;
    }
    snprintf(g_hit_table_json + pos, sizeof(g_hit_table_json) - (size_t)pos, "]}");
    return g_hit_table_json;
}

EMSCRIPTEN_KEEPALIVE
int popc_render_hit_gaf(const uint8_t *payload, int payload_len, float grid_scale) {
    if (!g.arenas_ready || !payload || payload_len <= 0 || grid_scale <= 0.0f) {
        return -1;
    }
    PopGafScene parsed;
    if (!pop_gaf_parse(&g.gaf_arena, payload, (size_t)payload_len, &parsed)) {
        return -1;
    }
    for (size_t i = 0; i < parsed.placement_count; i++) {
        const PopGafPlacement *p = &parsed.placements[i];
        if (p->element_index < 0 || (size_t)p->element_index >= parsed.element_count) {
            continue;
        }
        const PopGafAtlasElement *el = &parsed.elements[p->element_index];
        js_draw_hit_gaf_sprite(
            p->a, p->b, p->c, p->d, p->tx, p->ty,
            p->alpha, el->x, el->y, el->w, el->h,
            el->pivot_x, el->pivot_y, el->scale,
            el->is_rotated ? 1 : 0,
            grid_scale, g.scene.bounds.left, g.scene.bounds.top
        );
    }
    return (int)parsed.placement_count;
}

EMSCRIPTEN_KEEPALIVE
int popc_load_hit_mask(const uint8_t *cells, int w, int h, float scale) {
    if (!cells || w <= 0 || h <= 0 || scale <= 0.0f) {
        return 0;
    }
    size_t sz = (size_t)w * (size_t)h;
    if (sz > 4u * 1024u * 1024u) {
        return 0;
    }
    if (g.hit_mask) {
        free(g.hit_mask);
        g.hit_mask = NULL;
    }
    g.hit_mask = (uint8_t *)malloc(sz);
    if (!g.hit_mask) {
        return 0;
    }
    memcpy(g.hit_mask, cells, sz);
    g.hit_w = w;
    g.hit_h = h;
    g.hit_scale = scale;

    /* Snap player cleanly onto nearest real platform below spawn and free from walls. */
    if (g.scene_loaded) {
        float px = nudge_player_out_of_wall(g.eng.player.x, g.eng.player.y);
        float py = g.eng.player.y;
        float land_y = 0.0f;
        float max_snap_y = fminf(g.scene.bounds.bottom, py + 180.0f);
        bool grounded = false;

        /* If spawn starts inside a thick platform surface, scan upward for its top edge. */
        if (is_standable_kind(hit_mask_sample(px, py - 32.0f))) {
            float step = 1.0f / (g.hit_scale > 0.01f ? g.hit_scale : 0.25f);
            if (step < 2.0f) step = 2.0f;
            for (float y = py - 32.0f; y >= fmaxf(g.scene.bounds.top, py - 128.0f); y -= step) {
                if (!is_standable_kind(hit_mask_sample(px, y))) {
                    land_y = y + step;
                    grounded = true;
                    break;
                }
            }
        }
        if (!grounded && find_platform_below(px, py - 32.0f, max_snap_y, &land_y)) {
            grounded = true;
        }
        /* Try small horizontal offsets near door edges to catch adjacent thin floors. */
        if (!grounded) {
            static const float kOffsets[4] = { -16.0f, 16.0f, -32.0f, 32.0f };
            float left = g.scene.bounds.left + 24.0f;
            float right = g.scene.bounds.right - 24.0f;
            for (int oi = 0; oi < 4; oi++) {
                float tx = clampf(px + kOffsets[oi], left, right);
                if (!is_player_inside_wall(tx, py) &&
                    find_platform_below(tx, py - 32.0f, max_snap_y, &land_y)) {
                    px = tx;
                    grounded = true;
                    break;
                }
            }
        }
        /* For default scene spawns high above base ground, fall back to full-height scan. */
        if (!grounded && !g.spawned_via_door &&
            find_platform_below(px, py - 32.0f, g.scene.bounds.bottom, &land_y)) {
            grounded = true;
        }

        if (grounded) {
            px = nudge_player_out_of_wall(px, land_y);
            g.eng.player.x = px;
            g.eng.player.prev_x = px;
            g.eng.player.y = land_y;
            g.eng.player.prev_y = land_y;
            g.eng.player.vy = 0.0f;
            g.eng.player.grounded = true;
            float base_floor = g.scene.bounds.bottom;
            if (g.scene.camera_limits.bottom > g.scene.bounds.top + 80.0f &&
                g.scene.camera_limits.bottom < base_floor) {
                base_floor = g.scene.camera_limits.bottom;
            }
            g.scene_floor_y = (land_y > base_floor) ? land_y : base_floor;
        } else if (px != g.eng.player.x) {
            g.eng.player.x = px;
            g.eng.player.prev_x = px;
        }
        g.spawned_via_door = false;
        snap_camera_to_player();
        pop_engine_sample_render(&g.eng, &g.render);
    }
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
    if (parsed.trigger_count > 0) {
        sync_doors_from_gaf_triggers(&g.gaf_layers[layer_slot]);
    }
    return (int)parsed.placement_count;
}

EMSCRIPTEN_KEEPALIVE
void popc_scene_ready(void) {
    if (!g.scene_loaded) return;
    finalize_unmatched_doors();
    g.screen = POP_SCREEN_WORLD;
    g.active_modal = 0;
    g.menu_tray_open = false;
    g.pending_interact_npc = -1;
    g.pending_interact_door = -1;
    g.pending_interact_item = -1;
    snap_camera_to_player();
    sync_ui_dom();
    sync_quests_ui();
    set_cursor_if_changed(POP_CURSOR_DEFAULT);
    if (g.scene_music[0]) {
        js_play_music(g.scene_music);
    }

    /* Auto-trigger Amelia's welcome dialog on hub/homeHub, matching real /pop/. */
    if (strcmp(g.island, "hub") == 0 && strcmp(g.scene_name, "homeHub") == 0 &&
        !has_event("talk_amelia_done")) {
        int idx = dialog_find_by_trigger("amelia", "talk_amelia");
        if (idx >= 0) {
            dialog_show_entry(idx, true);
            pop_engine_sample_render(&g.eng, &g.render);
            push_word_balloon_to_dom(g.render.camera_x, g.render.camera_y);
        }
    }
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
    g.logged_in = true;
    if (username && username[0]) {
        snprintf(g.player_name, sizeof(g.player_name), "%s", username);
    }
    const char *dst_isl = (island && island[0]) ? island : "hub";
    const char *dst_scn = (scene_name && scene_name[0]) ? scene_name : "homeHub";
    begin_scene_travel(dst_isl, dst_scn);
}

EMSCRIPTEN_KEEPALIVE
void popc_ui_event(int event_id) {
    int total = g.quickpick_count > 0 ? (int)g.quickpick_count : 1;
    switch (event_id) {
        case POP_UI_PLAY_NOW:
            if (g.quickpick_count > 0) {
                int idx = ((g.selected_char % total) + total) % total;
                g.selected_char = idx;
                g.player_look = g.quickpick_looks[idx];
                request_look_parts(&g.player_look);
                if (!g.logged_in) {
                    snprintf(g.player_name, sizeof(g.player_name), "%s", g.player_look.id);
                }
            }
            begin_scene_travel("hub", "homeHub");
            break;

        case POP_UI_OPEN_LOGIN:
            g.login_return_screen = (g.screen == POP_SCREEN_WORLD) ? POP_SCREEN_WORLD : POP_SCREEN_TITLE;
            g.active_modal = 0;
            pop_dom_set_text(g.dom.login_err, "");
            g.screen = POP_SCREEN_LOGIN;
            sync_ui_dom();
            pop_dom_focus(g.dom.login_user);
            break;

        case POP_UI_CLOSE_LOGIN:
            g.screen = g.login_return_screen;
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
        case POP_UI_CHAR_PICK_0:
            g.selected_char = (g.selected_char + total - 1) % total;
            js_render_char_carousel(g.selected_char, total);
            sync_ui_dom();
            break;

        case POP_UI_CHAR_NEXT:
        case POP_UI_CHAR_PICK_2:
            g.selected_char = (g.selected_char + 1) % total;
            js_render_char_carousel(g.selected_char, total);
            sync_ui_dom();
            break;

        case POP_UI_CHAR_PICK_1:
            break;

        case POP_UI_HUD_MAP:
            g.menu_tray_open = false;
            g.active_modal = (g.active_modal == 1) ? 0 : 1;
            sync_ui_dom();
            break;

        case POP_UI_HUD_BACKPACK:
            g.menu_tray_open = false;
            g.active_modal = (g.active_modal == 2) ? 0 : 2;
            sync_ui_dom();
            break;

        case POP_UI_HUD_MENU:
            g.menu_tray_open = !g.menu_tray_open;
            sync_ui_dom();
            break;

        case POP_UI_CLOSE_MODAL:
            g.active_modal = 0;
            sync_ui_dom();
            break;

        case POPC_UI_HUD_QUESTS:
            g.menu_tray_open = false;
            g.active_modal = (g.active_modal == 4) ? 0 : 4;
            sync_quests_ui();
            sync_ui_dom();
            break;

        case POPC_UI_HUD_SOUND:
            g.sound_muted = !g.sound_muted;
            js_set_muted(g.sound_muted ? 1 : 0);
            break;

        case POPC_UI_HUD_COSTUMIZER:
            g.menu_tray_open = false;
            g.active_modal = (g.active_modal == 5) ? 0 : 5;
            sync_ui_dom();
            break;

        case POPC_UI_HUD_FRIENDS:
            g.menu_tray_open = false;
            g.active_modal = (g.active_modal == 6) ? 0 : 6;
            sync_ui_dom();
            break;

        case POPC_UI_HUD_SETTINGS:
            g.menu_tray_open = false;
            g.active_modal = (g.active_modal == 7) ? 0 : 7;
            sync_ui_dom();
            break;

        case POPC_UI_COSTUME_PREV:
            if (g.quickpick_count > 0) {
                g.selected_char = (g.selected_char + total - 1) % total;
                g.player_look = g.quickpick_looks[g.selected_char];
                request_look_parts(&g.player_look);
                sync_ui_dom();
            }
            break;

        case POPC_UI_COSTUME_NEXT:
            if (g.quickpick_count > 0) {
                g.selected_char = (g.selected_char + 1) % total;
                g.player_look = g.quickpick_looks[g.selected_char];
                request_look_parts(&g.player_look);
                sync_ui_dom();
            }
            break;

        case POPC_UI_DIALOG_ADVANCE:
            dialog_advance();
            if (g.scene_loaded) {
                push_word_balloon_to_dom(g.render.camera_x, g.render.camera_y);
            }
            break;

        case POP_UI_TRAVEL_HUB:       begin_scene_travel("hub", "homeHub"); break;
        case POP_UI_TRAVEL_CARROT:    begin_scene_travel("carrot", "mainStreet"); break;
        case POP_UI_TRAVEL_MYTH:      begin_scene_travel("myth", "mainStreet"); break;
        case POP_UI_TRAVEL_TIME:      begin_scene_travel("time", "mainStreet"); break;
        case POP_UI_TRAVEL_FAIRYTALE: begin_scene_travel("fairytale", "mainStreet"); break;
        case POP_UI_TRAVEL_GOOFBALL:  begin_scene_travel("goofball", "mainStreet"); break;
        case POP_UI_TRAVEL_PRISON:    begin_scene_travel("prison", "mainStreet"); break;
        case POP_UI_TRAVEL_JADE:      begin_scene_travel("jadeScarab", "mainStreet"); break;
        case POPC_UI_TRAVEL_CLUBHOUSE: begin_scene_travel("clubhouse", "clubhouse"); break;
        case POPC_UI_TRAVEL_ARCADE:    begin_scene_travel("hub", "starcade"); break;

        case POP_UI_BACK_TO_TITLE:
            dialog_close();
            memset(g.mp_peers, 0, sizeof(g.mp_peers));
            g.active_modal = 0;
            g.menu_tray_open = false;
            g.screen = POP_SCREEN_TITLE;
            sync_ui_dom();
            js_play_music("music/poptropica_menu_theme.mp3");
            break;

        default:
            if (event_id >= POPC_UI_DIALOG_CHOICE_BASE &&
                event_id < POPC_UI_DIALOG_CHOICE_BASE + POPC_MAX_CHOICES) {
                dialog_choose(event_id - POPC_UI_DIALOG_CHOICE_BASE);
                if (g.scene_loaded) {
                    push_word_balloon_to_dom(g.render.camera_x, g.render.camera_y);
                }
            }
            break;
    }
}

EMSCRIPTEN_KEEPALIVE
void popc_travel_scene(const char *island, const char *scene_name) {
    if (!island || !island[0]) return;
    const char *scn = (scene_name && scene_name[0]) ? scene_name : "mainStreet";
    begin_scene_travel(island, scn);
}

static size_t append_json_escaped(char *dst, size_t cap, size_t pos, const char *s) {
    if (pos >= cap) return pos;
    if (pos + 1 < cap) dst[pos++] = '"';
    if (s) {
        for (const char *p = s; *p && pos + 2 < cap; p++) {
            unsigned char ch = (unsigned char)*p;
            if (ch == '"' || ch == '\\') {
                if (pos + 3 >= cap) break;
                dst[pos++] = '\\';
                dst[pos++] = (char)ch;
            } else if (ch >= 0x20) {
                dst[pos++] = (char)ch;
            }
        }
    }
    if (pos + 1 < cap) dst[pos++] = '"';
    dst[pos < cap ? pos : cap - 1] = '\0';
    return pos;
}

EMSCRIPTEN_KEEPALIVE
const char *popc_get_look_json(void) {
    static char buf[8192];
    size_t pos = 0;
    pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, "{\"id\":");
    pos = append_json_escaped(buf, sizeof(buf), pos, g.player_look.id);
    pos += (size_t)snprintf(
        buf + pos, sizeof(buf) - pos,
        ",\"selected\":%d,\"skinColor\":%u,\"hairColor\":%u,\"hair\":",
        g.selected_char,
        (unsigned)(g.player_look.skin_color & 0xFFFFFFu),
        (unsigned)(g.player_look.hair_color & 0xFFFFFFu)
    );
    pos = append_json_escaped(buf, sizeof(buf), pos, g.player_look.parts[POP_SLOT_HAIR]);
    pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, ",\"shirt\":");
    pos = append_json_escaped(buf, sizeof(buf), pos, g.player_look.parts[POP_SLOT_SHIRT]);
    pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, ",\"pants\":");
    pos = append_json_escaped(buf, sizeof(buf), pos, g.player_look.parts[POP_SLOT_PANTS]);
    pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, ",\"mouth\":");
    pos = append_json_escaped(buf, sizeof(buf), pos, g.player_look.parts[POP_SLOT_MOUTH]);
    pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, ",\"facial\":");
    pos = append_json_escaped(buf, sizeof(buf), pos, g.player_look.parts[POP_SLOT_FACIAL]);
    pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, ",\"marks\":");
    pos = append_json_escaped(buf, sizeof(buf), pos, g.player_look.parts[POP_SLOT_MARKS]);
    pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, ",\"overshirt\":");
    pos = append_json_escaped(buf, sizeof(buf), pos, g.player_look.parts[POP_SLOT_OVERSHIRT]);
    pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, ",\"overpants\":");
    pos = append_json_escaped(buf, sizeof(buf), pos, g.player_look.parts[POP_SLOT_OVERPANTS]);
    pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, ",\"pack\":");
    pos = append_json_escaped(buf, sizeof(buf), pos, g.player_look.parts[POP_SLOT_PACK]);
    pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, ",\"item\":");
    pos = append_json_escaped(buf, sizeof(buf), pos, g.player_look.parts[POP_SLOT_ITEM]);
    pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, ",\"item2\":");
    pos = append_json_escaped(buf, sizeof(buf), pos, g.player_look.parts[POP_SLOT_ITEM2]);
    pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, ",\"gender\":");
    pos = append_json_escaped(buf, sizeof(buf), pos, g.player_look.gender);
    pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, ",\"eyeState\":");
    pos = append_json_escaped(buf, sizeof(buf), pos, g.player_look.eye_state);
    pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, ",\"quickpicks\":[");
    for (size_t i = 0; i < g.quickpick_count && pos + 160 < sizeof(buf); i++) {
        if (i > 0) pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, ",");
        pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, "{\"idx\":%zu,\"id\":", i);
        pos = append_json_escaped(buf, sizeof(buf), pos, g.quickpick_looks[i].id);
        pos += (size_t)snprintf(
            buf + pos, sizeof(buf) - pos,
            ",\"skinColor\":%u,\"hairColor\":%u,\"gender\":",
            (unsigned)(g.quickpick_looks[i].skin_color & 0xFFFFFFu),
            (unsigned)(g.quickpick_looks[i].hair_color & 0xFFFFFFu)
        );
        pos = append_json_escaped(buf, sizeof(buf), pos, g.quickpick_looks[i].gender);
        pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, "}");
    }
    snprintf(buf + pos, sizeof(buf) - pos, "]}");
    return buf;
}

EMSCRIPTEN_KEEPALIVE
void popc_set_look_preset(int idx) {
    if (g.quickpick_count == 0) return;
    int total = (int)g.quickpick_count;
    int norm = ((idx % total) + total) % total;
    g.selected_char = norm;
    g.player_look = g.quickpick_looks[norm];
    request_look_parts(&g.player_look);
    sync_ui_dom();
}

EMSCRIPTEN_KEEPALIVE
void popc_set_look_color(int which, uint32_t rgb) {
    uint32_t clean = rgb & 0xFFFFFFu;
    if (which == 0) {
        g.player_look.skin_color = clean;
    } else if (which == 1) {
        g.player_look.hair_color = clean;
    }
    sync_ui_dom();
}

EMSCRIPTEN_KEEPALIVE
void popc_set_look_part(const char *slot, const char *part_name) {
    if (!slot || !slot[0]) return;

    if (strcmp(slot, "eyeState") == 0 || strcmp(slot, "eyes") == 0) {
        const char *val = (part_name && part_name[0]) ? part_name : "squint";
        char norm_state[24];
        if (normalize_eye_state_cstr(val, norm_state, sizeof(norm_state))) {
            snprintf(g.player_look.eye_state, sizeof(g.player_look.eye_state), "%s", norm_state);
            if (!g.player_look.parts[POP_SLOT_EYES][0] ||
                normalize_eye_state_cstr(g.player_look.parts[POP_SLOT_EYES], NULL, 0)) {
                snprintf(g.player_look.parts[POP_SLOT_EYES], sizeof(g.player_look.parts[POP_SLOT_EYES]), "eyes");
            }
            js_request_avatar_part("eyes", g.player_look.parts[POP_SLOT_EYES]);
        } else if (strcmp(slot, "eyes") == 0 &&
                   !ascii_ieq_cstr(val, "empty") && !ascii_ieq_cstr(val, "none")) {
            snprintf(g.player_look.parts[POP_SLOT_EYES], sizeof(g.player_look.parts[POP_SLOT_EYES]), "%s", val);
            js_request_avatar_part("eyes", val);
        }
        sync_ui_dom();
        return;
    }

    PopPartSlot s = POP_SLOT_COUNT;
    if (strcmp(slot, "hair") == 0) s = POP_SLOT_HAIR;
    else if (strcmp(slot, "shirt") == 0) s = POP_SLOT_SHIRT;
    else if (strcmp(slot, "pants") == 0) s = POP_SLOT_PANTS;
    else if (strcmp(slot, "mouth") == 0) s = POP_SLOT_MOUTH;
    else if (strcmp(slot, "facial") == 0) s = POP_SLOT_FACIAL;
    else if (strcmp(slot, "marks") == 0) s = POP_SLOT_MARKS;
    else if (strcmp(slot, "overshirt") == 0) s = POP_SLOT_OVERSHIRT;
    else if (strcmp(slot, "overpants") == 0) s = POP_SLOT_OVERPANTS;
    else if (strcmp(slot, "pack") == 0) s = POP_SLOT_PACK;
    else if (strcmp(slot, "item") == 0) s = POP_SLOT_ITEM;
    else if (strcmp(slot, "item2") == 0) s = POP_SLOT_ITEM2;
    if (s == POP_SLOT_COUNT) return;

    bool is_clear = (!part_name || !part_name[0] ||
                     ascii_ieq_cstr(part_name, "empty") ||
                     ascii_ieq_cstr(part_name, "none") ||
                     (s == POP_SLOT_HAIR && ascii_ieq_cstr(part_name, "bald")));

    if (is_clear) {
        if (s == POP_SLOT_HAIR || s == POP_SLOT_FACIAL || s == POP_SLOT_MARKS ||
            s == POP_SLOT_ITEM || s == POP_SLOT_ITEM2 || s == POP_SLOT_PACK ||
            s == POP_SLOT_OVERSHIRT || s == POP_SLOT_OVERPANTS) {
            g.player_look.parts[s][0] = '\0';
        }
    } else {
        snprintf(g.player_look.parts[s], sizeof(g.player_look.parts[s]), "%s", part_name);
        /* Clear overshirt/overpants when picking a base shirt or pants so the change is visible. */
        if (s == POP_SLOT_SHIRT) {
            g.player_look.parts[POP_SLOT_OVERSHIRT][0] = '\0';
        } else if (s == POP_SLOT_PANTS) {
            g.player_look.parts[POP_SLOT_OVERPANTS][0] = '\0';
        }
        const char *folder = pop_avatar_slot_folder(s);
        if (folder && folder[0]) {
            js_request_avatar_part(folder, part_name);
        }
    }
    sync_ui_dom();
}

EMSCRIPTEN_KEEPALIVE
void popc_logout(void) {
    dialog_close();
    memset(g.mp_peers, 0, sizeof(g.mp_peers));
    g.logged_in = false;
    g.active_modal = 0;
    g.menu_tray_open = false;
    g.screen = POP_SCREEN_TITLE;
    if (g.quickpick_count > 0) {
        int idx = ((g.selected_char % (int)g.quickpick_count) + (int)g.quickpick_count) % (int)g.quickpick_count;
        snprintf(g.player_name, sizeof(g.player_name), "%s", g.quickpick_looks[idx].id);
    } else {
        snprintf(g.player_name, sizeof(g.player_name), "Poptropican");
    }
    sync_ui_dom();
    js_play_music("music/poptropica_menu_theme.mp3");
}

EMSCRIPTEN_KEEPALIVE
void popc_mp_clear(void) {
    memset(g.mp_peers, 0, sizeof(g.mp_peers));
}

EMSCRIPTEN_KEEPALIVE
void popc_mp_peer_remove(int peer_id) {
    if (peer_id <= 0) return;
    for (int i = 0; i < POPC_MAX_MP_PEERS; i++) {
        if (g.mp_peers[i].active && g.mp_peers[i].id == peer_id) {
            g.mp_peers[i].active = false;
            return;
        }
    }
}

EMSCRIPTEN_KEEPALIVE
void popc_mp_peer_update(int peer_id, const char *name, float x, float y,
                         int facing_left, const char *look_str) {
    if (peer_id <= 0) return;

    int slot = -1;
    int free_slot = -1;
    int oldest_slot = 0;
    float oldest_seen = g.sim_elapsed + 1.0f;

    for (int i = 0; i < POPC_MAX_MP_PEERS; i++) {
        if (g.mp_peers[i].active) {
            if (g.mp_peers[i].id == peer_id) {
                slot = i;
                break;
            }
            if (g.mp_peers[i].last_seen < oldest_seen) {
                oldest_seen = g.mp_peers[i].last_seen;
                oldest_slot = i;
            }
        } else if (free_slot < 0) {
            free_slot = i;
        }
    }

    bool is_new = false;
    if (slot < 0) {
        slot = (free_slot >= 0) ? free_slot : oldest_slot;
        is_new = true;
    }

    popc_mp_peer_t *p = &g.mp_peers[slot];
    if (is_new) {
        memset(p, 0, sizeof(*p));
        p->active = true;
        p->id = peer_id;
        p->x = x;
        p->y = y;
        pop_avatar_look_init_defaults(&p->look);
    }

    p->target_x = x;
    p->target_y = y;
    p->facing_left = (facing_left != 0);
    p->last_seen = g.sim_elapsed;

    if (name && name[0]) {
        snprintf(p->name, sizeof(p->name), "%s", name);
    } else if (is_new) {
        snprintf(p->name, sizeof(p->name), "Poptropican");
    }

    if (look_str && look_str[0]) {
        if (is_new || strcmp(p->look_raw, look_str) != 0) {
            snprintf(p->look_raw, sizeof(p->look_raw), "%s", look_str);
            if (!pop_avatar_parse_look_string(p->look_raw, &p->look)) {
                pop_avatar_look_init_defaults(&p->look);
            }
            request_look_parts(&p->look);
        }
    } else if (is_new) {
        request_look_parts(&p->look);
    }
}

EMSCRIPTEN_KEEPALIVE
void popc_key(int key_code, int down) {
    if (g.screen == POP_SCREEN_LOGIN) {
        if (down && key_code == 27) {
            g.screen = g.login_return_screen;
            sync_ui_dom();
        }
        return;
    }

    if (g.screen != POP_SCREEN_WORLD) {
        return;
    }

    if (down && key_code == 27) {
        if (g.active_modal != 0) {
            g.active_modal = 0;
            sync_ui_dom();
        } else if (g.dialog.active) {
            dialog_close();
        } else if (g.menu_tray_open) {
            g.menu_tray_open = false;
            sync_ui_dom();
        }
        return;
    }

    if (down && key_code == 77) {
        if (g.dialog.active) {
            dialog_close();
        }
        g.menu_tray_open = false;
        g.active_modal = (g.active_modal == 1) ? 0 : 1;
        sync_ui_dom();
        return;
    }

    if (g.active_modal != 0) {
        return;
    }

    if (g.dialog.active) {
        if (down) {
            if (key_code == 32 || key_code == 13) {
                dialog_advance();
                push_word_balloon_to_dom(g.render.camera_x, g.render.camera_y);
            }
        }
        return;
    }

    bool is_down = (down != 0);
    switch (key_code) {
        case 37:
        case 65:
            g.key_left = is_down;
            if (is_down) {
                g.click_move_active = false;
                g.pending_interact_npc = -1;
                g.pending_interact_door = -1;
                g.pending_interact_item = -1;
            }
            break;
        case 39:
        case 68:
            g.key_right = is_down;
            if (is_down) {
                g.click_move_active = false;
                g.pending_interact_npc = -1;
                g.pending_interact_door = -1;
                g.pending_interact_item = -1;
            }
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
            if (is_down && g.nearest_item >= 0 && (size_t)g.nearest_item < g.scene.item_count &&
                !is_item_collected(&g.scene.items[g.nearest_item])) {
                collect_item((size_t)g.nearest_item);
            } else if (is_down && g.nearest_door >= 0 && g.doors[g.nearest_door].has_target) {
                activate_door(&g.doors[g.nearest_door]);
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

    g.hovered_item = -1;
    for (size_t i = 0; i < g.scene.item_count; i++) {
        const pop_item_t *I = &g.scene.items[i];
        if (is_item_collected(I)) continue;
        if (fabsf(world_x - I->x) <= 32.0f && fabsf(world_y - I->y) <= 36.0f) {
            g.hovered_item = (int)i;
            break;
        }
    }

    g.hovered_door = -1;
    if (g.hovered_item < 0) {
        for (size_t i = 0; i < g.door_count; i++) {
            const popc_door_view_t *D = &g.doors[i];
            if (D->has_target && door_contains_point(D, world_x, world_y)) {
                g.hovered_door = (int)i;
                break;
            }
        }
    }

    g.hovered_npc = -1;
    if (g.hovered_item < 0 && g.hovered_door < 0) {
        for (size_t i = 0; i < g.render.npc_count && i < g.scene.npc_count; i++) {
            if (!is_npc_visible(&g.scene.npcs[i])) continue;
            if (fabsf(g.render.npc_x[i]) < 1.0f && fabsf(g.render.npc_y[i]) < 1.0f) continue;
            float nx = g.render.npc_x[i];
            float ny = g.render.npc_y[i];
            if (world_x >= nx - 38.0f && world_x <= nx + 38.0f &&
                world_y >= ny - 116.0f && world_y <= ny + 14.0f) {
                g.hovered_npc = (int)i;
                break;
            }
        }
    }

    if (g.hovered_item >= 0 || g.hovered_door >= 0 || g.hovered_npc >= 0) {
        set_cursor_if_changed(POP_CURSOR_HAND);
    } else if (g.cursor_mode == POP_CURSOR_HAND || g.cursor_mode == POP_CURSOR_LOADING) {
        /* Release hand/loading override so js_update_nav_cursor owns the world cursor. */
        set_cursor_if_changed(POP_CURSOR_DEFAULT);
    }

    if (event_type == 1) {
        if (g.dialog.active) {
            /* Clicking the world canvas advances non-choice balloons or dismisses dialog. */
            if (!g.dialog.has_choices) {
                dialog_advance();
                push_word_balloon_to_dom(g.render.camera_x, g.render.camera_y);
            }
            return;
        }

        if (g.hovered_item >= 0 && (size_t)g.hovered_item < g.scene.item_count) {
            size_t ii = (size_t)g.hovered_item;
            const pop_item_t *I = &g.scene.items[ii];
            float dx = g.eng.player.x - I->x;
            float dy = (g.eng.player.y - 32.0f) - I->y;
            if (sqrtf(dx * dx + dy * dy) <= 95.0f) {
                g.eng.player.facing_left = (I->x < g.eng.player.x);
                collect_item(ii);
            } else {
                g.pending_interact_item = g.hovered_item;
                g.pending_interact_npc = -1;
                g.pending_interact_door = -1;
                g.click_move_active = true;
                g.click_target_x = I->x;
                g.click_target_y = I->y;
                if (g.cursor_mode != POP_CURSOR_DEFAULT) {
                    set_cursor_if_changed(POP_CURSOR_DEFAULT);
                }
            }
            return;
        }

        if (g.hovered_npc >= 0) {
            size_t ni = (size_t)g.hovered_npc;
            float nx = g.render.npc_x[ni];
            float ny = g.render.npc_y[ni];
            float dx = fabsf(g.eng.player.x - nx);
            float dy = fabsf(g.eng.player.y - ny);
            if (dx <= 105.0f && dy <= 120.0f) {
                g.eng.player.facing_left = (nx < g.eng.player.x);
                char nid[48];
                copy_pop_str(g.scene.npcs[ni].id, nid, sizeof(nid));
                dialog_start_for_npc(nid);
                push_word_balloon_to_dom(g.render.camera_x, g.render.camera_y);
            } else {
                g.pending_interact_npc = g.hovered_npc;
                g.pending_interact_door = -1;
                g.pending_interact_item = -1;
                g.click_move_active = true;
                g.click_target_x = nx + (g.eng.player.x < nx ? -62.0f : 62.0f);
                g.click_target_y = ny;
                if (g.cursor_mode != POP_CURSOR_DEFAULT) {
                    set_cursor_if_changed(POP_CURSOR_DEFAULT);
                }
            }
            return;
        }

        if (g.hovered_door >= 0 && g.doors[g.hovered_door].has_target) {
            const popc_door_view_t *D = &g.doors[g.hovered_door];
            if (is_aerial_map_door(D) ||
                door_dist_to_player(D, g.eng.player.x, g.eng.player.y) <= 85.0f) {
                activate_door(D);
            } else {
                g.pending_interact_door = g.hovered_door;
                g.pending_interact_npc = -1;
                g.pending_interact_item = -1;
                g.click_move_active = true;
                g.click_target_x = D->x;
                g.click_target_y = D->y;
                if (g.cursor_mode != POP_CURSOR_DEFAULT) {
                    set_cursor_if_changed(POP_CURSOR_DEFAULT);
                }
            }
            return;
        }

        g.pending_interact_npc = -1;
        g.pending_interact_door = -1;
        g.pending_interact_item = -1;
        g.pointer_down = true;
        g.click_move_active = true;
        g.click_target_x = world_x;
        g.click_target_y = world_y;
        if (g.cursor_mode != POP_CURSOR_DEFAULT) {
            set_cursor_if_changed(POP_CURSOR_DEFAULT);
        }
    } else if (event_type == 2) {
        g.pointer_down = false;
    } else if (g.pointer_down) {
        g.click_target_x = world_x;
        g.click_target_y = world_y;
    }
}

static void step_player_physics_tick(float dt, bool want_kb_jump) {
    pop_body_t *pl = &g.eng.player;
    pl->prev_x = pl->x;
    pl->prev_y = pl->y;

    bool controls_enabled = (g.active_modal == 0 && !g.dialog.active);
    bool move_to_target = false;
    float target_dx = 0.0f;
    bool air_steer_active = false;
    float air_dx = 0.0f;
    bool trigger_jump = false;
    bool ballistic_jump = false;
    float jump_dx = 0.0f;
    float jump_dy = 0.0f;

    bool on_climb = (g.hit_mask && is_on_climb_surface(pl->x, pl->y));
    float climb_dir_y = 0.0f;
    float climb_dir_x = 0.0f;

    if (controls_enabled) {
        int kb_dir = 0;
        if (g.key_left) kb_dir -= 1;
        if (g.key_right) kb_dir += 1;

        if (on_climb) {
            if (g.key_up) climb_dir_y -= 1.0f;
            if (g.key_down) climb_dir_y += 1.0f;
            climb_dir_x = (float)kb_dir;
            if (climb_dir_y == 0.0f && (g.pointer_down || g.click_move_active)) {
                float tx = g.pointer_down ? (g.pointer_canvas_x + g.render.camera_x) : g.click_target_x;
                float ty = g.pointer_down ? (g.pointer_canvas_y + g.render.camera_y) : g.click_target_y;
                float pdx = tx - pl->x;
                float pdy = ty - (pl->y - 34.0f);
                if (fabsf(pdy) > 36.0f && fabsf(pdx) < 95.0f) {
                    climb_dir_y = (pdy < 0.0f) ? -1.0f : 1.0f;
                }
                if (fabsf(pdx) > 22.0f) {
                    climb_dir_x = (pdx < 0.0f) ? -1.0f : 1.0f;
                }
            }
            if (!g.climbing && climb_dir_y != 0.0f) {
                g.climbing = true;
                pl->grounded = false;
                g.spin_active = false;
                g.spin_angle = 0.0f;
            }
        } else {
            g.climbing = false;
        }

        if (g.climbing) {
            if (g.key_jump && want_kb_jump) {
                /* Space jumps off the rope/ladder. */
                g.climbing = false;
                pl->vy = POPC_JUMP_VEL;
                pl->vx = climb_dir_x * 260.0f;
                pl->grounded = false;
            } else {
                pl->vx = climb_dir_x * 140.0f;
                pl->vy = climb_dir_y * 260.0f;
                if (climb_dir_x < -0.1f) pl->facing_left = true;
                else if (climb_dir_x > 0.1f) pl->facing_left = false;
                if (fabsf(pl->vy) > 10.0f) {
                    g.climb_time += dt * 1.45f;
                }
                pl->x += pl->vx * dt;
                pl->y += pl->vy * dt;
                if (pl->y < g.scene.bounds.top) {
                    pl->y = g.scene.bounds.top;
                    if (pl->vy < 0.0f) pl->vy = 0.0f;
                }
                resolve_player_hit_mask(pl->prev_x, pl->prev_y);
                return;
            }
        }

        if (kb_dir != 0) {
            move_to_target = true;
            target_dx = (float)kb_dir * POPC_MOVE_FACTOR_X;
            air_steer_active = true;
            air_dx = target_dx;
        } else if (g.pointer_down) {
            float wx = g.pointer_canvas_x + g.render.camera_x;
            float wy = g.pointer_canvas_y + g.render.camera_y;
            float dx = wx - pl->x;
            float dy = wy - pl->y;
            if (fabsf(dx) > POPC_DEADZONE_X) {
                move_to_target = true;
                target_dx = dx;
                air_steer_active = true;
                air_dx = dx;
            }
            if (pl->grounded && -dy > POPC_DEADZONE_Y &&
                fabsf(-dy / (fabsf(dx) + 1.0f)) > 0.5f) {
                trigger_jump = true;
                ballistic_jump = true;
                jump_dx = dx;
                jump_dy = dy;
            }
        } else if (g.click_move_active) {
            float dx = g.click_target_x - pl->x;
            float dy = g.click_target_y - pl->y;
            if (fabsf(dx) <= POPC_DEADZONE_X) {
                g.click_move_active = false;
            } else {
                move_to_target = true;
                target_dx = dx;
                air_steer_active = true;
                air_dx = dx;
            }
            if (pl->grounded && -dy > POPC_DEADZONE_Y &&
                fabsf(-dy / (fabsf(dx) + 1.0f)) > 0.5f) {
                trigger_jump = true;
                ballistic_jump = true;
                jump_dx = dx;
                jump_dy = dy;
            }
        }

        if (want_kb_jump && (pl->grounded || g.in_water)) {
            trigger_jump = true;
            ballistic_jump = false;
        }
    } else if (g.climbing) {
        /* Hold position on rope/ladder when dialog or modal is open. */
        pl->vx = 0.0f;
        pl->vy = 0.0f;
        return;
    }

    if (pl->grounded) {
        /* Line-by-line Poptropica.js CharacterMovementSystem.moveGround / moveGroundFriction. */
        if (move_to_target) {
            float factor = clampf(target_dx / POPC_MOVE_FACTOR_X, -1.0f, 1.0f);
            float max_vx = POPC_MAX_VEL_X * fmaxf(0.5f, fabsf(factor));
            if ((factor > 0.0f && pl->vx < 0.0f) || (factor < 0.0f && pl->vx > 0.0f)) {
                pl->vx *= POPC_VEL_DAMPEN;
            }
            if (fabsf(pl->vx) < POPC_MIN_RUN_VEL) {
                pl->vx = (factor < 0.0f) ? -POPC_MIN_RUN_VEL : POPC_MIN_RUN_VEL;
            }
            pl->vx += factor * POPC_BASE_ACCEL * dt;
            pl->vx = clampf(pl->vx, -max_vx, max_vx);
        } else {
            float decel = POPC_FRICTION_STOP * dt;
            if (fabsf(pl->vx) <= decel) {
                pl->vx = 0.0f;
            } else if (pl->vx > 0.0f) {
                pl->vx -= decel;
            } else {
                pl->vx += decel;
            }
        }
    } else if (air_steer_active) {
        /* Line-by-line Poptropica.js CharacterMovementSystem.moveAir direct steering. */
        pl->vx = clampf(
            clampf(air_dx, -POPC_MOVE_FACTOR_X, POPC_MOVE_FACTOR_X) * POPC_AIR_STEER_SCALE,
            -POPC_MAX_AIR_VEL_X, POPC_MAX_AIR_VEL_X
        );
    }

    if (trigger_jump && (pl->grounded || g.in_water)) {
        if (g.in_water && !pl->grounded) {
            pl->vy = -560.0f;
            pl->grounded = false;
            g.spin_active = false;
            g.spin_angle = 0.0f;
        } else if (ballistic_jump) {
            /* Line-by-line Poptropica.js JumpState ballistic arc solve. */
            float d = fabsf(jump_dx) + 32.0f;
            float h = fmaxf(60.0f, -jump_dy);
            float v = clampf(sqrtf(2.0f * POPC_GRAVITY * h + 180000.0f), 620.0f, 950.0f);
            float v2 = v * v;
            float v4 = v2 * v2;
            float disc = fabsf(v4 - POPC_GRAVITY * (POPC_GRAVITY * d * d + 2.0f * h * v2));
            float angle = atanf((v2 + sqrtf(disc)) / (POPC_GRAVITY * d));
            pl->vx = cosf(angle) * v * (jump_dx < 0.0f ? -1.0f : 1.0f);
            pl->vy = -sinf(angle) * v;
            pl->grounded = false;
            if (fabsf(jump_dx) >= POPC_SPIN_MIN_DX) {
                g.spin_active = true;
                g.spin_angle = 0.0f;
            } else {
                g.spin_active = false;
                g.spin_angle = 0.0f;
            }
        } else {
            pl->vy = POPC_JUMP_VEL;
            pl->grounded = false;
            if (fabsf(target_dx) >= POPC_SPIN_MIN_DX) {
                g.spin_active = true;
                g.spin_angle = 0.0f;
            } else {
                g.spin_active = false;
                g.spin_angle = 0.0f;
            }
        }
    }

    if (pl->vx < -POPC_WALK_SPEED) {
        pl->facing_left = true;
    } else if (pl->vx > POPC_WALK_SPEED) {
        pl->facing_left = false;
    }

    if (g.in_water) {
        /* Buoyancy and swim drag inside water hits. */
        float water_grav = POPC_GRAVITY * 0.25f;
        pl->vy += water_grav * dt;
        if (hit_mask_sample(pl->x, pl->y - 28.0f) == POPC_HIT_WATER) {
            pl->vy -= 480.0f * dt;
        }
        if (g.key_up) pl->vy = fminf(pl->vy, -240.0f);
        if (g.key_down) pl->vy = fmaxf(pl->vy, 200.0f);
        pl->vx *= 0.90f;
        pl->vy = clampf(pl->vy * 0.94f, -560.0f, 320.0f);
    } else {
        pl->vy = fminf(pl->vy + POPC_GRAVITY * dt, POPC_MAX_FALL);
    }

    pl->x += pl->vx * dt;
    pl->y += pl->vy * dt;

    if (pl->y < g.scene.bounds.top) {
        pl->y = g.scene.bounds.top;
        if (pl->vy < 0.0f) pl->vy = 0.0f;
    }

    bool was_airborne = !pl->grounded;
    float pre_land_vy = pl->vy;
    resolve_player_hit_mask(pl->prev_x, pl->prev_y);
    if (pl->grounded) {
        g.spin_active = false;
        g.spin_angle = 0.0f;
        if (was_airborne && pre_land_vy > 180.0f) {
            play_surface_landing(sample_player_surface(pl->x, pl->y));
        }
    } else if (g.spin_active) {
        g.spin_angle += POPC_SPIN_DEG_PER_SEC * dt;
        if (g.spin_angle >= 360.0f) {
            g.spin_angle -= 360.0f;
        }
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

    if (g.screen == POP_SCREEN_TITLE ||
        (g.screen == POP_SCREEN_LOGIN && g.login_return_screen == POP_SCREEN_TITLE)) {
        js_update_nav_cursor(0, 0.0f, 0.0f);
        js_begin_frame(g.view_w, g.view_h);
        render_carousel_avatars();
        return;
    }

    bool login_over_world = (g.screen == POP_SCREEN_LOGIN &&
                             g.login_return_screen == POP_SCREEN_WORLD);
    if ((!login_over_world && g.screen != POP_SCREEN_WORLD) || !g.scene_loaded) {
        js_update_nav_cursor(0, 0.0f, 0.0f);
        js_begin_frame(g.view_w, g.view_h);
        return;
    }

    if (login_over_world) {
        js_update_nav_cursor(0, 0.0f, 0.0f);
    }

    /* Advance dialog auto-advance timer on active non-choice statements. */
    if (!login_over_world && g.active_modal == 0 && g.dialog.active && !g.dialog.has_choices && g.dialog.duration > 0.0f) {
        g.dialog.timer += (float)raw_dt;
        if (g.dialog.timer >= g.dialog.duration) {
            dialog_advance();
            if (g.screen != POP_SCREEN_WORLD) {
                return;
            }
        }
    }

    /* Advance every NPC's animation clock continuously every frame. */
    if (!login_over_world) {
        for (size_t i = 0; i < g.eng.npc_count && i < POP_MAX_NPCS; i++) {
            g.npc_anim_time[i] += (float)raw_dt;
        }
    }

    /* Smoothly interpolate active remote multiplayer peers and expire stale ones. */
    {
        float mp_dt = (float)raw_dt;
        float lerp_alpha = clampf(1.0f - expf(-10.0f * mp_dt), 0.0f, 1.0f);
        for (int i = 0; i < POPC_MAX_MP_PEERS; i++) {
            popc_mp_peer_t *p = &g.mp_peers[i];
            if (!p->active) continue;
            if ((g.sim_elapsed - p->last_seen) > POPC_MP_PEER_TIMEOUT_S) {
                p->active = false;
                continue;
            }
            float dx = p->target_x - p->x;
            float dy = p->target_y - p->y;
            float dist2 = dx * dx + dy * dy;
            if (dist2 > 640.0f * 640.0f) {
                p->x = p->target_x;
                p->y = p->target_y;
            } else {
                p->x += dx * lerp_alpha;
                p->y += dy * lerp_alpha;
            }
            if (dist2 > 9.0f) {
                p->walk_time += mp_dt;
            }
        }
    }

    bool want_kb_jump = (!login_over_world && !g.dialog.active && g.active_modal == 0)
        ? (g.jump_queued || g.key_jump || g.key_up)
        : false;
    g.jump_queued = false;

    double rem = login_over_world ? 0.0 : raw_dt;
    while (rem > 0.0) {
        double slice = rem > POP_FIXED_DT ? POP_FIXED_DT : rem;
        pop_body_t saved_player = g.eng.player;
        float prev_cam_x = g.eng.camera.x;
        float prev_cam_y = g.eng.camera.y;

        /* Pause patrolling for the active dialog speaker so they stay put while talking. */
        float speaker_saved_x[POP_MAX_NPCS];
        bool speaker_frozen[POP_MAX_NPCS];
        for (size_t i = 0; i < g.eng.npc_count && i < POP_MAX_NPCS; i++) {
            speaker_frozen[i] = is_npc_active_speaker(i);
            speaker_saved_x[i] = g.eng.npcs[i].body.x;
        }

        pop_input_t zero_input = { 0.0f, false };
        uint32_t ticks = pop_engine_step(&g.eng, slice, &zero_input);
        if (ticks > 0) {
            g.eng.player = saved_player;
            for (size_t i = 0; i < g.eng.npc_count && i < POP_MAX_NPCS; i++) {
                if (speaker_frozen[i]) {
                    g.eng.npcs[i].body.x = speaker_saved_x[i];
                    g.eng.npcs[i].body.prev_x = speaker_saved_x[i];
                }
            }

            for (uint32_t t = 0; t < ticks; t++) {
                step_player_physics_tick((float)POP_FIXED_DT, want_kb_jump);
                want_kb_jump = false;
            }

            /* 1:1 Poptropica smooth camera lerp (0.16/tick) with subtle velocity look-ahead. */
            float lookahead = g.eng.player.vx * 0.22f;
            if (lookahead < -90.0f) lookahead = -90.0f;
            if (lookahead > 90.0f) lookahead = 90.0f;
            float target_cx = g.eng.player.x + lookahead - g.eng.camera.view_w * 0.5f;
            float target_cy = g.eng.player.y - g.eng.camera.view_h * 0.78f;
            g.eng.camera.prev_x = prev_cam_x;
            g.eng.camera.prev_y = prev_cam_y;
            g.eng.camera.x = prev_cam_x + (target_cx - prev_cam_x) * 0.16f;
            g.eng.camera.y = prev_cam_y + (target_cy - prev_cam_y) * 0.16f;
            clamp_camera_to_scene(&g.eng.camera);

            if (g.eng.player.grounded) {
                g.jump_time = 0.0f;
                float avx = fabsf(g.eng.player.vx);
                if (avx >= POPC_WALK_SPEED) {
                    float anim_scale = avx / POPC_MIN_RUN_VEL;
                    if (anim_scale < 0.55f) anim_scale = 0.55f;
                    if (anim_scale > 1.85f) anim_scale = 1.85f;
                    g.walk_time += (float)(POP_FIXED_DT * (double)ticks) * anim_scale;
                    int step_idx = (int)(g.walk_time / 0.28f);
                    if (step_idx > g.footstep_phase) {
                        g.footstep_phase = step_idx;
                        if (!g.in_water) {
                            play_surface_footstep(
                                sample_player_surface(g.eng.player.x, g.eng.player.y),
                                step_idx
                            );
                        }
                    }
                } else {
                    g.walk_time = 0.0f;
                    g.footstep_phase = 0;
                }
            } else {
                g.jump_time += (float)(POP_FIXED_DT * (double)ticks);
                g.walk_time = 0.0f;
                g.footstep_phase = 0;
            }
        }
        rem -= slice;
    }

    pop_engine_sample_render(&g.eng, &g.render);

    /* Complete walk-to-NPC or walk-to-door interaction once in range. */
    if (!g.dialog.active && g.pending_interact_npc >= 0 &&
        (size_t)g.pending_interact_npc < g.render.npc_count &&
        (size_t)g.pending_interact_npc < g.scene.npc_count) {
        size_t ni = (size_t)g.pending_interact_npc;
        float dx = fabsf(g.eng.player.x - g.render.npc_x[ni]);
        float dy = fabsf(g.eng.player.y - g.render.npc_y[ni]);
        if (dx <= 100.0f && dy <= 125.0f) {
            g.pending_interact_npc = -1;
            g.click_move_active = false;
            g.eng.player.facing_left = (g.render.npc_x[ni] < g.eng.player.x);
            char nid[48];
            copy_pop_str(g.scene.npcs[ni].id, nid, sizeof(nid));
            dialog_start_for_npc(nid);
        }
    } else if (g.pending_interact_door >= 0 && (size_t)g.pending_interact_door < g.door_count) {
        const popc_door_view_t *D = &g.doors[g.pending_interact_door];
        bool in_range = (door_dist_to_player(D, g.eng.player.x, g.eng.player.y) <= 85.0f) ||
                        (D->is_map_exit &&
                         g.eng.player.x >= D->left - 85.0f &&
                         g.eng.player.x <= D->right + 85.0f);
        if (in_range && D->has_target) {
            g.pending_interact_door = -1;
            g.click_move_active = false;
            activate_door(D);
            return;
        }
    } else if (!g.dialog.active && g.pending_interact_item >= 0 &&
               (size_t)g.pending_interact_item < g.scene.item_count) {
        size_t ii = (size_t)g.pending_interact_item;
        const pop_item_t *I = &g.scene.items[ii];
        if (is_item_collected(I)) {
            g.pending_interact_item = -1;
        } else {
            float dx = g.eng.player.x - I->x;
            float dy = (g.eng.player.y - 32.0f) - I->y;
            if (sqrtf(dx * dx + dy * dy) <= 95.0f) {
                g.pending_interact_item = -1;
                g.click_move_active = false;
                g.eng.player.facing_left = (I->x < g.eng.player.x);
                collect_item(ii);
            }
        }
    }

    float cam_x = g.render.camera_x;
    float cam_y = g.render.camera_y;

    g.nearest_door = -1;
    float best_dist = 92.0f;
    for (size_t i = 0; i < g.door_count; i++) {
        if (!g.doors[i].has_target) continue;
        float dist = door_dist_to_player(&g.doors[i], g.render.player_x, g.render.player_y);
        if (dist < best_dist) {
            best_dist = dist;
            g.nearest_door = (int)i;
        }
    }

    g.nearest_item = -1;
    float best_item_dist = 95.0f;
    for (size_t i = 0; i < g.scene.item_count; i++) {
        const pop_item_t *I = &g.scene.items[i];
        if (is_item_collected(I)) continue;
        float dx = g.render.player_x - I->x;
        float dy = (g.render.player_y - 32.0f) - I->y;
        float dist = sqrtf(dx * dx + dy * dy);
        if (dist < best_item_dist) {
            best_item_dist = dist;
            g.nearest_item = (int)i;
        }
    }

    js_begin_frame(g.view_w, g.view_h);

    /* Real Poptropica GAF scene layers behind characters (in scene.xml layer order). */
    draw_scene_layers_pass(false, cam_x, cam_y);

    /* Uncollected scene <items> rendered with real GAF artwork (fallback: bobbing gem). */
    for (size_t i = 0; i < g.scene.item_count; i++) {
        const pop_item_t *I = &g.scene.items[i];
        if (is_item_collected(I)) continue;
        float sx = I->x - cam_x;
        float sy = I->y - cam_y;
        if (sx < -60.0f || sx > (float)g.view_w + 60.0f ||
            sy < -60.0f || sy > (float)g.view_h + 60.0f) {
            continue;
        }
        float phase = g.sim_elapsed * 3.4f + (float)i * 1.15f;
        float bob = sinf(phase) * 5.0f;
        bool hovered = ((int)i == g.hovered_item);
        bool drew_gaf = false;
        if (I->asset.len > 0) {
            char asset_name[96];
            char item_key[128];
            copy_pop_str(I->asset, asset_name, sizeof(asset_name));
            snprintf(item_key, sizeof(item_key), "scene_item/%s", asset_name);
            const popc_part_gaf_t *item_part = find_part_gaf(item_key);
            if (item_part && item_part->scene.placement_count > 0) {
                draw_scene_item_gaf(item_key, item_part, sx, sy, bob, phase, hovered);
                drew_gaf = true;
            }
        }
        if (!drew_gaf) {
            js_draw_item_pickup(sx, sy, bob, phase, hovered ? 1 : 0);
        }
    }

    /* Scene NPCs rendered with real Poptropica rig + GAF parts. */
    for (size_t i = 0; i < g.render.npc_count && i < g.scene.npc_count; i++) {
        const pop_npc_t *N = &g.scene.npcs[i];
        if (!is_npc_visible(N)) continue;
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
        if (sx < -100.0f || sx > (float)g.view_w + 100.0f) continue;

        const PopAvatarLook *nlook = (i < g.npc_look_count) ? &g.npc_looks[i] : &g.quickpick_looks[0];
        bool speaking = is_npc_active_speaker(i);
        bool patrolling = (!speaking && g.eng.npcs[i].range_x > 0.0f);
        bool npc_facing_left = speaking
            ? (g.render.player_x < g.render.npc_x[i])
            : g.eng.npcs[i].body.facing_left;
        bool drew_movieclip = false;
        if (N->movie_clip.len > 0) {
            char mc_path[112];
            char mc_key[128];
            copy_pop_str(N->movie_clip, mc_path, sizeof(mc_path));
            snprintf(mc_key, sizeof(mc_key), "movieclip/%s", mc_path);
            const popc_part_gaf_t *mc_part = find_part_gaf(mc_key);
            if (mc_part) {
                draw_movieclip_npc(mc_key, mc_part, sx, sy, npc_facing_left,
                                   g.npc_anim_time[i], speaking);
                drew_movieclip = true;
            } else {
                js_request_avatar_part("movieclip", mc_path);
            }
        }
        if (!drew_movieclip) {
            draw_avatar_instance(
                -1, sx, sy, g.rig.scale,
                npc_facing_left,
                patrolling ? POP_ANIM_WALK : POP_ANIM_STAND,
                g.npc_anim_time[i],
                speaking, 0.0f, nlook
            );
        }
        if (!speaking && is_npc_quest_marker_active(N)) {
            float bob = sinf(g.sim_elapsed * 4.2f + (float)i * 0.9f) * 4.5f;
            js_draw_quest_marker(sx, sy - 118.0f, bob);
        }
    }

    /* Remote multiplayer peers in the same scene. */
    for (int i = 0; i < POPC_MAX_MP_PEERS; i++) {
        const popc_mp_peer_t *p = &g.mp_peers[i];
        if (!p->active) continue;
        float sx = p->x - cam_x;
        float sy = p->y - cam_y;
        if (sx < -100.0f || sx > (float)g.view_w + 100.0f) continue;

        float dx = p->target_x - p->x;
        float dy = p->target_y - p->y;
        bool moving = (dx * dx + dy * dy) > 9.0f;
        draw_avatar_instance(
            -1, sx, sy, g.rig.scale,
            p->facing_left,
            moving ? POP_ANIM_WALK : POP_ANIM_STAND,
            moving ? p->walk_time : g.sim_elapsed,
            false, 0.0f, &p->look
        );
        if (p->name[0]) {
            js_draw_peer_nametag(sx, sy - 110.0f, p->name);
        }
    }

    /* Playable Poptropican character rendered with real Poptropica rig + GAF parts. */
    PopAnimId pl_anim = POP_ANIM_STAND;
    float pl_time = g.sim_elapsed;
    if (g.climbing) {
        pl_anim = (fabsf(g.eng.player.vy) > 10.0f) ? POP_ANIM_WALK : POP_ANIM_STAND;
        pl_time = g.climb_time;
    } else if (!g.eng.player.grounded) {
        pl_anim = POP_ANIM_JUMP;
        pl_time = g.jump_time;
    } else if (fabsf(g.eng.player.vx) >= POPC_WALK_SPEED) {
        pl_anim = POP_ANIM_WALK;
        pl_time = g.walk_time;
    }
    bool player_speaking = (g.dialog.active && !g.dialog.has_choices &&
                            strcmp(g.dialog.speaker_id, "player") == 0);
    float player_screen_x = g.render.player_x - cam_x;
    float player_screen_y = g.render.player_y - cam_y;
    draw_avatar_instance(
        -1, player_screen_x, player_screen_y, g.rig.scale,
        g.eng.player.facing_left, pl_anim, pl_time,
        player_speaking, g.spin_active ? -g.spin_angle : 0.0f, &g.player_look
    );

    /* Real Poptropica foreground GAF layer(s) on top of characters. */
    draw_scene_layers_pass(true, cam_x, cam_y);

    /* Render real animated player avatar on Costumizer dressing-room podium (slot 3). */
    if (g.active_modal == 5) {
        js_clear_carousel_slot(3);
        draw_avatar_instance(
            3, 130.0f, 280.0f, 0.78f,
            false, POP_ANIM_STAND, g.sim_elapsed,
            false, 0.0f, &g.player_look
        );
    }

    /* Contextual item or door sign only when hovering or standing near one. */
    int active_item = (g.hovered_item >= 0) ? g.hovered_item : g.nearest_item;
    int active_door = (g.hovered_door >= 0) ? g.hovered_door : g.nearest_door;
    if (!g.dialog.active && active_item >= 0 && (size_t)active_item < g.scene.item_count &&
        !is_item_collected(&g.scene.items[active_item])) {
        const pop_item_t *I = &g.scene.items[active_item];
        char ilabel[64];
        format_item_label(I, ilabel, sizeof(ilabel));
        js_draw_door_label(I->x - cam_x, (I->y - 34.0f) - cam_y, ilabel);
    } else if (!g.dialog.active && active_door >= 0 && (size_t)active_door < g.door_count) {
        const popc_door_view_t *D = &g.doors[active_door];
        float label_world_y = D->has_bounds ? D->top : (D->y - 102.0f);
        js_draw_door_label(D->x - cam_x, label_world_y - cam_y, D->label);
    }

    /* Line-by-line Poptropica.js NavigationArrowSystem cursor telemetry. */
    {
        if (g.cursor_mode == POP_CURSOR_LOADING) {
            set_cursor_if_changed(POP_CURSOR_DEFAULT);
        }
        float d = g.pointer_canvas_x - player_screen_x;
        float c = g.pointer_canvas_y - player_screen_y;
        float offset = POPC_NAV_CURSOR_OFFSET;
        float angle_deg = atan2f(c, d) * 180.0f / 3.14159265f;
        float dist_scale = fminf(7.0f, sqrtf(d * d + c * c) / 100.0f);
        int nav_mode = 1;
        if (g.active_modal != 0 || g.dialog.active ||
            g.hovered_item >= 0 || g.hovered_door >= 0 || g.hovered_npc >= 0 ||
            (fabsf(d) < offset * 0.25f && fabsf(c) <= offset)) {
            nav_mode = 0;
        } else if (c < -offset) {
            nav_mode = 2;
        } else if (c > offset && fabsf(d) < offset) {
            nav_mode = 3;
        }
        js_update_nav_cursor(nav_mode, angle_deg, dist_scale);
    }

    push_word_balloon_to_dom(cam_x, cam_y);
}

EMSCRIPTEN_KEEPALIVE
int popc_get_stats(char *out_buf, int out_cap) {
    if (!out_buf || out_cap <= 0) return 0;
    int mp_count = 0;
    for (int i = 0; i < POPC_MAX_MP_PEERS; i++) {
        if (g.mp_peers[i].active) mp_count++;
    }
    int n = snprintf(
        out_buf, (size_t)out_cap,
        "{\"island\":\"%s\",\"scene\":\"%s\",\"screen\":%d,"
        "\"player_x\":%.1f,\"player_y\":%.1f,\"facing_left\":%d,\"grounded\":%d,"
        "\"camera_x\":%.1f,\"camera_y\":%.1f,\"floor_y\":%.1f,"
        "\"hit_w\":%d,\"hit_h\":%d,\"quickpick_count\":%zu,"
        "\"part_gafs\":%zu,\"npcs\":%zu,\"mp_peers\":%d,\"doors\":%zu,\"music\":\"%s\",\"fps\":%.1f}",
        g.island, g.scene_name, (int)g.screen,
        g.render.player_x, g.render.player_y, g.eng.player.facing_left ? 1 : 0, g.eng.player.grounded ? 1 : 0,
        g.render.camera_x, g.render.camera_y, g.scene_floor_y,
        g.hit_w, g.hit_h, g.quickpick_count,
        g.part_gaf_count, g.render.npc_count, mp_count, g.door_count, g.scene_music, g.fps_display
    );
    return n > 0 ? n : 0;
}
