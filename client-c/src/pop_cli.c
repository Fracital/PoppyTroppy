#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif

#include "pop_assets.h"
#include "pop_cli.h"
#include "pop_engine.h"

#include <ctype.h>
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#define POP_PATH_MAX        1024
#define POP_MAX_SCENES      512
#define POP_MAX_BFS_QUEUE   256
#define POP_MAX_STRSET      512
#define POP_STRSET_ITEM_LEN 128

static const pop_island_entry_t k_playable_islands[] = {
    { "hub",        "homeHub" },
    { "jadeScarab", "mainStreet" },
    { "fairytale",  "mainStreet" },
    { "goofball",   "mainStreet" },
    { "deepDive1",  "ship" },
    { "deepDive2",  "pipeRoom" },
    { "survival1",  "woods" },
    { "survival2",  "fishingHole" },
    { "survival3",  "radioTower" },
    { "survival4",  "grounds" },
    { "con1",       "center" },
    { "con2",       "expo" },
    { "con3",       "hq" },
    { "arab1",      "bazaar" },
    { "arab2",      "entrance" },
    { "time",       "mainStreet" },
    { "myth",       "mainStreet" },
    { "carrot",     "mainStreet" },
    { "timmy",      "mainStreet" },
    { "prison",     "mainStreet" }
};

static const size_t k_playable_island_count =
    sizeof(k_playable_islands) / sizeof(k_playable_islands[0]);

static double monotonic_ms(void) {
#ifdef _WIN32
    LARGE_INTEGER freq, now;
    if (!QueryPerformanceFrequency(&freq) || freq.QuadPart == 0 ||
        !QueryPerformanceCounter(&now)) {
        return 0.0;
    }
    return (double)now.QuadPart * 1000.0 / (double)freq.QuadPart;
#else
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0.0;
    }
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1000000.0;
#endif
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

static void print_str(pop_str_t s) {
    if (s.data && s.len > 0) {
        fwrite(s.data, 1, s.len, stdout);
    } else {
        fputs("(none)", stdout);
    }
}

static bool file_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static bool ends_with(const char *str, const char *suffix) {
    size_t slen = strlen(str);
    size_t flen = strlen(suffix);
    if (slen < flen) {
        return false;
    }
    return memcmp(str + slen - flen, suffix, flen) == 0;
}

/* Fixed-capacity string set used for BFS visited scenes, events, and items. */
typedef struct pop_strset {
    char items[POP_MAX_STRSET][POP_STRSET_ITEM_LEN];
    size_t count;
} pop_strset_t;

static void strset_init(pop_strset_t *s) {
    s->count = 0;
}

static bool strset_contains(const pop_strset_t *s, const char *val) {
    for (size_t i = 0; i < s->count; i++) {
        if (strcmp(s->items[i], val) == 0) {
            return true;
        }
    }
    return false;
}

static bool strset_add(pop_strset_t *s, const char *val) {
    if (!val || !val[0]) {
        return false;
    }
    if (strset_contains(s, val)) {
        return false;
    }
    if (s->count >= POP_MAX_STRSET) {
        return false;
    }
    size_t len = strlen(val);
    if (len >= POP_STRSET_ITEM_LEN) {
        len = POP_STRSET_ITEM_LEN - 1;
    }
    memcpy(s->items[s->count], val, len);
    s->items[s->count][len] = '\0';
    s->count++;
    return true;
}

bool pop_cli_parse_door_target(const char *raw, pop_door_target_t *out) {
    memset(out, 0, sizeof(*out));
    if (!raw || !raw[0]) {
        return false;
    }

    if (ascii_ieq(raw, "dest")) {
        out->is_dest_placeholder = true;
        out->valid = true;
        snprintf(out->island, sizeof(out->island), "dest");
        snprintf(out->scene, sizeof(out->scene), "dest");
        return true;
    }

    /* Slash-separated path forms: "sidequests/baron_event/baronDeck" or "<island>/<scene>". */
    if (strchr(raw, '/') != NULL) {
        if (strncmp(raw, "sidequests/", 11) == 0) {
            snprintf(out->island, sizeof(out->island), "hub");
            snprintf(out->scene, sizeof(out->scene), "%s", raw);
            out->valid = true;
            return true;
        }
        const char *slash = strchr(raw, '/');
        size_t isl_len = (size_t)(slash - raw);
        const char *scn = slash + 1;
        if (isl_len > 0 && scn[0] != '\0') {
            if (isl_len >= sizeof(out->island)) {
                isl_len = sizeof(out->island) - 1;
            }
            memcpy(out->island, raw, isl_len);
            out->island[isl_len] = '\0';
            snprintf(out->scene, sizeof(out->scene), "%s", scn);
            out->is_map = ascii_ieq(out->island, "map");
            out->valid = true;
            return true;
        }
        return false;
    }

    const char *parts[10];
    size_t lens[10];
    int count = 0;
    const char *p = raw;
    while (*p && count < 10) {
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

    /* Any *.Map or *.map.Map target routes to the Island Map. */
    if (count >= 1 && lens[count - 1] == 3 &&
        tolower((unsigned char)parts[count - 1][0]) == 'm' &&
        tolower((unsigned char)parts[count - 1][1]) == 'a' &&
        tolower((unsigned char)parts[count - 1][2]) == 'p') {
        snprintf(out->island, sizeof(out->island), "map");
        snprintf(out->scene, sizeof(out->scene), "map");
        out->is_map = true;
        out->valid = true;
        return true;
    }

    if (count >= 4 && lens[0] == 4 && memcmp(parts[0], "game", 4) == 0 &&
        lens[1] == 6 && memcmp(parts[1], "scenes", 6) == 0) {
        size_t isl_len = lens[2];
        if (isl_len == 0) {
            return false;
        }
        if (isl_len >= sizeof(out->island)) {
            isl_len = sizeof(out->island) - 1;
        }
        memcpy(out->island, parts[2], isl_len);
        out->island[isl_len] = '\0';

        /* Nested sidequest format: game.scenes.hub.sidequests.<event>.<scene>.<Class> */
        if (count >= 6 && lens[3] == 10 && memcmp(parts[3], "sidequests", 10) == 0) {
            size_t pos = 0;
            for (int k = 3; k < count - 1; k++) {
                if (k > 3 && pos + 1 < sizeof(out->scene)) {
                    out->scene[pos++] = '/';
                }
                size_t seg = lens[k];
                if (pos + seg >= sizeof(out->scene)) {
                    seg = sizeof(out->scene) - 1 - pos;
                }
                memcpy(out->scene + pos, parts[k], seg);
                pos += seg;
            }
            out->scene[pos] = '\0';
        } else {
            size_t scn_len = lens[3];
            if (scn_len == 0) {
                return false;
            }
            if (scn_len >= sizeof(out->scene)) {
                scn_len = sizeof(out->scene) - 1;
            }
            memcpy(out->scene, parts[3], scn_len);
            out->scene[scn_len] = '\0';
        }
        out->is_map = ascii_ieq(out->island, "map");
        out->valid = true;
        return true;
    }

    if (count == 2 && lens[0] > 0 && lens[1] > 0) {
        size_t isl_len = lens[0] < (sizeof(out->island) - 1) ? lens[0] : (sizeof(out->island) - 1);
        size_t scn_len = lens[1] < (sizeof(out->scene) - 1) ? lens[1] : (sizeof(out->scene) - 1);
        memcpy(out->island, parts[0], isl_len);
        out->island[isl_len] = '\0';
        memcpy(out->scene, parts[1], scn_len);
        out->scene[scn_len] = '\0';
        out->is_map = ascii_ieq(out->island, "map");
        out->valid = true;
        return true;
    }

    return false;
}

static bool join_bundle_path(const char *assets_dir,
                             const char *subpath,
                             char *out_path,
                             size_t out_cap) {
    int n = snprintf(out_path, out_cap, "%s/resources/data/scenes/%s.bundle.xml",
                     assets_dir, subpath);
    return n > 0 && (size_t)n < out_cap;
}

bool pop_cli_resolve_bundle_path(const char *assets_dir,
                                 const char *island,
                                 const char *scene,
                                 char *out_path,
                                 size_t out_cap) {
    if (!assets_dir || !island || !scene || !out_path || out_cap == 0) {
        return false;
    }
    out_path[0] = '\0';

    char rel[256];
    int n = snprintf(rel, sizeof(rel), "%s/%s", island, scene);
    if (n > 0 && (size_t)n < sizeof(rel)) {
        if (join_bundle_path(assets_dir, rel, out_path, out_cap) && file_exists(out_path)) {
            return true;
        }
    }

    /* Hub sidequest bundles live under hub/sidequests/{baron_event,winter_event}/. */
    if (strcmp(island, "hub") == 0 && strchr(scene, '/') == NULL) {
        static const char *const sidequest_dirs[] = {
            "hub/sidequests/baron_event",
            "hub/sidequests/winter_event"
        };
        char alt[POP_PATH_MAX];
        for (size_t i = 0; i < sizeof(sidequest_dirs) / sizeof(sidequest_dirs[0]); i++) {
            int m = snprintf(rel, sizeof(rel), "%s/%s", sidequest_dirs[i], scene);
            if (m > 0 && (size_t)m < sizeof(rel) &&
                join_bundle_path(assets_dir, rel, alt, sizeof(alt)) &&
                file_exists(alt)) {
                size_t alen = strlen(alt);
                if (alen < out_cap) {
                    memcpy(out_path, alt, alen + 1);
                    return true;
                }
            }
        }
    }

    /* Fall back to on-demand HTTP cache when the bundle is not yet on disk. */
    char asset_rel[POP_PATH_MAX];
    int rn = snprintf(asset_rel, sizeof(asset_rel),
                      "resources/data/scenes/%s/%s.bundle.xml", island, scene);
    if (rn > 0 && (size_t)rn < sizeof(asset_rel) &&
        pop_assets_ensure_file(assets_dir, asset_rel, out_path, out_cap)) {
        return true;
    }

    if (strcmp(island, "hub") == 0 && strchr(scene, '/') == NULL) {
        static const char *const sidequest_dirs[] = {
            "hub/sidequests/baron_event",
            "hub/sidequests/winter_event"
        };
        for (size_t i = 0; i < sizeof(sidequest_dirs) / sizeof(sidequest_dirs[0]); i++) {
            int m = snprintf(asset_rel, sizeof(asset_rel),
                             "resources/data/scenes/%s/%s.bundle.xml",
                             sidequest_dirs[i], scene);
            if (m > 0 && (size_t)m < sizeof(asset_rel) &&
                pop_assets_ensure_file(assets_dir, asset_rel, out_path, out_cap)) {
                return true;
            }
        }
    }

    return false;
}

/* Recursively collect all .bundle.xml paths under root_dir. */
typedef struct bundle_list {
    char **paths;
    size_t count;
    size_t cap;
} bundle_list_t;

static void bundle_list_push(bundle_list_t *list, const char *path) {
    if (list->count >= list->cap) {
        size_t new_cap = list->cap == 0 ? 128 : list->cap * 2;
        char **next = (char **)realloc(list->paths, new_cap * sizeof(char *));
        if (!next) {
            return;
        }
        list->paths = next;
        list->cap = new_cap;
    }
    size_t len = strlen(path);
    char *copy = (char *)malloc(len + 1);
    if (!copy) {
        return;
    }
    memcpy(copy, path, len + 1);
    list->paths[list->count++] = copy;
}

static void bundle_list_free(bundle_list_t *list) {
    for (size_t i = 0; i < list->count; i++) {
        free(list->paths[i]);
    }
    free(list->paths);
    list->paths = NULL;
    list->count = 0;
    list->cap = 0;
}

static int cmp_cstr_ptr(const void *a, const void *b) {
    const char *sa = *(const char *const *)a;
    const char *sb = *(const char *const *)b;
    return strcmp(sa, sb);
}

static void scan_bundles_recursive(const char *dir_path, bundle_list_t *out) {
    DIR *dir = opendir(dir_path);
    if (!dir) {
        return;
    }
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
            continue;
        }
        char full[POP_PATH_MAX];
        int n = snprintf(full, sizeof(full), "%s/%s", dir_path, ent->d_name);
        if (n <= 0 || (size_t)n >= sizeof(full)) {
            continue;
        }
        struct stat st;
        if (stat(full, &st) != 0) {
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            scan_bundles_recursive(full, out);
        } else if (S_ISREG(st.st_mode) && ends_with(ent->d_name, ".bundle.xml")) {
            bundle_list_push(out, full);
        }
    }
    closedir(dir);
}

static bool is_cutscene_or_nonspatial(const pop_scene_t *scene) {
    if (scene->scene_type.len > 0) {
        char stype[64];
        copy_pop_str(scene->scene_type, stype, sizeof(stype));
        if (ascii_ieq(stype, "cutscene") || ascii_ieq(stype, "ad") ||
            ascii_ieq(stype, "loading") || ascii_ieq(stype, "game")) {
            return true;
        }
    }
    return false;
}

static bool has_valid_bounds(const pop_rect_t *b) {
    return isfinite(b->left) && isfinite(b->right) &&
           isfinite(b->top) && isfinite(b->bottom) &&
           (b->right > b->left) && (b->bottom > b->top);
}

/* Check for circular dialog links within a scene's dialog table. */
static size_t check_dialog_entries(const pop_scene_t *scene,
                                   size_t *out_empty_warnings,
                                   size_t *out_cycle_warnings) {
    size_t issues = 0;
    for (size_t i = 0; i < scene->dialog_count; i++) {
        const pop_dialog_entry_t *D = &scene->dialogs[i];
        bool has_content = (D->text.len > 0 || D->exchange_count > 0 ||
                            D->link.len > 0 || D->trigger_event.len > 0);
        if (!has_content) {
            (*out_empty_warnings)++;
            issues++;
        }

        if (D->link.len > 0) {
            /* Walk link chain up to 32 hops to detect cycles. */
            size_t visited[32];
            size_t vcount = 0;
            size_t cur = i;
            visited[vcount++] = cur;

            while (vcount < 32) {
                const pop_dialog_entry_t *C = &scene->dialogs[cur];
                if (C->link.len == 0) {
                    break;
                }
                pop_str_t target_char = C->link_entity_id.len > 0 ? C->link_entity_id : C->character_id;
                size_t next_idx = scene->dialog_count;
                for (size_t j = 0; j < scene->dialog_count; j++) {
                    if (pop_str_eq_slice(scene->dialogs[j].character_id, target_char) &&
                        pop_str_eq_slice(scene->dialogs[j].id, C->link)) {
                        next_idx = j;
                        break;
                    }
                }
                if (next_idx >= scene->dialog_count) {
                    break;
                }
                bool seen = false;
                for (size_t v = 0; v < vcount; v++) {
                    if (visited[v] == next_idx) {
                        seen = true;
                        break;
                    }
                }
                if (seen) {
                    (*out_cycle_warnings)++;
                    issues++;
                    break;
                }
                visited[vcount++] = next_idx;
                cur = next_idx;
            }
        }
    }
    return issues;
}

int pop_cli_run_legacy_check(pop_arena_t *arena, const char *path) {
    pop_arena_reset(arena);

    pop_scene_t scene;
    if (!pop_scene_load_bundle(arena, path, &scene)) {
        fprintf(stderr, "error: failed to load scene bundle: %s\n", path);
        return 1;
    }

    printf("=== Scene: %s ===\n", path);
    printf("  sceneType: ");
    print_str(scene.scene_type);
    printf(" | xml_nodes: %zu | arena_used: %zu / %zu bytes\n",
           scene.xml_nodes_parsed, arena->offset, arena->capacity);
    printf("  bounds:        [%.1f, %.1f] -> [%.1f, %.1f]\n",
           scene.bounds.left, scene.bounds.top, scene.bounds.right, scene.bounds.bottom);
    printf("  cameraLimits:  [%.1f, %.1f] -> [%.1f, %.1f]\n",
           scene.camera_limits.left, scene.camera_limits.top,
           scene.camera_limits.right, scene.camera_limits.bottom);
    printf("  playerSpawn:   (%.1f, %.1f) facing=%s\n",
           scene.player_spawn_x, scene.player_spawn_y,
           scene.player_facing_left ? "left" : "right");

    printf("  assets (%zu): ", scene.asset_count);
    for (size_t i = 0; i < scene.asset_count; i++) {
        if (i > 0) {
            fputs(", ", stdout);
        }
        print_str(scene.assets[i]);
    }
    putchar('\n');

    printf("  layers (%zu):\n", scene.layer_count);
    for (size_t i = 0; i < scene.layer_count; i++) {
        const pop_layer_t *L = &scene.layers[i];
        printf("    [%zu] asset=", i);
        print_str(L->asset);
        if (L->id.len > 0) {
            fputs(" id=", stdout);
            print_str(L->id);
        }
        if (L->event.len > 0) {
            fputs(" event=", stdout);
            print_str(L->event);
        }
        if (L->is_hit) {
            fputs(" hit=true", stdout);
        }
        putchar('\n');
    }

    printf("  hits (%zu):", scene.hit_count);
    for (size_t i = 0; i < scene.hit_count && i < 6; i++) {
        const pop_hit_t *H = &scene.hits[i];
        fputs(" ", stdout);
        print_str(H->id);
        if (H->has_color) {
            printf("(0x%06X", H->color);
        } else {
            fputs("(-", stdout);
        }
        fputs("/", stdout);
        print_str(H->type);
        putchar(')');
    }
    if (scene.hit_count > 6) {
        printf(" ... +%zu more", scene.hit_count - 6);
    }
    putchar('\n');

    printf("  doors (%zu):\n", scene.door_count);
    for (size_t i = 0; i < scene.door_count; i++) {
        const pop_door_t *D = &scene.doors[i];
        printf("    [%zu] ", i);
        print_str(D->id);
        fputs(" -> ", stdout);
        print_str(D->target_scene);
        printf(" @ (%.1f, %.1f)", D->x, D->y);
        if (D->label_text.len > 0) {
            fputs(" label=\"", stdout);
            print_str(D->label_text);
            putchar('"');
        }
        putchar('\n');
    }

    printf("  npcs (%zu):\n", scene.npc_count);
    for (size_t i = 0; i < scene.npc_count && i < 8; i++) {
        const pop_npc_t *N = &scene.npcs[i];
        printf("    [%zu] ", i);
        print_str(N->id);
        printf(" @ (%.1f, %.1f) range=(%.1f, %.1f)", N->x, N->y, N->range_x, N->range_y);
        if (N->event.len > 0) {
            fputs(" event=", stdout);
            print_str(N->event);
        }
        putchar('\n');
    }
    if (scene.npc_count > 8) {
        printf("    ... +%zu more NPC entries\n", scene.npc_count - 8);
    }

    printf("  items (%zu):\n", scene.item_count);
    for (size_t i = 0; i < scene.item_count; i++) {
        const pop_item_t *I = &scene.items[i];
        printf("    [%zu] ", i);
        print_str(I->id);
        fputs(" asset=", stdout);
        print_str(I->asset);
        printf(" @ (%.1f, %.1f)", I->x, I->y);
        if (I->label.len > 0) {
            fputs(" label=\"", stdout);
            print_str(I->label);
            putchar('"');
        }
        putchar('\n');
    }

    pop_engine_t eng;
    pop_engine_init(&eng, &scene, 960.0f, 540.0f);

    const double render_dt = 1.0 / 144.0;
    pop_render_state_t rs;
    for (int frame = 0; frame < 144; frame++) {
        pop_input_t in;
        in.move_x = 1.0f;
        in.jump = (frame == 10);
        pop_engine_step(&eng, render_dt, &in);
        pop_engine_sample_render(&eng, &rs);
    }

    pop_input_t idle = { 0.0f, false };
    uint32_t stall_ticks = pop_engine_step(&eng, 0.50, &idle);
    pop_engine_sample_render(&eng, &rs);

    printf("  sim_verify: 144 frames @144Hz -> ticks=%llu (sim_time=%.4fs), stall(0.50s) clamped_ticks=%u\n",
           (unsigned long long)(eng.tick_count - stall_ticks),
           eng.sim_time,
           stall_ticks);
    printf("  render_sample: alpha=%.3f player=(%.1f, %.1f) cam=(%.1f, %.1f)\n\n",
           rs.alpha, rs.player_x, rs.player_y, rs.camera_x, rs.camera_y);

    return 0;
}

int pop_cli_cmd_inspect(pop_arena_t *arena, const char *bundle_path) {
    pop_arena_reset(arena);

    pop_scene_t scene;
    if (!pop_scene_load_bundle(arena, bundle_path, &scene)) {
        fprintf(stderr, "error: failed to load scene bundle: %s\n", bundle_path);
        return 1;
    }

    printf("=== Inspect: %s ===\n", bundle_path);
    printf("  sceneType:    ");
    print_str(scene.scene_type);
    printf(" | xml_nodes: %zu | arena_used: %zu bytes\n",
           scene.xml_nodes_parsed, arena->offset);
    printf("  bounds:       [%.1f, %.1f] -> [%.1f, %.1f] (%.1fx%.1f)\n",
           scene.bounds.left, scene.bounds.top, scene.bounds.right, scene.bounds.bottom,
           scene.bounds.right - scene.bounds.left, scene.bounds.bottom - scene.bounds.top);
    printf("  cameraLimits: [%.1f, %.1f] -> [%.1f, %.1f]\n",
           scene.camera_limits.left, scene.camera_limits.top,
           scene.camera_limits.right, scene.camera_limits.bottom);
    printf("  playerSpawn:  (%.1f, %.1f) facing=%s\n",
           scene.player_spawn_x, scene.player_spawn_y,
           scene.player_facing_left ? "left" : "right");

    printf("  layers (%zu):\n", scene.layer_count);
    for (size_t i = 0; i < scene.layer_count; i++) {
        const pop_layer_t *L = &scene.layers[i];
        printf("    [%zu] asset=", i);
        print_str(L->asset);
        if (L->id.len > 0) {
            fputs(" id=", stdout);
            print_str(L->id);
        }
        if (L->event.len > 0) {
            fputs(" event=", stdout);
            print_str(L->event);
        }
        if (L->is_hit) {
            fputs(" hit=true", stdout);
        }
        printf(" offset=(%.1f,%.1f) rate=%.2f\n", L->offset_x, L->offset_y, L->rate);
    }

    printf("  hits (%zu):\n", scene.hit_count);
    for (size_t i = 0; i < scene.hit_count; i++) {
        const pop_hit_t *H = &scene.hits[i];
        printf("    [%zu] ", i);
        print_str(H->id);
        fputs(" type=", stdout);
        print_str(H->type);
        if (H->has_color) {
            printf(" color=0x%06X", H->color);
        }
        if (H->is_platform) {
            fputs(" platform=true", stdout);
        }
        putchar('\n');
    }

    printf("  doors (%zu):\n", scene.door_count);
    for (size_t i = 0; i < scene.door_count; i++) {
        const pop_door_t *D = &scene.doors[i];
        char raw[192];
        copy_pop_str(D->target_scene, raw, sizeof(raw));
        pop_door_target_t tgt;
        pop_cli_parse_door_target(raw, &tgt);
        printf("    [%zu] ", i);
        print_str(D->id);
        printf(" -> %s", raw[0] ? raw : "(empty)");
        if (tgt.valid) {
            printf(" [%s/%s%s]", tgt.island, tgt.scene, tgt.is_map ? " MAP" : "");
        }
        printf(" @ (%.1f, %.1f)", D->x, D->y);
        if (D->label_text.len > 0) {
            fputs(" label=\"", stdout);
            print_str(D->label_text);
            putchar('"');
        }
        putchar('\n');
    }

    printf("  npcs (%zu):\n", scene.npc_count);
    for (size_t i = 0; i < scene.npc_count; i++) {
        const pop_npc_t *N = &scene.npcs[i];
        printf("    [%zu] ", i);
        print_str(N->id);
        printf(" @ (%.1f, %.1f) range=(%.1f, %.1f) facing=%s",
               N->x, N->y, N->range_x, N->range_y, N->facing_left ? "left" : "right");
        if (N->event.len > 0) {
            fputs(" event=", stdout);
            print_str(N->event);
        }
        putchar('\n');
    }

    printf("  dialogs (%zu):\n", scene.dialog_count);
    for (size_t i = 0; i < scene.dialog_count; i++) {
        const pop_dialog_entry_t *E = &scene.dialogs[i];
        printf("    [%zu] char=", i);
        print_str(E->character_id);
        fputs(" id=", stdout);
        print_str(E->id);
        if (E->is_conversation) {
            printf(" conversation(%zu exchanges)", E->exchange_count);
        } else {
            fputs(" text=\"", stdout);
            if (E->text.len > 72) {
                fwrite(E->text.data, 1, 72, stdout);
                fputs("...", stdout);
            } else {
                print_str(E->text);
            }
            putchar('"');
        }
        if (E->link.len > 0) {
            fputs(" link=", stdout);
            print_str(E->link);
        }
        if (E->trigger_event.len > 0) {
            fputs(" trigger=", stdout);
            print_str(E->trigger_event);
        }
        putchar('\n');
    }

    printf("  items (%zu):\n", scene.item_count);
    for (size_t i = 0; i < scene.item_count; i++) {
        const pop_item_t *I = &scene.items[i];
        printf("    [%zu] ", i);
        print_str(I->id);
        fputs(" asset=", stdout);
        print_str(I->asset);
        printf(" @ (%.1f, %.1f)", I->x, I->y);
        if (I->label.len > 0) {
            fputs(" label=\"", stdout);
            print_str(I->label);
            putchar('"');
        }
        putchar('\n');
    }

    return 0;
}

static void scan_zip_for_gaf_and_png(const char *zip_path, bool *has_gaf, bool *has_png) {
    FILE *fp = fopen(zip_path, "rb");
    if (!fp) return;
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return;
    }
    long sz = ftell(fp);
    if (sz <= 22 || sz > 64L * 1024L * 1024L) {
        fclose(fp);
        return;
    }
    /* Read up to the last 64 KB to locate the End of Central Directory record. */
    long tail_len = sz < 65557L ? sz : 65557L;
    if (fseek(fp, sz - tail_len, SEEK_SET) != 0) {
        fclose(fp);
        return;
    }
    uint8_t *tail = (uint8_t *)malloc((size_t)tail_len);
    if (!tail) {
        fclose(fp);
        return;
    }
    if (fread(tail, 1, (size_t)tail_len, fp) != (size_t)tail_len) {
        free(tail);
        fclose(fp);
        return;
    }
    long eocd = -1;
    for (long p = tail_len - 22; p >= 0; p--) {
        if (tail[p] == 0x50 && tail[p + 1] == 0x4B &&
            tail[p + 2] == 0x05 && tail[p + 3] == 0x06) {
            eocd = p;
            break;
        }
    }
    if (eocd < 0) {
        free(tail);
        fclose(fp);
        return;
    }
    uint32_t cd_size = (uint32_t)tail[eocd + 12] |
                       ((uint32_t)tail[eocd + 13] << 8) |
                       ((uint32_t)tail[eocd + 14] << 16) |
                       ((uint32_t)tail[eocd + 15] << 24);
    uint32_t cd_off  = (uint32_t)tail[eocd + 16] |
                       ((uint32_t)tail[eocd + 17] << 8) |
                       ((uint32_t)tail[eocd + 18] << 16) |
                       ((uint32_t)tail[eocd + 19] << 24);
    free(tail);
    if (cd_size == 0 || (long)cd_off + (long)cd_size > sz || cd_size > 4U * 1024U * 1024U) {
        fclose(fp);
        return;
    }
    uint8_t *cd = (uint8_t *)malloc(cd_size);
    if (!cd) {
        fclose(fp);
        return;
    }
    if (fseek(fp, (long)cd_off, SEEK_SET) == 0 && fread(cd, 1, cd_size, fp) == cd_size) {
        size_t pos = 0;
        while (pos + 46 <= cd_size) {
            if (cd[pos] != 0x50 || cd[pos + 1] != 0x4B ||
                cd[pos + 2] != 0x01 || cd[pos + 3] != 0x02) {
                break;
            }
            uint16_t name_len  = (uint16_t)cd[pos + 28] | ((uint16_t)cd[pos + 29] << 8);
            uint16_t extra_len = (uint16_t)cd[pos + 30] | ((uint16_t)cd[pos + 31] << 8);
            uint16_t comm_len  = (uint16_t)cd[pos + 32] | ((uint16_t)cd[pos + 33] << 8);
            if (pos + 46 + name_len > cd_size) break;
            if (name_len >= 4) {
                const char *ext = (const char *)(cd + pos + 46 + name_len - 4);
                char ext4[5];
                ext4[0] = ext[0]; ext4[1] = ext[1]; ext4[2] = ext[2]; ext4[3] = ext[3]; ext4[4] = '\0';
                if (ascii_ieq(ext4, ".gaf")) *has_gaf = true;
                else if (ascii_ieq(ext4, ".png")) *has_png = true;
            }
            pos += 46 + name_len + extra_len + comm_len;
        }
    }
    free(cd);
    fclose(fp);
}

int pop_cli_cmd_verify_all(pop_arena_t *arena, const char *assets_dir) {
    double t0 = monotonic_ms();
    char scenes_root[POP_PATH_MAX];
    int n = snprintf(scenes_root, sizeof(scenes_root), "%s/resources/data/scenes", assets_dir);
    if (n <= 0 || (size_t)n >= sizeof(scenes_root)) {
        fprintf(stderr, "error: assets path too long: %s\n", assets_dir);
        return 1;
    }

    bundle_list_t list = { NULL, 0, 0 };
    scan_bundles_recursive(scenes_root, &list);
    if (list.count == 0) {
        fprintf(stderr, "error: no .bundle.xml files found under %s\n", scenes_root);
        return 1;
    }
    qsort(list.paths, list.count, sizeof(char *), cmp_cstr_ptr);

    size_t skipped_island_meta = 0;
    size_t verified_scenes = 0;
    size_t passed_scenes = 0;
    size_t failed_scenes = 0;
    size_t parse_failures = 0;
    size_t nan_or_oob_sim_failures = 0;

    size_t warn_zero_bounds = 0;
    size_t warn_missing_doors = 0;
    size_t warn_unparsed_doors = 0;
    size_t warn_bad_door_coords = 0;
    size_t warn_dialog_empty = 0;
    size_t warn_dialog_cycles = 0;
    size_t warn_item_oob = 0;
    size_t warn_npc_coords = 0;
    size_t warn_missing_render_assets = 0;

    size_t total_doors = 0;
    size_t total_npcs = 0;
    size_t total_dialogs = 0;
    size_t total_items = 0;

    size_t scenes_root_len = strlen(scenes_root);

    printf("PoppyTroppy verify-all: scanning %zu bundles under %s\n", list.count, scenes_root);

    for (size_t i = 0; i < list.count; i++) {
        const char *path = list.paths[i];
        const char *rel = path;
        if (strncmp(path, scenes_root, scenes_root_len) == 0 && path[scenes_root_len] == '/') {
            rel = path + scenes_root_len + 1;
        }

        /* Skip non-scene island.bundle.xml metadata files cleanly. */
        if (ends_with(path, "/island.bundle.xml") || strcmp(rel, "island.bundle.xml") == 0) {
            skipped_island_meta++;
            continue;
        }

        verified_scenes++;
        pop_arena_reset(arena);

        pop_scene_t scene;
        if (!pop_scene_load_bundle(arena, path, &scene)) {
            fprintf(stderr, "  [FAIL] parse failed: %s\n", rel);
            parse_failures++;
            failed_scenes++;
            continue;
        }

        bool scene_ok = true;
        bool valid_bounds = has_valid_bounds(&scene.bounds);
        bool is_cutscene = is_cutscene_or_nonspatial(&scene);

        if (!valid_bounds && !is_cutscene) {
            warn_zero_bounds++;
        }

        /* Step 120 fixed ticks (2.0s) and verify finite coords + bounds clamping. */
        pop_engine_t eng;
        pop_engine_init(&eng, &scene, 960.0f, 540.0f);
        pop_render_state_t rs;
        memset(&rs, 0, sizeof(rs));

        for (int tick = 0; tick < 120; tick++) {
            pop_input_t in;
            in.move_x = (tick < 60) ? 1.0f : -1.0f;
            in.jump = (tick == 10 || tick == 70);
            pop_engine_step(&eng, POP_FIXED_DT, &in);
            pop_engine_sample_render(&eng, &rs);

            if (!isfinite(eng.player.x) || !isfinite(eng.player.y) ||
                !isfinite(rs.player_x) || !isfinite(rs.player_y) ||
                !isfinite(rs.camera_x) || !isfinite(rs.camera_y)) {
                fprintf(stderr, "  [FAIL] non-finite sim state in %s at tick %d\n", rel, tick);
                nan_or_oob_sim_failures++;
                scene_ok = false;
                break;
            }
            if (valid_bounds) {
                const float eps = 1e-2f;
                if (eng.player.x < scene.bounds.left - eps ||
                    eng.player.x > scene.bounds.right + eps ||
                    eng.player.y < scene.bounds.top - eps ||
                    eng.player.y > scene.bounds.bottom + eps) {
                    fprintf(stderr, "  [FAIL] player out of bounds in %s: (%.1f, %.1f)\n",
                            rel, eng.player.x, eng.player.y);
                    nan_or_oob_sim_failures++;
                    scene_ok = false;
                    break;
                }
            }
        }

        /* Validate doors. */
        total_doors += scene.door_count;
        for (size_t d = 0; d < scene.door_count; d++) {
            const pop_door_t *D = &scene.doors[d];
            if (!isfinite(D->x) || !isfinite(D->y) ||
                D->x < -10000.0f || D->x > 100000.0f ||
                D->y < -10000.0f || D->y > 100000.0f) {
                warn_bad_door_coords++;
            }
            char raw[192];
            copy_pop_str(D->target_scene, raw, sizeof(raw));
            if (raw[0] == '\0') {
                warn_unparsed_doors++;
                continue;
            }
            pop_door_target_t tgt;
            if (!pop_cli_parse_door_target(raw, &tgt)) {
                warn_unparsed_doors++;
                continue;
            }
            if (!tgt.is_dest_placeholder) {
                char dest_path[POP_PATH_MAX];
                if (!pop_cli_resolve_bundle_path(assets_dir, tgt.island, tgt.scene,
                                                 dest_path, sizeof(dest_path))) {
                    warn_missing_doors++;
                }
            }
        }

        /* Validate NPCs. */
        total_npcs += scene.npc_count;
        for (size_t k = 0; k < scene.npc_count; k++) {
            const pop_npc_t *N = &scene.npcs[k];
            if (!isfinite(N->x) || !isfinite(N->y)) {
                warn_npc_coords++;
            }
        }

        /* Validate dialogs. */
        total_dialogs += scene.dialog_count;
        check_dialog_entries(&scene, &warn_dialog_empty, &warn_dialog_cycles);

        /* Validate items. */
        total_items += scene.item_count;
        for (size_t k = 0; k < scene.item_count; k++) {
            const pop_item_t *I = &scene.items[k];
            if (!isfinite(I->x) || !isfinite(I->y)) {
                warn_item_oob++;
            } else if (valid_bounds) {
                if (I->x < scene.bounds.left || I->x > scene.bounds.right ||
                    I->y < scene.bounds.top || I->y > scene.bounds.bottom) {
                    warn_item_oob++;
                }
            }
        }

        /* Verify renderable GAF + PNG atlas assets exist (catches blank rooms). */
        if (scene.layer_count > 0 && !pop_str_eq(scene.scene_type, "cutscene")) {
            char rel_no_ext[POP_PATH_MAX];
            size_t rlen = strlen(rel);
            const char *suf = ".bundle.xml";
            size_t slen = strlen(suf);
            if (rlen > slen && rlen - slen < sizeof(rel_no_ext)) {
                memcpy(rel_no_ext, rel, rlen - slen);
                rel_no_ext[rlen - slen] = '\0';
                bool has_gaf = false;
                bool has_png = false;
                char zpath[POP_PATH_MAX];
                int zn = snprintf(zpath, sizeof(zpath), "%s/resources/assets/scenes/%s/bundle.zip",
                                  assets_dir, rel_no_ext);
                if (zn > 0 && (size_t)zn < sizeof(zpath)) {
                    scan_zip_for_gaf_and_png(zpath, &has_gaf, &has_png);
                }
                if (!has_gaf || !has_png) {
                    for (size_t li = 0; li < scene.layer_count && (!has_gaf || !has_png); li++) {
                        if (scene.layers[li].asset.len == 0) continue;
                        char lname[128];
                        size_t ll = scene.layers[li].asset.len;
                        if (ll >= sizeof(lname)) ll = sizeof(lname) - 1;
                        memcpy(lname, scene.layers[li].asset.data, ll);
                        lname[ll] = '\0';
                        zn = snprintf(zpath, sizeof(zpath), "%s/resources/assets/scenes/%s/%s",
                                      assets_dir, rel_no_ext, lname);
                        if (zn > 0 && (size_t)zn < sizeof(zpath)) {
                            scan_zip_for_gaf_and_png(zpath, &has_gaf, &has_png);
                        }
                    }
                }
                if (!has_gaf || !has_png) {
                    warn_missing_render_assets++;
                }
            }
        }

        if (scene_ok) {
            passed_scenes++;
        } else {
            failed_scenes++;
        }
    }

    double elapsed_ms = monotonic_ms() - t0;
    size_t total_warnings = warn_zero_bounds + warn_missing_doors + warn_unparsed_doors +
                            warn_bad_door_coords + warn_dialog_empty + warn_dialog_cycles +
                            warn_item_oob + warn_npc_coords + warn_missing_render_assets;

    printf("\n+-------------------------------------+--------------+\n");
    printf("| verify-all summary                  | value        |\n");
    printf("+-------------------------------------+--------------+\n");
    printf("| total .bundle.xml discovered        | %12zu |\n", list.count);
    printf("| island.bundle.xml metadata skipped  | %12zu |\n", skipped_island_meta);
    printf("| playable scenes verified            | %12zu |\n", verified_scenes);
    printf("| scenes passed                       | %12zu |\n", passed_scenes);
    printf("| scenes failed                       | %12zu |\n", failed_scenes);
    printf("| parse failures                      | %12zu |\n", parse_failures);
    printf("| crashes / NaNs / OOB sim            | %12zu |\n", nan_or_oob_sim_failures);
    printf("+-------------------------------------+--------------+\n");
    printf("| doors checked                       | %12zu |\n", total_doors);
    printf("| npcs checked                        | %12zu |\n", total_npcs);
    printf("| dialogs checked                     | %12zu |\n", total_dialogs);
    printf("| items checked                       | %12zu |\n", total_items);
    printf("+-------------------------------------+--------------+\n");
    printf("| warnings (total)                    | %12zu |\n", total_warnings);
    printf("|   missing upstream door bundles     | %12zu |\n", warn_missing_doors);
    printf("|   unparsed/empty door targets       | %12zu |\n", warn_unparsed_doors);
    printf("|   bad door coordinates              | %12zu |\n", warn_bad_door_coords);
    printf("|   zero-bounds non-cutscene scenes   | %12zu |\n", warn_zero_bounds);
    printf("|   item pickups outside bounds       | %12zu |\n", warn_item_oob);
    printf("|   dialog empty entries              | %12zu |\n", warn_dialog_empty);
    printf("|   dialog circular links             | %12zu |\n", warn_dialog_cycles);
    printf("|   non-finite NPC coordinates        | %12zu |\n", warn_npc_coords);
    printf("|   scenes missing GAF/PNG atlas      | %12zu |\n", warn_missing_render_assets);
    printf("+-------------------------------------+--------------+\n");
    printf("| arena peak usage (bytes)            | %12zu |\n", arena->peak);
    printf("| elapsed wall time (ms)              | %12.1f |\n", elapsed_ms);
    printf("+-------------------------------------+--------------+\n");

    bundle_list_free(&list);
    return failed_scenes == 0 ? 0 : 1;
}

/* Walk player toward target_x using pop_engine_step up to max_ticks. */
static bool walk_player_to_x(pop_engine_t *eng, float target_x, int max_ticks) {
    for (int t = 0; t < max_ticks; t++) {
        float dx = target_x - eng->player.x;
        if (fabsf(dx) <= 12.0f) {
            break;
        }
        pop_input_t in;
        in.move_x = dx > 0.0f ? 1.0f : -1.0f;
        in.jump = false;
        pop_engine_step(eng, POP_FIXED_DT, &in);
        if (!isfinite(eng->player.x) || !isfinite(eng->player.y)) {
            return false;
        }
    }
    return true;
}

static void record_trigger_event(pop_strset_t *events_fired,
                                 pop_str_t ev_type,
                                 pop_str_t ev_args) {
    if (ev_type.len == 0) {
        return;
    }
    char type_buf[64];
    char args_buf[96];
    char key[POP_STRSET_ITEM_LEN];
    copy_pop_str(ev_type, type_buf, sizeof(type_buf));
    copy_pop_str(ev_args, args_buf, sizeof(args_buf));
    if (args_buf[0] != '\0') {
        if (strcmp(type_buf, "triggerEvent") == 0) {
            snprintf(key, sizeof(key), "%s", args_buf);
        } else {
            snprintf(key, sizeof(key), "%s:%s", type_buf, args_buf);
        }
    } else {
        snprintf(key, sizeof(key), "%s", type_buf);
    }
    strset_add(events_fired, key);
}

/* Fire all triggers and follow links for a dialog entry (cycle-guarded). */
static void fire_dialog_chain(const pop_scene_t *scene,
                              size_t start_idx,
                              pop_strset_t *events_fired) {
    size_t visited[32];
    size_t vcount = 0;
    size_t cur = start_idx;

    while (cur < scene->dialog_count && vcount < 32) {
        bool seen = false;
        for (size_t v = 0; v < vcount; v++) {
            if (visited[v] == cur) {
                seen = true;
                break;
            }
        }
        if (seen) {
            break;
        }
        visited[vcount++] = cur;

        const pop_dialog_entry_t *E = &scene->dialogs[cur];

        record_trigger_event(events_fired, E->trigger_event, E->trigger_event_args);

        for (size_t ex = 0; ex < E->exchange_count; ex++) {
            const pop_dialog_exchange_t *X = &E->exchanges[ex];
            record_trigger_event(events_fired, X->question_trigger_event, X->question_trigger_args);
            record_trigger_event(events_fired, X->answer_trigger_event, X->answer_trigger_args);
        }

        if (E->link.len == 0) {
            break;
        }
        pop_str_t target_char = E->link_entity_id.len > 0 ? E->link_entity_id : E->character_id;
        size_t next_idx = scene->dialog_count;
        for (size_t j = 0; j < scene->dialog_count; j++) {
            if (pop_str_eq_slice(scene->dialogs[j].character_id, target_char) &&
                pop_str_eq_slice(scene->dialogs[j].id, E->link)) {
                next_idx = j;
                break;
            }
        }
        cur = next_idx;
    }
}

typedef struct bfs_node {
    char island[64];
    char scene[128];
    float spawn_x;
    float spawn_y;
    bool has_spawn;
} bfs_node_t;

typedef struct island_scorecard {
    const char *island;
    size_t scenes_visited;
    size_t doors_traversed;
    size_t npcs_talked;
    size_t events_fired;
    size_t items_collected;
    bool map_exit;
    bool ok;
} island_scorecard_t;

static island_scorecard_t run_island_playthrough(pop_arena_t *arena,
                                                 const char *assets_dir,
                                                 const char *island,
                                                 const char *entry_scene) {
    island_scorecard_t sc;
    memset(&sc, 0, sizeof(sc));
    sc.island = island;
    sc.ok = true;

    bfs_node_t queue[POP_MAX_BFS_QUEUE];
    size_t q_head = 0;
    size_t q_tail = 0;

    pop_strset_t visited;
    pop_strset_t events_fired;
    pop_strset_t items_collected;
    strset_init(&visited);
    strset_init(&events_fired);
    strset_init(&items_collected);

    char start_key[192];
    snprintf(start_key, sizeof(start_key), "%s/%s", island, entry_scene);
    strset_add(&visited, start_key);

    memset(&queue[q_tail], 0, sizeof(queue[q_tail]));
    snprintf(queue[q_tail].island, sizeof(queue[q_tail].island), "%s", island);
    snprintf(queue[q_tail].scene, sizeof(queue[q_tail].scene), "%s", entry_scene);
    queue[q_tail].has_spawn = false;
    q_tail++;

    while (q_head < q_tail) {
        bfs_node_t cur = queue[q_head++];
        char bundle_path[POP_PATH_MAX];
        if (!pop_cli_resolve_bundle_path(assets_dir, cur.island, cur.scene,
                                         bundle_path, sizeof(bundle_path))) {
            if (sc.scenes_visited == 0) {
                sc.ok = false;
            }
            continue;
        }

        pop_arena_reset(arena);
        pop_scene_t scene;
        if (!pop_scene_load_bundle(arena, bundle_path, &scene)) {
            sc.ok = false;
            continue;
        }

        sc.scenes_visited++;

        pop_engine_t eng;
        pop_engine_init(&eng, &scene, 960.0f, 540.0f);
        if (cur.has_spawn && isfinite(cur.spawn_x) && isfinite(cur.spawn_y)) {
            if (has_valid_bounds(&scene.bounds)) {
                if (cur.spawn_x >= scene.bounds.left && cur.spawn_x <= scene.bounds.right &&
                    cur.spawn_y >= scene.bounds.top && cur.spawn_y <= scene.bounds.bottom) {
                    eng.player.x = cur.spawn_x;
                    eng.player.y = cur.spawn_y;
                }
            }
        }

        /* Baseline physics settle (30 ticks = 0.5s). */
        pop_input_t idle = { 0.0f, false };
        for (int t = 0; t < 30; t++) {
            pop_engine_step(&eng, POP_FIXED_DT, &idle);
        }
        if (!isfinite(eng.player.x) || !isfinite(eng.player.y)) {
            sc.ok = false;
            continue;
        }

        /* Walk to and talk to every reachable NPC in the scene. */
        pop_strset_t scene_npcs_talked;
        strset_init(&scene_npcs_talked);
        for (size_t n = 0; n < scene.npc_count; n++) {
            const pop_npc_t *N = &scene.npcs[n];
            char npc_id[POP_STRSET_ITEM_LEN];
            copy_pop_str(N->id, npc_id, sizeof(npc_id));
            if (npc_id[0] == '\0') {
                continue;
            }
            if (!strset_add(&scene_npcs_talked, npc_id)) {
                continue;
            }
            if (isfinite(N->x)) {
                if (!walk_player_to_x(&eng, N->x, 120)) {
                    sc.ok = false;
                }
            }
            sc.npcs_talked++;

            for (size_t d = 0; d < scene.dialog_count; d++) {
                if (pop_str_eq_slice(scene.dialogs[d].character_id, N->id)) {
                    fire_dialog_chain(&scene, d, &events_fired);
                }
            }
        }

        /* Also process any non-NPC dialogs (e.g. player/narrator events) in the scene. */
        for (size_t d = 0; d < scene.dialog_count; d++) {
            char cid[POP_STRSET_ITEM_LEN];
            copy_pop_str(scene.dialogs[d].character_id, cid, sizeof(cid));
            if (!strset_contains(&scene_npcs_talked, cid)) {
                fire_dialog_chain(&scene, d, &events_fired);
            }
        }

        /* Collect every <item> pickup in the scene. */
        for (size_t k = 0; k < scene.item_count; k++) {
            const pop_item_t *I = &scene.items[k];
            if (isfinite(I->x)) {
                if (!walk_player_to_x(&eng, I->x, 120)) {
                    sc.ok = false;
                }
            }
            char item_id[96];
            copy_pop_str(I->id, item_id, sizeof(item_id));
            if (item_id[0] != '\0') {
                char got_key[POP_STRSET_ITEM_LEN];
                snprintf(got_key, sizeof(got_key), "gotItem_%s", item_id);
                strset_add(&items_collected, got_key);
            }
        }

        /* Traverse every <door> into connected scenes. */
        for (size_t d = 0; d < scene.door_count; d++) {
            const pop_door_t *D = &scene.doors[d];
            char raw[192];
            copy_pop_str(D->target_scene, raw, sizeof(raw));
            pop_door_target_t tgt;
            if (!pop_cli_parse_door_target(raw, &tgt)) {
                continue;
            }
            if (tgt.is_map) {
                sc.map_exit = true;
                sc.doors_traversed++;
                continue;
            }
            if (tgt.is_dest_placeholder) {
                sc.doors_traversed++;
                continue;
            }

            char dest_path[POP_PATH_MAX];
            if (!pop_cli_resolve_bundle_path(assets_dir, tgt.island, tgt.scene,
                                             dest_path, sizeof(dest_path))) {
                continue;
            }

            sc.doors_traversed++;

            /* Stay within the current island's scene graph for per-island BFS. */
            if (strcmp(tgt.island, island) == 0) {
                char dest_key[192];
                snprintf(dest_key, sizeof(dest_key), "%s/%s", tgt.island, tgt.scene);
                if (!strset_contains(&visited, dest_key) && q_tail < POP_MAX_BFS_QUEUE) {
                    strset_add(&visited, dest_key);
                    bfs_node_t *next = &queue[q_tail++];
                    memset(next, 0, sizeof(*next));
                    snprintf(next->island, sizeof(next->island), "%s", tgt.island);
                    snprintf(next->scene, sizeof(next->scene), "%s", tgt.scene);
                    next->spawn_x = D->x;
                    next->spawn_y = D->y;
                    next->has_spawn = (fabsf(D->x) >= 1.0f || fabsf(D->y) >= 1.0f);
                }
            }
        }
    }

    sc.events_fired = events_fired.count;
    sc.items_collected = items_collected.count;
    if (sc.scenes_visited == 0) {
        sc.ok = false;
    }
    return sc;
}

static const char *lookup_entry_scene(const char *island) {
    for (size_t i = 0; i < k_playable_island_count; i++) {
        if (strcmp(k_playable_islands[i].island, island) == 0) {
            return k_playable_islands[i].entry_scene;
        }
    }
    if (strcmp(island, "clubhouse") == 0) {
        return "clubhouse";
    }
    if (strcmp(island, "zomberry2") == 0) {
        return "level1";
    }
    return "mainStreet";
}

int pop_cli_cmd_playthrough(pop_arena_t *arena, const char *island_arg, const char *assets_dir) {
    double t0 = monotonic_ms();
    bool run_all = ascii_ieq(island_arg, "all");

    printf("%-12s | %14s | %15s | %11s | %12s | %15s | %8s | %s\n",
           "island", "scenes_visited", "doors_traversed", "npcs_talked",
           "events_fired", "items_collected", "map_exit", "status");
    printf("-------------+----------------+-----------------+-------------+--------------+-----------------+----------+--------\n");

    size_t tot_scenes = 0;
    size_t tot_doors = 0;
    size_t tot_npcs = 0;
    size_t tot_events = 0;
    size_t tot_items = 0;
    size_t tot_map = 0;
    size_t failures = 0;

    if (run_all) {
        for (size_t i = 0; i < k_playable_island_count; i++) {
            island_scorecard_t sc = run_island_playthrough(
                arena, assets_dir,
                k_playable_islands[i].island,
                k_playable_islands[i].entry_scene);
            printf("%-12s | %14zu | %15zu | %11zu | %12zu | %15zu | %8s | %s\n",
                   sc.island, sc.scenes_visited, sc.doors_traversed, sc.npcs_talked,
                   sc.events_fired, sc.items_collected, sc.map_exit ? "yes" : "no",
                   sc.ok ? "PASS" : "FAIL");
            tot_scenes += sc.scenes_visited;
            tot_doors += sc.doors_traversed;
            tot_npcs += sc.npcs_talked;
            tot_events += sc.events_fired;
            tot_items += sc.items_collected;
            if (sc.map_exit) {
                tot_map++;
            }
            if (!sc.ok) {
                failures++;
            }
        }
        printf("-------------+----------------+-----------------+-------------+--------------+-----------------+----------+--------\n");
        printf("%-12s | %14zu | %15zu | %11zu | %12zu | %15zu | %5zu/%-2zu | %s\n",
               "TOTAL (20)", tot_scenes, tot_doors, tot_npcs,
               tot_events, tot_items, tot_map, k_playable_island_count,
               failures == 0 ? "PASS" : "FAIL");
    } else {
        const char *entry = lookup_entry_scene(island_arg);
        island_scorecard_t sc = run_island_playthrough(arena, assets_dir, island_arg, entry);
        printf("%-12s | %14zu | %15zu | %11zu | %12zu | %15zu | %8s | %s\n",
               sc.island, sc.scenes_visited, sc.doors_traversed, sc.npcs_talked,
               sc.events_fired, sc.items_collected, sc.map_exit ? "yes" : "no",
               sc.ok ? "PASS" : "FAIL");
        if (!sc.ok) {
            failures++;
        }
    }

    double elapsed_ms = monotonic_ms() - t0;
    printf("\narena peak: %zu bytes | elapsed: %.1f ms\n", arena->peak, elapsed_ms);
    return failures == 0 ? 0 : 1;
}

/* Interactive REPL state and helpers. */
typedef struct repl_state {
    pop_arena_t *arena;
    const char *assets_dir;
    char island[64];
    char scene_name[128];
    pop_scene_t scene;
    pop_engine_t eng;
    bool loaded;
    pop_strset_t quests;
    pop_strset_t inventory;
} repl_state_t;

static bool repl_load_scene(repl_state_t *st, const char *island, const char *scene_name,
                            bool has_spawn, float sx, float sy) {
    char path[POP_PATH_MAX];
    if (!pop_cli_resolve_bundle_path(st->assets_dir, island, scene_name, path, sizeof(path))) {
        printf("error: scene bundle not found for %s/%s\n", island, scene_name);
        return false;
    }

    pop_arena_reset(st->arena);
    pop_scene_t next_scene;
    if (!pop_scene_load_bundle(st->arena, path, &next_scene)) {
        printf("error: failed to parse %s\n", path);
        return false;
    }

    st->scene = next_scene;
    snprintf(st->island, sizeof(st->island), "%s", island);
    snprintf(st->scene_name, sizeof(st->scene_name), "%s", scene_name);
    pop_engine_init(&st->eng, &st->scene, 960.0f, 540.0f);
    if (has_spawn && isfinite(sx) && isfinite(sy) && has_valid_bounds(&st->scene.bounds)) {
        if (sx >= st->scene.bounds.left && sx <= st->scene.bounds.right &&
            sy >= st->scene.bounds.top && sy <= st->scene.bounds.bottom) {
            st->eng.player.x = sx;
            st->eng.player.y = sy;
        }
    }
    st->loaded = true;
    printf("Loaded %s/%s | bounds=[%.0f,%.0f]->[%.0f,%.0f] | doors=%zu npcs=%zu items=%zu dialogs=%zu\n",
           st->island, st->scene_name,
           st->scene.bounds.left, st->scene.bounds.top,
           st->scene.bounds.right, st->scene.bounds.bottom,
           st->scene.door_count, st->scene.npc_count,
           st->scene.item_count, st->scene.dialog_count);
    return true;
}

static void repl_print_help(void) {
    puts("Commands:");
    puts("  status                  Show scene, player, doors, NPCs, and items");
    puts("  walk <x>                Walk player to X coordinate");
    puts("  jump                    Jump and step physics until landing");
    puts("  talk <npc|index>        Talk to an NPC by id or index");
    puts("  take <item|index>       Walk to and collect an item by id or index");
    puts("  enter <door|index>      Traverse a door by id or index");
    puts("  travel <island>/<scene> Jump directly to any island/scene (or <island>)");
    puts("  map                     List all 20 islands and entry scenes");
    puts("  quests                  List fired quest/dialog events");
    puts("  items                   List collected inventory items and scene pickups");
    puts("  help                    Show this help");
    puts("  quit                    Exit the REPL");
}

static void repl_print_status(const repl_state_t *st) {
    printf("Scene: %s/%s | player=(%.1f, %.1f) vel=(%.1f, %.1f) grounded=%s facing=%s | ticks=%llu (%.2fs)\n",
           st->island, st->scene_name,
           st->eng.player.x, st->eng.player.y,
           st->eng.player.vx, st->eng.player.vy,
           st->eng.player.grounded ? "yes" : "no",
           st->eng.player.facing_left ? "left" : "right",
           (unsigned long long)st->eng.tick_count, st->eng.sim_time);

    if (st->scene.door_count > 0) {
        printf("Doors (%zu):\n", st->scene.door_count);
        for (size_t i = 0; i < st->scene.door_count; i++) {
            const pop_door_t *D = &st->scene.doors[i];
            printf("  [%zu] ", i);
            print_str(D->id);
            fputs(" -> ", stdout);
            print_str(D->target_scene);
            printf(" @ (%.0f, %.0f)\n", D->x, D->y);
        }
    }
    if (st->scene.npc_count > 0) {
        printf("NPCs (%zu):\n", st->scene.npc_count);
        for (size_t i = 0; i < st->scene.npc_count; i++) {
            const pop_npc_t *N = &st->scene.npcs[i];
            printf("  [%zu] ", i);
            print_str(N->id);
            printf(" @ (%.0f, %.0f)\n", N->x, N->y);
        }
    }
    if (st->scene.item_count > 0) {
        printf("Items (%zu):\n", st->scene.item_count);
        for (size_t i = 0; i < st->scene.item_count; i++) {
            const pop_item_t *I = &st->scene.items[i];
            printf("  [%zu] ", i);
            print_str(I->id);
            printf(" @ (%.0f, %.0f)\n", I->x, I->y);
        }
    }
}

static bool parse_index(const char *s, size_t *out) {
    if (!s || !isdigit((unsigned char)s[0])) {
        return false;
    }
    char *end = NULL;
    unsigned long v = strtoul(s, &end, 10);
    if (!end || *end != '\0') {
        return false;
    }
    *out = (size_t)v;
    return true;
}

int pop_cli_cmd_play(pop_arena_t *arena, const char *assets_dir, const char *initial_scene) {
    repl_state_t st;
    memset(&st, 0, sizeof(st));
    st.arena = arena;
    st.assets_dir = assets_dir;
    strset_init(&st.quests);
    strset_init(&st.inventory);

    const char *start = (initial_scene && initial_scene[0]) ? initial_scene : "hub/homeHub";
    pop_door_target_t init_tgt;
    if (pop_cli_parse_door_target(start, &init_tgt) && init_tgt.valid) {
        if (!repl_load_scene(&st, init_tgt.island, init_tgt.scene, false, 0.0f, 0.0f)) {
            return 1;
        }
    } else {
        const char *entry = lookup_entry_scene(start);
        if (!repl_load_scene(&st, start, entry, false, 0.0f, 0.0f)) {
            return 1;
        }
    }

    puts("PoppyTroppy native CLI REPL (type 'help' for commands, 'quit' to exit)");

    char line[256];
    for (;;) {
        printf("[%s/%s]> ", st.island, st.scene_name);
        fflush(stdout);
        if (!fgets(line, sizeof(line), stdin)) {
            putchar('\n');
            break;
        }

        /* Strip trailing newline/CR. */
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) {
            line[--len] = '\0';
        }
        char *p = line;
        while (*p && isspace((unsigned char)*p)) {
            p++;
        }
        if (*p == '\0') {
            continue;
        }

        char cmd[32];
        char arg[192];
        cmd[0] = '\0';
        arg[0] = '\0';
        int parts = sscanf(p, "%31s %191s", cmd, arg);
        if (parts <= 0) {
            continue;
        }

        if (strcmp(cmd, "quit") == 0 || strcmp(cmd, "exit") == 0) {
            break;
        } else if (strcmp(cmd, "help") == 0) {
            repl_print_help();
        } else if (strcmp(cmd, "status") == 0) {
            repl_print_status(&st);
        } else if (strcmp(cmd, "walk") == 0) {
            if (parts < 2) {
                puts("usage: walk <x>");
                continue;
            }
            float target_x = strtof(arg, NULL);
            uint64_t before = st.eng.tick_count;
            walk_player_to_x(&st.eng, target_x, 600);
            printf("Walked to (%.1f, %.1f) in %llu ticks\n",
                   st.eng.player.x, st.eng.player.y,
                   (unsigned long long)(st.eng.tick_count - before));
        } else if (strcmp(cmd, "jump") == 0) {
            pop_input_t in = { 0.0f, true };
            float min_y = st.eng.player.y;
            pop_engine_step(&st.eng, POP_FIXED_DT, &in);
            in.jump = false;
            for (int t = 0; t < 120; t++) {
                pop_engine_step(&st.eng, POP_FIXED_DT, &in);
                if (st.eng.player.y < min_y) {
                    min_y = st.eng.player.y;
                }
                if (st.eng.player.grounded && t > 2) {
                    break;
                }
            }
            printf("Jumped: apex_y=%.1f landed=(%.1f, %.1f)\n",
                   min_y, st.eng.player.x, st.eng.player.y);
        } else if (strcmp(cmd, "talk") == 0) {
            if (parts < 2) {
                puts("usage: talk <npc|index>");
                continue;
            }
            size_t idx = st.scene.npc_count;
            if (!parse_index(arg, &idx) || idx >= st.scene.npc_count) {
                idx = st.scene.npc_count;
                for (size_t i = 0; i < st.scene.npc_count; i++) {
                    if (pop_str_eq(st.scene.npcs[i].id, arg)) {
                        idx = i;
                        break;
                    }
                }
            }
            if (idx >= st.scene.npc_count) {
                printf("NPC not found: %s\n", arg);
                continue;
            }
            const pop_npc_t *N = &st.scene.npcs[idx];
            walk_player_to_x(&st.eng, N->x, 300);
            printf("Talking to ");
            print_str(N->id);
            printf(" @ (%.0f, %.0f):\n", N->x, N->y);
            size_t shown = 0;
            for (size_t d = 0; d < st.scene.dialog_count; d++) {
                const pop_dialog_entry_t *E = &st.scene.dialogs[d];
                if (!pop_str_eq_slice(E->character_id, N->id)) {
                    continue;
                }
                shown++;
                if (E->is_conversation) {
                    for (size_t ex = 0; ex < E->exchange_count; ex++) {
                        fputs("  Q: ", stdout);
                        print_str(E->exchanges[ex].question);
                        fputs("\n  A: ", stdout);
                        print_str(E->exchanges[ex].answer);
                        putchar('\n');
                    }
                } else if (E->text.len > 0) {
                    fputs("  ", stdout);
                    print_str(E->text);
                    putchar('\n');
                }
                fire_dialog_chain(&st.scene, d, &st.quests);
            }
            if (shown == 0) {
                puts("  (no dialog entries)");
            }
        } else if (strcmp(cmd, "take") == 0) {
            if (parts < 2) {
                puts("usage: take <item|index>");
                continue;
            }
            size_t idx = st.scene.item_count;
            if (!parse_index(arg, &idx) || idx >= st.scene.item_count) {
                idx = st.scene.item_count;
                for (size_t i = 0; i < st.scene.item_count; i++) {
                    if (pop_str_eq(st.scene.items[i].id, arg)) {
                        idx = i;
                        break;
                    }
                }
            }
            if (idx >= st.scene.item_count) {
                printf("Item not found: %s\n", arg);
                continue;
            }
            const pop_item_t *I = &st.scene.items[idx];
            walk_player_to_x(&st.eng, I->x, 300);
            char item_id[96];
            copy_pop_str(I->id, item_id, sizeof(item_id));
            char got_key[POP_STRSET_ITEM_LEN];
            snprintf(got_key, sizeof(got_key), "gotItem_%s", item_id);
            bool added = strset_add(&st.inventory, got_key);
            printf("%s %s\n", added ? "Collected" : "Already have", got_key);
        } else if (strcmp(cmd, "enter") == 0) {
            if (parts < 2) {
                puts("usage: enter <door|index>");
                continue;
            }
            size_t idx = st.scene.door_count;
            if (!parse_index(arg, &idx) || idx >= st.scene.door_count) {
                idx = st.scene.door_count;
                for (size_t i = 0; i < st.scene.door_count; i++) {
                    if (pop_str_eq(st.scene.doors[i].id, arg)) {
                        idx = i;
                        break;
                    }
                }
            }
            if (idx >= st.scene.door_count) {
                printf("Door not found: %s\n", arg);
                continue;
            }
            const pop_door_t *D = &st.scene.doors[idx];
            char raw[192];
            copy_pop_str(D->target_scene, raw, sizeof(raw));
            pop_door_target_t tgt;
            if (!pop_cli_parse_door_target(raw, &tgt)) {
                printf("Door has unparsed target: %s\n", raw);
                continue;
            }
            if (tgt.is_map) {
                puts("Opened Island Map (use 'map' to list islands or 'travel <island>/<scene>').");
                continue;
            }
            if (tgt.is_dest_placeholder) {
                puts("Ad scene placeholder door ('dest'). Use 'travel <island>/<scene>' to move.");
                continue;
            }
            float dx = D->x;
            float dy = D->y;
            bool has_sp = (fabsf(dx) >= 1.0f || fabsf(dy) >= 1.0f);
            repl_load_scene(&st, tgt.island, tgt.scene, has_sp, dx, dy);
        } else if (strcmp(cmd, "travel") == 0) {
            if (parts < 2) {
                puts("usage: travel <island>/<scene>");
                continue;
            }
            pop_door_target_t tgt;
            if (pop_cli_parse_door_target(arg, &tgt) && tgt.valid) {
                repl_load_scene(&st, tgt.island, tgt.scene, false, 0.0f, 0.0f);
            } else {
                const char *entry = lookup_entry_scene(arg);
                repl_load_scene(&st, arg, entry, false, 0.0f, 0.0f);
            }
        } else if (strcmp(cmd, "map") == 0) {
            puts("Playable islands:");
            for (size_t i = 0; i < k_playable_island_count; i++) {
                printf("  %-12s -> %s/%s\n",
                       k_playable_islands[i].island,
                       k_playable_islands[i].island,
                       k_playable_islands[i].entry_scene);
            }
        } else if (strcmp(cmd, "quests") == 0) {
            printf("Fired events (%zu):\n", st.quests.count);
            for (size_t i = 0; i < st.quests.count; i++) {
                printf("  %s\n", st.quests.items[i]);
            }
        } else if (strcmp(cmd, "items") == 0) {
            printf("Inventory (%zu):\n", st.inventory.count);
            for (size_t i = 0; i < st.inventory.count; i++) {
                printf("  %s\n", st.inventory.items[i]);
            }
            printf("Scene items (%zu):\n", st.scene.item_count);
            for (size_t i = 0; i < st.scene.item_count; i++) {
                printf("  [%zu] ", i);
                print_str(st.scene.items[i].id);
                printf(" @ (%.0f, %.0f)\n", st.scene.items[i].x, st.scene.items[i].y);
            }
        } else {
            printf("Unknown command: %s (type 'help')\n", cmd);
        }
    }

    return 0;
}

static void write_bash_completion(FILE *out) {
    static const char *const script =
        "# bash completion for poppytroppy\n"
        "_poppytroppy_completions() {\n"
        "    local cur prev\n"
        "    cur=\"${COMP_WORDS[COMP_CWORD]}\"\n"
        "    prev=\"\"\n"
        "    if [ \"$COMP_CWORD\" -gt 0 ]; then\n"
        "        prev=\"${COMP_WORDS[COMP_CWORD-1]}\"\n"
        "    fi\n"
        "\n"
        "    local subcmds=\"play inspect verify-all playthrough update version completion help\"\n"
        "    local top_flags=\"--scene --assets --tui --no-update --screenshot --version --help\"\n"
        "    local islands=\"all hub jadeScarab fairytale goofball deepDive1 deepDive2 survival1 survival2 survival3 survival4 con1 con2 con3 arab1 arab2 time myth carrot timmy prison\"\n"
        "    local scenes=\"title hub/homeHub hub/baronDeck hub/starcade clubhouse/clubhouse jadeScarab/mainStreet fairytale/mainStreet goofball/mainStreet deepDive1/ship deepDive2/pipeRoom survival1/woods survival2/fishingHole survival3/radioTower survival4/grounds con1/center con2/expo con3/hq arab1/bazaar arab2/entrance time/mainStreet myth/mainStreet carrot/mainStreet timmy/mainStreet prison/mainStreet\"\n"
        "\n"
        "    case \"$prev\" in\n"
        "        --scene)\n"
        "            COMPREPLY=( $(compgen -W \"$scenes\" -- \"$cur\") )\n"
        "            return 0\n"
        "            ;;\n"
        "        --assets)\n"
        "            COMPREPLY=( $(compgen -d -- \"$cur\") )\n"
        "            return 0\n"
        "            ;;\n"
        "        --screenshot)\n"
        "            COMPREPLY=( $(compgen -f -- \"$cur\") )\n"
        "            return 0\n"
        "            ;;\n"
        "    esac\n"
        "\n"
        "    if [ \"$COMP_CWORD\" -eq 1 ]; then\n"
        "        COMPREPLY=( $(compgen -W \"$subcmds $top_flags\" -- \"$cur\") )\n"
        "        return 0\n"
        "    fi\n"
        "\n"
        "    case \"${COMP_WORDS[1]}\" in\n"
        "        playthrough)\n"
        "            if [ \"$COMP_CWORD\" -eq 2 ]; then\n"
        "                COMPREPLY=( $(compgen -W \"$islands\" -- \"$cur\") )\n"
        "            else\n"
        "                COMPREPLY=( $(compgen -W \"--assets\" -- \"$cur\") )\n"
        "            fi\n"
        "            ;;\n"
        "        play)\n"
        "            COMPREPLY=( $(compgen -W \"--scene --assets\" -- \"$cur\") )\n"
        "            ;;\n"
        "        verify-all)\n"
        "            COMPREPLY=( $(compgen -W \"--assets\" -- \"$cur\") )\n"
        "            ;;\n"
        "        update)\n"
        "            COMPREPLY=( $(compgen -W \"--check --force\" -- \"$cur\") )\n"
        "            ;;\n"
        "        completion)\n"
        "            COMPREPLY=( $(compgen -W \"bash zsh install\" -- \"$cur\") )\n"
        "            ;;\n"
        "        inspect)\n"
        "            COMPREPLY=( $(compgen -f -- \"$cur\") )\n"
        "            ;;\n"
        "        --*)\n"
        "            COMPREPLY=( $(compgen -W \"$top_flags\" -- \"$cur\") )\n"
        "            ;;\n"
        "    esac\n"
        "}\n"
        "complete -F _poppytroppy_completions poppytroppy\n";
    fputs(script, out);
}

#ifndef _WIN32
static bool ensure_dir_chain(const char *dir) {
    if (!dir || !dir[0]) {
        return false;
    }
    char tmp[POP_PATH_MAX];
    size_t len = strlen(dir);
    if (len >= sizeof(tmp)) {
        return false;
    }
    memcpy(tmp, dir, len + 1);
    for (size_t i = 1; i < len; i++) {
        if (tmp[i] == '/') {
            tmp[i] = '\0';
            (void)mkdir(tmp, 0755);
            tmp[i] = '/';
        }
    }
    (void)mkdir(tmp, 0755);
    struct stat st;
    return stat(tmp, &st) == 0 && S_ISDIR(st.st_mode);
}
#endif

bool pop_cli_install_bash_completion(char *out_path, size_t out_cap) {
#ifdef _WIN32
    (void)out_path;
    (void)out_cap;
    return false;
#else
    char dir[POP_PATH_MAX];
    const char *xdg = getenv("XDG_DATA_HOME");
    if (xdg && xdg[0]) {
        int n = snprintf(dir, sizeof(dir), "%s/bash-completion/completions", xdg);
        if (n <= 0 || (size_t)n >= sizeof(dir)) {
            return false;
        }
    } else {
        const char *home = getenv("HOME");
        if (!home || !home[0]) {
            return false;
        }
        int n = snprintf(dir, sizeof(dir), "%s/.local/share/bash-completion/completions", home);
        if (n <= 0 || (size_t)n >= sizeof(dir)) {
            return false;
        }
    }
    if (!ensure_dir_chain(dir)) {
        return false;
    }
    char dst[POP_PATH_MAX];
    int dn = snprintf(dst, sizeof(dst), "%s/poppytroppy", dir);
    if (dn <= 0 || (size_t)dn >= sizeof(dst)) {
        return false;
    }
    FILE *fp = fopen(dst, "w");
    if (!fp) {
        return false;
    }
    write_bash_completion(fp);
    if (fclose(fp) != 0) {
        return false;
    }
    if (out_path && out_cap > 0) {
        snprintf(out_path, out_cap, "%s", dst);
    }
    return true;
#endif
}

int pop_cli_cmd_completion(const char *shell) {
    if (!shell || !shell[0] || strcmp(shell, "bash") == 0) {
        write_bash_completion(stdout);
        return 0;
    }
    if (strcmp(shell, "zsh") == 0) {
        puts("#compdef poppytroppy");
        puts("autoload -U +X bashcompinit && bashcompinit");
        write_bash_completion(stdout);
        return 0;
    }
    if (strcmp(shell, "install") == 0) {
        char installed[POP_PATH_MAX];
        if (!pop_cli_install_bash_completion(installed, sizeof(installed))) {
            fprintf(stderr, "error: failed to install bash completion\n");
            return 1;
        }
        printf("installed bash completion to %s\n", installed);
        return 0;
    }
    fprintf(stderr, "usage: poppytroppy completion [bash|zsh|install]\n");
    return 1;
}

void pop_cli_print_usage(const char *prog) {
    printf("Usage:\n");
    printf("  %s [--scene <island/scene>] [--assets <dir>] [--tui] [--no-update]\n", prog);
    printf("  %s --screenshot <out.png> [--scene <island/scene>] [--assets <dir>]\n", prog);
    printf("  %s inspect <bundle.xml>\n", prog);
    printf("  %s verify-all [--assets <dir>]\n", prog);
    printf("  %s playthrough <island|all> [--assets <dir>]\n", prog);
    printf("  %s play [--assets <dir>] [--scene hub/homeHub]\n", prog);
    printf("  %s completion [bash|zsh|install]\n", prog);
    printf("  %s update [--check] [--force]\n", prog);
    printf("  %s version | --version | -v\n", prog);
    printf("  %s <bundle.xml> [bundle2.xml ...]   (legacy scene summary)\n", prog);
    printf("\nDefault --assets: %s\n", POP_CLI_DEFAULT_ASSETS);
}
