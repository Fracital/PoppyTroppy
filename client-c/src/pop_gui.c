#define _POSIX_C_SOURCE 200809L

#include "pop_gui.h"
#include "pop_arena.h"
#include "pop_assets.h"
#include "pop_avatar.h"
#include "pop_cli.h"
#include "pop_engine.h"
#include "pop_gaf.h"
#include "pop_scene.h"
#include "pop_xml.h"

#include <cairo.h>
#include <gtk/gtk.h>
#include <png.h>
#include <zlib.h>

#include <ctype.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define POP_WIN_W                1280
#define POP_WIN_H                720
#define POP_GUI_PI               3.14159265358979323846
#define POP_GUI_PATH_MAX         1024
#define POP_GUI_MAX_ZIP_BYTES    (32u * 1024u * 1024u)
#define POP_GUI_MAX_LAYERS       24
#define POP_GUI_MAX_EVENTS       512
#define POP_GUI_EVENT_LEN        128
#define POP_GUI_MAX_NPC_LOOKS    64
#define POP_GUI_MAX_QUICKPICK    16
#define POP_GUI_MAX_PART_CACHE   256
#define POP_GUI_MAX_TINT_CACHE   512
#define POP_GUI_MAX_MC_NPCS      32
#define POP_GUI_MAX_ISLAND_THUMBS 32
#define POP_GUI_MAX_SCENE_ITEMS   32
#define POP_GUI_MAX_DIALOG_CHOICES 8

/* Poptropica.js CharacterMotionControl and gravity constants. */
#define POP_GUI_GRAVITY          1700.0f
#define POP_GUI_MAX_FALL         1000.0f
#define POP_GUI_JUMP_VEL         -900.0f
#define POP_GUI_MAX_AIR_VEL_X    500.0f
#define POP_GUI_AIR_STEER_SCALE  2.08f
#define POP_GUI_BASE_ACCEL       850.0f
#define POP_GUI_MOVE_FACTOR_X    240.0f
#define POP_GUI_MAX_VEL_X        800.0f
#define POP_GUI_MIN_RUN_VEL      200.0f
#define POP_GUI_VEL_DAMPEN       0.6f
#define POP_GUI_WALK_SPEED       10.0f
#define POP_GUI_FRICTION_STOP    5000.0f
#define POP_GUI_DEADZONE_X       19.2f
#define POP_GUI_DEADZONE_Y       75.6f
#define POP_GUI_SPIN_MIN_DX      96.0f
#define POP_GUI_SPIN_DEG_PER_SEC 384.0f

enum {
    POP_GUI_HIT_EMPTY    = 0,
    POP_GUI_HIT_PLATFORM = 1,
    POP_GUI_HIT_CLIMB    = 2,
    POP_GUI_HIT_WALL     = 3,
    POP_GUI_HIT_BOUNCE   = 4,
    POP_GUI_HIT_CEILING  = 5,
    POP_GUI_HIT_WATER    = 6
};

enum {
    POP_HAIR_TINT_NONE     = 0,
    POP_HAIR_TINT_MULTIPLY = 1,
    POP_HAIR_TINT_ATOP     = 2
};

typedef struct {
    const char *island;
    const char *entry_scene;
    const char *label;
} pop_gui_island_t;

static const pop_gui_island_t k_gui_islands[] = {
    { "hub",        "homeHub",    "Home Island" },
    { "jadeScarab", "mainStreet", "Jade Scarab" },
    { "fairytale",  "mainStreet", "Fairytale" },
    { "goofball",   "mainStreet", "Goofball" },
    { "deepDive1",  "ship",       "Atlantis 1" },
    { "deepDive2",  "pipeRoom",   "Atlantis 2" },
    { "survival1",  "woods",      "Survival 1" },
    { "survival2",  "fishingHole","Survival 2" },
    { "survival3",  "radioTower", "Survival 3" },
    { "survival4",  "grounds",    "Survival 4" },
    { "con1",       "center",     "PoptropiCon 1" },
    { "con2",       "expo",       "PoptropiCon 2" },
    { "con3",       "hq",         "PoptropiCon 3" },
    { "arab1",      "bazaar",     "Arabian 1" },
    { "arab2",      "entrance",   "Arabian 2" },
    { "time",       "mainStreet", "Time Tangled" },
    { "myth",       "mainStreet", "Mythology" },
    { "carrot",     "mainStreet", "24 Carrot" },
    { "timmy",      "mainStreet", "Timmy Failure" },
    { "prison",     "mainStreet", "Escape Pelican" }
};

static const size_t k_gui_island_count =
    sizeof(k_gui_islands) / sizeof(k_gui_islands[0]);

/* =========================================================================
 * Minimal in-memory ZIP Central Directory reader (STORE + DEFLATE)
 * ========================================================================= */

typedef struct {
    char name[256];
    uint16_t method;
    uint32_t comp_size;
    uint32_t uncomp_size;
    uint32_t local_offset;
} pop_zip_entry_t;

typedef struct {
    uint8_t *buf;
    size_t len;
    pop_zip_entry_t *entries;
    size_t count;
} pop_zip_t;

static uint16_t rd_le16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_le32(const uint8_t *p) {
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

static uint8_t *read_whole_file(const char *path, size_t max_bytes, size_t *out_len) {
    *out_len = 0;
    FILE *f = fopen(path, "rb");
    if (!f) {
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long sz = ftell(f);
    if (sz <= 0 || (size_t)sz > max_bytes) {
        fclose(f);
        return NULL;
    }
    rewind(f);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    size_t got = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if (got != (size_t)sz) {
        free(buf);
        return NULL;
    }
    *out_len = got;
    return buf;
}

static void pop_zip_close(pop_zip_t *z) {
    free(z->entries);
    free(z->buf);
    memset(z, 0, sizeof(*z));
}

static bool pop_zip_open(const char *path, pop_zip_t *z) {
    memset(z, 0, sizeof(*z));
    z->buf = read_whole_file(path, POP_GUI_MAX_ZIP_BYTES, &z->len);
    if (!z->buf || z->len < 22) {
        pop_zip_close(z);
        return false;
    }

    /* Locate End of Central Directory (PK\x05\x06). */
    size_t min_pos = (z->len > 65557) ? (z->len - 65557) : 0;
    size_t eocd = z->len;
    for (size_t pos = z->len - 22; ; pos--) {
        if (rd_le32(z->buf + pos) == 0x06054b50u) {
            eocd = pos;
            break;
        }
        if (pos == min_pos) {
            break;
        }
    }
    if (eocd == z->len) {
        pop_zip_close(z);
        return false;
    }

    uint16_t total_entries = rd_le16(z->buf + eocd + 10);
    uint32_t cd_size = rd_le32(z->buf + eocd + 12);
    uint32_t cd_off = rd_le32(z->buf + eocd + 16);
    if (total_entries == 0 || (size_t)cd_off + (size_t)cd_size > z->len) {
        pop_zip_close(z);
        return false;
    }

    z->entries = (pop_zip_entry_t *)calloc(total_entries, sizeof(pop_zip_entry_t));
    if (!z->entries) {
        pop_zip_close(z);
        return false;
    }

    size_t pos = cd_off;
    size_t end = (size_t)cd_off + (size_t)cd_size;
    for (uint16_t i = 0; i < total_entries && pos + 46 <= end; i++) {
        if (rd_le32(z->buf + pos) != 0x02014b50u) {
            break;
        }
        uint16_t method = rd_le16(z->buf + pos + 10);
        uint32_t comp_size = rd_le32(z->buf + pos + 20);
        uint32_t uncomp_size = rd_le32(z->buf + pos + 24);
        uint16_t name_len = rd_le16(z->buf + pos + 28);
        uint16_t extra_len = rd_le16(z->buf + pos + 30);
        uint16_t comm_len = rd_le16(z->buf + pos + 32);
        uint32_t local_off = rd_le32(z->buf + pos + 42);

        if (pos + 46 + name_len > end) {
            break;
        }

        pop_zip_entry_t *e = &z->entries[z->count++];
        size_t copy_len = name_len < sizeof(e->name) - 1 ? name_len : sizeof(e->name) - 1;
        memcpy(e->name, z->buf + pos + 46, copy_len);
        e->name[copy_len] = '\0';
        e->method = method;
        e->comp_size = comp_size;
        e->uncomp_size = uncomp_size;
        e->local_offset = local_off;

        pos += 46u + name_len + extra_len + comm_len;
    }
    return z->count > 0;
}

static uint8_t *pop_zip_extract(const pop_zip_t *z, const pop_zip_entry_t *e, size_t *out_len) {
    *out_len = 0;
    if (!z || !e || (size_t)e->local_offset + 30 > z->len) {
        return NULL;
    }
    const uint8_t *lh = z->buf + e->local_offset;
    if (rd_le32(lh) != 0x04034b50u) {
        return NULL;
    }
    uint16_t name_len = rd_le16(lh + 26);
    uint16_t extra_len = rd_le16(lh + 28);
    size_t data_off = (size_t)e->local_offset + 30u + name_len + extra_len;
    if (data_off + e->comp_size > z->len) {
        return NULL;
    }
    if (e->uncomp_size == 0 || e->uncomp_size > POP_GUI_MAX_ZIP_BYTES) {
        return NULL;
    }

    uint8_t *out = (uint8_t *)malloc(e->uncomp_size);
    if (!out) {
        return NULL;
    }

    if (e->method == 0) {
        if (e->comp_size != e->uncomp_size) {
            free(out);
            return NULL;
        }
        memcpy(out, z->buf + data_off, e->uncomp_size);
        *out_len = e->uncomp_size;
        return out;
    }

    if (e->method == 8) {
        z_stream zs;
        memset(&zs, 0, sizeof(zs));
        zs.next_in = (Bytef *)(z->buf + data_off);
        zs.avail_in = (uInt)e->comp_size;
        zs.next_out = (Bytef *)out;
        zs.avail_out = (uInt)e->uncomp_size;

        if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) {
            free(out);
            return NULL;
        }
        int ret = inflate(&zs, Z_FINISH);
        size_t total_out = (size_t)zs.total_out;
        inflateEnd(&zs);
        if (ret != Z_STREAM_END && ret != Z_OK) {
            free(out);
            return NULL;
        }
        *out_len = total_out;
        return out;
    }

    free(out);
    return NULL;
}

static bool ascii_ieq(const char *a, const char *b) {
    if (!a || !b) {
        return false;
    }
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
            return false;
        }
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static bool ascii_iends_with(const char *str, const char *suffix) {
    size_t slen = strlen(str);
    size_t flen = strlen(suffix);
    if (slen < flen) {
        return false;
    }
    return ascii_ieq(str + slen - flen, suffix);
}

static bool ascii_istarts_with(const char *str, const char *prefix) {
    size_t plen = strlen(prefix);
    for (size_t i = 0; i < plen; i++) {
        if (!str[i] || tolower((unsigned char)str[i]) != tolower((unsigned char)prefix[i])) {
            return false;
        }
    }
    return true;
}

static const char *path_basename(const char *p) {
    const char *s = strrchr(p, '/');
    return s ? (s + 1) : p;
}

/* Match atlas PNG: exact bundle.png, else bundle*.png, else largest .png. */
static const pop_zip_entry_t *zip_find_atlas_png(const pop_zip_t *z) {
    const pop_zip_entry_t *exact = NULL;
    const pop_zip_entry_t *prefixed = NULL;
    const pop_zip_entry_t *largest = NULL;

    for (size_t i = 0; i < z->count; i++) {
        const pop_zip_entry_t *e = &z->entries[i];
        const char *base = path_basename(e->name);
        if (!ascii_iends_with(base, ".png")) {
            continue;
        }
        if (ascii_ieq(base, "bundle.png")) {
            exact = e;
            break;
        }
        if (ascii_istarts_with(base, "bundle")) {
            if (!prefixed || e->uncomp_size > prefixed->uncomp_size) {
                prefixed = e;
            }
        }
        if (!largest || e->uncomp_size > largest->uncomp_size) {
            largest = e;
        }
    }
    if (exact) {
        return exact;
    }
    if (prefixed) {
        return prefixed;
    }
    return largest;
}

static const pop_zip_entry_t *zip_find_gaf(const pop_zip_t *z, const char *stem) {
    char target[128];
    snprintf(target, sizeof(target), "%s.gaf", stem);
    for (size_t i = 0; i < z->count; i++) {
        const char *base = path_basename(z->entries[i].name);
        if (ascii_ieq(base, target)) {
            return &z->entries[i];
        }
    }
    return NULL;
}

static const pop_zip_entry_t *zip_find_any_gaf(const pop_zip_t *z) {
    for (size_t i = 0; i < z->count; i++) {
        const char *base = path_basename(z->entries[i].name);
        if (ascii_iends_with(base, ".gaf")) {
            return &z->entries[i];
        }
    }
    return NULL;
}

/* =========================================================================
 * PNG -> premultiplied Cairo ARGB32 surface via libpng
 * ========================================================================= */

typedef struct {
    const uint8_t *data;
    size_t len;
    size_t pos;
} png_mem_reader_t;

static void png_read_mem_cb(png_structp png_ptr, png_bytep out, png_size_t count) {
    png_mem_reader_t *r = (png_mem_reader_t *)png_get_io_ptr(png_ptr);
    if (!r || r->pos + count > r->len) {
        png_error(png_ptr, "unexpected EOF in PNG");
        return;
    }
    memcpy(out, r->data + r->pos, count);
    r->pos += count;
}

typedef struct {
    png_bytep *rows;
    uint8_t *rgba;
    cairo_surface_t *surface;
} png_decode_state_t;

static cairo_surface_t *decode_png_to_cairo(const uint8_t *data, size_t len) {
    if (!data || len < 8 || png_sig_cmp(data, 0, 8) != 0) {
        return NULL;
    }

    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    if (!png) {
        return NULL;
    }
    png_infop info = png_create_info_struct(png);
    if (!info) {
        png_destroy_read_struct(&png, NULL, NULL);
        return NULL;
    }

    png_decode_state_t st;
    memset(&st, 0, sizeof(st));
    png_mem_reader_t reader = { data, len, 0 };

    if (setjmp(png_jmpbuf(png))) {
        free(st.rows);
        free(st.rgba);
        if (st.surface) {
            cairo_surface_destroy(st.surface);
        }
        png_destroy_read_struct(&png, &info, NULL);
        return NULL;
    }

    png_set_read_fn(png, &reader, png_read_mem_cb);
    png_read_info(png, info);

    png_uint_32 w = png_get_image_width(png, info);
    png_uint_32 h = png_get_image_height(png, info);
    png_byte color_type = png_get_color_type(png, info);
    png_byte bit_depth = png_get_bit_depth(png, info);

    if (w == 0 || h == 0 || w > 8192 || h > 8192) {
        png_error(png, "invalid PNG dimensions");
    }

    if (bit_depth == 16) {
        png_set_strip_16(png);
    }
    if (color_type == PNG_COLOR_TYPE_PALETTE) {
        png_set_palette_to_rgb(png);
    }
    if (color_type == PNG_COLOR_TYPE_GRAY && bit_depth < 8) {
        png_set_expand_gray_1_2_4_to_8(png);
    }
    if (png_get_valid(png, info, PNG_INFO_tRNS)) {
        png_set_tRNS_to_alpha(png);
    }
    if (color_type == PNG_COLOR_TYPE_RGB ||
        color_type == PNG_COLOR_TYPE_GRAY ||
        color_type == PNG_COLOR_TYPE_PALETTE) {
        png_set_filler(png, 0xFF, PNG_FILLER_AFTER);
    }
    if (color_type == PNG_COLOR_TYPE_GRAY ||
        color_type == PNG_COLOR_TYPE_GRAY_ALPHA) {
        png_set_gray_to_rgb(png);
    }
    png_read_update_info(png, info);

    size_t row_bytes = (size_t)w * 4u;
    st.rgba = (uint8_t *)malloc(row_bytes * (size_t)h);
    st.rows = (png_bytep *)malloc(sizeof(png_bytep) * (size_t)h);
    if (!st.rgba || !st.rows) {
        png_error(png, "out of memory");
    }
    for (png_uint_32 y = 0; y < h; y++) {
        st.rows[y] = st.rgba + (size_t)y * row_bytes;
    }

    png_read_image(png, st.rows);
    png_read_end(png, NULL);

    st.surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, (int)w, (int)h);
    if (cairo_surface_status(st.surface) != CAIRO_STATUS_SUCCESS) {
        png_error(png, "cairo surface creation failed");
    }

    cairo_surface_flush(st.surface);
    uint8_t *dst_base = cairo_image_surface_get_data(st.surface);
    int dst_stride = cairo_image_surface_get_stride(st.surface);

    for (png_uint_32 y = 0; y < h; y++) {
        const uint8_t *src = st.rgba + (size_t)y * row_bytes;
        uint32_t *dst = (uint32_t *)(void *)(dst_base + (size_t)y * (size_t)dst_stride);
        for (png_uint_32 x = 0; x < w; x++) {
            uint32_t r = src[x * 4u + 0u];
            uint32_t g = src[x * 4u + 1u];
            uint32_t b = src[x * 4u + 2u];
            uint32_t a = src[x * 4u + 3u];
            uint32_t pr = (r * a + 127u) / 255u;
            uint32_t pg = (g * a + 127u) / 255u;
            uint32_t pb = (b * a + 127u) / 255u;
            dst[x] = (a << 24) | (pr << 16) | (pg << 8) | pb;
        }
    }
    cairo_surface_mark_dirty(st.surface);

    free(st.rows);
    free(st.rgba);
    png_destroy_read_struct(&png, &info, NULL);
    return st.surface;
}

/* =========================================================================
 * GAF decompression (CAG\0 zlib or raw GAF\0) + pop_gaf_parse
 * ========================================================================= */

static bool parse_gaf_bytes(pop_arena_t *arena, const uint8_t *raw, size_t raw_len,
                            PopGafScene *out_scene) {
    if (!raw || raw_len < 10) {
        return false;
    }

    if (memcmp(raw, "GAF\0", 4) == 0) {
        return pop_gaf_parse(arena, raw + 10, raw_len - 10, out_scene);
    }

    if (memcmp(raw, "CAG\0", 4) == 0) {
        uint32_t expected = rd_le32(raw + 6);
        size_t cap = (expected > 0 && expected <= POP_GUI_MAX_ZIP_BYTES)
                         ? (size_t)expected
                         : (raw_len * 8u + 4096u);
        uint8_t *inflated = (uint8_t *)malloc(cap);
        if (!inflated) {
            return false;
        }
        uLongf dest_len = (uLongf)cap;
        int zrc = uncompress((Bytef *)inflated, &dest_len,
                             (const Bytef *)(raw + 10), (uLong)(raw_len - 10));
        if (zrc == Z_BUF_ERROR) {
            free(inflated);
            cap = POP_GUI_MAX_ZIP_BYTES / 2u;
            inflated = (uint8_t *)malloc(cap);
            if (!inflated) {
                return false;
            }
            dest_len = (uLongf)cap;
            zrc = uncompress((Bytef *)inflated, &dest_len,
                             (const Bytef *)(raw + 10), (uLong)(raw_len - 10));
        }
        bool ok = false;
        if (zrc == Z_OK) {
            ok = pop_gaf_parse(arena, inflated, (size_t)dest_len, out_scene);
        }
        free(inflated);
        return ok;
    }

    return false;
}

/* =========================================================================
 * GUI Application State
 * ========================================================================= */

typedef struct {
    char stem[64];
    float rate;
    bool is_front;
    bool is_clouds;
    bool is_interactive;
    PopGafScene gaf;
    cairo_surface_t *atlas;
    bool owns_atlas;
    bool loaded;
} pop_gui_layer_t;

typedef struct {
    double x;
    double y;
    double w;
    double h;
} pop_gui_rect_t;

typedef enum {
    POP_GUI_SCREEN_TITLE = 0,
    POP_GUI_SCREEN_LOADING = 1,
    POP_GUI_SCREEN_WORLD = 2
} pop_gui_screen_t;

typedef struct {
    bool active;
    size_t npc_index;
    size_t dialog_index;
    size_t exchange_index;
    bool showing_answer;
    bool is_player;
    bool is_amelia_intro;
    bool showing_choices;
    size_t choice_count;
    size_t choice_exchange_indices[POP_GUI_MAX_DIALOG_CHOICES];
    char choice_labels[POP_GUI_MAX_DIALOG_CHOICES][256];
    pop_gui_rect_t choice_rects[POP_GUI_MAX_DIALOG_CHOICES];
    double auto_timer;
    int chain_steps;
    char speaker[64];
    char text[512];
} pop_gui_dialog_t;

typedef struct {
    PopGafScene gaf;
    cairo_surface_t *atlas;
    bool loaded;
    bool has_gaf;
} pop_scene_item_art_t;

typedef struct {
    bool active;
    char item_id[32];
    char title[128];
    cairo_surface_t *card_art;
    cairo_surface_t *popup_atlas;
} pop_gui_award_popup_t;

typedef enum {
    POP_ACT_NONE = 0,
    POP_ACT_NPC,
    POP_ACT_ITEM,
    POP_ACT_DOOR
} pop_gui_action_kind_t;

typedef struct {
    char key[96];
    bool attempted;
    bool loaded;
    PopGafScene gaf;
    cairo_surface_t *atlas;
    int hair_tint_style;
} pop_part_entry_t;

typedef struct {
    char key[128];
    cairo_surface_t *surface;
} pop_tinted_entry_t;

typedef struct {
    pop_part_entry_t entries[POP_GUI_MAX_PART_CACHE];
    size_t count;
    pop_tinted_entry_t tinted[POP_GUI_MAX_TINT_CACHE];
    size_t tinted_count;
} pop_part_cache_t;

typedef struct {
    char id[64];
    char event[128];
    char movieclip_path[256];
    PopGafScene gaf;
    cairo_surface_t *atlas;
    bool loaded;
} pop_movieclip_npc_t;

typedef struct {
    char assets_dir[POP_GUI_PATH_MAX];
    char island[64];
    char scene_name[128];

    pop_arena_t scene_arena;
    pop_arena_t gaf_arena;
    pop_arena_t rig_arena;
    pop_arena_t part_arena;

    pop_scene_t scene;
    pop_engine_t engine;
    bool scene_loaded;
    float floor_y;

    /* Real bitmap_hits.gaf 1-byte-per-cell collision grid. */
    uint8_t *hit_mask;
    int hit_w;
    int hit_h;
    float hit_scale;
    float scene_bounce_vy;
    bool climbing;
    bool in_water;
    bool spin_active;
    float spin_angle;

    PopRig rig;
    PopAnimSet anims;
    PopAvatarLook quickpick_looks[POP_GUI_MAX_QUICKPICK];
    size_t quickpick_count;
    size_t selected_quickpick;
    PopAvatarLook player_look;
    PopAvatarLook npc_looks[POP_GUI_MAX_NPC_LOOKS];
    size_t npc_look_count;

    pop_part_cache_t parts;
    pop_movieclip_npc_t mc_npcs[POP_GUI_MAX_MC_NPCS];
    size_t mc_npc_count;
    pop_scene_item_art_t item_art[POP_GUI_MAX_SCENE_ITEMS];
    size_t item_art_count;

    cairo_surface_t *bundle_atlas;
    pop_gui_layer_t layers[POP_GUI_MAX_LAYERS];
    size_t layer_count;

    cairo_surface_t *island_thumbs[POP_GUI_MAX_ISLAND_THUMBS];
    bool island_thumb_tried[POP_GUI_MAX_ISLAND_THUMBS];

    char events[POP_GUI_MAX_EVENTS][POP_GUI_EVENT_LEN];
    size_t event_count;

    /* Screen state (Pick A Character -> Loading Splash -> World) */
    pop_gui_screen_t screen;
    double loading_timer;
    double loading_progress;
    bool loading_scene_triggered;
    char pending_island[64];
    char pending_scene[128];
    cairo_surface_t *loader_bg;

    /* Controls & interaction */
    bool screenshot_mode;
    bool cursor_inside;
    bool key_left;
    bool key_right;
    bool key_up;
    bool key_down;
    bool key_jump;
    bool jump_edge;
    double mouse_x;
    double mouse_y;
    bool has_walk_target;
    float walk_target_x;
    float walk_target_y;
    pop_gui_action_kind_t pending_action;
    size_t pending_index;

    bool map_open;
    bool menu_open;
    pop_gui_dialog_t dialog;
    pop_gui_award_popup_t award;
    double sim_elapsed;
    char toast[256];
    double toast_timer;

    /* Non-blocking scene music via detached ffplay child */
    pid_t music_pid;
    char current_music_path[POP_GUI_PATH_MAX];

    GtkWidget *window;
    GtkWidget *canvas;
} pop_gui_app_t;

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

static bool event_has(const pop_gui_app_t *app, const char *ev) {
    if (!ev || !ev[0]) {
        return false;
    }
    for (size_t i = 0; i < app->event_count; i++) {
        if (ascii_ieq(app->events[i], ev)) {
            return true;
        }
    }
    return false;
}

static bool event_add(pop_gui_app_t *app, const char *ev) {
    if (!ev || !ev[0] || event_has(app, ev)) {
        return false;
    }
    if (app->event_count >= POP_GUI_MAX_EVENTS) {
        return false;
    }
    size_t elen = strlen(ev);
    if (elen >= POP_GUI_EVENT_LEN) {
        elen = POP_GUI_EVENT_LEN - 1;
    }
    memcpy(app->events[app->event_count], ev, elen);
    app->events[app->event_count][elen] = '\0';
    app->event_count++;
    return true;
}

static void show_toast(pop_gui_app_t *app, const char *msg) {
    snprintf(app->toast, sizeof(app->toast), "%s", msg);
    app->toast_timer = 3.0;
}

static void close_award_popup(pop_gui_app_t *app) {
    if (app->award.card_art) {
        cairo_surface_destroy(app->award.card_art);
        app->award.card_art = NULL;
    }
    if (app->award.popup_atlas) {
        cairo_surface_destroy(app->award.popup_atlas);
        app->award.popup_atlas = NULL;
    }
    app->award.active = false;
    app->award.item_id[0] = '\0';
    app->award.title[0] = '\0';
}

static cairo_surface_t *load_zip_png_surface(const char *zip_path) {
    pop_zip_t z;
    if (!pop_zip_open(zip_path, &z)) {
        return NULL;
    }
    cairo_surface_t *surf = NULL;
    const pop_zip_entry_t *pe = zip_find_atlas_png(&z);
    if (pe) {
        size_t plen = 0;
        uint8_t *pbytes = pop_zip_extract(&z, pe, &plen);
        if (pbytes) {
            surf = decode_png_to_cairo(pbytes, plen);
            free(pbytes);
        }
    }
    pop_zip_close(&z);
    return surf;
}

static void open_award_popup(pop_gui_app_t *app, const char *item_id, const char *title) {
    close_award_popup(app);
    snprintf(app->award.item_id, sizeof(app->award.item_id), "%s",
             (item_id && item_id[0]) ? item_id : "");
    snprintf(app->award.title, sizeof(app->award.title), "%s",
             (title && title[0]) ? title : "NEW ITEM");

    if (app->award.item_id[0]) {
        char zip_path[POP_GUI_PATH_MAX + 128];
        int n = snprintf(zip_path, sizeof(zip_path),
                         "%s/resources/assets/items/store/item%s.zip",
                         app->assets_dir, app->award.item_id);
        if (n > 0 && (size_t)n < sizeof(zip_path)) {
            (void)pop_assets_ensure_path(app->assets_dir, zip_path);
            app->award.card_art = load_zip_png_surface(zip_path);
        }
    }
    {
        char popup_zip[POP_GUI_PATH_MAX + 128];
        int pn = snprintf(popup_zip, sizeof(popup_zip),
                          "%s/resources/assets/ui/awardItems/awardItemsPopup.zip",
                          app->assets_dir);
        if (pn > 0 && (size_t)pn < sizeof(popup_zip)) {
            (void)pop_assets_ensure_path(app->assets_dir, popup_zip);
            app->award.popup_atlas = load_zip_png_surface(popup_zip);
        }
    }
    app->award.active = true;
}

/* Equip the item3767.xml Adventurer Outfit parts onto the player look. */
static void equip_adventurer_outfit(pop_gui_app_t *app) {
    snprintf(app->player_look.parts[POP_SLOT_MOUTH],
             sizeof(app->player_look.parts[POP_SLOT_MOUTH]), "%s", "wwannie");
    snprintf(app->player_look.parts[POP_SLOT_MARKS],
             sizeof(app->player_look.parts[POP_SLOT_MARKS]), "%s", "adv_novice");
    snprintf(app->player_look.parts[POP_SLOT_FACIAL],
             sizeof(app->player_look.parts[POP_SLOT_FACIAL]), "%s", "adv_novice");
    snprintf(app->player_look.parts[POP_SLOT_HAIR],
             sizeof(app->player_look.parts[POP_SLOT_HAIR]), "%s", "adv_novice");
    snprintf(app->player_look.parts[POP_SLOT_SHIRT],
             sizeof(app->player_look.parts[POP_SLOT_SHIRT]), "%s", "adv_novice");
    snprintf(app->player_look.parts[POP_SLOT_PANTS],
             sizeof(app->player_look.parts[POP_SLOT_PANTS]), "%s", "adv_novice");
    snprintf(app->player_look.parts[POP_SLOT_PACK],
             sizeof(app->player_look.parts[POP_SLOT_PACK]), "%s", "adv_novice");
    snprintf(app->player_look.parts[POP_SLOT_OVERPANTS],
             sizeof(app->player_look.parts[POP_SLOT_OVERPANTS]), "%s", "adv_novice");
    app->player_look.parts[POP_SLOT_OVERSHIRT][0] = '\0';
    show_toast(app, "Equipped Adventurer Outfit!");
}

static void extract_layer_stem(pop_str_t asset, char *out, size_t cap) {
    char tmp[128];
    copy_pop_str(asset, tmp, sizeof(tmp));
    const char *base = path_basename(tmp);
    snprintf(out, cap, "%s", base);
    char *dot = strrchr(out, '.');
    if (dot) {
        *dot = '\0';
    }
}

static float clampf_gui(float v, float lo, float hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static void part_cache_destroy(pop_part_cache_t *pc) {
    for (size_t i = 0; i < pc->count; i++) {
        if (pc->entries[i].atlas) {
            cairo_surface_destroy(pc->entries[i].atlas);
        }
    }
    for (size_t i = 0; i < pc->tinted_count; i++) {
        if (pc->tinted[i].surface) {
            cairo_surface_destroy(pc->tinted[i].surface);
        }
    }
    memset(pc, 0, sizeof(*pc));
}

static int classify_hair_tint_style(cairo_surface_t *surf) {
    if (!surf) {
        return POP_HAIR_TINT_NONE;
    }
    cairo_surface_flush(surf);
    int w = cairo_image_surface_get_width(surf);
    int h = cairo_image_surface_get_height(surf);
    int stride = cairo_image_surface_get_stride(surf);
    const uint8_t *base = cairo_image_surface_get_data(surf);
    if (!base || w <= 0 || h <= 0) {
        return POP_HAIR_TINT_NONE;
    }

    double sum_l = 0.0;
    double sum_sat = 0.0;
    size_t cnt = 0;
    for (int y = 0; y < h; y++) {
        const uint32_t *row = (const uint32_t *)(const void *)(base + (size_t)y * (size_t)stride);
        for (int x = 0; x < w; x++) {
            uint32_t px = row[x];
            uint32_t a = (px >> 24) & 0xFFu;
            if (a < 160u) {
                continue;
            }
            uint32_t pr = (px >> 16) & 0xFFu;
            uint32_t pg = (px >> 8) & 0xFFu;
            uint32_t pb = px & 0xFFu;
            uint32_t r = (pr * 255u) / a;
            uint32_t g = (pg * 255u) / a;
            uint32_t b = (pb * 255u) / a;
            if (r > 255u) r = 255u;
            if (g > 255u) g = 255u;
            if (b > 255u) b = 255u;
            uint32_t mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
            uint32_t mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
            sum_l += (double)(r + g + b) / 3.0;
            sum_sat += (double)(mx - mn);
            cnt++;
        }
    }
    if (cnt == 0) {
        return POP_HAIR_TINT_NONE;
    }
    double avg_l = sum_l / (double)cnt;
    double avg_sat = sum_sat / (double)cnt;
    if (avg_sat > 24.0) {
        return POP_HAIR_TINT_NONE;
    }
    if (avg_l < 60.0) {
        return POP_HAIR_TINT_ATOP;
    }
    return POP_HAIR_TINT_MULTIPLY;
}

static const pop_part_entry_t *part_cache_get(pop_gui_app_t *app,
                                              const char *folder,
                                              const char *part_name) {
    if (!folder || !folder[0] || !part_name || !part_name[0]) {
        return NULL;
    }
    char key[96];
    snprintf(key, sizeof(key), "%s/%s", folder, part_name);

    for (size_t i = 0; i < app->parts.count; i++) {
        if (strcmp(app->parts.entries[i].key, key) == 0) {
            return app->parts.entries[i].loaded ? &app->parts.entries[i] : NULL;
        }
    }
    if (app->parts.count >= POP_GUI_MAX_PART_CACHE) {
        return NULL;
    }

    pop_part_entry_t *e = &app->parts.entries[app->parts.count++];
    memset(e, 0, sizeof(*e));
    snprintf(e->key, sizeof(e->key), "%s", key);
    e->attempted = true;

    char zip_path[POP_GUI_PATH_MAX];
    int n = snprintf(zip_path, sizeof(zip_path),
                     "%s/resources/assets/entity/character/%s/%s.zip",
                     app->assets_dir, folder, part_name);
    if (n <= 0 || (size_t)n >= sizeof(zip_path)) {
        return NULL;
    }

    (void)pop_assets_ensure_path(app->assets_dir, zip_path);
    pop_zip_t z;
    if (!pop_zip_open(zip_path, &z)) {
        return NULL;
    }

    const pop_zip_entry_t *pe = zip_find_atlas_png(&z);
    const pop_zip_entry_t *ge = zip_find_any_gaf(&z);
    if (pe && ge) {
        size_t png_len = 0;
        size_t gaf_len = 0;
        uint8_t *png_bytes = pop_zip_extract(&z, pe, &png_len);
        uint8_t *gaf_bytes = pop_zip_extract(&z, ge, &gaf_len);
        if (png_bytes && gaf_bytes) {
            cairo_surface_t *surf = decode_png_to_cairo(png_bytes, png_len);
            if (surf) {
                if (parse_gaf_bytes(&app->part_arena, gaf_bytes, gaf_len, &e->gaf)) {
                    e->atlas = surf;
                    e->hair_tint_style = ascii_ieq(folder, "hair")
                                             ? classify_hair_tint_style(surf)
                                             : POP_HAIR_TINT_NONE;
                    e->loaded = true;
                } else {
                    cairo_surface_destroy(surf);
                }
            }
        }
        free(png_bytes);
        free(gaf_bytes);
    }
    pop_zip_close(&z);
    return e->loaded ? e : NULL;
}

static cairo_surface_t *part_cache_get_tinted(pop_gui_app_t *app,
                                              const pop_part_entry_t *entry,
                                              PopTintMode tint_mode,
                                              uint32_t tint_rgb) {
    if (!entry || !entry->atlas) {
        return NULL;
    }
    if (tint_mode == POP_TINT_NONE) {
        return entry->atlas;
    }
    int style = (tint_mode == POP_TINT_SKIN) ? POP_HAIR_TINT_MULTIPLY : entry->hair_tint_style;
    if (style == POP_HAIR_TINT_NONE) {
        return entry->atlas;
    }

    char tkey[128];
    snprintf(tkey, sizeof(tkey), "%s#%d#%06x",
             entry->key, style, (unsigned)(tint_rgb & 0xFFFFFFu));
    for (size_t i = 0; i < app->parts.tinted_count; i++) {
        if (strcmp(app->parts.tinted[i].key, tkey) == 0) {
            return app->parts.tinted[i].surface;
        }
    }

    if (app->parts.tinted_count >= POP_GUI_MAX_TINT_CACHE) {
        for (size_t i = 0; i < app->parts.tinted_count; i++) {
            cairo_surface_destroy(app->parts.tinted[i].surface);
        }
        app->parts.tinted_count = 0;
    }

    int w = cairo_image_surface_get_width(entry->atlas);
    int h = cairo_image_surface_get_height(entry->atlas);
    cairo_surface_t *dst = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    if (cairo_surface_status(dst) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(dst);
        return entry->atlas;
    }

    double r = (double)((tint_rgb >> 16) & 0xFFu) / 255.0;
    double g = (double)((tint_rgb >> 8) & 0xFFu) / 255.0;
    double b = (double)(tint_rgb & 0xFFu) / 255.0;

    cairo_t *tcr = cairo_create(dst);
    cairo_set_operator(tcr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_surface(tcr, entry->atlas, 0.0, 0.0);
    cairo_paint(tcr);

    if (style == POP_HAIR_TINT_MULTIPLY) {
        cairo_set_operator(tcr, CAIRO_OPERATOR_MULTIPLY);
        cairo_set_source_rgb(tcr, r, g, b);
        cairo_paint(tcr);
        cairo_set_operator(tcr, CAIRO_OPERATOR_DEST_IN);
        cairo_set_source_surface(tcr, entry->atlas, 0.0, 0.0);
        cairo_paint(tcr);
    } else if (style == POP_HAIR_TINT_ATOP) {
        cairo_set_operator(tcr, CAIRO_OPERATOR_ATOP);
        cairo_set_source_rgb(tcr, r, g, b);
        cairo_paint(tcr);
    }
    cairo_destroy(tcr);

    pop_tinted_entry_t *te = &app->parts.tinted[app->parts.tinted_count++];
    snprintf(te->key, sizeof(te->key), "%s", tkey);
    te->surface = dst;
    return dst;
}

static void unload_scene_assets(pop_gui_app_t *app) {
    for (size_t i = 0; i < app->layer_count; i++) {
        if (app->layers[i].owns_atlas && app->layers[i].atlas) {
            cairo_surface_destroy(app->layers[i].atlas);
        }
    }
    memset(app->layers, 0, sizeof(app->layers));
    app->layer_count = 0;

    for (size_t i = 0; i < app->mc_npc_count; i++) {
        if (app->mc_npcs[i].atlas) {
            cairo_surface_destroy(app->mc_npcs[i].atlas);
        }
    }
    memset(app->mc_npcs, 0, sizeof(app->mc_npcs));
    app->mc_npc_count = 0;

    for (size_t i = 0; i < app->item_art_count; i++) {
        if (app->item_art[i].atlas) {
            cairo_surface_destroy(app->item_art[i].atlas);
        }
    }
    memset(app->item_art, 0, sizeof(app->item_art));
    app->item_art_count = 0;

    if (app->bundle_atlas) {
        cairo_surface_destroy(app->bundle_atlas);
        app->bundle_atlas = NULL;
    }
    if (app->hit_mask) {
        free(app->hit_mask);
        app->hit_mask = NULL;
    }
    app->hit_w = 0;
    app->hit_h = 0;
    app->hit_scale = 0.0f;
    app->climbing = false;
    app->in_water = false;
    app->spin_active = false;
    app->spin_angle = 0.0f;

    pop_arena_reset(&app->gaf_arena);
    pop_arena_reset(&app->scene_arena);
    app->scene_loaded = false;
    app->npc_look_count = 0;
}

static bool is_hit_layer_stem(const char *stem) {
    return ascii_ieq(stem, "hits") || ascii_ieq(stem, "bitmap_hits") ||
           ascii_ieq(stem, "hit");
}

static bool load_layer_from_zip(pop_gui_app_t *app,
                                const pop_zip_t *bundle_zip,
                                const char *asset_dir,
                                const char *stem,
                                float rate,
                                bool is_front,
                                bool fetch_standalone) {
    if (app->layer_count >= POP_GUI_MAX_LAYERS || !stem[0] || is_hit_layer_stem(stem)) {
        return false;
    }
    for (size_t i = 0; i < app->layer_count; i++) {
        if (ascii_ieq(app->layers[i].stem, stem)) {
            return true;
        }
    }

    pop_gui_layer_t *L = &app->layers[app->layer_count];
    memset(L, 0, sizeof(*L));
    snprintf(L->stem, sizeof(L->stem), "%s", stem);
    L->rate = rate;
    L->is_front = is_front;
    L->is_clouds = ascii_ieq(stem, "clouds");
    L->is_interactive = ascii_ieq(stem, "interactive");

    /* Prefer layer GAF inside bundle.zip when present. */
    if (bundle_zip && bundle_zip->count > 0 && app->bundle_atlas) {
        const pop_zip_entry_t *ge = zip_find_gaf(bundle_zip, stem);
        if (ge) {
            size_t gaf_len = 0;
            uint8_t *gaf_bytes = pop_zip_extract(bundle_zip, ge, &gaf_len);
            if (gaf_bytes) {
                bool ok = parse_gaf_bytes(&app->gaf_arena, gaf_bytes, gaf_len, &L->gaf);
                free(gaf_bytes);
                if (ok) {
                    L->atlas = app->bundle_atlas;
                    L->owns_atlas = false;
                    L->loaded = true;
                    app->layer_count++;
                    return true;
                }
            }
        }
    }

    /* Fallback: standalone <asset_dir>/<stem>.zip. */
    char zip_path[POP_GUI_PATH_MAX];
    int n = snprintf(zip_path, sizeof(zip_path), "%s/%s.zip", asset_dir, stem);
    if (n <= 0 || (size_t)n >= sizeof(zip_path)) {
        return false;
    }
    if (fetch_standalone) {
        (void)pop_assets_ensure_path(app->assets_dir, zip_path);
    }
    pop_zip_t szip;
    if (!pop_zip_open(zip_path, &szip)) {
        return false;
    }

    const pop_zip_entry_t *pe = zip_find_atlas_png(&szip);
    const pop_zip_entry_t *ge = zip_find_gaf(&szip, stem);
    if (!ge) {
        ge = zip_find_any_gaf(&szip);
    }

    bool ok = false;
    if (pe && ge) {
        size_t png_len = 0;
        size_t gaf_len = 0;
        uint8_t *png_bytes = pop_zip_extract(&szip, pe, &png_len);
        uint8_t *gaf_bytes = pop_zip_extract(&szip, ge, &gaf_len);
        if (png_bytes && gaf_bytes) {
            cairo_surface_t *surf = decode_png_to_cairo(png_bytes, png_len);
            if (surf) {
                if (parse_gaf_bytes(&app->gaf_arena, gaf_bytes, gaf_len, &L->gaf)) {
                    L->atlas = surf;
                    L->owns_atlas = true;
                    L->loaded = true;
                    app->layer_count++;
                    ok = true;
                } else {
                    cairo_surface_destroy(surf);
                }
            }
        }
        free(png_bytes);
        free(gaf_bytes);
    }
    pop_zip_close(&szip);
    return ok;
}

static bool derive_asset_dir_from_bundle(const char *assets_dir,
                                         const char *bundle_path,
                                         char *out_dir,
                                         size_t cap) {
    const char *needle = "/resources/data/scenes/";
    const char *p = strstr(bundle_path, needle);
    if (!p) {
        return false;
    }
    const char *rel = p + strlen(needle);
    size_t rlen = strlen(rel);
    const char *ext = ".bundle.xml";
    size_t elen = strlen(ext);
    if (rlen <= elen || memcmp(rel + rlen - elen, ext, elen) != 0) {
        return false;
    }
    size_t stem_len = rlen - elen;
    int n = snprintf(out_dir, cap, "%s/resources/assets/scenes/%.*s",
                     assets_dir, (int)stem_len, rel);
    return n > 0 && (size_t)n < cap;
}

/* =========================================================================
 * MovieClip NPC loader (variant="movieclip", e.g. amelia2.zip on Home Island)
 * ========================================================================= */

static void load_movieclip_npcs_from_xml(pop_gui_app_t *app,
                                         const char *xml,
                                         size_t xml_len) {
    if (!xml || xml_len == 0) {
        return;
    }
    /* Strip XML comments so commented-out <npc> definitions are ignored. */
    char *clean = (char *)malloc(xml_len + 1u);
    if (!clean) {
        return;
    }
    size_t r = 0;
    size_t w = 0;
    while (r < xml_len) {
        if (r + 4 <= xml_len && memcmp(xml + r, "<!--", 4) == 0) {
            r += 4;
            while (r + 3 <= xml_len && memcmp(xml + r, "-->", 3) != 0) {
                r++;
            }
            r = (r + 3 <= xml_len) ? (r + 3) : xml_len;
            continue;
        }
        clean[w++] = xml[r++];
    }
    clean[w] = '\0';

    pop_arena_t tmp;
    if (!pop_arena_init(&tmp, 2u * 1024u * 1024u)) {
        free(clean);
        return;
    }

    pop_xml_doc_t doc;
    if (pop_xml_parse(&tmp, clean, w, &doc) && doc.root) {
        const pop_xml_node_t *npcs_node = NULL;
        if (pop_str_eq(doc.root->tag, "npcs")) {
            npcs_node = doc.root;
        } else if (pop_str_eq(doc.root->tag, "merged")) {
            for (const pop_xml_node_t *f = doc.root->first_child; f; f = f->next_sibling) {
                if (!pop_str_eq(f->tag, "file")) {
                    continue;
                }
                pop_str_t fpath = { NULL, 0 };
                if (pop_xml_get_attr(f, "path", &fpath) &&
                    (pop_str_eq(fpath, "/npcs.xml") || pop_str_eq(fpath, "npcs.xml"))) {
                    npcs_node = pop_xml_find_child(f, "npcs");
                    if (npcs_node) {
                        break;
                    }
                }
            }
        }

        if (npcs_node) {
            for (const pop_xml_node_t *n = npcs_node->first_child;
                 n && app->mc_npc_count < POP_GUI_MAX_MC_NPCS;
                 n = n->next_sibling) {
                if (!pop_str_eq(n->tag, "npc")) {
                    continue;
                }
                pop_str_t variant = { NULL, 0 };
                if (!pop_xml_get_attr(n, "variant", &variant) ||
                    !pop_str_eq(variant, "movieclip")) {
                    continue;
                }
                const pop_xml_node_t *mc_node = pop_xml_find_child(n, "movieClip");
                if (!mc_node || mc_node->text.len == 0) {
                    continue;
                }

                pop_movieclip_npc_t *mc = &app->mc_npcs[app->mc_npc_count];
                memset(mc, 0, sizeof(*mc));
                pop_str_t attr_id = { NULL, 0 };
                pop_str_t attr_ev = { NULL, 0 };
                if (pop_xml_get_attr(n, "id", &attr_id)) {
                    copy_pop_str(attr_id, mc->id, sizeof(mc->id));
                }
                if (pop_xml_get_attr(n, "event", &attr_ev)) {
                    copy_pop_str(attr_ev, mc->event, sizeof(mc->event));
                }

                /* Trim leading/trailing whitespace from <movieClip> path. */
                char rel[256];
                copy_pop_str(mc_node->text, rel, sizeof(rel));
                char *s = rel;
                while (*s && isspace((unsigned char)*s)) s++;
                size_t slen = strlen(s);
                while (slen > 0 && isspace((unsigned char)s[slen - 1])) {
                    s[--slen] = '\0';
                }
                if (!s[0]) {
                    continue;
                }
                snprintf(mc->movieclip_path, sizeof(mc->movieclip_path), "%s", s);

                char zip_path[POP_GUI_PATH_MAX];
                int zn = snprintf(zip_path, sizeof(zip_path), "%s/resources/assets/%s",
                                  app->assets_dir, mc->movieclip_path);
                if (zn <= 0 || (size_t)zn >= sizeof(zip_path)) {
                    continue;
                }

                (void)pop_assets_ensure_path(app->assets_dir, zip_path);
                pop_zip_t z;
                if (!pop_zip_open(zip_path, &z)) {
                    continue;
                }
                const pop_zip_entry_t *pe = zip_find_atlas_png(&z);
                const pop_zip_entry_t *ge = zip_find_any_gaf(&z);
                if (pe && ge) {
                    size_t plen = 0;
                    size_t glen = 0;
                    uint8_t *pbytes = pop_zip_extract(&z, pe, &plen);
                    uint8_t *gbytes = pop_zip_extract(&z, ge, &glen);
                    if (pbytes && gbytes) {
                        cairo_surface_t *surf = decode_png_to_cairo(pbytes, plen);
                        if (surf) {
                            if (parse_gaf_bytes(&app->gaf_arena, gbytes, glen, &mc->gaf)) {
                                mc->atlas = surf;
                                mc->loaded = true;
                                app->mc_npc_count++;
                            } else {
                                cairo_surface_destroy(surf);
                            }
                        }
                    }
                    free(pbytes);
                    free(gbytes);
                }
                pop_zip_close(&z);
            }
        }
    }

    pop_arena_destroy(&tmp);
    free(clean);
}

/* =========================================================================
 * Collectible <item><asset> GAF+PNG loader & Non-Blocking Scene Music
 * ========================================================================= */

static bool try_load_item_zip(pop_gui_app_t *app, const char *zip_path,
                              pop_scene_item_art_t *out) {
    (void)pop_assets_ensure_path(app->assets_dir, zip_path);
    pop_zip_t z;
    if (!pop_zip_open(zip_path, &z)) {
        return false;
    }
    bool ok = false;
    const pop_zip_entry_t *pe = zip_find_atlas_png(&z);
    const pop_zip_entry_t *ge = zip_find_any_gaf(&z);
    if (pe) {
        size_t plen = 0;
        uint8_t *pbytes = pop_zip_extract(&z, pe, &plen);
        if (pbytes) {
            cairo_surface_t *surf = decode_png_to_cairo(pbytes, plen);
            free(pbytes);
            if (surf) {
                bool parsed_gaf = false;
                if (ge) {
                    size_t glen = 0;
                    uint8_t *gbytes = pop_zip_extract(&z, ge, &glen);
                    if (gbytes) {
                        parsed_gaf = parse_gaf_bytes(&app->gaf_arena, gbytes, glen, &out->gaf);
                        free(gbytes);
                    }
                }
                out->atlas = surf;
                out->has_gaf = parsed_gaf;
                out->loaded = true;
                ok = true;
            }
        }
    }
    pop_zip_close(&z);
    return ok;
}

static void load_scene_item_art(pop_gui_app_t *app, const char *asset_dir) {
    size_t count = app->scene.item_count;
    if (count > POP_GUI_MAX_SCENE_ITEMS) {
        count = POP_GUI_MAX_SCENE_ITEMS;
    }
    app->item_art_count = count;

    for (size_t i = 0; i < count; i++) {
        pop_scene_item_art_t *art = &app->item_art[i];
        memset(art, 0, sizeof(*art));

        char raw_asset[192];
        copy_pop_str(app->scene.items[i].asset, raw_asset, sizeof(raw_asset));
        char *s = raw_asset;
        while (*s && isspace((unsigned char)*s)) s++;
        size_t slen = strlen(s);
        while (slen > 0 && isspace((unsigned char)s[slen - 1])) {
            s[--slen] = '\0';
        }
        if (!s[0]) {
            copy_pop_str(app->scene.items[i].id, raw_asset, sizeof(raw_asset));
            s = raw_asset;
            slen = strlen(s);
        }
        if (!s[0]) {
            continue;
        }

        char asset_file[200];
        if (ascii_iends_with(s, ".swf") && slen > 4) {
            snprintf(asset_file, sizeof(asset_file), "%.*s.zip", (int)(slen - 4), s);
        } else if (ascii_iends_with(s, ".zip")) {
            snprintf(asset_file, sizeof(asset_file), "%s", s);
        } else {
            snprintf(asset_file, sizeof(asset_file), "%s.zip", s);
        }

        char cand[POP_GUI_PATH_MAX + 256];
        if (asset_dir && asset_dir[0]) {
            int n = snprintf(cand, sizeof(cand), "%s/%s", asset_dir, asset_file);
            if (n > 0 && (size_t)n < sizeof(cand) && try_load_item_zip(app, cand, art)) {
                continue;
            }
        }
        {
            int n = snprintf(cand, sizeof(cand), "%s/resources/assets/scenes/%s/items/%s",
                             app->assets_dir, app->island, asset_file);
            if (n > 0 && (size_t)n < sizeof(cand) && try_load_item_zip(app, cand, art)) {
                continue;
            }
        }
        {
            int n = snprintf(cand, sizeof(cand), "%s/resources/assets/items/%s/%s",
                             app->assets_dir, app->island, asset_file);
            if (n > 0 && (size_t)n < sizeof(cand) && try_load_item_zip(app, cand, art)) {
                continue;
            }
        }
        {
            int n = snprintf(cand, sizeof(cand), "%s/resources/assets/items/shared/%s",
                             app->assets_dir, asset_file);
            if (n > 0 && (size_t)n < sizeof(cand)) {
                try_load_item_zip(app, cand, art);
            }
        }
    }
}

static void stop_scene_music(pop_gui_app_t *app) {
    if (app->music_pid > 0) {
        kill(app->music_pid, SIGTERM);
        int status = 0;
        waitpid(app->music_pid, &status, 0);
        app->music_pid = 0;
    }
    app->current_music_path[0] = '\0';
}

static bool extract_scene_music_from_xml(const char *xml, size_t xml_len,
                                         char *out_fname, size_t cap) {
    if (!out_fname || cap == 0) {
        return false;
    }
    out_fname[0] = '\0';
    if (!xml || xml_len == 0) {
        return false;
    }

    char *clean = (char *)malloc(xml_len + 1u);
    if (!clean) {
        return false;
    }
    size_t r = 0;
    size_t w = 0;
    while (r < xml_len) {
        if (r + 4 <= xml_len && memcmp(xml + r, "<!--", 4) == 0) {
            r += 4;
            while (r + 3 <= xml_len && memcmp(xml + r, "-->", 3) != 0) {
                r++;
            }
            r = (r + 3 <= xml_len) ? (r + 3) : xml_len;
            continue;
        }
        clean[w++] = xml[r++];
    }
    clean[w] = '\0';

    pop_arena_t tmp;
    if (!pop_arena_init(&tmp, 2u * 1024u * 1024u)) {
        free(clean);
        return false;
    }

    bool found = false;
    char fallback_name[128] = "";
    pop_xml_doc_t doc;
    if (pop_xml_parse(&tmp, clean, w, &doc) && doc.root) {
        const pop_xml_node_t *sounds_node = NULL;
        if (pop_str_eq(doc.root->tag, "sounds")) {
            sounds_node = doc.root;
        } else if (pop_str_eq(doc.root->tag, "merged")) {
            for (const pop_xml_node_t *f = doc.root->first_child; f; f = f->next_sibling) {
                if (!pop_str_eq(f->tag, "file")) {
                    continue;
                }
                pop_str_t fpath = { NULL, 0 };
                if (pop_xml_get_attr(f, "path", &fpath) &&
                    (pop_str_eq(fpath, "/sounds.xml") || pop_str_eq(fpath, "sounds.xml"))) {
                    sounds_node = pop_xml_find_child(f, "sounds");
                    if (sounds_node) {
                        break;
                    }
                }
            }
        }

        if (sounds_node) {
            for (const pop_xml_node_t *snd = sounds_node->first_child; snd && !found;
                 snd = snd->next_sibling) {
                if (!pop_str_eq(snd->tag, "sound")) {
                    continue;
                }
                pop_str_t stype = { NULL, 0 };
                if (!pop_xml_get_attr(snd, "type", &stype) || !pop_str_eq(stype, "music")) {
                    continue;
                }
                for (const pop_xml_node_t *a = snd->first_child; a; a = a->next_sibling) {
                    if (!pop_str_eq(a->tag, "asset")) {
                        continue;
                    }
                    char raw[128];
                    copy_pop_str(a->text, raw, sizeof(raw));
                    char *s = raw;
                    while (*s && isspace((unsigned char)*s)) s++;
                    size_t slen = strlen(s);
                    while (slen > 0 && isspace((unsigned char)s[slen - 1])) {
                        s[--slen] = '\0';
                    }
                    if (!s[0] || !ascii_iends_with(s, ".mp3")) {
                        continue;
                    }

                    pop_str_t ev_attr = { NULL, 0 };
                    bool gated =
                        (pop_xml_get_attr(a, "triggeredByEvent", &ev_attr) && ev_attr.len > 0) ||
                        (pop_xml_get_attr(a, "event", &ev_attr) && ev_attr.len > 0);
                    if (gated) {
                        if (!fallback_name[0]) {
                            snprintf(fallback_name, sizeof(fallback_name), "%s", s);
                        }
                        continue;
                    }
                    snprintf(out_fname, cap, "%s", s);
                    found = true;
                    break;
                }
            }
        }
    }

    if (!found && fallback_name[0]) {
        snprintf(out_fname, cap, "%s", fallback_name);
        found = true;
    }

    pop_arena_destroy(&tmp);
    free(clean);
    return found;
}

static void start_scene_music(pop_gui_app_t *app, const char *xml, size_t xml_len) {
    if (app->screenshot_mode) {
        return;
    }
    char fname[128];
    if (!extract_scene_music_from_xml(xml, xml_len, fname, sizeof(fname))) {
        stop_scene_music(app);
        return;
    }
    if (access("/usr/bin/ffplay", X_OK) != 0) {
        return;
    }

    char mp3_path[POP_GUI_PATH_MAX];
    int n = 0;
    if (ascii_istarts_with(fname, "music/")) {
        n = snprintf(mp3_path, sizeof(mp3_path), "%s/resources/sound/%s",
                     app->assets_dir, fname);
    } else {
        n = snprintf(mp3_path, sizeof(mp3_path), "%s/resources/sound/music/%s",
                     app->assets_dir, fname);
    }
    if (n <= 0 || (size_t)n >= sizeof(mp3_path)) {
        stop_scene_music(app);
        return;
    }
    (void)pop_assets_ensure_path(app->assets_dir, mp3_path);
    if (access(mp3_path, R_OK) != 0) {
        stop_scene_music(app);
        return;
    }

    if (app->music_pid > 0 && strcmp(app->current_music_path, mp3_path) == 0) {
        int st = 0;
        if (waitpid(app->music_pid, &st, WNOHANG) == 0) {
            return;
        }
        app->music_pid = 0;
    }

    stop_scene_music(app);

    pid_t pid = fork();
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > STDERR_FILENO) {
                close(devnull);
            }
        }
        execl("/usr/bin/ffplay", "ffplay",
              "-nodisp", "-autoexit", "-loglevel", "quiet",
              "-loop", "0", "-volume", "35",
              mp3_path, (char *)NULL);
        _exit(127);
    }
    if (pid > 0) {
        app->music_pid = pid;
        snprintf(app->current_music_path, sizeof(app->current_music_path), "%s", mp3_path);
    }
}

/* =========================================================================
 * Real bitmap_hits.gaf Collision Grid & Platforming Helpers
 * ========================================================================= */

static uint8_t hit_mask_sample(const pop_gui_app_t *app, float wx, float wy) {
    if (!app->hit_mask || app->hit_w <= 0 || app->hit_h <= 0 || app->hit_scale <= 0.0f) {
        return POP_GUI_HIT_EMPTY;
    }
    int gx = (int)floorf((wx - app->scene.bounds.left) * app->hit_scale);
    int gy = (int)floorf((wy - app->scene.bounds.top) * app->hit_scale);
    if (gx < 0 || gy < 0 || gx >= app->hit_w || gy >= app->hit_h) {
        return POP_GUI_HIT_EMPTY;
    }
    return app->hit_mask[(size_t)gy * (size_t)app->hit_w + (size_t)gx];
}

static bool is_standable_kind(uint8_t k) {
    return k == POP_GUI_HIT_PLATFORM || k == POP_GUI_HIT_BOUNCE;
}

static bool is_on_climb_surface(const pop_gui_app_t *app, float wx, float wy) {
    return hit_mask_sample(app, wx, wy - 30.0f) == POP_GUI_HIT_CLIMB ||
           hit_mask_sample(app, wx, wy - 52.0f) == POP_GUI_HIT_CLIMB ||
           hit_mask_sample(app, wx, wy - 10.0f) == POP_GUI_HIT_CLIMB;
}

static bool find_surface_below(const pop_gui_app_t *app, float wx,
                               float start_y, float max_y,
                               float *out_y, uint8_t *out_kind) {
    if (!app->hit_mask || app->hit_w <= 0 || app->hit_h <= 0) {
        return false;
    }
    float step = 1.0f / (app->hit_scale > 0.01f ? app->hit_scale : 0.25f);
    if (step < 2.0f) step = 2.0f;
    bool prev_solid = is_standable_kind(hit_mask_sample(app, wx, start_y - step));
    for (float y = start_y; y <= max_y; y += step) {
        uint8_t cur = hit_mask_sample(app, wx, y);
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

static bool is_player_inside_wall(const pop_gui_app_t *app, float wx, float wy) {
    return hit_mask_sample(app, wx, wy - 24.0f) == POP_GUI_HIT_WALL ||
           hit_mask_sample(app, wx, wy - 34.0f) == POP_GUI_HIT_WALL ||
           hit_mask_sample(app, wx, wy - 52.0f) == POP_GUI_HIT_WALL;
}

static float nudge_player_out_of_wall(const pop_gui_app_t *app, float wx, float wy) {
    if (!is_player_inside_wall(app, wx, wy)) {
        return wx;
    }
    float left = app->scene.bounds.left + 24.0f;
    float right = app->scene.bounds.right - 24.0f;
    for (float dist = 16.0f; dist <= 160.0f; dist += 16.0f) {
        float rx = clampf_gui(wx + dist, left, right);
        if (!is_player_inside_wall(app, rx, wy)) return rx;
        float lx = clampf_gui(wx - dist, left, right);
        if (!is_player_inside_wall(app, lx, wy)) return lx;
    }
    return wx;
}

static void clamp_camera_to_scene(const pop_gui_app_t *app, pop_camera_t *cam) {
    const pop_rect_t *lim = &app->scene.camera_limits;
    float min_x = lim->left;
    float max_x = lim->right - cam->view_w;
    if (max_x < min_x) max_x = min_x;

    float min_y = fminf(lim->top, app->scene.bounds.top);
    float eff_bottom = lim->bottom;
    float max_ground_bottom = app->scene.bounds.bottom + 36.0f;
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

static void snap_camera_to_player(pop_gui_app_t *app) {
    if (!app->scene_loaded) return;
    pop_camera_t *cam = &app->engine.camera;
    cam->x = app->engine.player.x - cam->view_w * 0.5f;
    cam->y = app->engine.player.y - cam->view_h * 0.78f;
    clamp_camera_to_scene(app, cam);
    cam->prev_x = cam->x;
    cam->prev_y = cam->y;
}

static bool build_hit_mask_from_gaf(pop_gui_app_t *app,
                                    const pop_zip_t *bundle_zip,
                                    const char *asset_dir) {
    PopGafScene hit_gaf;
    memset(&hit_gaf, 0, sizeof(hit_gaf));
    cairo_surface_t *hit_atlas = NULL;
    bool owns_hit_atlas = false;
    bool parsed = false;

    pop_arena_t tmp;
    if (!pop_arena_init(&tmp, 2u * 1024u * 1024u)) {
        return false;
    }

    /* 1. Try bitmap_hits.gaf inside bundle.zip. */
    if (bundle_zip && bundle_zip->count > 0 && app->bundle_atlas) {
        const pop_zip_entry_t *ge = zip_find_gaf(bundle_zip, "bitmap_hits");
        if (!ge) {
            ge = zip_find_gaf(bundle_zip, "hits");
        }
        if (ge) {
            size_t glen = 0;
            uint8_t *gbytes = pop_zip_extract(bundle_zip, ge, &glen);
            if (gbytes) {
                parsed = parse_gaf_bytes(&tmp, gbytes, glen, &hit_gaf);
                free(gbytes);
                if (parsed) {
                    hit_atlas = app->bundle_atlas;
                }
            }
        }
    }

    /* 2. Fallback: standalone bitmap_hits.zip. */
    if (!parsed && asset_dir && asset_dir[0]) {
        char zip_path[POP_GUI_PATH_MAX + 32];
        snprintf(zip_path, sizeof(zip_path), "%s/bitmap_hits.zip", asset_dir);
        (void)pop_assets_ensure_path(app->assets_dir, zip_path);
        pop_zip_t szip;
        if (pop_zip_open(zip_path, &szip)) {
            const pop_zip_entry_t *pe = zip_find_atlas_png(&szip);
            const pop_zip_entry_t *ge = zip_find_any_gaf(&szip);
            if (pe && ge) {
                size_t plen = 0;
                size_t glen = 0;
                uint8_t *pbytes = pop_zip_extract(&szip, pe, &plen);
                uint8_t *gbytes = pop_zip_extract(&szip, ge, &glen);
                if (pbytes && gbytes) {
                    cairo_surface_t *surf = decode_png_to_cairo(pbytes, plen);
                    if (surf) {
                        if (parse_gaf_bytes(&tmp, gbytes, glen, &hit_gaf)) {
                            hit_atlas = surf;
                            owns_hit_atlas = true;
                            parsed = true;
                        } else {
                            cairo_surface_destroy(surf);
                        }
                    }
                }
                free(pbytes);
                free(gbytes);
            }
            pop_zip_close(&szip);
        }
    }

    if (!parsed || !hit_atlas) {
        pop_arena_destroy(&tmp);
        return false;
    }

    float bw = app->scene.bounds.right - app->scene.bounds.left;
    float bh = app->scene.bounds.bottom - app->scene.bounds.top;
    if (bw < 64.0f) bw = 2000.0f;
    if (bh < 64.0f) bh = 1000.0f;
    const float grid_scale = 0.25f;
    int gw = (int)ceilf(bw * grid_scale);
    int gh = (int)ceilf(bh * grid_scale);
    if (gw <= 0 || gh <= 0 || (size_t)gw * (size_t)gh > 4u * 1024u * 1024u) {
        if (owns_hit_atlas) cairo_surface_destroy(hit_atlas);
        pop_arena_destroy(&tmp);
        return false;
    }

    cairo_surface_t *off = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, gw, gh);
    if (cairo_surface_status(off) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(off);
        if (owns_hit_atlas) cairo_surface_destroy(hit_atlas);
        pop_arena_destroy(&tmp);
        return false;
    }

    cairo_t *hcr = cairo_create(off);
    cairo_set_operator(hcr, CAIRO_OPERATOR_CLEAR);
    cairo_paint(hcr);
    cairo_set_operator(hcr, CAIRO_OPERATOR_OVER);
    cairo_set_antialias(hcr, CAIRO_ANTIALIAS_NONE);

    for (size_t i = 0; i < hit_gaf.placement_count; i++) {
        const PopGafPlacement *p = &hit_gaf.placements[i];
        if (p->element_index < 0 || (size_t)p->element_index >= hit_gaf.element_count) {
            continue;
        }
        const PopGafAtlasElement *el = &hit_gaf.elements[p->element_index];
        if (el->w <= 0.0f || el->h <= 0.0f || p->alpha <= 0.001f) {
            continue;
        }
        double det = (double)p->a * (double)p->d - (double)p->b * (double)p->c;
        if (fabs(det) < 1e-6) {
            continue;
        }
        double inv = (el->scale > 0.0001f) ? (1.0 / (double)el->scale) : 1.0;

        cairo_save(hcr);
        cairo_scale(hcr, (double)grid_scale, (double)grid_scale);
        cairo_translate(hcr, -(double)app->scene.bounds.left, -(double)app->scene.bounds.top);
        cairo_matrix_t m;
        cairo_matrix_init(&m, p->a, p->b, p->c, p->d, p->tx, p->ty);
        cairo_transform(hcr, &m);
        cairo_translate(hcr, -(double)el->pivot_x * inv, -(double)el->pivot_y * inv);
        cairo_scale(hcr, inv, inv);
        if (el->is_rotated) {
            cairo_translate(hcr, 0.0, (double)el->w);
            cairo_rotate(hcr, -POP_GUI_PI * 0.5);
        }
        cairo_rectangle(hcr, 0.0, 0.0, (double)el->w, (double)el->h);
        cairo_clip(hcr);
        cairo_set_source_surface(hcr, hit_atlas, -(double)el->x, -(double)el->y);
        cairo_pattern_set_filter(cairo_get_source(hcr), CAIRO_FILTER_NEAREST);
        cairo_paint_with_alpha(hcr, (double)(p->alpha > 1.0f ? 1.0f : p->alpha));
        cairo_restore(hcr);
    }
    cairo_destroy(hcr);
    cairo_surface_flush(off);

    /* Build hit color palette from scene.hits + Poptropica standard defaults. */
    typedef struct {
        int r;
        int g;
        int b;
        uint8_t kind;
    } hit_color_entry_t;

    hit_color_entry_t palette[96];
    size_t pal_count = 0;
    app->scene_bounce_vy = -1000.0f;

    for (size_t i = 0; i < app->scene.hit_count && pal_count < 80; i++) {
        const pop_hit_t *H = &app->scene.hits[i];
        if (!H->has_color) {
            continue;
        }
        uint8_t kind = POP_GUI_HIT_EMPTY;
        if (pop_str_eq(H->type, "bounce") || pop_str_eq(H->type, "wireBounce") ||
            pop_str_eq(H->type, "platformRebound")) {
            kind = POP_GUI_HIT_BOUNCE;
            if (H->bounce_vy < -100.0f) {
                app->scene_bounce_vy = H->bounce_vy;
            }
        } else if (pop_str_eq(H->type, "water")) {
            kind = POP_GUI_HIT_WATER;
        } else if (pop_str_eq(H->type, "ceiling")) {
            kind = POP_GUI_HIT_CEILING;
        } else if (pop_str_eq(H->type, "climb")) {
            kind = POP_GUI_HIT_CLIMB;
        } else if (pop_str_eq(H->type, "wall")) {
            kind = POP_GUI_HIT_WALL;
        } else if (H->is_platform || pop_str_eq(H->type, "platform") ||
                   pop_str_eq(H->type, "movingPlatform") || pop_str_eq(H->type, "platformTop")) {
            kind = POP_GUI_HIT_PLATFORM;
        }
        if (kind == POP_GUI_HIT_EMPTY) {
            continue;
        }
        palette[pal_count].r = (int)((H->color >> 16) & 0xFFu);
        palette[pal_count].g = (int)((H->color >> 8) & 0xFFu);
        palette[pal_count].b = (int)(H->color & 0xFFu);
        palette[pal_count].kind = kind;
        pal_count++;
    }

    static const hit_color_entry_t k_default_hits[] = {
        { 0x00, 0xFF, 0x00, POP_GUI_HIT_PLATFORM },
        { 0x00, 0x66, 0x33, POP_GUI_HIT_PLATFORM },
        { 0x00, 0xFF, 0x66, POP_GUI_HIT_PLATFORM },
        { 0x33, 0x33, 0x33, POP_GUI_HIT_PLATFORM },
        { 0x99, 0x33, 0x00, POP_GUI_HIT_PLATFORM },
        { 0xC2, 0xD6, 0xD6, POP_GUI_HIT_PLATFORM },
        { 0xF4, 0xDF, 0xA3, POP_GUI_HIT_PLATFORM },
        { 0xFF, 0xFF, 0x00, POP_GUI_HIT_CLIMB    },
        { 0xFF, 0x66, 0x00, POP_GUI_HIT_WALL     }
    };
    for (size_t i = 0; i < sizeof(k_default_hits) / sizeof(k_default_hits[0]) && pal_count < 96; i++) {
        palette[pal_count++] = k_default_hits[i];
    }

    uint8_t *cells = (uint8_t *)calloc((size_t)gw * (size_t)gh, 1u);
    if (cells) {
        const uint8_t *base = cairo_image_surface_get_data(off);
        int stride = cairo_image_surface_get_stride(off);
        for (int y = 0; y < gh; y++) {
            const uint32_t *row = (const uint32_t *)(const void *)(base + (size_t)y * (size_t)stride);
            for (int x = 0; x < gw; x++) {
                uint32_t px = row[x];
                uint32_t a = (px >> 24) & 0xFFu;
                if (a < 100u) {
                    continue;
                }
                int r = (int)((((px >> 16) & 0xFFu) * 255u) / a);
                int g = (int)((((px >> 8) & 0xFFu) * 255u) / a);
                int b = (int)(((px & 0xFFu) * 255u) / a);
                for (size_t pi = 0; pi < pal_count; pi++) {
                    if (abs(r - palette[pi].r) <= 20 &&
                        abs(g - palette[pi].g) <= 20 &&
                        abs(b - palette[pi].b) <= 20) {
                        cells[(size_t)y * (size_t)gw + (size_t)x] = palette[pi].kind;
                        break;
                    }
                }
            }
        }
        app->hit_mask = cells;
        app->hit_w = gw;
        app->hit_h = gh;
        app->hit_scale = grid_scale;
    }

    cairo_surface_destroy(off);
    if (owns_hit_atlas) {
        cairo_surface_destroy(hit_atlas);
    }
    pop_arena_destroy(&tmp);
    return app->hit_mask != NULL;
}

static void snap_scene_entities_to_hit_mask(pop_gui_app_t *app) {
    if (!app->hit_mask || !app->scene_loaded) {
        return;
    }

    /* Snap player cleanly onto nearest real platform below spawn and free from walls. */
    float px = nudge_player_out_of_wall(app, app->engine.player.x, app->engine.player.y);
    float py = app->engine.player.y;
    float land_y = 0.0f;
    float max_snap_y = fminf(app->scene.bounds.bottom, py + 180.0f);
    bool grounded = false;

    if (is_standable_kind(hit_mask_sample(app, px, py - 32.0f))) {
        float step = 1.0f / (app->hit_scale > 0.01f ? app->hit_scale : 0.25f);
        if (step < 2.0f) step = 2.0f;
        for (float y = py - 32.0f; y >= fmaxf(app->scene.bounds.top, py - 128.0f); y -= step) {
            if (!is_standable_kind(hit_mask_sample(app, px, y))) {
                land_y = y + step;
                grounded = true;
                break;
            }
        }
    }
    if (!grounded && find_surface_below(app, px, py - 32.0f, max_snap_y, &land_y, NULL)) {
        grounded = true;
    }
    if (!grounded && find_surface_below(app, px, py - 32.0f, app->scene.bounds.bottom, &land_y, NULL)) {
        grounded = true;
    }

    if (grounded) {
        px = nudge_player_out_of_wall(app, px, land_y);
        app->engine.player.x = px;
        app->engine.player.prev_x = px;
        app->engine.player.y = land_y;
        app->engine.player.prev_y = land_y;
        app->engine.player.vy = 0.0f;
        app->engine.player.grounded = true;
        float base_floor = app->scene.bounds.bottom;
        if (app->scene.camera_limits.bottom > app->scene.bounds.top + 80.0f &&
            app->scene.camera_limits.bottom < base_floor) {
            base_floor = app->scene.camera_limits.bottom;
        }
        app->floor_y = (land_y > base_floor) ? land_y : base_floor;
    }

    /* Snap human NPCs onto real platforms (leave movieClip NPCs at their exact XML coords). */
    for (size_t i = 0; i < app->engine.npc_count && i < app->scene.npc_count; i++) {
        if (pop_str_eq(app->scene.npcs[i].variant, "movieclip")) {
            continue;
        }
        float nx = app->engine.npcs[i].body.x;
        float ny = app->engine.npcs[i].body.y;
        float nland = 0.0f;
        if (find_surface_below(app, nx, ny - 32.0f, fminf(app->scene.bounds.bottom, ny + 180.0f),
                               &nland, NULL)) {
            app->engine.npcs[i].body.y = nland;
            app->engine.npcs[i].body.prev_y = nland;
            app->engine.npcs[i].body.grounded = true;
        }
    }

    snap_camera_to_player(app);
}

static void start_amelia_intro(pop_gui_app_t *app);

static bool gui_load_scene(pop_gui_app_t *app, const char *island, const char *scene_name) {
    char bundle_path[POP_GUI_PATH_MAX];
    if (!pop_cli_resolve_bundle_path(app->assets_dir, island, scene_name,
                                     bundle_path, sizeof(bundle_path))) {
        fprintf(stderr, "error: cannot resolve scene %s/%s under %s\n",
                island, scene_name, app->assets_dir);
        return false;
    }

    unload_scene_assets(app);

    if (!pop_scene_load_bundle(&app->scene_arena, bundle_path, &app->scene)) {
        fprintf(stderr, "error: failed to parse %s\n", bundle_path);
        return false;
    }

    snprintf(app->island, sizeof(app->island), "%s", island);
    snprintf(app->scene_name, sizeof(app->scene_name), "%s", scene_name);
    app->scene_loaded = true;

    /* Parse full NPC looks and movieClip NPCs from the bundle XML if present. */
    size_t raw_xml_len = 0;
    uint8_t *raw_xml = read_whole_file(bundle_path, 4u * 1024u * 1024u, &raw_xml_len);
    if (raw_xml) {
        pop_arena_t tmp_arena;
        if (pop_arena_init(&tmp_arena, 2u * 1024u * 1024u)) {
            app->npc_look_count = pop_avatar_parse_npcs_xml(
                &tmp_arena, (const char *)raw_xml, raw_xml_len,
                app->npc_looks, POP_GUI_MAX_NPC_LOOKS);
            pop_arena_destroy(&tmp_arena);
        }
        load_movieclip_npcs_from_xml(app, (const char *)raw_xml, raw_xml_len);
        start_scene_music(app, (const char *)raw_xml, raw_xml_len);
        free(raw_xml);
    } else {
        stop_scene_music(app);
    }

    /* Clamp player spawn inside scene bounds (bounds.bottom is baseGround). */
    if (app->scene.bounds.bottom > app->scene.bounds.top + 80.0f &&
        app->scene.player_spawn_y > app->scene.bounds.bottom) {
        app->scene.player_spawn_y = app->scene.bounds.bottom;
    }

    /* Derive floor Y from spawn (or bounds bottom if spawn is unset). */
    app->floor_y = app->scene.player_spawn_y;
    if (app->floor_y <= app->scene.bounds.top + 40.0f) {
        app->floor_y = app->scene.bounds.bottom - 80.0f;
    }

    pop_engine_init(&app->engine, &app->scene, (float)POP_WIN_W, (float)POP_WIN_H);
    app->has_walk_target = false;
    app->pending_action = POP_ACT_NONE;
    app->dialog.active = false;
    close_award_popup(app);
    app->map_open = false;
    app->menu_open = false;

    /* Load bundle.zip, scene layers, and bitmap_hits.gaf collision grid. */
    char asset_dir[POP_GUI_PATH_MAX];
    if (derive_asset_dir_from_bundle(app->assets_dir, bundle_path, asset_dir, sizeof(asset_dir))) {
        char bzip_path[POP_GUI_PATH_MAX + 32];
        snprintf(bzip_path, sizeof(bzip_path), "%s/bundle.zip", asset_dir);
        (void)pop_assets_ensure_path(app->assets_dir, bzip_path);

        pop_zip_t bzip;
        bool has_bzip = pop_zip_open(bzip_path, &bzip);
        if (has_bzip) {
            const pop_zip_entry_t *pe = zip_find_atlas_png(&bzip);
            if (pe) {
                size_t plen = 0;
                uint8_t *pbytes = pop_zip_extract(&bzip, pe, &plen);
                if (pbytes) {
                    app->bundle_atlas = decode_png_to_cairo(pbytes, plen);
                    free(pbytes);
                }
            }
        }

        bool seen_fg = false;
        for (size_t i = 0; i < app->scene.layer_count; i++) {
            const pop_layer_t *sl = &app->scene.layers[i];
            if (sl->is_hit) {
                continue;
            }
            char stem[64];
            extract_layer_stem(sl->asset, stem, sizeof(stem));
            if (!stem[0] || is_hit_layer_stem(stem)) {
                continue;
            }
            if (ascii_ieq(stem, "foreground")) {
                seen_fg = true;
            }
            bool is_front = seen_fg || ascii_ieq(stem, "foreground");
            float rate = sl->rate;
            if (ascii_ieq(stem, "clouds") && fabsf(rate - 1.0f) < 0.001f) {
                rate = 0.55f;
            }
            load_layer_from_zip(app, has_bzip ? &bzip : NULL, asset_dir, stem, rate, is_front, true);
        }

        /* Load standard GAF layers present in bundle.zip if omitted in XML. */
        static const char *const k_default_layers[] = {
            "backdrop", "clouds", "background", "interactive",
            "interactive2", "interactive3", "foreground"
        };
        for (size_t i = 0; i < sizeof(k_default_layers) / sizeof(k_default_layers[0]); i++) {
            const char *stem = k_default_layers[i];
            bool is_front = ascii_ieq(stem, "foreground");
            float rate = ascii_ieq(stem, "clouds") ? 0.55f : 1.0f;
            load_layer_from_zip(app, has_bzip ? &bzip : NULL, asset_dir, stem, rate, is_front, !has_bzip);
        }

        load_scene_item_art(app, asset_dir);

        if (build_hit_mask_from_gaf(app, has_bzip ? &bzip : NULL, asset_dir)) {
            snap_scene_entities_to_hit_mask(app);
        } else {
            snap_camera_to_player(app);
        }

        if (has_bzip) {
            pop_zip_close(&bzip);
        }
    } else {
        load_scene_item_art(app, NULL);
    }

    if (app->window) {
        char title[256];
        snprintf(title, sizeof(title), "PoppyTroppy - %s/%s", app->island, app->scene_name);
        gtk_window_set_title(GTK_WINDOW(app->window), title);
    }

    if (ascii_ieq(island, "hub") && ascii_ieq(scene_name, "homeHub") &&
        !app->screenshot_mode && !event_has(app, "talk_amelia_done")) {
        start_amelia_intro(app);
    }

    return true;
}

static bool parse_scene_spec(const char *spec, char *island, size_t icap,
                             char *scene, size_t scap) {
    if (!spec || !spec[0]) {
        snprintf(island, icap, "hub");
        snprintf(scene, scap, "homeHub");
        return true;
    }
    const char *slash = strchr(spec, '/');
    if (slash && slash != spec && slash[1] != '\0') {
        size_t ilen = (size_t)(slash - spec);
        if (ilen >= icap) {
            ilen = icap - 1;
        }
        memcpy(island, spec, ilen);
        island[ilen] = '\0';
        snprintf(scene, scap, "%s", slash + 1);
        return true;
    }
    for (size_t i = 0; i < k_gui_island_count; i++) {
        if (ascii_ieq(spec, k_gui_islands[i].island)) {
            snprintf(island, icap, "%s", k_gui_islands[i].island);
            snprintf(scene, scap, "%s", k_gui_islands[i].entry_scene);
            return true;
        }
    }
    return false;
}

/* =========================================================================
 * Gameplay Helpers: NPC visibility, Dialogs, Items, Doors
 * ========================================================================= */

static bool npc_is_visible(const pop_gui_app_t *app, size_t idx) {
    const pop_npc_t *n = &app->scene.npcs[idx];
    /* Skip Flash runtime friend-list placeholder slots (npc_friend, npc_friend_bitmap). */
    if (n->id.len >= 10 && strncmp(n->id.data, "npc_friend", 10) == 0) {
        return false;
    }
    if (n->event.len == 0) {
        return true;
    }
    char ev[128];
    copy_pop_str(n->event, ev, sizeof(ev));
    if (ascii_ieq(ev, "default")) {
        return true;
    }
    return event_has(app, ev);
}

static bool item_is_collected(const pop_gui_app_t *app, size_t idx) {
    char id[64];
    char ev[96];
    copy_pop_str(app->scene.items[idx].id, id, sizeof(id));
    snprintf(ev, sizeof(ev), "gotItem_%s", id);
    return event_has(app, ev);
}

static bool is_npc_quest_marker_active(const pop_gui_app_t *app, const pop_npc_t *N) {
    if (!N || N->quest_marker.len == 0) {
        return false;
    }
    char buf[160];
    copy_pop_str(N->quest_marker, buf, sizeof(buf));

    char *show_ev = buf;
    char *hide_ev = NULL;
    char *c1 = strchr(buf, ',');
    if (c1) {
        *c1 = '\0';
        hide_ev = c1 + 1;
        char *c2 = strchr(hide_ev, ',');
        if (c2) {
            *c2 = '\0';
        }
    }

    while (*show_ev == ' ' || *show_ev == '\t') {
        show_ev++;
    }
    bool show_ok = (show_ev[0] == '\0' ||
                    ascii_ieq(show_ev, "start") ||
                    ascii_ieq(show_ev, "started") ||
                    event_has(app, show_ev));
    if (!show_ok) {
        return false;
    }

    if (hide_ev) {
        while (*hide_ev == ' ' || *hide_ev == '\t') {
            hide_ev++;
        }
        if (hide_ev[0] != '\0' && !ascii_ieq(hide_ev, "none") && event_has(app, hide_ev)) {
            return false;
        }
    }
    return true;
}

static double compute_dialog_duration(const char *text) {
    size_t len = text ? strlen(text) : 0u;
    double dur = 2.6 + (double)len * 0.036;
    if (dur < 2.8) dur = 2.8;
    if (dur > 7.5) dur = 7.5;
    return dur;
}

static void fire_dialog_trigger_event(pop_gui_app_t *app,
                                      pop_str_t trig_ev,
                                      pop_str_t trig_args) {
    char ev_name[128] = "";
    char raw_ev[128] = "";
    char raw_args[128] = "";
    copy_pop_str(trig_ev, raw_ev, sizeof(raw_ev));
    copy_pop_str(trig_args, raw_args, sizeof(raw_args));

    if (raw_ev[0] && !ascii_ieq(raw_ev, "triggerEvent")) {
        snprintf(ev_name, sizeof(ev_name), "%s", raw_ev);
    } else if (raw_args[0]) {
        snprintf(ev_name, sizeof(ev_name), "%s", raw_args);
    }
    char *comma = strchr(ev_name, ',');
    if (comma) {
        *comma = '\0';
    }
    char *s = ev_name;
    while (*s && isspace((unsigned char)*s)) s++;
    size_t slen = strlen(s);
    while (slen > 0 && isspace((unsigned char)s[slen - 1])) {
        s[--slen] = '\0';
    }
    if (s[0] && event_add(app, s)) {
        char msg[256];
        snprintf(msg, sizeof(msg), "Event: %s", s);
        show_toast(app, msg);
    }
}

static size_t find_npc_index_by_id(const pop_gui_app_t *app, const char *char_id) {
    if (!char_id || !char_id[0]) {
        return app->engine.npc_count;
    }
    for (size_t i = 0; i < app->engine.npc_count && i < app->scene.npc_count; i++) {
        char nid[64];
        copy_pop_str(app->scene.npcs[i].id, nid, sizeof(nid));
        if (ascii_ieq(nid, char_id)) {
            return i;
        }
    }
    size_t clen = strlen(char_id);
    for (size_t i = 0; i < app->engine.npc_count && i < app->scene.npc_count; i++) {
        char nid[64];
        copy_pop_str(app->scene.npcs[i].id, nid, sizeof(nid));
        if (strlen(nid) >= clen && ascii_istarts_with(nid, char_id)) {
            return i;
        }
    }
    return app->engine.npc_count;
}

static size_t find_dialog_by_trigger(const pop_gui_app_t *app,
                                     const char *character_id,
                                     const char *trigger_event) {
    if (!trigger_event || !trigger_event[0]) {
        return app->scene.dialog_count;
    }
    for (size_t i = 0; i < app->scene.dialog_count; i++) {
        const pop_dialog_entry_t *d = &app->scene.dialogs[i];
        if (d->triggered_by_event.len == 0) {
            continue;
        }
        char tev[128];
        copy_pop_str(d->triggered_by_event, tev, sizeof(tev));
        if (!ascii_ieq(tev, trigger_event)) {
            continue;
        }
        if (character_id && character_id[0]) {
            char cid[64];
            copy_pop_str(d->character_id, cid, sizeof(cid));
            if (!ascii_ieq(cid, character_id)) {
                continue;
            }
        }
        return i;
    }
    return app->scene.dialog_count;
}

static size_t find_linked_dialog_entry(const pop_gui_app_t *app,
                                       pop_str_t link_id,
                                       pop_str_t link_entity,
                                       const char *fallback_char) {
    if (link_id.len == 0) {
        return app->scene.dialog_count;
    }
    char want_id[128];
    char want_char[64];
    copy_pop_str(link_id, want_id, sizeof(want_id));
    if (link_entity.len > 0) {
        copy_pop_str(link_entity, want_char, sizeof(want_char));
    } else if (fallback_char && fallback_char[0]) {
        snprintf(want_char, sizeof(want_char), "%s", fallback_char);
    } else {
        want_char[0] = '\0';
    }

    size_t fallback_match = app->scene.dialog_count;
    for (size_t i = 0; i < app->scene.dialog_count; i++) {
        const pop_dialog_entry_t *d = &app->scene.dialogs[i];
        char did[128];
        copy_pop_str(d->id, did, sizeof(did));
        if (!ascii_ieq(did, want_id)) {
            continue;
        }
        char cid[64];
        copy_pop_str(d->character_id, cid, sizeof(cid));
        if (want_char[0] && ascii_ieq(cid, want_char)) {
            return i;
        }
        if (fallback_match >= app->scene.dialog_count) {
            fallback_match = i;
        }
    }
    return fallback_match;
}

static void enter_dialog_entry(pop_gui_app_t *app,
                               size_t entry_idx,
                               pop_str_t link_entity_override) {
    if (entry_idx >= app->scene.dialog_count) {
        return;
    }
    const pop_dialog_entry_t *d = &app->scene.dialogs[entry_idx];
    app->dialog.dialog_index = entry_idx;
    app->dialog.exchange_index = 0;
    app->dialog.showing_answer = false;
    app->dialog.showing_choices = false;
    app->dialog.choice_count = 0;
    app->dialog.text[0] = '\0';

    /* Resolve speaker when linkEntityId or entry character_id switches entities. */
    char target_speaker[64];
    target_speaker[0] = '\0';
    if (link_entity_override.len > 0) {
        copy_pop_str(link_entity_override, target_speaker, sizeof(target_speaker));
    } else if (d->character_id.len > 0) {
        copy_pop_str(d->character_id, target_speaker, sizeof(target_speaker));
    }

    bool speaker_is_player = ascii_ieq(target_speaker, "player");
    if (speaker_is_player) {
        snprintf(app->dialog.speaker, sizeof(app->dialog.speaker), "player");
    } else if (target_speaker[0]) {
        /* Keep amelia2 anchor for Amelia's intro chain (dialogs live under id="amelia"). */
        if (!(app->dialog.is_amelia_intro &&
              ascii_ieq(target_speaker, "amelia") &&
              ascii_ieq(app->dialog.speaker, "amelia2"))) {
            snprintf(app->dialog.speaker, sizeof(app->dialog.speaker), "%s", target_speaker);
        }
        size_t nidx = find_npc_index_by_id(app, app->dialog.speaker);
        if (nidx < app->engine.npc_count) {
            app->dialog.npc_index = nidx;
        }
    }

    if (d->is_conversation && d->exchange_count > 0) {
        size_t qcount = 0;
        for (size_t i = 0; i < d->exchange_count && qcount < POP_GUI_MAX_DIALOG_CHOICES; i++) {
            if (d->exchanges[i].question.len > 0) {
                app->dialog.choice_exchange_indices[qcount] = i;
                copy_pop_str(d->exchanges[i].question,
                             app->dialog.choice_labels[qcount],
                             sizeof(app->dialog.choice_labels[qcount]));
                qcount++;
            }
        }
        if (qcount >= 2) {
            app->dialog.showing_choices = true;
            app->dialog.choice_count = qcount;
            app->dialog.is_player = true;
            app->dialog.auto_timer = 0.0;
            return;
        }

        const pop_dialog_exchange_t *ex = &d->exchanges[0];
        if (ex->question.len > 0) {
            app->dialog.is_player = true;
            app->dialog.showing_answer = false;
            copy_pop_str(ex->question, app->dialog.text, sizeof(app->dialog.text));
            fire_dialog_trigger_event(app, ex->question_trigger_event,
                                      ex->question_trigger_args);
        } else {
            app->dialog.is_player = false;
            app->dialog.showing_answer = true;
            copy_pop_str(ex->answer, app->dialog.text, sizeof(app->dialog.text));
            fire_dialog_trigger_event(app, ex->answer_trigger_event,
                                      ex->answer_trigger_args);
        }
        app->dialog.auto_timer = compute_dialog_duration(app->dialog.text);
        return;
    }

    app->dialog.is_player = speaker_is_player;
    copy_pop_str(d->text, app->dialog.text, sizeof(app->dialog.text));
    fire_dialog_trigger_event(app, d->trigger_event, d->trigger_event_args);
    app->dialog.auto_timer = compute_dialog_duration(app->dialog.text);
}

static void select_dialog_choice(pop_gui_app_t *app, size_t choice_idx) {
    if (!app->dialog.active || !app->dialog.showing_choices ||
        choice_idx >= app->dialog.choice_count ||
        app->dialog.dialog_index >= app->scene.dialog_count) {
        return;
    }
    const pop_dialog_entry_t *d = &app->scene.dialogs[app->dialog.dialog_index];
    size_t ex_idx = app->dialog.choice_exchange_indices[choice_idx];
    if (ex_idx >= d->exchange_count) {
        return;
    }
    const pop_dialog_exchange_t *ex = &d->exchanges[ex_idx];
    app->dialog.showing_choices = false;
    app->dialog.exchange_index = ex_idx;
    app->dialog.showing_answer = false;
    app->dialog.is_player = true;
    copy_pop_str(ex->question, app->dialog.text, sizeof(app->dialog.text));
    fire_dialog_trigger_event(app, ex->question_trigger_event, ex->question_trigger_args);
    app->dialog.auto_timer = compute_dialog_duration(app->dialog.text);
}

static void start_amelia_intro(pop_gui_app_t *app) {
    size_t idx = find_dialog_by_trigger(app, "amelia", "talk_amelia");
    if (idx >= app->scene.dialog_count) {
        return;
    }
    memset(&app->dialog, 0, sizeof(app->dialog));
    app->dialog.active = true;
    app->dialog.is_amelia_intro = true;
    snprintf(app->dialog.speaker, sizeof(app->dialog.speaker), "amelia2");
    app->dialog.npc_index = find_npc_index_by_id(app, "amelia2");

    pop_str_t empty_entity = { NULL, 0 };
    enter_dialog_entry(app, idx, empty_entity);
}

static void start_npc_dialog(pop_gui_app_t *app, size_t npc_idx) {
    if (npc_idx >= app->scene.npc_count) {
        return;
    }
    char nid[64];
    copy_pop_str(app->scene.npcs[npc_idx].id, nid, sizeof(nid));

    /*
     * Exact Poptropica DialogSystem selection rules:
     * 1. Last entry for nid whose event matches an active event (or "default" if none active).
     * 2. First entry for nid with no event, no id, and no triggeredByEvent.
     * 3. First entry for nid with no event and no triggeredByEvent.
     * triggeredByEvent entries are never chosen as generic clickable dialogs.
     */
    size_t best_event = app->scene.dialog_count;
    size_t best_default_ev = app->scene.dialog_count;
    size_t best_default = app->scene.dialog_count;
    size_t first_any = app->scene.dialog_count;

    for (size_t i = 0; i < app->scene.dialog_count; i++) {
        const pop_dialog_entry_t *d = &app->scene.dialogs[i];
        char cid[64];
        copy_pop_str(d->character_id, cid, sizeof(cid));
        if (!ascii_ieq(cid, nid)) {
            continue;
        }
        if (d->triggered_by_event.len > 0) {
            continue;
        }
        if (d->event.len > 0) {
            char ev[128];
            copy_pop_str(d->event, ev, sizeof(ev));
            if (ascii_ieq(ev, "default")) {
                best_default_ev = i;
            } else if (event_has(app, ev)) {
                best_event = i;
            }
        } else {
            if (first_any >= app->scene.dialog_count) {
                first_any = i;
            }
            if (d->id.len == 0 && best_default >= app->scene.dialog_count) {
                best_default = i;
            }
        }
    }

    size_t chosen = app->scene.dialog_count;
    if (best_event < app->scene.dialog_count) {
        chosen = best_event;
    } else if (best_default_ev < app->scene.dialog_count) {
        chosen = best_default_ev;
    } else if (best_default < app->scene.dialog_count) {
        chosen = best_default;
    } else if (first_any < app->scene.dialog_count) {
        chosen = first_any;
    }

    memset(&app->dialog, 0, sizeof(app->dialog));
    app->dialog.active = true;
    app->dialog.npc_index = npc_idx;
    snprintf(app->dialog.speaker, sizeof(app->dialog.speaker), "%s", nid[0] ? nid : "NPC");

    if (chosen >= app->scene.dialog_count) {
        snprintf(app->dialog.text, sizeof(app->dialog.text), "Welcome to %s!", app->scene_name);
        app->dialog.dialog_index = app->scene.dialog_count;
        app->dialog.is_player = false;
        app->dialog.auto_timer = compute_dialog_duration(app->dialog.text);
        return;
    }

    pop_str_t empty_entity = { NULL, 0 };
    enter_dialog_entry(app, chosen, empty_entity);
}

static void finish_dialog(pop_gui_app_t *app) {
    bool was_amelia_intro = app->dialog.is_amelia_intro;
    char finished_speaker[64];
    snprintf(finished_speaker, sizeof(finished_speaker), "%s", app->dialog.speaker);
    app->dialog.active = false;
    app->dialog.is_amelia_intro = false;
    app->dialog.showing_choices = false;
    app->dialog.auto_timer = 0.0;

    if (was_amelia_intro ||
        (ascii_ieq(app->island, "hub") && ascii_ieq(app->scene_name, "homeHub") &&
         (ascii_ieq(finished_speaker, "amelia2") || ascii_ieq(finished_speaker, "amelia")) &&
         !event_has(app, "talk_amelia_done"))) {
        event_add(app, "talk_amelia");
        event_add(app, "talk_amelia_done");
        if (!event_has(app, "gotItem_3767")) {
            event_add(app, "gotItem_3767");
            open_award_popup(app, "3767", "Adventurer Outfit");
        }
    }
}

static void advance_dialog(pop_gui_app_t *app) {
    if (!app->dialog.active || app->dialog.showing_choices) {
        return;
    }
    if (app->dialog.dialog_index >= app->scene.dialog_count) {
        finish_dialog(app);
        return;
    }
    const pop_dialog_entry_t *d = &app->scene.dialogs[app->dialog.dialog_index];
    char cur_char[64];
    if (d->character_id.len > 0) {
        copy_pop_str(d->character_id, cur_char, sizeof(cur_char));
    } else {
        snprintf(cur_char, sizeof(cur_char), "%s", app->dialog.speaker);
    }

    if (d->is_conversation && d->exchange_count > 0 &&
        app->dialog.exchange_index < d->exchange_count) {
        const pop_dialog_exchange_t *ex = &d->exchanges[app->dialog.exchange_index];
        if (!app->dialog.showing_answer && ex->answer.len > 0) {
            app->dialog.showing_answer = true;
            app->dialog.is_player = false;
            copy_pop_str(ex->answer, app->dialog.text, sizeof(app->dialog.text));
            fire_dialog_trigger_event(app, ex->answer_trigger_event,
                                      ex->answer_trigger_args);
            app->dialog.auto_timer = compute_dialog_duration(app->dialog.text);
            return;
        }
        if (app->dialog.chain_steps < 24) {
            pop_str_t lnk = app->dialog.showing_answer ? ex->answer_link : ex->question_link;
            pop_str_t lent = app->dialog.showing_answer ? ex->answer_link_entity
                                                        : ex->question_link_entity;
            size_t next_idx = find_linked_dialog_entry(app, lnk, lent, cur_char);
            if (next_idx < app->scene.dialog_count && next_idx != app->dialog.dialog_index) {
                app->dialog.chain_steps++;
                enter_dialog_entry(app, next_idx, lent);
                return;
            }
        }
        finish_dialog(app);
        return;
    }

    if (app->dialog.chain_steps < 24 && d->link.len > 0) {
        size_t next_idx = find_linked_dialog_entry(app, d->link, d->link_entity_id, cur_char);
        if (next_idx < app->scene.dialog_count && next_idx != app->dialog.dialog_index) {
            app->dialog.chain_steps++;
            enter_dialog_entry(app, next_idx, d->link_entity_id);
            return;
        }
    }
    finish_dialog(app);
}

static void trigger_door(pop_gui_app_t *app, size_t door_idx) {
    if (door_idx >= app->scene.door_count) {
        return;
    }
    const pop_door_t *d = &app->scene.doors[door_idx];
    char id[64];
    char raw[192];
    copy_pop_str(d->id, id, sizeof(id));
    copy_pop_str(d->target_scene, raw, sizeof(raw));

    /* Special-case Baron airship door and blimp/map exits. */
    if (ascii_ieq(id, "doorBaron")) {
        gui_load_scene(app, "hub", "baronDeck");
        return;
    }
    if (ascii_istarts_with(id, "exitToMap") || ascii_ieq(id, "blimp") ||
        ascii_ieq(id, "doorMap")) {
        app->map_open = true;
        return;
    }

    pop_door_target_t tgt;
    if (pop_cli_parse_door_target(raw, &tgt) && tgt.valid) {
        if (tgt.is_map) {
            app->map_open = true;
            return;
        }
        if (!tgt.is_dest_placeholder) {
            if (!gui_load_scene(app, tgt.island, tgt.scene)) {
                char msg[256];
                snprintf(msg, sizeof(msg), "Cannot open %s/%s", tgt.island, tgt.scene);
                show_toast(app, msg);
            }
            return;
        }
    }
    app->map_open = true;
}

static void pickup_item(pop_gui_app_t *app, size_t item_idx) {
    if (item_idx >= app->scene.item_count) {
        return;
    }
    char id[64];
    char ev[96];
    char msg[128];
    copy_pop_str(app->scene.items[item_idx].id, id, sizeof(id));
    snprintf(ev, sizeof(ev), "gotItem_%s", id);
    if (event_add(app, ev)) {
        snprintf(msg, sizeof(msg), "Picked up %s", id);
        show_toast(app, msg);
    }
}

/* =========================================================================
 * Cairo Rendering: GAF layers, Avatars (pop_avatar.c), World & HUD
 * ========================================================================= */

static void set_rgb24(cairo_t *cr, uint32_t rgb, double alpha) {
    double r = (double)((rgb >> 16) & 0xFFu) / 255.0;
    double g = (double)((rgb >> 8) & 0xFFu) / 255.0;
    double b = (double)(rgb & 0xFFu) / 255.0;
    cairo_set_source_rgba(cr, r, g, b, alpha);
}

static void draw_rounded_rect(cairo_t *cr, double x, double y, double w, double h, double r) {
    if (r > w * 0.5) r = w * 0.5;
    if (r > h * 0.5) r = h * 0.5;
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -POP_GUI_PI * 0.5, 0.0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0.0, POP_GUI_PI * 0.5);
    cairo_arc(cr, x + r, y + h - r, r, POP_GUI_PI * 0.5, POP_GUI_PI);
    cairo_arc(cr, x + r, y + r, r, POP_GUI_PI, POP_GUI_PI * 1.5);
    cairo_close_path(cr);
}

static void draw_gaf_layer(cairo_t *cr, const pop_gui_app_t *app,
                           const pop_gui_layer_t *L, float cam_x, float cam_y) {
    if (!L->loaded || !L->atlas) {
        return;
    }
    float eff_cam_x = app->scene.bounds.left + (cam_x - app->scene.bounds.left) * L->rate;
    float eff_cam_y = app->scene.bounds.top + (cam_y - app->scene.bounds.top) * L->rate;

    float scene_w = app->scene.bounds.right - app->scene.bounds.left;
    if (scene_w < 1600.0f) {
        scene_w = 1600.0f;
    }
    float cloud_span = scene_w + 500.0f;

    const PopGafScene *S = &L->gaf;
    static PopGafPlacement anim_buf[1024];
    const PopGafPlacement *plist = S->placements;
    size_t pcount = S->placement_count;
    if (S->frame_count > 1) {
        pcount = pop_gaf_sample_frame(S, app->sim_elapsed, anim_buf, 1024);
        plist = anim_buf;
    }
    for (size_t i = 0; i < pcount; i++) {
        const PopGafPlacement *p = &plist[i];
        if (p->element_index < 0 || (size_t)p->element_index >= S->element_count) {
            continue;
        }
        const PopGafAtlasElement *el = &S->elements[p->element_index];
        if (el->w <= 0.0f || el->h <= 0.0f) {
            continue;
        }
        double alpha = (double)p->alpha;
        if (alpha <= 0.001) {
            continue;
        }
        if (alpha > 1.0) {
            alpha = 1.0;
        }

        double det = (double)p->a * (double)p->d - (double)p->b * (double)p->c;
        if (fabs(det) < 1e-6) {
            continue;
        }

        double inv = (el->scale > 0.0001f) ? (1.0 / (double)el->scale) : 1.0;
        float tx = p->tx;
        float ty = p->ty;
        float phase = (float)(p->object_id & 0xFFu) * 0.73f + (float)i * 0.41f;

        if (L->is_clouds) {
            float sprite_w = (float)((el->is_rotated ? el->h : el->w) * inv) * fabsf(p->a);
            if (sprite_w < 900.0f) {
                float speed = 10.0f + (float)(i % 3u) * 4.5f;
                float rel = (tx - (app->scene.bounds.left - 250.0f)) +
                            (float)app->sim_elapsed * speed;
                float wrapped = fmodf(rel, cloud_span);
                if (wrapped < 0.0f) {
                    wrapped += cloud_span;
                }
                tx = (app->scene.bounds.left - 250.0f) + wrapped;
            }
            ty += sinf((float)app->sim_elapsed * 0.72f + phase) * 3.5f;
        }

        cairo_save(cr);
        cairo_matrix_t m;
        cairo_matrix_init(&m,
                          (double)p->a, (double)p->b,
                          (double)p->c, (double)p->d,
                          (double)(tx - eff_cam_x), (double)(ty - eff_cam_y));
        cairo_transform(cr, &m);

        cairo_translate(cr, -(double)el->pivot_x * inv, -(double)el->pivot_y * inv);
        cairo_scale(cr, inv, inv);
        if (el->is_rotated) {
            cairo_translate(cr, 0.0, (double)el->w);
            cairo_rotate(cr, -POP_GUI_PI * 0.5);
        }

        cairo_rectangle(cr, 0.0, 0.0, (double)el->w, (double)el->h);
        cairo_clip(cr);
        cairo_set_source_surface(cr, L->atlas, -(double)el->x, -(double)el->y);
        cairo_paint_with_alpha(cr, alpha);
        cairo_restore(cr);
    }
}

static const pop_movieclip_npc_t *find_movieclip_npc(const pop_gui_app_t *app, size_t npc_idx) {
    if (npc_idx >= app->scene.npc_count) {
        return NULL;
    }
    const pop_npc_t *n = &app->scene.npcs[npc_idx];
    if (!pop_str_eq(n->variant, "movieclip")) {
        return NULL;
    }
    char nid[64];
    char nev[128];
    copy_pop_str(n->id, nid, sizeof(nid));
    copy_pop_str(n->event, nev, sizeof(nev));

    const pop_movieclip_npc_t *fallback = NULL;
    for (size_t i = 0; i < app->mc_npc_count; i++) {
        const pop_movieclip_npc_t *mc = &app->mc_npcs[i];
        if (!mc->loaded || !ascii_ieq(mc->id, nid)) {
            continue;
        }
        if (ascii_ieq(mc->event, nev)) {
            return mc;
        }
        if (!fallback) {
            fallback = mc;
        }
    }
    return fallback;
}

static void draw_movieclip_npc(cairo_t *cr, const pop_movieclip_npc_t *mc,
                               float screen_x, float screen_y, bool facing_left) {
    if (!mc || !mc->loaded || !mc->atlas) {
        return;
    }
    /* Ground shadow ellipse beneath movieClip NPC. */
    cairo_save(cr);
    cairo_translate(cr, (double)screen_x, (double)screen_y + 2.0);
    cairo_scale(cr, 1.0, 0.25);
    cairo_arc(cr, 0.0, 0.0, 20.0, 0.0, 2.0 * POP_GUI_PI);
    cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.24);
    cairo_fill(cr);
    cairo_restore(cr);

    const PopGafScene *S = &mc->gaf;
    /* Align feet/bottom to screen_y and flip around the visual horizontal center. */
    double align_x = (S->root_rect_w > 0.0f)
                         ? (double)(S->root_rect_x + S->root_rect_w * 0.5f)
                         : 0.0;
    double align_y = (S->root_rect_h > 0.0f)
                         ? (double)(S->root_rect_y + S->root_rect_h)
                         : 0.0;
    for (size_t i = 0; i < S->placement_count; i++) {
        const PopGafPlacement *p = &S->placements[i];
        if (p->element_index < 0 || (size_t)p->element_index >= S->element_count) {
            continue;
        }
        const PopGafAtlasElement *el = &S->elements[p->element_index];
        if (el->w <= 0.0f || el->h <= 0.0f) {
            continue;
        }
        double alpha = (double)p->alpha;
        if (alpha <= 0.001) {
            continue;
        }
        if (alpha > 1.0) {
            alpha = 1.0;
        }
        double det = (double)p->a * (double)p->d - (double)p->b * (double)p->c;
        if (fabs(det) < 1e-6) {
            continue;
        }

        double inv = (el->scale > 0.0001f) ? (1.0 / (double)el->scale) : 1.0;

        cairo_save(cr);
        cairo_translate(cr, (double)screen_x, (double)screen_y);
        if (facing_left) {
            cairo_scale(cr, -1.0, 1.0);
        }
        cairo_translate(cr, -align_x, -align_y);
        cairo_matrix_t m;
        cairo_matrix_init(&m,
                          (double)p->a, (double)p->b,
                          (double)p->c, (double)p->d,
                          (double)p->tx, (double)p->ty);
        cairo_transform(cr, &m);

        cairo_translate(cr, -(double)el->pivot_x * inv, -(double)el->pivot_y * inv);
        cairo_scale(cr, inv, inv);
        if (el->is_rotated) {
            cairo_translate(cr, 0.0, (double)el->w);
            cairo_rotate(cr, -POP_GUI_PI * 0.5);
        }

        cairo_rectangle(cr, 0.0, 0.0, (double)el->w, (double)el->h);
        cairo_clip(cr);
        cairo_set_source_surface(cr, mc->atlas, -(double)el->x, -(double)el->y);
        cairo_paint_with_alpha(cr, alpha);
        cairo_restore(cr);
    }
}

static void draw_avatar(cairo_t *cr, pop_gui_app_t *app,
                        float screen_x, float screen_y, bool facing_left,
                        PopAnimId anim_id, float anim_time,
                        float spin_deg, const PopAvatarLook *look) {
    if (!look) {
        return;
    }

    PopAnimPose pose;
    pop_anim_sample(&app->rig, &app->anims, anim_id, anim_time, &pose);

    PopAvatarDrawCmd cmds[POP_AVATAR_MAX_CMDS];
    size_t ncmds = pop_avatar_emit_draw_order(&app->rig, &pose, look, cmds, POP_AVATAR_MAX_CMDS);

    double scale = (double)(app->rig.scale > 0.01f ? app->rig.scale : 0.36f);
    double ox = (double)screen_x;
    double oy = (double)screen_y - (double)app->rig.edge_bottom * scale;
    double flip_x = facing_left ? 1.0 : -1.0;

    bool do_spin = (fabsf(spin_deg) > 0.01f);
    float spin_rad = spin_deg * (float)(POP_GUI_PI / 180.0);
    float cos_r = do_spin ? cosf(spin_rad) : 1.0f;
    float sin_r = do_spin ? sinf(spin_rad) : 0.0f;

    /* Ground shadow ellipse. */
    if (!do_spin) {
        cairo_save(cr);
        cairo_translate(cr, (double)screen_x, (double)screen_y + 2.0 * scale);
        cairo_scale(cr, 1.0, 0.25);
        cairo_arc(cr, 0.0, 0.0, 48.0 * scale, 0.0, 2.0 * POP_GUI_PI);
        cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.24);
        cairo_fill(cr);
        cairo_restore(cr);
    }

    for (size_t i = 0; i < ncmds; i++) {
        const PopAvatarDrawCmd *c = &cmds[i];
        if (c->kind == POP_DRAW_LIMB) {
            float x0 = c->x0, y0 = c->y0;
            float cx = c->cx, cy = c->cy;
            float x1 = c->x1, y1 = c->y1;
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
            double cp1x = (double)x0 + (2.0 / 3.0) * (double)(cx - x0);
            double cp1y = (double)y0 + (2.0 / 3.0) * (double)(cy - y0);
            double cp2x = (double)x1 + (2.0 / 3.0) * (double)(cx - x1);
            double cp2y = (double)y1 + (2.0 / 3.0) * (double)(cy - y1);

            cairo_save(cr);
            cairo_translate(cr, ox, oy);
            cairo_scale(cr, flip_x * scale, scale);
            cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
            cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

            cairo_move_to(cr, (double)x0, (double)y0);
            cairo_curve_to(cr, cp1x, cp1y, cp2x, cp2y, (double)x1, (double)y1);
            set_rgb24(cr, c->outline_rgb, 1.0);
            cairo_set_line_width(cr, (double)c->line_width + 4.5);
            cairo_stroke_preserve(cr);

            set_rgb24(cr, c->tint_rgb, 1.0);
            cairo_set_line_width(cr, (double)c->line_width);
            cairo_stroke(cr);
            cairo_restore(cr);
            continue;
        }

        const char *folder = pop_avatar_slot_folder(c->slot);
        if (!folder || !folder[0] || !c->part_name[0]) {
            continue;
        }

        const pop_part_entry_t *part = part_cache_get(app, folder, c->part_name);
        if (!part) {
            if (c->slot == POP_SLOT_MOUTH && strcmp(c->part_name, "1") != 0) {
                part = part_cache_get(app, "mouth", "1");
            } else if (c->slot == POP_SLOT_EYES && strcmp(c->part_name, "eyes") != 0) {
                part = part_cache_get(app, "eyes", "eyes");
            }
            if (!part) {
                continue;
            }
        }

        cairo_surface_t *img = part_cache_get_tinted(app, part, c->tint_mode, c->tint_rgb);
        if (!img) {
            continue;
        }

        float draw_jx = c->x;
        float draw_jy = c->y;
        float draw_rot = c->rot_deg;
        if (do_spin) {
            float rjx = draw_jx * cos_r - draw_jy * sin_r;
            float rjy = draw_jx * sin_r + draw_jy * cos_r;
            draw_jx = rjx;
            draw_jy = rjy;
            draw_rot += spin_deg;
        }

        const PopGafScene *S = &part->gaf;
        for (size_t pi = 0; pi < S->placement_count; pi++) {
            const PopGafPlacement *p = &S->placements[pi];
            if (p->element_index < 0 || (size_t)p->element_index >= S->element_count) {
                continue;
            }
            const PopGafAtlasElement *el = &S->elements[p->element_index];
            if (el->w <= 0.0f || el->h <= 0.0f) {
                continue;
            }
            double alpha = (double)p->alpha;
            if (alpha <= 0.001) {
                continue;
            }
            if (alpha > 1.0) {
                alpha = 1.0;
            }
            double det = (double)p->a * (double)p->d - (double)p->b * (double)p->c;
            if (fabs(det) < 1e-6) {
                continue;
            }
            double inv = (el->scale > 0.0001f) ? (1.0 / (double)el->scale) : 1.0;

            cairo_save(cr);
            cairo_translate(cr, ox, oy);
            cairo_scale(cr, flip_x * scale, scale);
            cairo_translate(cr, (double)draw_jx, (double)draw_jy);
            if (draw_rot != 0.0f) {
                cairo_rotate(cr, (double)draw_rot * POP_GUI_PI / 180.0);
            }
            cairo_matrix_t m;
            cairo_matrix_init(&m,
                              (double)p->a, (double)p->b,
                              (double)p->c, (double)p->d,
                              (double)p->tx, (double)p->ty);
            cairo_transform(cr, &m);

            cairo_translate(cr, -(double)el->pivot_x * inv, -(double)el->pivot_y * inv);
            cairo_scale(cr, inv, inv);
            if (el->is_rotated) {
                cairo_translate(cr, 0.0, (double)el->w);
                cairo_rotate(cr, -POP_GUI_PI * 0.5);
            }
            cairo_rectangle(cr, 0.0, 0.0, (double)el->w, (double)el->h);
            cairo_clip(cr);
            cairo_set_source_surface(cr, img, -(double)el->x, -(double)el->y);
            cairo_paint_with_alpha(cr, alpha);
            cairo_restore(cr);
        }
    }
}

static const PopAvatarLook *find_npc_look(const pop_gui_app_t *app, size_t idx,
                                          PopAvatarLook *fallback) {
    char nid[64];
    copy_pop_str(app->scene.npcs[idx].id, nid, sizeof(nid));
    for (size_t i = 0; i < app->npc_look_count; i++) {
        if (ascii_ieq(app->npc_looks[i].id, nid)) {
            return &app->npc_looks[i];
        }
    }
    pop_avatar_look_init_defaults(fallback);
    if (app->scene.npcs[idx].skin_color != 0) {
        fallback->skin_color = app->scene.npcs[idx].skin_color;
    }
    if (app->scene.npcs[idx].hair_color != 0) {
        fallback->hair_color = app->scene.npcs[idx].hair_color;
    }
    snprintf(fallback->parts[POP_SLOT_SHIRT], sizeof(fallback->parts[POP_SLOT_SHIRT]),
             "%s", nid[0] ? nid : "npc");
    return fallback;
}

static void draw_comic_balloon_path(cairo_t *cr,
                                    double bx, double by, double bw, double bh, double r,
                                    double tail_base_x, double tail_tip_x, double tail_tip_y) {
    if (r > bw * 0.45) r = bw * 0.45;
    if (r > bh * 0.45) r = bh * 0.45;
    double half_tail = 10.0;
    double min_tb = bx + r + half_tail + 4.0;
    double max_tb = bx + bw - r - half_tail - 4.0;
    if (max_tb < min_tb) {
        min_tb = max_tb = bx + bw * 0.5;
    }
    if (tail_base_x < min_tb) tail_base_x = min_tb;
    if (tail_base_x > max_tb) tail_base_x = max_tb;

    cairo_new_sub_path(cr);
    /* Top-right corner -> bottom-right corner */
    cairo_arc(cr, bx + bw - r, by + r, r, -POP_GUI_PI * 0.5, 0.0);
    cairo_arc(cr, bx + bw - r, by + bh - r, r, 0.0, POP_GUI_PI * 0.5);
    /* Bottom edge with continuous triangular speech pointer tail */
    cairo_line_to(cr, tail_base_x + half_tail, by + bh);
    cairo_line_to(cr, tail_tip_x, tail_tip_y);
    cairo_line_to(cr, tail_base_x - half_tail, by + bh);
    /* Bottom-left corner -> top-left corner */
    cairo_arc(cr, bx + r, by + bh - r, r, POP_GUI_PI * 0.5, POP_GUI_PI);
    cairo_arc(cr, bx + r, by + r, r, POP_GUI_PI, POP_GUI_PI * 1.5);
    cairo_close_path(cr);
}

static size_t wrap_comic_text(const char *src, char lines[][80], size_t max_lines,
                              size_t max_chars) {
    if (!src || !src[0] || max_lines == 0) {
        return 0;
    }
    if (max_chars >= 79) {
        max_chars = 78;
    }
    size_t count = 0;
    const char *p = src;
    while (*p && count < max_lines) {
        while (*p == ' ') p++;
        if (!*p) break;

        size_t take = 0;
        size_t last_space = 0;
        while (p[take] && p[take] != '\n' && take < max_chars) {
            if (p[take] == ' ') {
                last_space = take;
            }
            take++;
        }
        if (p[take] != '\0' && p[take] != '\n' && last_space > 8) {
            take = last_space;
        }
        if (take == 0) {
            break;
        }
        memcpy(lines[count], p, take);
        lines[count][take] = '\0';
        count++;
        p += take;
        if (*p == '\n') {
            p++;
        }
        while (*p == ' ') {
            p++;
        }
    }
    return count;
}

static void get_dialog_speaker_anchor(const pop_gui_app_t *app, float cam_x, float cam_y,
                                      double *out_x, double *out_y) {
    double ax = (double)POP_WIN_W * 0.5;
    double ay = (double)POP_WIN_H * 0.48;
    if (app->dialog.is_player) {
        ax = (double)(app->engine.player.x - cam_x);
        ay = (double)(app->engine.player.y - cam_y) - 108.0;
    } else if (app->dialog.npc_index < app->engine.npc_count) {
        ax = (double)(app->engine.npcs[app->dialog.npc_index].body.x - cam_x);
        ay = (double)(app->engine.npcs[app->dialog.npc_index].body.y - cam_y) - 108.0;
    }
    *out_x = ax;
    *out_y = ay;
}

static void draw_word_balloon(cairo_t *cr, pop_gui_app_t *app,
                              float cam_x, float cam_y) {
    if (!app->dialog.active) {
        return;
    }

    double anchor_x = 0.0;
    double anchor_y = 0.0;
    get_dialog_speaker_anchor(app, cam_x, cam_y, &anchor_x, &anchor_y);

    if (app->dialog.showing_choices && app->dialog.choice_count > 0) {
        cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
        cairo_set_font_size(cr, 13.5);

        double max_btn_w = 240.0;
        double btn_heights[POP_GUI_MAX_DIALOG_CHOICES];
        char btn_lines[POP_GUI_MAX_DIALOG_CHOICES][2][80];
        size_t btn_line_counts[POP_GUI_MAX_DIALOG_CHOICES];

        for (size_t i = 0; i < app->dialog.choice_count; i++) {
            btn_line_counts[i] = wrap_comic_text(app->dialog.choice_labels[i],
                                                 btn_lines[i], 2, 42);
            if (btn_line_counts[i] == 0) {
                snprintf(btn_lines[i][0], sizeof(btn_lines[i][0]), "...");
                btn_line_counts[i] = 1;
            }
            for (size_t li = 0; li < btn_line_counts[i]; li++) {
                cairo_text_extents_t ext;
                cairo_text_extents(cr, btn_lines[i][li], &ext);
                double need = ext.width + 32.0;
                if (need > max_btn_w) {
                    max_btn_w = need;
                }
            }
            btn_heights[i] = (btn_line_counts[i] > 1) ? 46.0 : 34.0;
        }
        if (max_btn_w > 410.0) {
            max_btn_w = 410.0;
        }

        double pad_x = 14.0;
        double pad_y = 12.0;
        double gap = 8.0;
        double total_btn_h = 0.0;
        for (size_t i = 0; i < app->dialog.choice_count; i++) {
            total_btn_h += btn_heights[i];
            if (i + 1 < app->dialog.choice_count) {
                total_btn_h += gap;
            }
        }

        double bw = max_btn_w + pad_x * 2.0;
        double bh = total_btn_h + pad_y * 2.0;
        double bx = anchor_x - bw * 0.5;
        double by = anchor_y - bh - 18.0;
        double min_by = (app->toast_timer > 0.0 && app->toast[0]) ? 48.0 : 24.0;
        if (bx < 20.0) bx = 20.0;
        if (bx + bw > (double)POP_WIN_W - 20.0) bx = (double)POP_WIN_W - 20.0 - bw;
        if (by < min_by) by = min_by;
        if (by + bh > (double)POP_WIN_H - 44.0) by = (double)POP_WIN_H - 44.0 - bh;

        double tail_tip_x = anchor_x;
        if (tail_tip_x < bx + 18.0) tail_tip_x = bx + 18.0;
        if (tail_tip_x > bx + bw - 18.0) tail_tip_x = bx + bw - 18.0;
        double tail_tip_y = by + bh + 15.0;

        /* Drop shadow */
        draw_comic_balloon_path(cr, bx + 3.0, by + 4.0, bw, bh, 18.0,
                                anchor_x + 3.0, tail_tip_x + 3.0, tail_tip_y + 4.0);
        set_rgb24(cr, 0x13294B, 0.24);
        cairo_fill(cr);

        /* Player choice comic balloon (#F0F8FF fill, #13294B 3px outline) */
        draw_comic_balloon_path(cr, bx, by, bw, bh, 18.0,
                                anchor_x, tail_tip_x, tail_tip_y);
        set_rgb24(cr, 0xF0F8FF, 1.0);
        cairo_fill_preserve(cr);
        set_rgb24(cr, 0x13294B, 1.0);
        cairo_set_line_width(cr, 3.0);
        cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
        cairo_stroke(cr);

        double cur_y = by + pad_y;
        for (size_t i = 0; i < app->dialog.choice_count; i++) {
            double rx = bx + pad_x;
            double ry = cur_y;
            double rw = max_btn_w;
            double rh = btn_heights[i];
            app->dialog.choice_rects[i].x = rx;
            app->dialog.choice_rects[i].y = ry;
            app->dialog.choice_rects[i].w = rw;
            app->dialog.choice_rects[i].h = rh;

            bool hovered = (app->mouse_x >= rx && app->mouse_x <= rx + rw &&
                            app->mouse_y >= ry && app->mouse_y <= ry + rh);

            draw_rounded_rect(cr, rx, ry, rw, rh, 14.0);
            if (hovered) {
                set_rgb24(cr, 0xD6ECFF, 1.0);
            } else {
                set_rgb24(cr, 0xFFFFFF, 1.0);
            }
            cairo_fill_preserve(cr);
            set_rgb24(cr, hovered ? 0x13294B : 0x1C8CF8, 1.0);
            cairo_set_line_width(cr, hovered ? 2.5 : 2.0);
            cairo_stroke(cr);

            set_rgb24(cr, 0x13294B, 1.0);
            double line_h = 17.0;
            double text_start_y = ry + (rh - (double)btn_line_counts[i] * line_h) * 0.5 + 13.0;
            for (size_t li = 0; li < btn_line_counts[i]; li++) {
                cairo_text_extents_t ext;
                cairo_text_extents(cr, btn_lines[i][li], &ext);
                cairo_move_to(cr, rx + (rw - ext.width) * 0.5,
                              text_start_y + (double)li * line_h);
                cairo_show_text(cr, btn_lines[i][li]);
            }
            cur_y += rh + gap;
        }
        return;
    }

    /* Non-choice statement / question / answer comic word balloon. */
    cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_font_size(cr, 14.0);

    char lines[6][80];
    size_t line_count = wrap_comic_text(app->dialog.text, lines, 6, 38);
    if (line_count == 0) {
        return;
    }

    double max_lw = 120.0;
    for (size_t i = 0; i < line_count; i++) {
        cairo_text_extents_t ext;
        cairo_text_extents(cr, lines[i], &ext);
        if (ext.width > max_lw) {
            max_lw = ext.width;
        }
    }

    double pad_x = 20.0;
    double pad_y = 14.0;
    double line_h = 19.5;
    double bw = max_lw + pad_x * 2.0;
    if (bw < 148.0) bw = 148.0;
    if (bw > 376.0) bw = 376.0;
    double bh = pad_y * 2.0 + (double)line_count * line_h;

    double bx = anchor_x - bw * 0.5;
    double by = anchor_y - bh - 18.0;
    double min_by = (app->toast_timer > 0.0 && app->toast[0]) ? 48.0 : 24.0;
    if (bx < 20.0) bx = 20.0;
    if (bx + bw > (double)POP_WIN_W - 20.0) bx = (double)POP_WIN_W - 20.0 - bw;
    if (by < min_by) by = min_by;
    if (by + bh > (double)POP_WIN_H - 44.0) by = (double)POP_WIN_H - 44.0 - bh;

    double tail_tip_x = anchor_x;
    if (tail_tip_x < bx + 18.0) tail_tip_x = bx + 18.0;
    if (tail_tip_x > bx + bw - 18.0) tail_tip_x = bx + bw - 18.0;
    double tail_tip_y = by + bh + 15.0;

    /* Drop shadow */
    draw_comic_balloon_path(cr, bx + 3.0, by + 4.0, bw, bh, 18.0,
                            anchor_x + 3.0, tail_tip_x + 3.0, tail_tip_y + 4.0);
    set_rgb24(cr, 0x13294B, 0.24);
    cairo_fill(cr);

    /* Comic word balloon fill (#FFFFFF for NPC, #F0F8FF for player) & #13294B 3px outline */
    draw_comic_balloon_path(cr, bx, by, bw, bh, 18.0,
                            anchor_x, tail_tip_x, tail_tip_y);
    set_rgb24(cr, app->dialog.is_player ? 0xF0F8FF : 0xFFFFFF, 1.0);
    cairo_fill_preserve(cr);
    set_rgb24(cr, 0x13294B, 1.0);
    cairo_set_line_width(cr, 3.0);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_stroke(cr);

    /* Centered comic dialogue text */
    set_rgb24(cr, 0x13294B, 1.0);
    double start_y = by + pad_y + 14.5;
    for (size_t i = 0; i < line_count; i++) {
        cairo_text_extents_t ext;
        cairo_text_extents(cr, lines[i], &ext);
        cairo_move_to(cr, bx + (bw - ext.width) * 0.5, start_y + (double)i * line_h);
        cairo_show_text(cr, lines[i]);
    }
}

static cairo_surface_t *get_island_thumb(pop_gui_app_t *app, size_t idx) {
    if (idx >= k_gui_island_count || idx >= POP_GUI_MAX_ISLAND_THUMBS) {
        return NULL;
    }
    if (app->island_thumb_tried[idx]) {
        return app->island_thumbs[idx];
    }
    app->island_thumb_tried[idx] = true;

    char zip_path[POP_GUI_PATH_MAX];
    int n = snprintf(zip_path, sizeof(zip_path),
                     "%s/resources/assets/scenes/map/map/islands/%s/island.zip",
                     app->assets_dir, k_gui_islands[idx].island);
    if (n <= 0 || (size_t)n >= sizeof(zip_path)) {
        return NULL;
    }

    (void)pop_assets_ensure_path(app->assets_dir, zip_path);
    pop_zip_t z;
    if (!pop_zip_open(zip_path, &z)) {
        return NULL;
    }
    const pop_zip_entry_t *pe = zip_find_atlas_png(&z);
    if (pe) {
        size_t plen = 0;
        uint8_t *pbytes = pop_zip_extract(&z, pe, &plen);
        if (pbytes) {
            app->island_thumbs[idx] = decode_png_to_cairo(pbytes, plen);
            free(pbytes);
        }
    }
    pop_zip_close(&z);
    return app->island_thumbs[idx];
}

static void draw_island_map_overlay(cairo_t *cr, pop_gui_app_t *app) {
    if (!app->map_open) {
        return;
    }

    cairo_set_source_rgba(cr, 0.04, 0.08, 0.14, 0.72);
    cairo_rectangle(cr, 0.0, 0.0, POP_WIN_W, POP_WIN_H);
    cairo_fill(cr);

    double mw = 960.0;
    double mh = 610.0;
    double mx = (POP_WIN_W - mw) * 0.5;
    double my = (POP_WIN_H - mh) * 0.5;

    /* Warm parchment Poptropica map card with wooden frame border. */
    draw_rounded_rect(cr, mx + 6.0, my + 8.0, mw, mh, 20.0);
    cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.32);
    cairo_fill(cr);

    cairo_pattern_t *parch = cairo_pattern_create_linear(mx, my, mx, my + mh);
    cairo_pattern_add_color_stop_rgb(parch, 0.0, 0.97, 0.92, 0.80);
    cairo_pattern_add_color_stop_rgb(parch, 1.0, 0.89, 0.80, 0.63);
    draw_rounded_rect(cr, mx, my, mw, mh, 20.0);
    cairo_set_source(cr, parch);
    cairo_fill_preserve(cr);
    cairo_pattern_destroy(parch);
    cairo_set_source_rgb(cr, 0.48, 0.30, 0.14);
    cairo_set_line_width(cr, 4.0);
    cairo_stroke(cr);

    draw_rounded_rect(cr, mx + 8.0, my + 8.0, mw - 16.0, mh - 16.0, 14.0);
    cairo_set_source_rgba(cr, 0.62, 0.44, 0.22, 0.55);
    cairo_set_line_width(cr, 1.5);
    cairo_stroke(cr);

    cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_font_size(cr, 23.0);
    cairo_set_source_rgb(cr, 0.34, 0.19, 0.07);
    cairo_move_to(cr, mx + 30.0, my + 44.0);
    cairo_show_text(cr, "POPTROPICA ISLAND MAP");

    cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, 12.5);
    cairo_set_source_rgb(cr, 0.45, 0.31, 0.17);
    cairo_move_to(cr, mx + mw - 236.0, my + 40.0);
    cairo_show_text(cr, "Select an island  |  [M/Esc] Close");

    int cols = 5;
    double pad = 14.0;
    double cw = (mw - 60.0 - pad * (cols - 1)) / (double)cols;
    double ch = 118.0;
    double start_x = mx + 30.0;
    double start_y = my + 64.0;

    for (size_t i = 0; i < k_gui_island_count; i++) {
        int col = (int)(i % (size_t)cols);
        int row = (int)(i / (size_t)cols);
        double cx = start_x + (double)col * (cw + pad);
        double cy = start_y + (double)row * (ch + pad);

        bool hovered = (app->mouse_x >= cx && app->mouse_x <= cx + cw &&
                        app->mouse_y >= cy && app->mouse_y <= cy + ch);
        bool current = ascii_ieq(app->island, k_gui_islands[i].island);

        draw_rounded_rect(cr, cx, cy, cw, ch, 12.0);
        if (current) {
            cairo_set_source_rgba(cr, 0.98, 0.90, 0.64, 0.95);
        } else if (hovered) {
            cairo_set_source_rgba(cr, 0.99, 0.96, 0.86, 0.96);
        } else {
            cairo_set_source_rgba(cr, 0.94, 0.87, 0.72, 0.82);
        }
        cairo_fill_preserve(cr);

        if (current) {
            cairo_set_source_rgb(cr, 0.85, 0.56, 0.08);
            cairo_set_line_width(cr, 3.0);
        } else if (hovered) {
            cairo_set_source_rgb(cr, 0.14, 0.48, 0.86);
            cairo_set_line_width(cr, 2.5);
        } else {
            cairo_set_source_rgba(cr, 0.58, 0.41, 0.22, 0.55);
            cairo_set_line_width(cr, 1.5);
        }
        cairo_stroke(cr);

        /* Render real island.png artwork centered in upper tile area. */
        cairo_surface_t *thumb = get_island_thumb(app, i);
        if (thumb) {
            int tw = cairo_image_surface_get_width(thumb);
            int th = cairo_image_surface_get_height(thumb);
            if (tw > 0 && th > 0) {
                double max_w = cw - 16.0;
                double max_h = ch - 34.0;
                double s = fmin(max_w / (double)tw, max_h / (double)th);
                if (s > 1.0) s = 1.0;
                double dw = (double)tw * s;
                double dh = (double)th * s;
                double dx = cx + (cw - dw) * 0.5;
                double dy = cy + 6.0 + (max_h - dh) * 0.5;
                cairo_save(cr);
                cairo_translate(cr, dx, dy);
                cairo_scale(cr, s, s);
                cairo_set_source_surface(cr, thumb, 0.0, 0.0);
                cairo_paint(cr);
                cairo_restore(cr);
            }
        }

        /* Island title label centered along bottom of tile. */
        cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
        cairo_set_font_size(cr, 12.5);
        cairo_text_extents_t ext;
        cairo_text_extents(cr, k_gui_islands[i].label, &ext);
        cairo_set_source_rgb(cr, 0.24, 0.14, 0.05);
        cairo_move_to(cr, cx + (cw - ext.width) * 0.5, cy + ch - 10.0);
        cairo_show_text(cr, k_gui_islands[i].label);
    }
}

typedef struct {
    double card_x, card_y, card_w, card_h;
    double pill_x, pill_y, pill_w, pill_h;
    double frame_x, frame_y, frame_w, frame_h;
    double chest_x, chest_y, chest_w, chest_h;
    double beam_x, beam_y, beam_w, beam_h;
    double cost_x, cost_y, cost_w, cost_h;
    double ok_x, ok_y, ok_w, ok_h;
} pop_award_layout_t;

static void compute_award_layout(pop_award_layout_t *L) {
    double cx = (double)POP_WIN_W * 0.5;

    L->card_w = 500.0;
    L->card_h = 568.0;
    L->card_x = cx - L->card_w * 0.5;
    L->card_y = ((double)POP_WIN_H - L->card_h) * 0.5;

    /* White rounded title pill at top of the award assembly. */
    L->pill_w = 340.0;
    L->pill_h = 56.0;
    L->pill_x = cx - L->pill_w * 0.5;
    L->pill_y = L->card_y + 26.0;

    /* Floating blue item card frame inside the golden light beam. */
    L->frame_w = 224.0;
    L->frame_h = 192.0;
    L->frame_x = cx - L->frame_w * 0.5;
    L->frame_y = L->pill_y + L->pill_h + 18.0;

    /* Open wooden treasure chest base below the floating card. */
    L->chest_w = 252.0;
    L->chest_h = 145.0;
    L->chest_x = cx - L->chest_w * 0.5;
    L->chest_y = L->frame_y + L->frame_h + 26.0;

    /* Golden upward light beam rising from the open chest mouth behind the card. */
    L->beam_w = 460.0;
    L->beam_h = (L->chest_y + L->chest_h * (62.0 / 138.0)) - (L->frame_y - 12.0);
    L->beam_x = cx - L->beam_w * 0.5;
    L->beam_y = L->frame_y - 12.0;

    /* Action buttons centered directly beneath the treasure chest. */
    double btn_y = L->chest_y + L->chest_h + 18.0;
    double btn_h = 44.0;
    double gap = 18.0;
    L->cost_w = 192.0;
    L->cost_h = btn_h;
    L->ok_w = 132.0;
    L->ok_h = btn_h;
    double total_w = L->cost_w + gap + L->ok_w;
    L->cost_x = cx - total_w * 0.5;
    L->cost_y = btn_y;
    L->ok_x = L->cost_x + L->cost_w + gap;
    L->ok_y = btn_y;
}

static void blit_atlas_rect(cairo_t *cr, cairo_surface_t *atlas,
                            double sx, double sy, double sw, double sh,
                            double dx, double dy, double dw, double dh,
                            double alpha) {
    if (!atlas || sw <= 0.0 || sh <= 0.0 || dw <= 0.0 || dh <= 0.0) {
        return;
    }
    cairo_save(cr);
    cairo_rectangle(cr, dx, dy, dw, dh);
    cairo_clip(cr);
    cairo_translate(cr, dx, dy);
    cairo_scale(cr, dw / sw, dh / sh);
    cairo_set_source_surface(cr, atlas, -sx, -sy);
    if (alpha >= 0.999) {
        cairo_paint(cr);
    } else {
        cairo_paint_with_alpha(cr, alpha);
    }
    cairo_restore(cr);
}

static void draw_award_item_overlay(cairo_t *cr, const pop_gui_app_t *app) {
    if (!app->award.active) {
        return;
    }

    cairo_set_source_rgba(cr, 0.03, 0.07, 0.15, 0.72);
    cairo_rectangle(cr, 0.0, 0.0, POP_WIN_W, POP_WIN_H);
    cairo_fill(cr);

    pop_award_layout_t L;
    compute_award_layout(&L);

    cairo_surface_t *atlas = app->award.popup_atlas;
    double cx = (double)POP_WIN_W * 0.5;

    /*
     * Sprite rects inside awardItemsPopup.png (512x512):
     *   Open wooden chest base: (1, 1, 240, 138)
     *     - Dark chest interior: (1, 1, 240, 57)
     *     - Front wooden rim + blue ribbon + gold trim: (1, 58, 240, 81)
     *   Golden upward light beam: (1, 141, 293, 92)
     *   Blue rounded item card frame: (296, 101, 154, 132)
     *   Blue star corner badge: (452, 101, 48, 45)
     *   Yellow sparkle star: (243, 101, 38, 36)
     *   White rounded title pill: (297, 235, 138, 69)
     */
    if (atlas) {
        /* 1. Soft radial golden glow behind the floating card and beam. */
        double glow_cy = L.frame_y + L.frame_h * 0.55;
        cairo_pattern_t *glow = cairo_pattern_create_radial(
            cx, glow_cy, 24.0, cx, glow_cy, 240.0);
        cairo_pattern_add_color_stop_rgba(glow, 0.0, 1.0, 0.95, 0.55, 0.42);
        cairo_pattern_add_color_stop_rgba(glow, 0.6, 1.0, 0.88, 0.35, 0.14);
        cairo_pattern_add_color_stop_rgba(glow, 1.0, 1.0, 0.85, 0.25, 0.0);
        cairo_set_source(cr, glow);
        cairo_arc(cr, cx, glow_cy, 240.0, 0.0, 2.0 * POP_GUI_PI);
        cairo_fill(cr);
        cairo_pattern_destroy(glow);

        /* 2. Ground shadow beneath the treasure chest. */
        cairo_save(cr);
        cairo_translate(cr, cx, L.chest_y + L.chest_h - 4.0);
        cairo_scale(cr, 1.0, 0.18);
        cairo_arc(cr, 0.0, 0.0, L.chest_w * 0.56, 0.0, 2.0 * POP_GUI_PI);
        cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.45);
        cairo_fill(cr);
        cairo_restore(cr);

        /* 3. Open chest dark interior behind the golden light beam. */
        double split_ratio = 57.0 / 138.0;
        double top_h = L.chest_h * split_ratio;
        double bot_h = L.chest_h - top_h;
        blit_atlas_rect(cr, atlas,
                        1.0, 1.0, 240.0, 57.0,
                        L.chest_x, L.chest_y, L.chest_w, top_h, 1.0);

        /* 4. Golden upward light beam shining out of the open chest. */
        blit_atlas_rect(cr, atlas,
                        1.0, 141.0, 293.0, 92.0,
                        L.beam_x, L.beam_y, L.beam_w, L.beam_h, 0.96);

        /* 5. Open chest front wooden rim + blue ribbon + gold trim over beam base. */
        blit_atlas_rect(cr, atlas,
                        1.0, 58.0, 240.0, 81.0,
                        L.chest_x, L.chest_y + top_h, L.chest_w, bot_h, 1.0);

        /* 6. Floating sparkle stars inside the golden light beam. */
        double pulse = 0.78 + 0.22 * sin(app->sim_elapsed * 4.0);
        blit_atlas_rect(cr, atlas,
                        243.0, 101.0, 38.0, 36.0,
                        L.frame_x - 46.0, L.frame_y + 24.0, 34.0, 32.0, pulse);
        blit_atlas_rect(cr, atlas,
                        243.0, 101.0, 38.0, 36.0,
                        L.frame_x + L.frame_w + 14.0, L.frame_y + 72.0, 28.0, 26.0,
                        0.72 + 0.28 * cos(app->sim_elapsed * 3.4));
        blit_atlas_rect(cr, atlas,
                        243.0, 101.0, 38.0, 36.0,
                        L.frame_x - 28.0, L.frame_y + L.frame_h - 30.0, 24.0, 23.0,
                        0.70 + 0.30 * sin(app->sim_elapsed * 5.0 + 1.2));

        /* 7. Blue rounded item card frame floating in the golden beam. */
        draw_rounded_rect(cr, L.frame_x + 5.0, L.frame_y + 7.0,
                          L.frame_w, L.frame_h, 20.0);
        cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.28);
        cairo_fill(cr);

        blit_atlas_rect(cr, atlas,
                        296.0, 101.0, 154.0, 132.0,
                        L.frame_x, L.frame_y, L.frame_w, L.frame_h, 1.0);

        /* 8. Blue star corner badge on the top-right corner of the item card. */
        double badge_w = 66.0;
        double badge_h = 62.0;
        blit_atlas_rect(cr, atlas,
                        452.0, 101.0, 48.0, 45.0,
                        L.frame_x + L.frame_w - badge_w - 3.0,
                        L.frame_y + 3.0,
                        badge_w, badge_h, 1.0);

        /* 9. White rounded title pill (3-slice to preserve crisp rounded corners). */
        double cap_src = 24.0;
        double cap_dst = cap_src * (L.pill_h / 69.0);
        double mid_dst = L.pill_w - 2.0 * cap_dst;
        blit_atlas_rect(cr, atlas,
                        297.0, 235.0, cap_src, 69.0,
                        L.pill_x, L.pill_y, cap_dst, L.pill_h, 1.0);
        blit_atlas_rect(cr, atlas,
                        297.0 + cap_src, 235.0, 138.0 - 2.0 * cap_src, 69.0,
                        L.pill_x + cap_dst, L.pill_y, mid_dst, L.pill_h, 1.0);
        blit_atlas_rect(cr, atlas,
                        297.0 + 138.0 - cap_src, 235.0, cap_src, 69.0,
                        L.pill_x + L.pill_w - cap_dst, L.pill_y, cap_dst, L.pill_h, 1.0);
    } else {
        /* Fallback frame if awardItemsPopup.zip is unavailable. */
        cairo_pattern_t *bg = cairo_pattern_create_linear(L.frame_x, L.frame_y,
                                                          L.frame_x, L.frame_y + L.frame_h);
        cairo_pattern_add_color_stop_rgb(bg, 0.0, 0.20, 0.57, 0.96);
        cairo_pattern_add_color_stop_rgb(bg, 1.0, 0.09, 0.34, 0.72);
        draw_rounded_rect(cr, L.frame_x, L.frame_y, L.frame_w, L.frame_h, 18.0);
        cairo_set_source(cr, bg);
        cairo_fill_preserve(cr);
        cairo_pattern_destroy(bg);
        cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
        cairo_set_line_width(cr, 3.0);
        cairo_stroke(cr);

        draw_rounded_rect(cr, L.pill_x, L.pill_y, L.pill_w, L.pill_h, 16.0);
        cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
        cairo_fill_preserve(cr);
        cairo_set_source_rgb(cr, 0.14, 0.45, 0.86);
        cairo_set_line_width(cr, 2.5);
        cairo_stroke(cr);
    }

    /* Small golden eyebrow label above the white title pill. */
    const char *eyebrow = "YOU GOT A NEW ITEM!";
    cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_font_size(cr, 14.0);
    cairo_text_extents_t eext;
    cairo_text_extents(cr, eyebrow, &eext);
    double ex = cx - eext.width * 0.5;
    double ey = L.pill_y - 8.0;
    cairo_set_source_rgba(cr, 0.04, 0.10, 0.22, 0.85);
    cairo_move_to(cr, ex + 1.0, ey + 1.5);
    cairo_show_text(cr, eyebrow);
    cairo_set_source_rgb(cr, 1.0, 0.94, 0.44);
    cairo_move_to(cr, ex, ey);
    cairo_show_text(cr, eyebrow);

    /* Item title centered inside the white rounded pill ("ADVENTURER OUTFIT"). */
    cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_font_size(cr, 20.0);
    cairo_text_extents_t hext;
    cairo_text_extents(cr, app->award.title, &hext);
    double hx = L.pill_x + (L.pill_w - hext.width) * 0.5 - hext.x_bearing;
    double hy = L.pill_y + (L.pill_h - hext.height) * 0.5 - hext.y_bearing;
    cairo_set_source_rgb(cr, 0.07, 0.28, 0.62);
    cairo_move_to(cr, hx, hy);
    cairo_show_text(cr, app->award.title);

    /* Real item3767.zip Adventurer Outfit art centered inside the blue item card. */
    if (app->award.card_art) {
        int aw = cairo_image_surface_get_width(app->award.card_art);
        int ah = cairo_image_surface_get_height(app->award.card_art);
        if (aw > 0 && ah > 0) {
            double art_cx = L.frame_x + L.frame_w * 0.5;
            double art_cy = L.frame_y + L.frame_h * 0.5;
            double max_w = L.frame_w - 36.0;
            double max_h = L.frame_h - 24.0;
            double s = fmin(max_w / (double)aw, max_h / (double)ah);
            if (s > 1.35) {
                s = 1.35;
            }
            double dw = (double)aw * s;
            double dh = (double)ah * s;
            cairo_save(cr);
            cairo_translate(cr, art_cx - dw * 0.5, art_cy - dh * 0.5);
            cairo_scale(cr, s, s);
            cairo_set_source_surface(cr, app->award.card_art, 0.0, 0.0);
            cairo_paint(cr);
            cairo_restore(cr);
        }
    }

    /* Green COSTUMIZE button. */
    bool cost_hover = (app->mouse_x >= L.cost_x && app->mouse_x <= L.cost_x + L.cost_w &&
                       app->mouse_y >= L.cost_y && app->mouse_y <= L.cost_y + L.cost_h);
    cairo_pattern_t *cbtn = cairo_pattern_create_linear(L.cost_x, L.cost_y,
                                                        L.cost_x, L.cost_y + L.cost_h);
    if (cost_hover) {
        cairo_pattern_add_color_stop_rgb(cbtn, 0.0, 0.28, 0.84, 0.36);
        cairo_pattern_add_color_stop_rgb(cbtn, 1.0, 0.14, 0.62, 0.22);
    } else {
        cairo_pattern_add_color_stop_rgb(cbtn, 0.0, 0.20, 0.74, 0.28);
        cairo_pattern_add_color_stop_rgb(cbtn, 1.0, 0.10, 0.52, 0.18);
    }
    draw_rounded_rect(cr, L.cost_x, L.cost_y, L.cost_w, L.cost_h, 12.0);
    cairo_set_source(cr, cbtn);
    cairo_fill_preserve(cr);
    cairo_pattern_destroy(cbtn);
    cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
    cairo_set_line_width(cr, 2.5);
    cairo_stroke(cr);

    cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_font_size(cr, 16.0);
    cairo_text_extents_t cext;
    cairo_text_extents(cr, "COSTUMIZE", &cext);
    cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
    cairo_move_to(cr, L.cost_x + (L.cost_w - cext.width) * 0.5,
                  L.cost_y + (L.cost_h + cext.height) * 0.5 - 1.0);
    cairo_show_text(cr, "COSTUMIZE");

    /* Blue OK button. */
    bool ok_hover = (app->mouse_x >= L.ok_x && app->mouse_x <= L.ok_x + L.ok_w &&
                     app->mouse_y >= L.ok_y && app->mouse_y <= L.ok_y + L.ok_h);
    cairo_pattern_t *obtn = cairo_pattern_create_linear(L.ok_x, L.ok_y,
                                                        L.ok_x, L.ok_y + L.ok_h);
    if (ok_hover) {
        cairo_pattern_add_color_stop_rgb(obtn, 0.0, 0.30, 0.68, 1.0);
        cairo_pattern_add_color_stop_rgb(obtn, 1.0, 0.14, 0.45, 0.86);
    } else {
        cairo_pattern_add_color_stop_rgb(obtn, 0.0, 0.19, 0.57, 0.95);
        cairo_pattern_add_color_stop_rgb(obtn, 1.0, 0.09, 0.37, 0.75);
    }
    draw_rounded_rect(cr, L.ok_x, L.ok_y, L.ok_w, L.ok_h, 12.0);
    cairo_set_source(cr, obtn);
    cairo_fill_preserve(cr);
    cairo_pattern_destroy(obtn);
    cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
    cairo_set_line_width(cr, 2.5);
    cairo_stroke(cr);

    cairo_text_extents_t oext;
    cairo_text_extents(cr, "OK", &oext);
    cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
    cairo_move_to(cr, L.ok_x + (L.ok_w - oext.width) * 0.5,
                  L.ok_y + (L.ok_h + oext.height) * 0.5 - 1.0);
    cairo_show_text(cr, "OK");

    /* Keyboard shortcut hint. */
    const char *hint = "[E / Enter] Costumize   |   [Esc] OK";
    cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, 11.5);
    cairo_text_extents_t hint_ext;
    cairo_text_extents(cr, hint, &hint_ext);
    cairo_set_source_rgba(cr, 0.90, 0.95, 1.0, 0.88);
    cairo_move_to(cr, cx - hint_ext.width * 0.5,
                  L.cost_y + L.cost_h + 22.0);
    cairo_show_text(cr, hint);
}

static const char *const k_hud_menu_items[] = {
    "Quest", "Character", "Map", "House", "Arcade"
};
static const size_t k_hud_menu_count =
    sizeof(k_hud_menu_items) / sizeof(k_hud_menu_items[0]);

static void draw_poptropica_hud(cairo_t *cr, const pop_gui_app_t *app) {
    /* Top-right 3-bar Poptropica menu button (no background box). */
    double bx = (double)POP_WIN_W - 44.0;
    double by = 18.0;
    double bw = 28.0;
    double bh = 4.6;
    double gap = 8.4;

    for (int i = 0; i < 3; i++) {
        double ry = by + (double)i * gap;
        draw_rounded_rect(cr, bx, ry, bw, bh, 2.3);
        cairo_set_source_rgba(cr, 0.06, 0.10, 0.18, 0.78);
        cairo_set_line_width(cr, 3.0);
        cairo_stroke_preserve(cr);
        cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
        cairo_fill(cr);
    }

    if (!app->menu_open) {
        return;
    }

    /* Expandable vertical Poptropica menu column beneath the 3-bar icon. */
    double item_w = 132.0;
    double item_h = 38.0;
    double item_gap = 8.0;
    double mx = (double)POP_WIN_W - item_w - 16.0;
    double my = 56.0;

    static const uint32_t k_item_colors[] = {
        0xF5B700, /* Quest */
        0x1D8CF8, /* Character */
        0x22B573, /* Map */
        0xE86A33, /* House */
        0x8E44AD  /* Arcade */
    };

    for (size_t i = 0; i < k_hud_menu_count; i++) {
        double iy = my + (double)i * (item_h + item_gap);
        bool hovered = (app->mouse_x >= mx && app->mouse_x <= mx + item_w &&
                        app->mouse_y >= iy && app->mouse_y <= iy + item_h);

        draw_rounded_rect(cr, mx + 2.0, iy + 3.0, item_w, item_h, 19.0);
        cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.24);
        cairo_fill(cr);

        draw_rounded_rect(cr, mx, iy, item_w, item_h, 19.0);
        if (hovered) {
            cairo_set_source_rgb(cr, 1.0, 0.98, 0.90);
        } else {
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.95);
        }
        cairo_fill_preserve(cr);
        cairo_set_source_rgb(cr, 0.11, 0.45, 0.88);
        cairo_set_line_width(cr, 2.4);
        cairo_stroke(cr);

        /* Colored badge dot on left of pill. */
        cairo_arc(cr, mx + 20.0, iy + item_h * 0.5, 9.5, 0.0, 2.0 * POP_GUI_PI);
        set_rgb24(cr, k_item_colors[i], 1.0);
        cairo_fill_preserve(cr);
        cairo_set_source_rgb(cr, 0.12, 0.14, 0.20);
        cairo_set_line_width(cr, 1.5);
        cairo_stroke(cr);

        cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
        cairo_set_font_size(cr, 13.5);
        cairo_set_source_rgb(cr, 0.08, 0.22, 0.45);
        cairo_move_to(cr, mx + 38.0, iy + 24.0);
        cairo_show_text(cr, k_hud_menu_items[i]);
    }
}

static void draw_scene_item_art(cairo_t *cr, const pop_scene_item_art_t *art,
                                double screen_x, double screen_y) {
    if (!art || !art->loaded || !art->atlas) {
        return;
    }
    if (art->has_gaf && art->gaf.placement_count > 0) {
        const PopGafScene *S = &art->gaf;
        for (size_t i = 0; i < S->placement_count; i++) {
            const PopGafPlacement *p = &S->placements[i];
            if (p->element_index < 0 || (size_t)p->element_index >= S->element_count) {
                continue;
            }
            const PopGafAtlasElement *el = &S->elements[p->element_index];
            if (el->w <= 0.0f || el->h <= 0.0f) {
                continue;
            }
            double alpha = (double)p->alpha;
            if (alpha <= 0.001) {
                continue;
            }
            if (alpha > 1.0) {
                alpha = 1.0;
            }
            double det = (double)p->a * (double)p->d - (double)p->b * (double)p->c;
            if (fabs(det) < 1e-6) {
                continue;
            }
            double inv = (el->scale > 0.0001f) ? (1.0 / (double)el->scale) : 1.0;

            cairo_save(cr);
            cairo_translate(cr, screen_x, screen_y);
            cairo_matrix_t m;
            cairo_matrix_init(&m,
                              (double)p->a, (double)p->b,
                              (double)p->c, (double)p->d,
                              (double)p->tx, (double)p->ty);
            cairo_transform(cr, &m);
            cairo_translate(cr, -(double)el->pivot_x * inv, -(double)el->pivot_y * inv);
            cairo_scale(cr, inv, inv);
            if (el->is_rotated) {
                cairo_translate(cr, 0.0, (double)el->w);
                cairo_rotate(cr, -POP_GUI_PI * 0.5);
            }
            cairo_rectangle(cr, 0.0, 0.0, (double)el->w, (double)el->h);
            cairo_clip(cr);
            cairo_set_source_surface(cr, art->atlas, -(double)el->x, -(double)el->y);
            cairo_paint_with_alpha(cr, alpha);
            cairo_restore(cr);
        }
        return;
    }

    int aw = cairo_image_surface_get_width(art->atlas);
    int ah = cairo_image_surface_get_height(art->atlas);
    if (aw > 0 && ah > 0) {
        double s = 1.0;
        if (aw > 72 || ah > 72) {
            s = fmin(72.0 / (double)aw, 72.0 / (double)ah);
        }
        cairo_save(cr);
        cairo_translate(cr, screen_x - (double)aw * s * 0.5,
                        screen_y - (double)ah * s * 0.5);
        cairo_scale(cr, s, s);
        cairo_set_source_surface(cr, art->atlas, 0.0, 0.0);
        cairo_paint(cr);
        cairo_restore(cr);
    }
}

static bool is_cursor_over_interactive(const pop_gui_app_t *app) {
    double mx = app->mouse_x;
    double my = app->mouse_y;

    if (app->screen == POP_GUI_SCREEN_TITLE || app->screen == POP_GUI_SCREEN_LOADING) {
        return true;
    }

    if (app->award.active) {
        pop_award_layout_t L;
        compute_award_layout(&L);
        if ((mx >= L.cost_x && mx <= L.cost_x + L.cost_w &&
             my >= L.cost_y && my <= L.cost_y + L.cost_h) ||
            (mx >= L.ok_x && mx <= L.ok_x + L.ok_w &&
             my >= L.ok_y && my <= L.ok_y + L.ok_h)) {
            return true;
        }
        return false;
    }

    if (app->map_open) {
        double mw = 960.0;
        double mh = 610.0;
        double rx = ((double)POP_WIN_W - mw) * 0.5;
        double ry = ((double)POP_WIN_H - mh) * 0.5;
        int cols = 5;
        double pad = 14.0;
        double cw = (mw - 60.0 - pad * (cols - 1)) / (double)cols;
        double ch = 118.0;
        double start_x = rx + 30.0;
        double start_y = ry + 64.0;
        for (size_t i = 0; i < k_gui_island_count; i++) {
            int col = (int)(i % (size_t)cols);
            int row = (int)(i / (size_t)cols);
            double cx = start_x + (double)col * (cw + pad);
            double cy = start_y + (double)row * (ch + pad);
            if (mx >= cx && mx <= cx + cw && my >= cy && my <= cy + ch) {
                return true;
            }
        }
        return false;
    }

    if (app->dialog.active) {
        if (app->dialog.showing_choices) {
            for (size_t i = 0; i < app->dialog.choice_count; i++) {
                const pop_gui_rect_t *r = &app->dialog.choice_rects[i];
                if (mx >= r->x && mx <= r->x + r->w &&
                    my >= r->y && my <= r->y + r->h) {
                    return true;
                }
            }
            return false;
        }
        return true;
    }

    /* Top-right 3-bar HUD menu toggle button. */
    if (mx >= (double)POP_WIN_W - 56.0 && mx <= (double)POP_WIN_W - 8.0 &&
        my >= 8.0 && my <= 52.0) {
        return true;
    }

    /* Open HUD menu column items. */
    if (app->menu_open) {
        double item_w = 132.0;
        double item_h = 38.0;
        double item_gap = 8.0;
        double hx = (double)POP_WIN_W - item_w - 16.0;
        double hy = 56.0;
        for (size_t i = 0; i < k_hud_menu_count; i++) {
            double iy = hy + (double)i * (item_h + item_gap);
            if (mx >= hx && mx <= hx + item_w && my >= iy && my <= iy + item_h) {
                return true;
            }
        }
    }

    if (!app->scene_loaded) {
        return false;
    }

    float wx = (float)mx + app->engine.camera.x;
    float wy = (float)my + app->engine.camera.y;

    for (size_t i = 0; i < app->scene.item_count; i++) {
        if (item_is_collected(app, i)) {
            continue;
        }
        if (hypotf(wx - app->scene.items[i].x, wy - app->scene.items[i].y) < 55.0f) {
            return true;
        }
    }

    for (size_t i = 0; i < app->engine.npc_count; i++) {
        if (!npc_is_visible(app, i)) {
            continue;
        }
        float nx = app->engine.npcs[i].body.x;
        float ny = app->engine.npcs[i].body.y;
        if (fabsf(wx - nx) < 42.0f && wy >= ny - 105.0f && wy <= ny + 18.0f) {
            return true;
        }
    }

    for (size_t i = 0; i < app->scene.door_count; i++) {
        if (hypotf(wx - app->scene.doors[i].x, wy - app->scene.doors[i].y) < 75.0f) {
            return true;
        }
    }

    return false;
}

static void draw_poptropica_cursor(cairo_t *cr, const pop_gui_app_t *app) {
    if (app->screenshot_mode || !app->cursor_inside) {
        return;
    }

    double mx = app->mouse_x;
    double my = app->mouse_y;

    if (is_cursor_over_interactive(app)) {
        /* Crisp white/blue Poptropica pointer hand with hotspot at (mx, my). */
        cairo_save(cr);
        cairo_translate(cr, mx, my);
        cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);

        /* Soft drop shadow */
        cairo_save(cr);
        cairo_translate(cr, 2.0, 3.0);
        cairo_new_path(cr);
        cairo_move_to(cr, 0.0, 0.0);
        cairo_line_to(cr, 0.0, 17.0);
        cairo_line_to(cr, 4.5, 13.5);
        cairo_line_to(cr, 8.0, 21.0);
        cairo_line_to(cr, 12.0, 19.0);
        cairo_line_to(cr, 8.5, 11.5);
        cairo_line_to(cr, 14.5, 11.5);
        cairo_close_path(cr);
        set_rgb24(cr, 0x13294B, 0.30);
        cairo_fill(cr);
        cairo_restore(cr);

        /* Pointer silhouette (white fill, #13294B outline, #1C8CF8 inner accent) */
        cairo_new_path(cr);
        cairo_move_to(cr, 0.0, 0.0);
        cairo_line_to(cr, 0.0, 17.0);
        cairo_line_to(cr, 4.5, 13.5);
        cairo_line_to(cr, 8.0, 21.0);
        cairo_line_to(cr, 12.0, 19.0);
        cairo_line_to(cr, 8.5, 11.5);
        cairo_line_to(cr, 14.5, 11.5);
        cairo_close_path(cr);
        set_rgb24(cr, 0xFFFFFF, 1.0);
        cairo_fill_preserve(cr);
        set_rgb24(cr, 0x13294B, 1.0);
        cairo_set_line_width(cr, 2.4);
        cairo_stroke(cr);

        /* Blue cuff dot accent at base */
        cairo_arc(cr, 9.2, 17.5, 2.4, 0.0, 2.0 * POP_GUI_PI);
        set_rgb24(cr, 0x1C8CF8, 1.0);
        cairo_fill(cr);

        cairo_restore(cr);
        return;
    }

    /* Open-world lime-green white-outlined directional navigation arrow. */
    double px = (double)POP_WIN_W * 0.5;
    double py = (double)POP_WIN_H * 0.5;
    if (app->scene_loaded) {
        px = (double)(app->engine.player.x - app->engine.camera.x);
        py = (double)(app->engine.player.y - app->engine.camera.y) - 42.0;
    }
    double dx = mx - px;
    double dy = my - py;
    double dist = hypot(dx, dy);
    double angle = (dist > 1.0) ? atan2(dy, dx) : 0.0;

    cairo_save(cr);
    cairo_translate(cr, mx, my);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);

    if (dist < 26.0) {
        /* Compact lime-green target ring directly over the player. */
        cairo_arc(cr, 0.0, 0.0, 9.5, 0.0, 2.0 * POP_GUI_PI);
        set_rgb24(cr, 0x66EE22, 0.92);
        cairo_fill_preserve(cr);
        set_rgb24(cr, 0x13294B, 0.85);
        cairo_set_line_width(cr, 4.4);
        cairo_stroke_preserve(cr);
        set_rgb24(cr, 0xFFFFFF, 1.0);
        cairo_set_line_width(cr, 2.2);
        cairo_stroke(cr);
    } else {
        double scale = 0.82 + dist / 460.0;
        if (scale > 1.18) scale = 1.18;
        cairo_rotate(cr, angle);
        cairo_scale(cr, scale, scale);

        /* Soft drop shadow */
        cairo_save(cr);
        cairo_translate(cr, 1.5, 2.5);
        cairo_new_path(cr);
        cairo_move_to(cr, 14.0, 0.0);
        cairo_line_to(cr, -8.0, -10.5);
        cairo_line_to(cr, -3.5, 0.0);
        cairo_line_to(cr, -8.0, 10.5);
        cairo_close_path(cr);
        set_rgb24(cr, 0x13294B, 0.30);
        cairo_fill(cr);
        cairo_restore(cr);

        /* Outer dark contrast ring + crisp white border + bright lime-green fill */
        cairo_new_path(cr);
        cairo_move_to(cr, 14.0, 0.0);
        cairo_line_to(cr, -8.0, -10.5);
        cairo_line_to(cr, -3.5, 0.0);
        cairo_line_to(cr, -8.0, 10.5);
        cairo_close_path(cr);

        set_rgb24(cr, 0x13294B, 0.85);
        cairo_set_line_width(cr, 5.2);
        cairo_stroke_preserve(cr);

        set_rgb24(cr, 0xFFFFFF, 1.0);
        cairo_set_line_width(cr, 3.0);
        cairo_stroke_preserve(cr);

        cairo_pattern_t *lg = cairo_pattern_create_linear(-8.0, -10.0, 14.0, 10.0);
        cairo_pattern_add_color_stop_rgb(lg, 0.0, 0.62, 1.00, 0.24);
        cairo_pattern_add_color_stop_rgb(lg, 1.0, 0.26, 0.84, 0.12);
        cairo_set_source(cr, lg);
        cairo_fill(cr);
        cairo_pattern_destroy(lg);
    }

    cairo_restore(cr);
}

static cairo_surface_t *load_image_file_to_cairo(const char *path) {
    if (!path || !path[0]) {
        return NULL;
    }
    GError *err = NULL;
    GdkPixbuf *pb = gdk_pixbuf_new_from_file(path, &err);
    if (err) {
        g_error_free(err);
    }
    if (!pb) {
        return NULL;
    }
    int w = gdk_pixbuf_get_width(pb);
    int h = gdk_pixbuf_get_height(pb);
    cairo_surface_t *surf = NULL;
    if (w > 0 && h > 0) {
        surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
        cairo_t *cr = cairo_create(surf);
        gdk_cairo_set_source_pixbuf(cr, pb, 0.0, 0.0);
        cairo_paint(cr);
        cairo_destroy(cr);
    }
    g_object_unref(pb);
    return surf;
}

typedef struct {
    double left_cx, left_cy, arrow_r;
    double right_cx, right_cy;
    double left_av_x, left_av_y;
    double center_av_x, center_av_y;
    double right_av_x, right_av_y;
    double play_x, play_y, play_w, play_h;
} pop_title_layout_t;

static void compute_title_layout(pop_title_layout_t *L) {
    L->left_cx = 175.0;
    L->left_cy = 390.0;
    L->right_cx = (double)POP_WIN_W - 175.0;
    L->right_cy = 390.0;
    L->arrow_r = 38.0;
    L->left_av_x = 365.0;
    L->left_av_y = 485.0;
    L->center_av_x = (double)POP_WIN_W * 0.5;
    L->center_av_y = 505.0;
    L->right_av_x = (double)POP_WIN_W - 365.0;
    L->right_av_y = 485.0;
    L->play_w = 276.0;
    L->play_h = 66.0;
    L->play_x = ((double)POP_WIN_W - L->play_w) * 0.5;
    L->play_y = 598.0;
}

static void title_cycle_character(pop_gui_app_t *app, int delta) {
    if (app->quickpick_count == 0) {
        return;
    }
    size_t n = app->quickpick_count;
    if (delta < 0) {
        app->selected_quickpick = (app->selected_quickpick + n - 1u) % n;
    } else {
        app->selected_quickpick = (app->selected_quickpick + 1u) % n;
    }
    app->player_look = app->quickpick_looks[app->selected_quickpick];
}

static void title_begin_play(pop_gui_app_t *app) {
    if (app->quickpick_count > 0) {
        app->player_look = app->quickpick_looks[app->selected_quickpick % app->quickpick_count];
    }
    if (!app->pending_island[0] || !app->pending_scene[0]) {
        snprintf(app->pending_island, sizeof(app->pending_island), "hub");
        snprintf(app->pending_scene, sizeof(app->pending_scene), "homeHub");
    }
    app->screen = POP_GUI_SCREEN_LOADING;
    app->loading_timer = 0.0;
    app->loading_progress = 0.0;
    app->loading_scene_triggered = false;
    if (app->window) {
        gtk_window_set_title(GTK_WINDOW(app->window), "PoppyTroppy - Loading Home Island...");
    }
}

static void draw_soft_cloud(cairo_t *cr, double cx, double cy, double scale, double alpha) {
    cairo_save(cr);
    cairo_translate(cr, cx, cy);
    cairo_scale(cr, scale, scale);
    cairo_new_path(cr);
    cairo_arc(cr, -42.0, 6.0, 26.0, 0.0, 2.0 * POP_GUI_PI);
    cairo_arc(cr, -14.0, -10.0, 34.0, 0.0, 2.0 * POP_GUI_PI);
    cairo_arc(cr, 22.0, -4.0, 30.0, 0.0, 2.0 * POP_GUI_PI);
    cairo_arc(cr, 48.0, 8.0, 22.0, 0.0, 2.0 * POP_GUI_PI);
    cairo_rectangle(cr, -42.0, 4.0, 90.0, 28.0);
    cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, alpha);
    cairo_fill(cr);
    cairo_restore(cr);
}

static void draw_sky_and_sunburst(cairo_t *cr, double elapsed, double cx, double cy) {
    cairo_pattern_t *sky = cairo_pattern_create_linear(0.0, 0.0, 0.0, (double)POP_WIN_H);
    cairo_pattern_add_color_stop_rgb(sky, 0.0, 0.07, 0.49, 0.94);
    cairo_pattern_add_color_stop_rgb(sky, 0.52, 0.25, 0.72, 0.99);
    cairo_pattern_add_color_stop_rgb(sky, 1.0, 0.64, 0.90, 1.00);
    cairo_set_source(cr, sky);
    cairo_rectangle(cr, 0.0, 0.0, POP_WIN_W, POP_WIN_H);
    cairo_fill(cr);
    cairo_pattern_destroy(sky);

    /* Subtle Poptropica sunburst rays radiating from behind the stage center. */
    cairo_save(cr);
    cairo_translate(cr, cx, cy);
    double rot = elapsed * 0.08;
    int ray_count = 16;
    double step = (2.0 * POP_GUI_PI) / (double)ray_count;
    for (int i = 0; i < ray_count; i++) {
        double a0 = rot + (double)i * step;
        double a1 = a0 + step * 0.48;
        cairo_new_path(cr);
        cairo_move_to(cr, 0.0, 0.0);
        cairo_arc(cr, 0.0, 0.0, 1100.0, a0, a1);
        cairo_close_path(cr);
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.11);
        cairo_fill(cr);
    }
    cairo_restore(cr);

    /* Soft white clouds drifting gently across the sky. */
    double drift = fmod(elapsed * 8.0, 160.0);
    draw_soft_cloud(cr, 150.0 + drift * 0.25, 165.0, 1.15, 0.85);
    draw_soft_cloud(cr, 1110.0 - drift * 0.20, 150.0, 1.25, 0.82);
    draw_soft_cloud(cr, 250.0 - drift * 0.15, 535.0, 0.95, 0.55);
    draw_soft_cloud(cr, 1040.0 + drift * 0.18, 525.0, 1.05, 0.55);
}

static void draw_title_screen(cairo_t *cr, pop_gui_app_t *app) {
    pop_title_layout_t L;
    compute_title_layout(&L);

    draw_sky_and_sunburst(cr, app->sim_elapsed, L.center_av_x, 385.0);

    /* Curved stage hill / horizon arc at bottom to ground the 3 avatars. */
    cairo_save(cr);
    cairo_new_path(cr);
    cairo_move_to(cr, -40.0, 560.0);
    cairo_curve_to(cr, 320.0, 488.0, 960.0, 488.0, (double)POP_WIN_W + 40.0, 560.0);
    cairo_line_to(cr, (double)POP_WIN_W + 40.0, (double)POP_WIN_H + 20.0);
    cairo_line_to(cr, -40.0, (double)POP_WIN_H + 20.0);
    cairo_close_path(cr);
    cairo_pattern_t *hill = cairo_pattern_create_linear(0.0, 490.0, 0.0, (double)POP_WIN_H);
    cairo_pattern_add_color_stop_rgb(hill, 0.0, 0.92, 0.98, 1.00);
    cairo_pattern_add_color_stop_rgb(hill, 0.35, 0.78, 0.93, 1.00);
    cairo_pattern_add_color_stop_rgb(hill, 1.0, 0.56, 0.84, 0.98);
    cairo_set_source(cr, hill);
    cairo_fill_preserve(cr);
    cairo_pattern_destroy(hill);
    set_rgb24(cr, 0xFFFFFF, 0.85);
    cairo_set_line_width(cr, 4.0);
    cairo_stroke(cr);
    cairo_restore(cr);

    /* Top curved blue ribbon banner: "PICK A CHARACTER". */
    {
        double rx = (double)POP_WIN_W * 0.5;
        double ry = 76.0;
        double hw = 250.0;
        double hh = 34.0;
        double arch = 14.0;

        /* Left ribbon tail */
        cairo_new_path(cr);
        cairo_move_to(cr, rx - hw + 22.0, ry - hh + 12.0);
        cairo_line_to(cr, rx - hw - 52.0, ry - hh + 24.0);
        cairo_line_to(cr, rx - hw - 32.0, ry + 14.0);
        cairo_line_to(cr, rx - hw - 52.0, ry + hh + 14.0);
        cairo_line_to(cr, rx - hw + 26.0, ry + hh + 6.0);
        cairo_close_path(cr);
        set_rgb24(cr, 0x0F5CC0, 1.0);
        cairo_fill_preserve(cr);
        set_rgb24(cr, 0x13294B, 1.0);
        cairo_set_line_width(cr, 3.6);
        cairo_stroke(cr);

        /* Right ribbon tail */
        cairo_new_path(cr);
        cairo_move_to(cr, rx + hw - 22.0, ry - hh + 12.0);
        cairo_line_to(cr, rx + hw + 52.0, ry - hh + 24.0);
        cairo_line_to(cr, rx + hw + 32.0, ry + 14.0);
        cairo_line_to(cr, rx + hw + 52.0, ry + hh + 14.0);
        cairo_line_to(cr, rx + hw - 26.0, ry + hh + 6.0);
        cairo_close_path(cr);
        set_rgb24(cr, 0x0F5CC0, 1.0);
        cairo_fill_preserve(cr);
        set_rgb24(cr, 0x13294B, 1.0);
        cairo_set_line_width(cr, 3.6);
        cairo_stroke(cr);

        /* Drop shadow under curved ribbon */
        cairo_save(cr);
        cairo_translate(cr, 0.0, 5.0);
        cairo_new_path(cr);
        cairo_move_to(cr, rx - hw, ry - hh + arch);
        cairo_curve_to(cr, rx - hw * 0.45, ry - hh - arch, rx + hw * 0.45, ry - hh - arch,
                       rx + hw, ry - hh + arch);
        cairo_line_to(cr, rx + hw, ry + hh + arch);
        cairo_curve_to(cr, rx + hw * 0.45, ry + hh - arch, rx - hw * 0.45, ry + hh - arch,
                       rx - hw, ry + hh + arch);
        cairo_close_path(cr);
        set_rgb24(cr, 0x13294B, 0.28);
        cairo_fill(cr);
        cairo_restore(cr);

        /* Main curved ribbon fill + navy border */
        cairo_new_path(cr);
        cairo_move_to(cr, rx - hw, ry - hh + arch);
        cairo_curve_to(cr, rx - hw * 0.45, ry - hh - arch, rx + hw * 0.45, ry - hh - arch,
                       rx + hw, ry - hh + arch);
        cairo_line_to(cr, rx + hw, ry + hh + arch);
        cairo_curve_to(cr, rx + hw * 0.45, ry + hh - arch, rx - hw * 0.45, ry + hh - arch,
                       rx - hw, ry + hh + arch);
        cairo_close_path(cr);

        cairo_pattern_t *rg = cairo_pattern_create_linear(0.0, ry - hh - arch, 0.0, ry + hh + arch);
        cairo_pattern_add_color_stop_rgb(rg, 0.0, 0.24, 0.68, 1.00);
        cairo_pattern_add_color_stop_rgb(rg, 0.55, 0.10, 0.52, 0.96);
        cairo_pattern_add_color_stop_rgb(rg, 1.0, 0.06, 0.38, 0.82);
        cairo_set_source(cr, rg);
        cairo_fill_preserve(cr);
        cairo_pattern_destroy(rg);
        set_rgb24(cr, 0x13294B, 1.0);
        cairo_set_line_width(cr, 4.0);
        cairo_stroke(cr);

        /* Inner glossy white top curve */
        cairo_new_path(cr);
        cairo_move_to(cr, rx - hw + 12.0, ry - hh + arch + 6.0);
        cairo_curve_to(cr, rx - hw * 0.45, ry - hh - arch + 6.0,
                       rx + hw * 0.45, ry - hh - arch + 6.0,
                       rx + hw - 12.0, ry - hh + arch + 6.0);
        set_rgb24(cr, 0xFFFFFF, 0.42);
        cairo_set_line_width(cr, 3.0);
        cairo_stroke(cr);

        /* Banner title text */
        const char *heading = "PICK A CHARACTER";
        cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
        cairo_set_font_size(cr, 32.0);
        cairo_text_extents_t ext;
        cairo_text_extents(cr, heading, &ext);
        double tx = rx - ext.width * 0.5 - ext.x_bearing;
        double ty = ry + ext.height * 0.5 - 2.0;

        set_rgb24(cr, 0x13294B, 0.85);
        cairo_move_to(cr, tx + 2.5, ty + 3.0);
        cairo_show_text(cr, heading);

        set_rgb24(cr, 0xFFFFFF, 1.0);
        cairo_move_to(cr, tx, ty);
        cairo_show_text(cr, heading);
    }

    /* Center spotlight halo + elliptical podium shadow behind center avatar. */
    {
        cairo_pattern_t *glow = cairo_pattern_create_radial(
            L.center_av_x, 380.0, 20.0,
            L.center_av_x, 380.0, 210.0);
        cairo_pattern_add_color_stop_rgba(glow, 0.0, 1.0, 1.0, 1.0, 0.42);
        cairo_pattern_add_color_stop_rgba(glow, 0.65, 1.0, 1.0, 1.0, 0.14);
        cairo_pattern_add_color_stop_rgba(glow, 1.0, 1.0, 1.0, 1.0, 0.0);
        cairo_set_source(cr, glow);
        cairo_arc(cr, L.center_av_x, 380.0, 210.0, 0.0, 2.0 * POP_GUI_PI);
        cairo_fill(cr);
        cairo_pattern_destroy(glow);

        /* Spotlight podium shadow under center character */
        cairo_save(cr);
        cairo_translate(cr, L.center_av_x, L.center_av_y + 6.0);
        cairo_scale(cr, 1.0, 0.24);
        cairo_arc(cr, 0.0, 0.0, 96.0, 0.0, 2.0 * POP_GUI_PI);
        set_rgb24(cr, 0x13294B, 0.22);
        cairo_fill(cr);
        cairo_arc(cr, 0.0, 0.0, 72.0, 0.0, 2.0 * POP_GUI_PI);
        set_rgb24(cr, 0x1C8CF8, 0.20);
        cairo_fill(cr);
        cairo_restore(cr);
    }

    /* 3 live animated real GAF Poptropica avatars (left, right, center). */
    const PopAvatarLook *center_look = &app->player_look;
    const PopAvatarLook *left_look = &app->player_look;
    const PopAvatarLook *right_look = &app->player_look;
    size_t center_idx = 0;
    if (app->quickpick_count > 0) {
        center_idx = app->selected_quickpick % app->quickpick_count;
        size_t left_idx = (center_idx + app->quickpick_count - 1u) % app->quickpick_count;
        size_t right_idx = (center_idx + 1u) % app->quickpick_count;
        center_look = &app->quickpick_looks[center_idx];
        left_look = &app->quickpick_looks[left_idx];
        right_look = &app->quickpick_looks[right_idx];
    }

    /* Left avatar (smaller, facing right toward center) */
    cairo_save(cr);
    cairo_translate(cr, L.left_av_x, L.left_av_y);
    cairo_scale(cr, 1.65, 1.65);
    draw_avatar(cr, app, 0.0f, 0.0f, false, POP_ANIM_STAND,
                (float)app->sim_elapsed + 0.6f, 0.0f, left_look);
    cairo_restore(cr);

    /* Right avatar (smaller, facing left toward center) */
    cairo_save(cr);
    cairo_translate(cr, L.right_av_x, L.right_av_y);
    cairo_scale(cr, 1.65, 1.65);
    draw_avatar(cr, app, 0.0f, 0.0f, true, POP_ANIM_STAND,
                (float)app->sim_elapsed + 1.3f, 0.0f, right_look);
    cairo_restore(cr);

    /* Center avatar (enlarged & highlighted) */
    cairo_save(cr);
    cairo_translate(cr, L.center_av_x, L.center_av_y);
    cairo_scale(cr, 2.25, 2.25);
    draw_avatar(cr, app, 0.0f, 0.0f, false, POP_ANIM_STAND,
                (float)app->sim_elapsed, 0.0f, center_look);
    cairo_restore(cr);

    /* Left and right chevron arrow buttons (< and >). */
    for (int side = 0; side < 2; side++) {
        double cx = (side == 0) ? L.left_cx : L.right_cx;
        double cy = (side == 0) ? L.left_cy : L.right_cy;
        bool hover = (!app->screenshot_mode &&
                      hypot(app->mouse_x - cx, app->mouse_y - cy) <= L.arrow_r);

        /* Soft drop shadow */
        cairo_arc(cr, cx + 2.0, cy + 4.0, L.arrow_r, 0.0, 2.0 * POP_GUI_PI);
        set_rgb24(cr, 0x13294B, 0.25);
        cairo_fill(cr);

        /* Glossy blue/white circle */
        cairo_arc(cr, cx, cy, L.arrow_r, 0.0, 2.0 * POP_GUI_PI);
        cairo_pattern_t *bg = cairo_pattern_create_linear(0.0, cy - L.arrow_r, 0.0, cy + L.arrow_r);
        if (hover) {
            cairo_pattern_add_color_stop_rgb(bg, 0.0, 0.42, 0.80, 1.00);
            cairo_pattern_add_color_stop_rgb(bg, 1.0, 0.14, 0.56, 0.96);
        } else {
            cairo_pattern_add_color_stop_rgb(bg, 0.0, 0.22, 0.66, 0.99);
            cairo_pattern_add_color_stop_rgb(bg, 1.0, 0.08, 0.42, 0.86);
        }
        cairo_set_source(cr, bg);
        cairo_fill_preserve(cr);
        cairo_pattern_destroy(bg);

        set_rgb24(cr, 0xFFFFFF, 1.0);
        cairo_set_line_width(cr, 5.5);
        cairo_stroke_preserve(cr);
        set_rgb24(cr, 0x13294B, 1.0);
        cairo_set_line_width(cr, 2.8);
        cairo_stroke(cr);

        /* Bold white chevron icon */
        double dir = (side == 0) ? -1.0 : 1.0;
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
        cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
        cairo_new_path(cr);
        cairo_move_to(cr, cx - dir * 8.0, cy - 15.0);
        cairo_line_to(cr, cx + dir * 10.0, cy);
        cairo_line_to(cr, cx - dir * 8.0, cy + 15.0);
        set_rgb24(cr, 0x13294B, 0.50);
        cairo_set_line_width(cr, 8.5);
        cairo_stroke_preserve(cr);
        set_rgb24(cr, 0xFFFFFF, 1.0);
        cairo_set_line_width(cr, 5.5);
        cairo_stroke(cr);
    }

    /* Selected character name badge below the center avatar. */
    {
        const char *cname = (center_look && center_look->id[0]) ? center_look->id : "Poptropican";
        cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
        cairo_set_font_size(cr, 22.0);
        cairo_text_extents_t ext;
        cairo_text_extents(cr, cname, &ext);
        double pw = ext.width + 44.0;
        if (pw < 200.0) pw = 200.0;
        double ph = 38.0;
        double px = L.center_av_x - pw * 0.5;
        double py = 532.0;

        draw_rounded_rect(cr, px + 2.0, py + 3.0, pw, ph, 19.0);
        set_rgb24(cr, 0x13294B, 0.20);
        cairo_fill(cr);

        draw_rounded_rect(cr, px, py, pw, ph, 19.0);
        set_rgb24(cr, 0xFFFFFF, 0.96);
        cairo_fill_preserve(cr);
        set_rgb24(cr, 0x13294B, 1.0);
        cairo_set_line_width(cr, 2.8);
        cairo_stroke(cr);

        set_rgb24(cr, 0x13294B, 1.0);
        cairo_move_to(cr, L.center_av_x - ext.width * 0.5 - ext.x_bearing,
                      py + ph * 0.5 + ext.height * 0.5 - 1.0);
        cairo_show_text(cr, cname);

        /* Subtle pagination dots for the 8 QuickPick characters. */
        if (app->quickpick_count > 1) {
            double dot_gap = 14.0;
            double total_w = (double)(app->quickpick_count - 1u) * dot_gap;
            double dx0 = L.center_av_x - total_w * 0.5;
            double dy = py + ph + 14.0;
            for (size_t i = 0; i < app->quickpick_count; i++) {
                bool sel = (i == center_idx);
                cairo_arc(cr, dx0 + (double)i * dot_gap, dy, sel ? 4.8 : 3.2, 0.0, 2.0 * POP_GUI_PI);
                set_rgb24(cr, sel ? 0x1C8CF8 : 0x13294B, sel ? 1.0 : 0.35);
                cairo_fill(cr);
            }
        }
    }

    /* Big glossy green PLAY NOW button. */
    {
        bool hover = (!app->screenshot_mode &&
                      app->mouse_x >= L.play_x && app->mouse_x <= L.play_x + L.play_w &&
                      app->mouse_y >= L.play_y && app->mouse_y <= L.play_y + L.play_h);

        /* Drop shadow */
        draw_rounded_rect(cr, L.play_x + 2.0, L.play_y + 5.0, L.play_w, L.play_h, 33.0);
        set_rgb24(cr, 0x13294B, 0.30);
        cairo_fill(cr);

        /* Button fill */
        draw_rounded_rect(cr, L.play_x, L.play_y, L.play_w, L.play_h, 33.0);
        cairo_pattern_t *pg = cairo_pattern_create_linear(0.0, L.play_y, 0.0, L.play_y + L.play_h);
        if (hover) {
            cairo_pattern_add_color_stop_rgb(pg, 0.0, 0.58, 0.98, 0.24);
            cairo_pattern_add_color_stop_rgb(pg, 0.55, 0.26, 0.84, 0.14);
            cairo_pattern_add_color_stop_rgb(pg, 1.0, 0.14, 0.66, 0.08);
        } else {
            cairo_pattern_add_color_stop_rgb(pg, 0.0, 0.48, 0.95, 0.18);
            cairo_pattern_add_color_stop_rgb(pg, 0.55, 0.18, 0.76, 0.10);
            cairo_pattern_add_color_stop_rgb(pg, 1.0, 0.10, 0.58, 0.06);
        }
        cairo_set_source(cr, pg);
        cairo_fill_preserve(cr);
        cairo_pattern_destroy(pg);

        /* Crisp white + navy double border */
        set_rgb24(cr, 0xFFFFFF, 0.92);
        cairo_set_line_width(cr, 6.0);
        cairo_stroke_preserve(cr);
        set_rgb24(cr, 0x13294B, 1.0);
        cairo_set_line_width(cr, 3.2);
        cairo_stroke(cr);

        /* Glossy top highlight band */
        draw_rounded_rect(cr, L.play_x + 14.0, L.play_y + 7.0,
                          L.play_w - 28.0, L.play_h * 0.36, 14.0);
        set_rgb24(cr, 0xFFFFFF, 0.32);
        cairo_fill(cr);

        const char *label = "PLAY NOW";
        cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
        cairo_set_font_size(cr, 28.0);
        cairo_text_extents_t ext;
        cairo_text_extents(cr, label, &ext);
        double tx = L.play_x + (L.play_w - ext.width) * 0.5 - ext.x_bearing;
        double ty = L.play_y + (L.play_h + ext.height) * 0.5 - 2.0;

        set_rgb24(cr, 0x0B3D04, 0.85);
        cairo_move_to(cr, tx + 2.0, ty + 2.5);
        cairo_show_text(cr, label);

        set_rgb24(cr, 0xFFFFFF, 1.0);
        cairo_move_to(cr, tx, ty);
        cairo_show_text(cr, label);
    }

    draw_poptropica_cursor(cr, app);
}

static void draw_loading_screen(cairo_t *cr, pop_gui_app_t *app) {
    if (app->loader_bg) {
        int bw = cairo_image_surface_get_width(app->loader_bg);
        int bh = cairo_image_surface_get_height(app->loader_bg);
        if (bw > 0 && bh > 0) {
            double sx = (double)POP_WIN_W / (double)bw;
            double sy = (double)POP_WIN_H / (double)bh;
            double sc = (sx > sy) ? sx : sy;
            double dx = ((double)POP_WIN_W - (double)bw * sc) * 0.5;
            double dy = ((double)POP_WIN_H - (double)bh * sc) * 0.5;
            cairo_save(cr);
            cairo_translate(cr, dx, dy);
            cairo_scale(cr, sc, sc);
            cairo_set_source_surface(cr, app->loader_bg, 0.0, 0.0);
            cairo_paint(cr);
            cairo_restore(cr);
        }
    } else {
        draw_sky_and_sunburst(cr, app->sim_elapsed, (double)POP_WIN_W * 0.5, (double)POP_WIN_H * 0.45);
    }

    /* Centered loading card with progress bar. */
    double cw = 480.0;
    double ch = 132.0;
    double cx = ((double)POP_WIN_W - cw) * 0.5;
    double cy = (double)POP_WIN_H * 0.64;

    draw_rounded_rect(cr, cx + 3.0, cy + 5.0, cw, ch, 22.0);
    set_rgb24(cr, 0x13294B, 0.35);
    cairo_fill(cr);

    draw_rounded_rect(cr, cx, cy, cw, ch, 22.0);
    set_rgb24(cr, 0xFFFFFF, 0.96);
    cairo_fill_preserve(cr);
    set_rgb24(cr, 0x13294B, 1.0);
    cairo_set_line_width(cr, 3.6);
    cairo_stroke(cr);

    draw_rounded_rect(cr, cx + 3.0, cy + 3.0, cw - 6.0, ch - 6.0, 19.0);
    set_rgb24(cr, 0x1C8CF8, 0.90);
    cairo_set_line_width(cr, 2.0);
    cairo_stroke(cr);

    const char *msg = "Loading Home Island...";
    cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_font_size(cr, 24.0);
    cairo_text_extents_t ext;
    cairo_text_extents(cr, msg, &ext);
    set_rgb24(cr, 0x13294B, 1.0);
    cairo_move_to(cr, cx + (cw - ext.width) * 0.5 - ext.x_bearing, cy + 48.0);
    cairo_show_text(cr, msg);

    /* Progress bar track and fill */
    double bx = cx + 44.0;
    double by = cy + 74.0;
    double bw = cw - 88.0;
    double bh = 28.0;

    draw_rounded_rect(cr, bx, by, bw, bh, 14.0);
    set_rgb24(cr, 0xDDEEFF, 1.0);
    cairo_fill_preserve(cr);
    set_rgb24(cr, 0x13294B, 1.0);
    cairo_set_line_width(cr, 2.6);
    cairo_stroke(cr);

    double prog = app->loading_progress;
    if (prog < 0.08) prog = 0.08;
    if (prog > 1.0) prog = 1.0;
    double fw = (bw - 6.0) * prog;
    if (fw < 22.0) fw = 22.0;

    draw_rounded_rect(cr, bx + 3.0, by + 3.0, fw, bh - 6.0, 11.0);
    cairo_pattern_t *fg = cairo_pattern_create_linear(0.0, by, 0.0, by + bh);
    cairo_pattern_add_color_stop_rgb(fg, 0.0, 0.48, 0.95, 0.18);
    cairo_pattern_add_color_stop_rgb(fg, 1.0, 0.14, 0.70, 0.10);
    cairo_set_source(cr, fg);
    cairo_fill(cr);
    cairo_pattern_destroy(fg);

    draw_poptropica_cursor(cr, app);
}

static void render_frame(cairo_t *cr, pop_gui_app_t *app) {
    if (app->screen == POP_GUI_SCREEN_TITLE) {
        draw_title_screen(cr, app);
        return;
    }
    if (app->screen == POP_GUI_SCREEN_LOADING) {
        draw_loading_screen(cr, app);
        return;
    }

    /* Sky gradient fallback behind transparent layer areas. */
    cairo_pattern_t *sky = cairo_pattern_create_linear(0.0, 0.0, 0.0, (double)POP_WIN_H);
    cairo_pattern_add_color_stop_rgb(sky, 0.0, 0.16, 0.66, 0.98);
    cairo_pattern_add_color_stop_rgb(sky, 1.0, 0.65, 0.91, 1.00);
    cairo_set_source(cr, sky);
    cairo_rectangle(cr, 0.0, 0.0, POP_WIN_W, POP_WIN_H);
    cairo_fill(cr);
    cairo_pattern_destroy(sky);

    if (!app->scene_loaded) {
        return;
    }

    float cam_x = app->engine.camera.x;
    float cam_y = app->engine.camera.y;

    /* Pass 1: Scene layers behind characters. */
    for (size_t i = 0; i < app->layer_count; i++) {
        if (!app->layers[i].is_front) {
            draw_gaf_layer(cr, app, &app->layers[i], cam_x, cam_y);
        }
    }

    /* Collectible items: real loaded <item><asset> GAF+PNG artwork, subtle sparkle fallback. */
    for (size_t i = 0; i < app->scene.item_count; i++) {
        if (item_is_collected(app, i)) {
            continue;
        }
        double ix = (double)(app->scene.items[i].x - cam_x);
        double iy = (double)(app->scene.items[i].y - cam_y);
        if (ix < -100.0 || ix > POP_WIN_W + 100.0 || iy < -100.0 || iy > POP_WIN_H + 100.0) {
            continue;
        }
        if (i < app->item_art_count && app->item_art[i].loaded && app->item_art[i].atlas) {
            draw_scene_item_art(cr, &app->item_art[i], ix, iy);
        } else {
            double pulse = 0.72 + 0.28 * sin(app->sim_elapsed * 4.5 + (double)i);
            double r_outer = 9.0 * pulse;
            double r_inner = 2.6 * pulse;
            cairo_save(cr);
            cairo_translate(cr, ix, iy - 12.0);
            cairo_new_path(cr);
            for (int k = 0; k < 8; k++) {
                double a = (double)k * (POP_GUI_PI * 0.25);
                double rad = (k % 2 == 0) ? r_outer : r_inner;
                double sx = cos(a) * rad;
                double sy = sin(a) * rad;
                if (k == 0) cairo_move_to(cr, sx, sy);
                else cairo_line_to(cr, sx, sy);
            }
            cairo_close_path(cr);
            set_rgb24(cr, 0xFFFFFF, 0.90);
            cairo_fill_preserve(cr);
            set_rgb24(cr, 0x1C8CF8, 0.80);
            cairo_set_line_width(cr, 1.4);
            cairo_stroke(cr);
            cairo_restore(cr);
        }
    }

    /* 3. Visible NPCs (movieClip GAF NPCs + real GAF human avatars) and Player avatar. */
    for (size_t i = 0; i < app->engine.npc_count; i++) {
        if (!npc_is_visible(app, i)) {
            continue;
        }
        float sx = app->engine.npcs[i].body.x - cam_x;
        float sy = app->engine.npcs[i].body.y - cam_y;
        if (sx < -160.0f || sx > (float)POP_WIN_W + 160.0f) {
            continue;
        }

        const pop_movieclip_npc_t *mc = find_movieclip_npc(app, i);
        if (mc) {
            draw_movieclip_npc(cr, mc, sx, sy, app->engine.npcs[i].body.facing_left);
        } else {
            PopAvatarLook fallback;
            const PopAvatarLook *look = find_npc_look(app, i, &fallback);
            PopAnimId anim = (fabsf(app->engine.npcs[i].body.vx) > 4.0f)
                                 ? POP_ANIM_WALK
                                 : POP_ANIM_STAND;
            draw_avatar(cr, app, sx, sy, app->engine.npcs[i].body.facing_left,
                        anim, (float)app->sim_elapsed + (float)i * 0.4f, 0.0f, look);
        }
    }

    /* Player avatar. */
    {
        float px = app->engine.player.x - cam_x;
        float py = app->engine.player.y - cam_y;
        PopAnimId panim = POP_ANIM_STAND;
        if (!app->engine.player.grounded) {
            panim = POP_ANIM_JUMP;
        } else if (fabsf(app->engine.player.vx) > 5.0f) {
            panim = POP_ANIM_WALK;
        }
        draw_avatar(cr, app, px, py, app->engine.player.facing_left,
                    panim, (float)app->sim_elapsed,
                    app->spin_active ? app->spin_angle : 0.0f,
                    &app->player_look);
    }

    /* 4. Foreground GAF layer(s) in front of characters. */
    for (size_t i = 0; i < app->layer_count; i++) {
        if (app->layers[i].is_front) {
            draw_gaf_layer(cr, app, &app->layers[i], cam_x, cam_y);
        }
    }

    /* 5. World-space markers: golden ! quest markers above foreground layers. */
    for (size_t i = 0; i < app->engine.npc_count; i++) {
        if (!npc_is_visible(app, i)) {
            continue;
        }
        float sx = app->engine.npcs[i].body.x - cam_x;
        float sy = app->engine.npcs[i].body.y - cam_y;
        if (sx < -160.0f || sx > (float)POP_WIN_W + 160.0f) {
            continue;
        }
        bool npc_speaking = (app->dialog.active && !app->dialog.is_player &&
                             app->dialog.npc_index == i);
        if (!npc_speaking && is_npc_quest_marker_active(app, &app->scene.npcs[i])) {
            double bob = sin(app->sim_elapsed * 4.2 + (double)i) * 4.0;
            double qx = (double)sx;
            double qy = (double)sy - 134.0 + bob;
            cairo_arc(cr, qx, qy, 11.0, 0.0, 2.0 * POP_GUI_PI);
            cairo_set_source_rgb(cr, 1.0, 0.82, 0.14);
            cairo_fill_preserve(cr);
            cairo_set_source_rgb(cr, 0.35, 0.22, 0.02);
            cairo_set_line_width(cr, 2.2);
            cairo_stroke(cr);

            cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
            cairo_set_font_size(cr, 15.0);
            cairo_set_source_rgb(cr, 0.18, 0.10, 0.02);
            cairo_move_to(cr, qx - 3.0, qy + 5.5);
            cairo_show_text(cr, "!");
        }
    }

    /* World-space markers: white/blue door hover and proximity labels. */
    for (size_t i = 0; i < app->scene.door_count; i++) {
        const pop_door_t *d = &app->scene.doors[i];
        double dx = (double)(d->x - cam_x);
        double dy = (double)(d->y - cam_y);
        if (dx < -100.0 || dx > POP_WIN_W + 100.0 || dy < -100.0 || dy > POP_WIN_H + 100.0) {
            continue;
        }
        double dist_mouse = hypot(app->mouse_x - dx, app->mouse_y - dy);
        double dist_player = hypot((double)(app->engine.player.x - d->x),
                                   (double)(app->engine.player.y - d->y));
        if (dist_mouse < 85.0 || dist_player < 110.0) {
            char label[64];
            if (d->label_text.len > 0) {
                copy_pop_str(d->label_text, label, sizeof(label));
            } else {
                copy_pop_str(d->id, label, sizeof(label));
            }
            for (char *p = label; *p; p++) {
                *p = (char)toupper((unsigned char)*p);
            }
            cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
            cairo_set_font_size(cr, 12.5);
            cairo_text_extents_t ext;
            cairo_text_extents(cr, label, &ext);
            double pw = ext.width + 24.0;
            double ph = 26.0;
            double sx = dx - pw * 0.5;
            double sy = dy - 66.0;

            /* Poptropica white-and-blue rounded door sign (#FFFFFF fill, #13294B / #1C8CF8 border). */
            draw_rounded_rect(cr, sx + 2.0, sy + 3.0, pw, ph, 12.0);
            set_rgb24(cr, 0x13294B, 0.25);
            cairo_fill(cr);

            draw_rounded_rect(cr, sx, sy, pw, ph, 12.0);
            set_rgb24(cr, 0xFFFFFF, 1.0);
            cairo_fill_preserve(cr);
            set_rgb24(cr, 0x13294B, 1.0);
            cairo_set_line_width(cr, 2.8);
            cairo_stroke(cr);

            draw_rounded_rect(cr, sx + 2.2, sy + 2.2, pw - 4.4, ph - 4.4, 9.8);
            set_rgb24(cr, 0x1C8CF8, 1.0);
            cairo_set_line_width(cr, 1.6);
            cairo_stroke(cr);

            set_rgb24(cr, 0x13294B, 1.0);
            cairo_move_to(cr, dx - ext.width * 0.5, sy + 17.5);
            cairo_show_text(cr, label);
        }
    }

    /* 6. In-game HUD (top-right 3-bar menu button and expanded vertical menu). */
    draw_poptropica_hud(cr, app);

    /* 7. Comic word balloons and conversation choice buttons (above HUD and markers). */
    draw_word_balloon(cr, app, cam_x, cam_y);

    /* 8. Toast notification (top-left, clear of active word balloons). */
    if (app->toast_timer > 0.0 && app->toast[0]) {
        cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
        cairo_set_font_size(cr, 13.0);
        cairo_text_extents_t ext;
        cairo_text_extents(cr, app->toast, &ext);
        double tw = ext.width + 26.0;
        double th = 28.0;
        double tx = 16.0;
        double ty = 12.0;
        draw_rounded_rect(cr, tx, ty, tw, th, 10.0);
        cairo_set_source_rgba(cr, 0.10, 0.45, 0.25, 0.90);
        cairo_fill_preserve(cr);
        cairo_set_source_rgb(cr, 0.65, 0.98, 0.78);
        cairo_set_line_width(cr, 1.5);
        cairo_stroke(cr);

        cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
        cairo_move_to(cr, tx + 13.0, ty + 19.0);
        cairo_show_text(cr, app->toast);
    }

    /* Island Map modal overlay. */
    draw_island_map_overlay(cr, app);

    /* Award Item modal overlay. */
    draw_award_item_overlay(cr, app);

    /* Custom Poptropica cursor (lime-green directional arrow / white-blue hand). */
    draw_poptropica_cursor(cr, app);
}

/* =========================================================================
 * Real Poptropica Platforming Physics (bitmap_hits.gaf)
 * ========================================================================= */

static void trigger_bounce_pad(pop_gui_app_t *app, pop_body_t *pl, float surface_y) {
    pl->y = surface_y;
    pl->vy = (app->scene_bounce_vy < -400.0f) ? app->scene_bounce_vy : -1000.0f;
    pl->grounded = false;
    app->climbing = false;
    app->spin_active = true;
    app->spin_angle = 0.0f;
}

static void resolve_player_hit_mask(pop_gui_app_t *app, float prev_x, float prev_y) {
    pop_body_t *pl = &app->engine.player;
    float left = app->scene.bounds.left + 20.0f;
    float right = app->scene.bounds.right - 20.0f;
    if (right > left) {
        if (pl->x < left) { pl->x = left; pl->vx = 0.0f; }
        if (pl->x > right) { pl->x = right; pl->vx = 0.0f; }
    }

    if (app->hit_mask && app->hit_w > 0 && app->hit_h > 0) {
        float probe_dx = (pl->x >= prev_x) ? 12.0f : -12.0f;
        if (hit_mask_sample(app, pl->x + probe_dx, pl->y - 24.0f) == POP_GUI_HIT_WALL ||
            hit_mask_sample(app, pl->x + probe_dx, pl->y - 52.0f) == POP_GUI_HIT_WALL ||
            hit_mask_sample(app, pl->x, pl->y - 34.0f) == POP_GUI_HIT_WALL) {
            pl->x = prev_x;
            pl->vx = 0.0f;
        }

        if (pl->vy < 0.0f) {
            uint8_t head_hit = hit_mask_sample(app, pl->x, pl->y - 74.0f);
            uint8_t upper_hit = hit_mask_sample(app, pl->x, pl->y - 62.0f);
            if (head_hit == POP_GUI_HIT_CEILING || head_hit == POP_GUI_HIT_WALL ||
                upper_hit == POP_GUI_HIT_CEILING) {
                pl->y = prev_y;
                pl->vy = 40.0f;
            }
        }

        app->in_water = (hit_mask_sample(app, pl->x, pl->y - 24.0f) == POP_GUI_HIT_WATER ||
                         hit_mask_sample(app, pl->x, pl->y - 6.0f) == POP_GUI_HIT_WATER);

        if (app->climbing && !is_on_climb_surface(app, pl->x, pl->y)) {
            app->climbing = false;
        }

        if (!app->climbing && pl->vy >= 0.0f) {
            float scan_top = prev_y - 12.0f;
            float scan_bot = pl->y + 6.0f;
            float land_y = 0.0f;
            uint8_t land_kind = POP_GUI_HIT_EMPTY;
            if (find_surface_below(app, pl->x, scan_top, scan_bot, &land_y, &land_kind)) {
                if (land_kind == POP_GUI_HIT_BOUNCE) {
                    trigger_bounce_pad(app, pl, land_y);
                } else {
                    pl->y = land_y;
                    pl->vy = 0.0f;
                    pl->grounded = true;
                }
            } else {
                uint8_t foot_hit = hit_mask_sample(app, pl->x, pl->y);
                uint8_t shin_hit = hit_mask_sample(app, pl->x, pl->y - 16.0f);
                if (foot_hit == POP_GUI_HIT_BOUNCE && shin_hit != POP_GUI_HIT_BOUNCE) {
                    trigger_bounce_pad(app, pl, pl->y);
                } else if (foot_hit == POP_GUI_HIT_PLATFORM && shin_hit != POP_GUI_HIT_PLATFORM) {
                    float sy = pl->y;
                    while (sy > prev_y - 16.0f &&
                           hit_mask_sample(app, pl->x, sy - 2.0f) == POP_GUI_HIT_PLATFORM) {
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

    if (pl->y >= app->floor_y) {
        pl->y = app->floor_y;
        pl->vy = 0.0f;
        pl->grounded = true;
    }
}

static void step_player_physics_tick(pop_gui_app_t *app, float dt, bool want_kb_jump) {
    pop_body_t *pl = &app->engine.player;
    pl->prev_x = pl->x;
    pl->prev_y = pl->y;

    bool controls_enabled = (!app->map_open && !app->dialog.active && !app->award.active);
    bool move_to_target = false;
    float target_dx = 0.0f;
    bool air_steer_active = false;
    float air_dx = 0.0f;
    bool trigger_jump = false;
    bool ballistic_jump = false;
    float jump_dx = 0.0f;
    float jump_dy = 0.0f;

    bool on_climb = (app->hit_mask != NULL && is_on_climb_surface(app, pl->x, pl->y));
    float climb_dir_y = 0.0f;
    float climb_dir_x = 0.0f;

    if (controls_enabled) {
        int kb_dir = 0;
        if (app->key_left) {
            kb_dir -= 1;
            app->has_walk_target = false;
            app->pending_action = POP_ACT_NONE;
        }
        if (app->key_right) {
            kb_dir += 1;
            app->has_walk_target = false;
            app->pending_action = POP_ACT_NONE;
        }

        if (on_climb) {
            if (app->key_up) climb_dir_y -= 1.0f;
            if (app->key_down) climb_dir_y += 1.0f;
            climb_dir_x = (float)kb_dir;
            if (climb_dir_y == 0.0f && app->has_walk_target) {
                float pdx = app->walk_target_x - pl->x;
                float pdy = app->walk_target_y - (pl->y - 34.0f);
                if (fabsf(pdy) > 36.0f && fabsf(pdx) < 95.0f) {
                    climb_dir_y = (pdy < 0.0f) ? -1.0f : 1.0f;
                }
                if (fabsf(pdx) > 22.0f) {
                    climb_dir_x = (pdx < 0.0f) ? -1.0f : 1.0f;
                }
            }
            if (!app->climbing && climb_dir_y != 0.0f) {
                app->climbing = true;
                pl->grounded = false;
                app->spin_active = false;
                app->spin_angle = 0.0f;
            }
        } else {
            app->climbing = false;
        }

        if (app->climbing) {
            if (app->key_jump && want_kb_jump) {
                app->climbing = false;
                pl->vy = POP_GUI_JUMP_VEL;
                pl->vx = climb_dir_x * 260.0f;
                pl->grounded = false;
            } else {
                pl->vx = climb_dir_x * 140.0f;
                pl->vy = climb_dir_y * 260.0f;
                if (climb_dir_x < -0.1f) pl->facing_left = true;
                else if (climb_dir_x > 0.1f) pl->facing_left = false;
                pl->x += pl->vx * dt;
                pl->y += pl->vy * dt;
                if (pl->y < app->scene.bounds.top) {
                    pl->y = app->scene.bounds.top;
                    if (pl->vy < 0.0f) pl->vy = 0.0f;
                }
                resolve_player_hit_mask(app, pl->prev_x, pl->prev_y);
                return;
            }
        }

        if (kb_dir != 0) {
            move_to_target = true;
            target_dx = (float)kb_dir * POP_GUI_MOVE_FACTOR_X;
            air_steer_active = true;
            air_dx = target_dx;
        } else if (app->has_walk_target) {
            float dx = app->walk_target_x - pl->x;
            float dy = app->walk_target_y - pl->y;
            if (fabsf(dx) <= POP_GUI_DEADZONE_X) {
                app->has_walk_target = false;
                pop_gui_action_kind_t act = app->pending_action;
                size_t idx = app->pending_index;
                app->pending_action = POP_ACT_NONE;
                if (act == POP_ACT_NPC) {
                    start_npc_dialog(app, idx);
                } else if (act == POP_ACT_ITEM) {
                    pickup_item(app, idx);
                } else if (act == POP_ACT_DOOR) {
                    trigger_door(app, idx);
                }
            } else {
                move_to_target = true;
                target_dx = dx;
                air_steer_active = true;
                air_dx = dx;
            }
            if (pl->grounded && -dy > POP_GUI_DEADZONE_Y &&
                fabsf(-dy / (fabsf(dx) + 1.0f)) > 0.5f) {
                trigger_jump = true;
                ballistic_jump = true;
                jump_dx = dx;
                jump_dy = dy;
            }
        }

        if (want_kb_jump && (pl->grounded || app->in_water)) {
            trigger_jump = true;
            ballistic_jump = false;
        }
    } else if (app->climbing) {
        pl->vx = 0.0f;
        pl->vy = 0.0f;
        return;
    }

    if (pl->grounded) {
        if (move_to_target) {
            float factor = clampf_gui(target_dx / POP_GUI_MOVE_FACTOR_X, -1.0f, 1.0f);
            float max_vx = POP_GUI_MAX_VEL_X * fmaxf(0.5f, fabsf(factor));
            if ((factor > 0.0f && pl->vx < 0.0f) || (factor < 0.0f && pl->vx > 0.0f)) {
                pl->vx *= POP_GUI_VEL_DAMPEN;
            }
            if (fabsf(pl->vx) < POP_GUI_MIN_RUN_VEL) {
                pl->vx = (factor < 0.0f) ? -POP_GUI_MIN_RUN_VEL : POP_GUI_MIN_RUN_VEL;
            }
            pl->vx += factor * POP_GUI_BASE_ACCEL * dt;
            pl->vx = clampf_gui(pl->vx, -max_vx, max_vx);
        } else {
            float decel = POP_GUI_FRICTION_STOP * dt;
            if (fabsf(pl->vx) <= decel) {
                pl->vx = 0.0f;
            } else if (pl->vx > 0.0f) {
                pl->vx -= decel;
            } else {
                pl->vx += decel;
            }
        }
    } else if (air_steer_active) {
        pl->vx = clampf_gui(
            clampf_gui(air_dx, -POP_GUI_MOVE_FACTOR_X, POP_GUI_MOVE_FACTOR_X) * POP_GUI_AIR_STEER_SCALE,
            -POP_GUI_MAX_AIR_VEL_X, POP_GUI_MAX_AIR_VEL_X
        );
    }

    if (trigger_jump && (pl->grounded || app->in_water)) {
        if (app->in_water && !pl->grounded) {
            pl->vy = -560.0f;
            pl->grounded = false;
            app->spin_active = false;
            app->spin_angle = 0.0f;
        } else if (ballistic_jump) {
            float d = fabsf(jump_dx) + 32.0f;
            float h = fmaxf(60.0f, -jump_dy);
            float v = clampf_gui(sqrtf(2.0f * POP_GUI_GRAVITY * h + 180000.0f), 620.0f, 950.0f);
            float v2 = v * v;
            float v4 = v2 * v2;
            float disc = fabsf(v4 - POP_GUI_GRAVITY * (POP_GUI_GRAVITY * d * d + 2.0f * h * v2));
            float angle = atanf((v2 + sqrtf(disc)) / (POP_GUI_GRAVITY * d));
            pl->vx = cosf(angle) * v * (jump_dx < 0.0f ? -1.0f : 1.0f);
            pl->vy = -sinf(angle) * v;
            pl->grounded = false;
            app->spin_active = (fabsf(jump_dx) >= POP_GUI_SPIN_MIN_DX);
            app->spin_angle = 0.0f;
        } else {
            pl->vy = POP_GUI_JUMP_VEL;
            pl->grounded = false;
            app->spin_active = (fabsf(target_dx) >= POP_GUI_SPIN_MIN_DX);
            app->spin_angle = 0.0f;
        }
    }

    if (pl->vx < -POP_GUI_WALK_SPEED) {
        pl->facing_left = true;
    } else if (pl->vx > POP_GUI_WALK_SPEED) {
        pl->facing_left = false;
    }

    if (app->in_water) {
        float water_grav = POP_GUI_GRAVITY * 0.25f;
        pl->vy += water_grav * dt;
        if (hit_mask_sample(app, pl->x, pl->y - 28.0f) == POP_GUI_HIT_WATER) {
            pl->vy -= 480.0f * dt;
        }
        if (app->key_up) pl->vy = fminf(pl->vy, -240.0f);
        if (app->key_down) pl->vy = fmaxf(pl->vy, 200.0f);
        pl->vx *= 0.90f;
        pl->vy = clampf_gui(pl->vy * 0.94f, -560.0f, 320.0f);
    } else {
        pl->vy = fminf(pl->vy + POP_GUI_GRAVITY * dt, POP_GUI_MAX_FALL);
    }

    pl->x += pl->vx * dt;
    pl->y += pl->vy * dt;

    if (pl->y < app->scene.bounds.top) {
        pl->y = app->scene.bounds.top;
        if (pl->vy < 0.0f) pl->vy = 0.0f;
    }

    resolve_player_hit_mask(app, pl->prev_x, pl->prev_y);
    if (pl->grounded) {
        app->spin_active = false;
        app->spin_angle = 0.0f;
    } else if (app->spin_active) {
        app->spin_angle += POP_GUI_SPIN_DEG_PER_SEC * dt;
        if (app->spin_angle >= 360.0f) {
            app->spin_angle -= 360.0f;
        }
    }
}

/* =========================================================================
 * GTK3 Event Handlers & 60 FPS Tick Loop
 * ========================================================================= */

static gboolean on_draw(GtkWidget *widget, cairo_t *cr, gpointer user_data) {
    (void)widget;
    pop_gui_app_t *app = (pop_gui_app_t *)user_data;
    render_frame(cr, app);
    return FALSE;
}

static void perform_interact(pop_gui_app_t *app) {
    if (app->award.active) {
        equip_adventurer_outfit(app);
        close_award_popup(app);
        return;
    }
    if (app->dialog.active) {
        if (app->dialog.showing_choices) {
            if (app->dialog.choice_count > 0) {
                select_dialog_choice(app, 0);
            }
        } else {
            advance_dialog(app);
        }
        return;
    }
    if (app->map_open) {
        return;
    }

    float px = app->engine.player.x;
    float py = app->engine.player.y;

    /* 1. Nearest uncollected item within 130px. */
    for (size_t i = 0; i < app->scene.item_count; i++) {
        if (item_is_collected(app, i)) {
            continue;
        }
        if (hypotf(app->scene.items[i].x - px, app->scene.items[i].y - py) < 130.0f) {
            pickup_item(app, i);
            return;
        }
    }

    /* 2. Nearest visible NPC within 140px. */
    size_t best_npc = app->engine.npc_count;
    float best_d = 140.0f;
    for (size_t i = 0; i < app->engine.npc_count; i++) {
        if (!npc_is_visible(app, i)) {
            continue;
        }
        float d = hypotf(app->engine.npcs[i].body.x - px, app->engine.npcs[i].body.y - py);
        if (d < best_d) {
            best_d = d;
            best_npc = i;
        }
    }
    if (best_npc < app->engine.npc_count) {
        start_npc_dialog(app, best_npc);
        return;
    }

    /* 3. Nearest door within 140px. */
    size_t best_door = app->scene.door_count;
    best_d = 140.0f;
    for (size_t i = 0; i < app->scene.door_count; i++) {
        float d = hypotf(app->scene.doors[i].x - px, app->scene.doors[i].y - py);
        if (d < best_d) {
            best_d = d;
            best_door = i;
        }
    }
    if (best_door < app->scene.door_count) {
        trigger_door(app, best_door);
    }
}

static gboolean on_tick(gpointer user_data) {
    pop_gui_app_t *app = (pop_gui_app_t *)user_data;
    const float dt = (float)(1.0 / 60.0);
    app->sim_elapsed += (double)dt;

    if (app->screen == POP_GUI_SCREEN_TITLE) {
        if (app->canvas) {
            gtk_widget_queue_draw(app->canvas);
        }
        return G_SOURCE_CONTINUE;
    }

    if (app->screen == POP_GUI_SCREEN_LOADING) {
        app->loading_timer += (double)dt;
        app->loading_progress = app->loading_timer / 0.45;
        if (!app->loading_scene_triggered && app->loading_timer >= 0.10) {
            app->loading_scene_triggered = true;
            if (!gui_load_scene(app, app->pending_island, app->pending_scene)) {
                app->screen = POP_GUI_SCREEN_TITLE;
            }
        } else if (app->loading_scene_triggered && app->loading_timer >= 0.45) {
            app->screen = POP_GUI_SCREEN_WORLD;
        }
        if (app->canvas) {
            gtk_widget_queue_draw(app->canvas);
        }
        return G_SOURCE_CONTINUE;
    }

    if (!app->scene_loaded) {
        return G_SOURCE_CONTINUE;
    }
    if (app->toast_timer > 0.0) {
        app->toast_timer -= (double)dt;
        if (app->toast_timer < 0.0) {
            app->toast_timer = 0.0;
        }
    }
    if (app->dialog.active && !app->dialog.showing_choices && app->dialog.auto_timer > 0.0) {
        app->dialog.auto_timer -= (double)dt;
        if (app->dialog.auto_timer <= 0.0) {
            app->dialog.auto_timer = 0.0;
            advance_dialog(app);
        }
    }

    bool want_kb_jump = app->key_jump || app->jump_edge;
    app->jump_edge = false;
    step_player_physics_tick(app, dt, want_kb_jump);

    /* Patrol human NPCs within their range_x. */
    for (size_t i = 0; i < app->engine.npc_count && i < app->scene.npc_count; i++) {
        pop_npc_sim_t *npc = &app->engine.npcs[i];
        if (npc->range_x <= 4.0f || pop_str_eq(app->scene.npcs[i].variant, "movieclip")) {
            npc->body.vx = 0.0f;
            continue;
        }
        float speed = 55.0f;
        npc->body.vx = npc->patrol_dir * speed;
        npc->body.x += npc->body.vx * dt;
        if (npc->body.x > npc->home_x + npc->range_x) {
            npc->body.x = npc->home_x + npc->range_x;
            npc->patrol_dir = -1.0f;
        } else if (npc->body.x < npc->home_x - npc->range_x) {
            npc->body.x = npc->home_x - npc->range_x;
            npc->patrol_dir = 1.0f;
        }
        npc->body.facing_left = (npc->patrol_dir < 0.0f);
    }

    /* Smooth camera follow toward player. */
    pop_camera_t *cam = &app->engine.camera;
    float target_cx = app->engine.player.x - cam->view_w * 0.5f;
    float target_cy = app->engine.player.y - cam->view_h * 0.72f;
    cam->x += (target_cx - cam->x) * 0.14f;
    cam->y += (target_cy - cam->y) * 0.14f;
    clamp_camera_to_scene(app, cam);

    if (app->canvas) {
        gtk_widget_queue_draw(app->canvas);
    }
    return G_SOURCE_CONTINUE;
}

static void on_canvas_realize(GtkWidget *widget, gpointer user_data) {
    (void)user_data;
    GdkWindow *gw = gtk_widget_get_window(widget);
    if (!gw) {
        return;
    }
    GdkDisplay *disp = gdk_window_get_display(gw);
    GdkCursor *blank = gdk_cursor_new_for_display(disp, GDK_BLANK_CURSOR);
    if (blank) {
        gdk_window_set_cursor(gw, blank);
        g_object_unref(blank);
    }
}

static gboolean on_enter_notify(GtkWidget *widget, GdkEventCrossing *ev, gpointer user_data) {
    (void)widget;
    pop_gui_app_t *app = (pop_gui_app_t *)user_data;
    app->cursor_inside = true;
    app->mouse_x = ev->x;
    app->mouse_y = ev->y;
    return FALSE;
}

static gboolean on_leave_notify(GtkWidget *widget, GdkEventCrossing *ev, gpointer user_data) {
    (void)widget;
    (void)ev;
    pop_gui_app_t *app = (pop_gui_app_t *)user_data;
    app->cursor_inside = false;
    return FALSE;
}

static gboolean on_motion(GtkWidget *widget, GdkEventMotion *ev, gpointer user_data) {
    (void)widget;
    pop_gui_app_t *app = (pop_gui_app_t *)user_data;
    app->cursor_inside = true;
    app->mouse_x = ev->x;
    app->mouse_y = ev->y;
    return FALSE;
}

static void handle_hud_menu_action(pop_gui_app_t *app, size_t idx) {
    app->menu_open = false;
    switch (idx) {
        case 0: { /* Quest */
            char msg[256];
            snprintf(msg, sizeof(msg), "Active Island: %s (%s)", app->island, app->scene_name);
            show_toast(app, msg);
            break;
        }
        case 1: { /* Character */
            if (app->quickpick_count > 0) {
                app->selected_quickpick = (app->selected_quickpick + 1u) % app->quickpick_count;
                app->player_look = app->quickpick_looks[app->selected_quickpick];
                char msg[128];
                snprintf(msg, sizeof(msg), "Look: %s",
                         app->player_look.id[0] ? app->player_look.id : "Poptropican");
                show_toast(app, msg);
            }
            break;
        }
        case 2: /* Map */
            app->map_open = true;
            break;
        case 3: /* House */
            if (!gui_load_scene(app, "hub", "ameliaHouse")) {
                gui_load_scene(app, "hub", "homeHub");
            }
            break;
        case 4: /* Arcade */
            if (!gui_load_scene(app, "hub", "starcade")) {
                gui_load_scene(app, "hub", "homeHub");
            }
            break;
        default:
            break;
    }
}

static gboolean on_button_press(GtkWidget *widget, GdkEventButton *ev, gpointer user_data) {
    (void)widget;
    pop_gui_app_t *app = (pop_gui_app_t *)user_data;
    if (ev->button != 1) {
        return FALSE;
    }
    app->mouse_x = ev->x;
    app->mouse_y = ev->y;

    if (app->screen == POP_GUI_SCREEN_LOADING) {
        return TRUE;
    }

    if (app->screen == POP_GUI_SCREEN_TITLE) {
        pop_title_layout_t L;
        compute_title_layout(&L);
        if (hypot(ev->x - L.left_cx, ev->y - L.left_cy) <= L.arrow_r + 6.0 ||
            (ev->x >= L.left_av_x - 75.0 && ev->x <= L.left_av_x + 75.0 &&
             ev->y >= L.left_av_y - 210.0 && ev->y <= L.left_av_y + 16.0)) {
            title_cycle_character(app, -1);
            return TRUE;
        }
        if (hypot(ev->x - L.right_cx, ev->y - L.right_cy) <= L.arrow_r + 6.0 ||
            (ev->x >= L.right_av_x - 75.0 && ev->x <= L.right_av_x + 75.0 &&
             ev->y >= L.right_av_y - 210.0 && ev->y <= L.right_av_y + 16.0)) {
            title_cycle_character(app, 1);
            return TRUE;
        }
        if (ev->x >= L.play_x && ev->x <= L.play_x + L.play_w &&
            ev->y >= L.play_y && ev->y <= L.play_y + L.play_h) {
            title_begin_play(app);
            return TRUE;
        }
        return TRUE;
    }

    if (app->award.active) {
        pop_award_layout_t L;
        compute_award_layout(&L);
        if (ev->x >= L.cost_x && ev->x <= L.cost_x + L.cost_w &&
            ev->y >= L.cost_y && ev->y <= L.cost_y + L.cost_h) {
            equip_adventurer_outfit(app);
            close_award_popup(app);
            return TRUE;
        }
        if (ev->x >= L.ok_x && ev->x <= L.ok_x + L.ok_w &&
            ev->y >= L.ok_y && ev->y <= L.ok_y + L.ok_h) {
            close_award_popup(app);
            return TRUE;
        }
        if (ev->x < L.card_x || ev->x > L.card_x + L.card_w ||
            ev->y < L.card_y || ev->y > L.card_y + L.card_h) {
            close_award_popup(app);
        }
        return TRUE;
    }

    if (app->map_open) {
        double mw = 960.0;
        double mh = 610.0;
        double mx = (POP_WIN_W - mw) * 0.5;
        double my = (POP_WIN_H - mh) * 0.5;
        int cols = 5;
        double pad = 14.0;
        double cw = (mw - 60.0 - pad * (cols - 1)) / (double)cols;
        double ch = 118.0;
        double start_x = mx + 30.0;
        double start_y = my + 64.0;

        for (size_t i = 0; i < k_gui_island_count; i++) {
            int col = (int)(i % (size_t)cols);
            int row = (int)(i / (size_t)cols);
            double cx = start_x + (double)col * (cw + pad);
            double cy = start_y + (double)row * (ch + pad);
            if (ev->x >= cx && ev->x <= cx + cw && ev->y >= cy && ev->y <= cy + ch) {
                gui_load_scene(app, k_gui_islands[i].island, k_gui_islands[i].entry_scene);
                return TRUE;
            }
        }
        if (ev->x < mx || ev->x > mx + mw || ev->y < my || ev->y > my + mh) {
            app->map_open = false;
        }
        return TRUE;
    }

    /* 2. Active word balloon and conversation choice buttons (above HUD). */
    if (app->dialog.active) {
        if (app->dialog.showing_choices) {
            for (size_t i = 0; i < app->dialog.choice_count; i++) {
                const pop_gui_rect_t *r = &app->dialog.choice_rects[i];
                if (ev->x >= r->x && ev->x <= r->x + r->w &&
                    ev->y >= r->y && ev->y <= r->y + r->h) {
                    select_dialog_choice(app, i);
                    return TRUE;
                }
            }
            return TRUE;
        }
        advance_dialog(app);
        return TRUE;
    }

    /* 3. Top-right 3-bar Poptropica HUD menu toggle button and vertical menu items. */
    if (ev->x >= (double)POP_WIN_W - 56.0 && ev->x <= (double)POP_WIN_W - 8.0 &&
        ev->y >= 8.0 && ev->y <= 52.0) {
        app->menu_open = !app->menu_open;
        return TRUE;
    }

    if (app->menu_open) {
        double item_w = 132.0;
        double item_h = 38.0;
        double item_gap = 8.0;
        double mx = (double)POP_WIN_W - item_w - 16.0;
        double my = 56.0;
        for (size_t i = 0; i < k_hud_menu_count; i++) {
            double iy = my + (double)i * (item_h + item_gap);
            if (ev->x >= mx && ev->x <= mx + item_w &&
                ev->y >= iy && ev->y <= iy + item_h) {
                handle_hud_menu_action(app, i);
                return TRUE;
            }
        }
        app->menu_open = false;
    }

    float wx = (float)ev->x + app->engine.camera.x;
    float wy = (float)ev->y + app->engine.camera.y;

    /* 4. World interactive entities in reverse draw order: doors -> NPCs -> items. */
    for (size_t i = 0; i < app->scene.door_count; i++) {
        float dx = app->scene.doors[i].x;
        float dy = app->scene.doors[i].y;
        if (hypotf(wx - dx, wy - dy) < 75.0f) {
            if (fabsf(app->engine.player.x - dx) < 110.0f) {
                trigger_door(app, i);
            } else {
                app->has_walk_target = true;
                app->walk_target_x = dx;
                app->walk_target_y = dy;
                app->pending_action = POP_ACT_DOOR;
                app->pending_index = i;
            }
            return TRUE;
        }
    }

    for (size_t i = 0; i < app->engine.npc_count; i++) {
        if (!npc_is_visible(app, i)) {
            continue;
        }
        float nx = app->engine.npcs[i].body.x;
        float ny = app->engine.npcs[i].body.y;
        if (fabsf(wx - nx) < 42.0f && wy >= ny - 105.0f && wy <= ny + 18.0f) {
            if (fabsf(app->engine.player.x - nx) < 140.0f) {
                start_npc_dialog(app, i);
            } else {
                app->has_walk_target = true;
                app->walk_target_x = nx;
                app->walk_target_y = ny;
                app->pending_action = POP_ACT_NPC;
                app->pending_index = i;
            }
            return TRUE;
        }
    }

    for (size_t i = 0; i < app->scene.item_count; i++) {
        if (item_is_collected(app, i)) {
            continue;
        }
        if (hypotf(wx - app->scene.items[i].x, wy - app->scene.items[i].y) < 55.0f) {
            app->has_walk_target = true;
            app->walk_target_x = app->scene.items[i].x;
            app->walk_target_y = app->scene.items[i].y;
            app->pending_action = POP_ACT_ITEM;
            app->pending_index = i;
            return TRUE;
        }
    }

    /* Walk/jump toward clicked point. */
    app->has_walk_target = true;
    app->walk_target_x = wx;
    app->walk_target_y = wy;
    app->pending_action = POP_ACT_NONE;
    if (wy < app->engine.player.y - 90.0f) {
        app->jump_edge = true;
    }
    return TRUE;
}

static gboolean on_key_press(GtkWidget *widget, GdkEventKey *ev, gpointer user_data) {
    (void)widget;
    pop_gui_app_t *app = (pop_gui_app_t *)user_data;

    if (app->screen == POP_GUI_SCREEN_TITLE) {
        switch (ev->keyval) {
            case GDK_KEY_a:
            case GDK_KEY_A:
            case GDK_KEY_Left:
                title_cycle_character(app, -1);
                return TRUE;
            case GDK_KEY_d:
            case GDK_KEY_D:
            case GDK_KEY_Right:
                title_cycle_character(app, 1);
                return TRUE;
            case GDK_KEY_Return:
            case GDK_KEY_space:
                title_begin_play(app);
                return TRUE;
            case GDK_KEY_Escape:
                if (gtk_main_level() > 0) {
                    gtk_main_quit();
                }
                return TRUE;
            default:
                return TRUE;
        }
    }

    if (app->screen == POP_GUI_SCREEN_LOADING) {
        if (ev->keyval == GDK_KEY_Escape && gtk_main_level() > 0) {
            gtk_main_quit();
        }
        return TRUE;
    }

    switch (ev->keyval) {
        case GDK_KEY_a:
        case GDK_KEY_A:
        case GDK_KEY_Left:
            app->key_left = true;
            return TRUE;
        case GDK_KEY_d:
        case GDK_KEY_D:
        case GDK_KEY_Right:
            app->key_right = true;
            return TRUE;
        case GDK_KEY_w:
        case GDK_KEY_W:
        case GDK_KEY_Up:
            app->key_up = true;
            app->key_jump = true;
            app->jump_edge = true;
            return TRUE;
        case GDK_KEY_s:
        case GDK_KEY_S:
        case GDK_KEY_Down:
            app->key_down = true;
            return TRUE;
        case GDK_KEY_space:
            if (app->dialog.active) {
                if (!app->dialog.showing_choices) {
                    advance_dialog(app);
                }
                return TRUE;
            }
            app->key_jump = true;
            app->jump_edge = true;
            return TRUE;
        case GDK_KEY_e:
        case GDK_KEY_E:
        case GDK_KEY_Return:
            perform_interact(app);
            return TRUE;
        case GDK_KEY_m:
        case GDK_KEY_M:
            if (app->award.active) {
                return TRUE;
            }
            app->map_open = !app->map_open;
            app->menu_open = false;
            return TRUE;
        case GDK_KEY_Escape:
            if (app->award.active) {
                close_award_popup(app);
            } else if (app->map_open) {
                app->map_open = false;
            } else if (app->dialog.active) {
                app->dialog.active = false;
            } else if (app->menu_open) {
                app->menu_open = false;
            } else {
                if (gtk_main_level() > 0) {
                    gtk_main_quit();
                }
            }
            return TRUE;
        default:
            return FALSE;
    }
}

static gboolean on_key_release(GtkWidget *widget, GdkEventKey *ev, gpointer user_data) {
    (void)widget;
    pop_gui_app_t *app = (pop_gui_app_t *)user_data;

    switch (ev->keyval) {
        case GDK_KEY_a:
        case GDK_KEY_A:
        case GDK_KEY_Left:
            app->key_left = false;
            return TRUE;
        case GDK_KEY_d:
        case GDK_KEY_D:
        case GDK_KEY_Right:
            app->key_right = false;
            return TRUE;
        case GDK_KEY_w:
        case GDK_KEY_W:
        case GDK_KEY_Up:
            app->key_up = false;
            app->key_jump = false;
            return TRUE;
        case GDK_KEY_s:
        case GDK_KEY_S:
        case GDK_KEY_Down:
            app->key_down = false;
            return TRUE;
        case GDK_KEY_space:
            app->key_jump = false;
            return TRUE;
        default:
            return FALSE;
    }
}

/* =========================================================================
 * Public Entry Points
 * ========================================================================= */

static bool app_init(pop_gui_app_t *app, const char *assets_dir, bool screenshot_mode) {
    memset(app, 0, sizeof(*app));
    app->screenshot_mode = screenshot_mode;
    snprintf(app->assets_dir, sizeof(app->assets_dir), "%s",
             (assets_dir && assets_dir[0]) ? assets_dir : POP_CLI_DEFAULT_ASSETS);

    if (!pop_arena_init(&app->scene_arena, 4u * 1024u * 1024u)) {
        return false;
    }
    if (!pop_arena_init(&app->gaf_arena, 8u * 1024u * 1024u)) {
        pop_arena_destroy(&app->scene_arena);
        return false;
    }
    if (!pop_arena_init(&app->rig_arena, 2u * 1024u * 1024u)) {
        pop_arena_destroy(&app->gaf_arena);
        pop_arena_destroy(&app->scene_arena);
        return false;
    }
    if (!pop_arena_init(&app->part_arena, 8u * 1024u * 1024u)) {
        pop_arena_destroy(&app->rig_arena);
        pop_arena_destroy(&app->gaf_arena);
        pop_arena_destroy(&app->scene_arena);
        return false;
    }

    pop_rig_init_defaults(&app->rig);
    pop_anim_init_defaults(&app->rig_arena, &app->anims);
    pop_avatar_look_init_defaults(&app->player_look);

    /* Load real Poptropica human rig bundle. */
    {
        char rig_path[POP_GUI_PATH_MAX + 128];
        snprintf(rig_path, sizeof(rig_path),
                 "%s/resources/data/entity/character/variants/human.bundle.xml",
                 app->assets_dir);
        (void)pop_assets_ensure_path(app->assets_dir, rig_path);
        size_t rlen = 0;
        uint8_t *rbytes = read_whole_file(rig_path, 1024u * 1024u, &rlen);
        if (rbytes) {
            pop_arena_t tmp;
            if (pop_arena_init(&tmp, 256u * 1024u)) {
                pop_rig_parse_bundle(&tmp, (const char *)rbytes, rlen, &app->rig);
                pop_arena_destroy(&tmp);
            }
            free(rbytes);
        }
    }

    /* Load real Poptropica navigation animations (stand/walk/jump). */
    {
        char nav_path[POP_GUI_PATH_MAX + 128];
        snprintf(nav_path, sizeof(nav_path),
                 "%s/resources/data/entity/character/animation/human/navigation.bundle.xml",
                 app->assets_dir);
        (void)pop_assets_ensure_path(app->assets_dir, nav_path);
        size_t nlen = 0;
        uint8_t *nbytes = read_whole_file(nav_path, 2u * 1024u * 1024u, &nlen);
        if (nbytes) {
            pop_anim_parse_bundle(&app->rig_arena, (const char *)nbytes, nlen, &app->anims);
            free(nbytes);
        }
    }

    /* Load real Poptropica quickPick character looks for the player. */
    {
        char qp_path[POP_GUI_PATH_MAX + 128];
        snprintf(qp_path, sizeof(qp_path),
                 "%s/resources/data/scenes/start/quickPick/npcs.xml",
                 app->assets_dir);
        (void)pop_assets_ensure_path(app->assets_dir, qp_path);
        size_t qlen = 0;
        uint8_t *qbytes = read_whole_file(qp_path, 1024u * 1024u, &qlen);
        if (qbytes) {
            pop_arena_t tmp;
            if (pop_arena_init(&tmp, 256u * 1024u)) {
                app->quickpick_count = pop_avatar_parse_npcs_xml(
                    &tmp, (const char *)qbytes, qlen,
                    app->quickpick_looks, POP_GUI_MAX_QUICKPICK);
                pop_arena_destroy(&tmp);
            }
            free(qbytes);
        }
        if (app->quickpick_count > 0) {
            if (screenshot_mode) {
                /* Match QuickPick.center = 1 (Coolin Dude) for deterministic screenshots. */
                app->selected_quickpick = (app->quickpick_count > 1) ? 1u : 0u;
            } else {
                srand((unsigned)time(NULL));
                app->selected_quickpick = (size_t)(rand() % (int)app->quickpick_count);
            }
            app->player_look = app->quickpick_looks[app->selected_quickpick];
        }
    }

    /* Load Poptropica loader splash background (assets/loader-background.jpg). */
    {
        char bg_path[POP_GUI_PATH_MAX + 128];
        int bn = snprintf(bg_path, sizeof(bg_path), "%s/assets/loader-background.jpg",
                          app->assets_dir);
        if (bn > 0 && (size_t)bn < sizeof(bg_path)) {
            (void)pop_assets_ensure_path(app->assets_dir, bg_path);
            app->loader_bg = load_image_file_to_cairo(bg_path);
        }
    }

    return true;
}

static void app_destroy(pop_gui_app_t *app) {
    stop_scene_music(app);
    close_award_popup(app);
    unload_scene_assets(app);
    if (app->loader_bg) {
        cairo_surface_destroy(app->loader_bg);
        app->loader_bg = NULL;
    }
    part_cache_destroy(&app->parts);
    for (size_t i = 0; i < POP_GUI_MAX_ISLAND_THUMBS; i++) {
        if (app->island_thumbs[i]) {
            cairo_surface_destroy(app->island_thumbs[i]);
            app->island_thumbs[i] = NULL;
        }
    }
    pop_arena_destroy(&app->part_arena);
    pop_arena_destroy(&app->rig_arena);
    pop_arena_destroy(&app->gaf_arena);
    pop_arena_destroy(&app->scene_arena);
}

int pop_gui_screenshot(const char *assets_dir,
                       const char *scene_spec,
                       const char *out_png) {
    if (!out_png || !out_png[0]) {
        fprintf(stderr, "error: screenshot output path required\n");
        return 1;
    }

    pop_gui_app_t *app = (pop_gui_app_t *)calloc(1, sizeof(pop_gui_app_t));
    if (!app || !app_init(app, assets_dir, true)) {
        free(app);
        fprintf(stderr, "error: failed to initialize renderer\n");
        return 1;
    }

    bool is_title = (scene_spec && ascii_ieq(scene_spec, "title"));
    if (is_title) {
        app->screen = POP_GUI_SCREEN_TITLE;
    } else {
        app->screen = POP_GUI_SCREEN_WORLD;
        char island[64];
        char scene[128];
        if (!parse_scene_spec(scene_spec, island, sizeof(island), scene, sizeof(scene)) ||
            !gui_load_scene(app, island, scene)) {
            app_destroy(app);
            free(app);
            return 1;
        }
    }

    cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, POP_WIN_W, POP_WIN_H);
    cairo_t *cr = cairo_create(surf);
    render_frame(cr, app);
    cairo_status_t st = cairo_surface_write_to_png(surf, out_png);
    cairo_destroy(cr);
    cairo_surface_destroy(surf);

    if (st != CAIRO_STATUS_SUCCESS) {
        fprintf(stderr, "error: failed to write PNG %s: %s\n",
                out_png, cairo_status_to_string(st));
        app_destroy(app);
        free(app);
        return 1;
    }

    if (is_title) {
        printf("rendered title (quickPick, %zu characters) -> %s (%dx%d)\n",
               app->quickpick_count, out_png, POP_WIN_W, POP_WIN_H);
    } else {
        printf("rendered %s/%s (%zu layers, %zu NPCs) -> %s (%dx%d)\n",
               app->island, app->scene_name, app->layer_count,
               app->engine.npc_count, out_png, POP_WIN_W, POP_WIN_H);
    }

    app_destroy(app);
    free(app);
    return 0;
}

static void on_window_destroy(GtkWidget *w, gpointer ud) {
    (void)w;
    (void)ud;
    if (gtk_main_level() > 0) {
        gtk_main_quit();
    }
}

int pop_gui_run(const char *assets_dir, const char *initial_scene, bool start_at_title) {
    int dummy_argc = 0;
    char **dummy_argv = NULL;
    if (!gtk_init_check(&dummy_argc, &dummy_argv)) {
        fprintf(stderr, "error: GTK3 display initialization failed\n");
        return 1;
    }

    pop_gui_app_t *app = (pop_gui_app_t *)calloc(1, sizeof(pop_gui_app_t));
    if (!app || !app_init(app, assets_dir, false)) {
        free(app);
        fprintf(stderr, "error: failed to initialize native GUI\n");
        return 1;
    }

    app->window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_default_size(GTK_WINDOW(app->window), POP_WIN_W, POP_WIN_H);
    gtk_window_set_resizable(GTK_WINDOW(app->window), FALSE);

    app->canvas = gtk_drawing_area_new();
    gtk_widget_set_size_request(app->canvas, POP_WIN_W, POP_WIN_H);
    gtk_widget_add_events(app->canvas,
                          GDK_BUTTON_PRESS_MASK |
                          GDK_POINTER_MOTION_MASK |
                          GDK_ENTER_NOTIFY_MASK |
                          GDK_LEAVE_NOTIFY_MASK);
    gtk_container_add(GTK_CONTAINER(app->window), app->canvas);

    g_signal_connect(app->window, "destroy", G_CALLBACK(on_window_destroy), NULL);
    g_signal_connect(app->window, "key-press-event", G_CALLBACK(on_key_press), app);
    g_signal_connect(app->window, "key-release-event", G_CALLBACK(on_key_release), app);
    g_signal_connect(app->canvas, "realize", G_CALLBACK(on_canvas_realize), app);
    g_signal_connect(app->canvas, "draw", G_CALLBACK(on_draw), app);
    g_signal_connect(app->canvas, "button-press-event", G_CALLBACK(on_button_press), app);
    g_signal_connect(app->canvas, "motion-notify-event", G_CALLBACK(on_motion), app);
    g_signal_connect(app->canvas, "enter-notify-event", G_CALLBACK(on_enter_notify), app);
    g_signal_connect(app->canvas, "leave-notify-event", G_CALLBACK(on_leave_notify), app);

    if (start_at_title || (initial_scene && ascii_ieq(initial_scene, "title"))) {
        app->screen = POP_GUI_SCREEN_TITLE;
        snprintf(app->pending_island, sizeof(app->pending_island), "hub");
        snprintf(app->pending_scene, sizeof(app->pending_scene), "homeHub");
        gtk_window_set_title(GTK_WINDOW(app->window), "PoppyTroppy - Pick A Character");
    } else {
        app->screen = POP_GUI_SCREEN_WORLD;
        char island[64];
        char scene[128];
        if (!parse_scene_spec(initial_scene, island, sizeof(island), scene, sizeof(scene)) ||
            !gui_load_scene(app, island, scene)) {
            gtk_widget_destroy(app->window);
            app_destroy(app);
            free(app);
            return 1;
        }
    }

    guint timer_id = g_timeout_add(16, on_tick, app);
    gtk_widget_show_all(app->window);
    gtk_main();

    g_source_remove(timer_id);
    app_destroy(app);
    free(app);
    return 0;
}
