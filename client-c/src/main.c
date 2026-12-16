#include "pop_arena.h"
#include "pop_engine.h"
#include "pop_scene.h"

#include <stdio.h>
#include <string.h>

static void print_str(pop_str_t s) {
    if (s.data && s.len > 0) {
        fwrite(s.data, 1, s.len, stdout);
    } else {
        fputs("(none)", stdout);
    }
}

static int run_scene_check(pop_arena_t *arena, const char *path) {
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

    /* Verify fixed 60 Hz sim under an uncapped 144 Hz render loop + a 500 ms stall. */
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

    /* Inject a 500 ms OS stall and verify delta clamping caps catch-up to 6 ticks. */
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

int main(int argc, char **argv) {
    static const char *const default_scenes[] = {
        "/home/dev/src/poppytroppy/archive/www.poptropica.com/cmg/play/resources/data/scenes/carrot/mainStreet.bundle.xml",
        "/home/dev/src/poppytroppy/archive/www.poptropica.com/cmg/play/resources/data/scenes/hub/homeHub.bundle.xml"
    };

    pop_arena_t arena;
    if (!pop_arena_init(&arena, 2u * 1024u * 1024u)) {
        fprintf(stderr, "error: failed to allocate 2 MiB scene arena\n");
        return 1;
    }

    int failures = 0;
    if (argc > 1) {
        for (int i = 1; i < argc; i++) {
            failures += run_scene_check(&arena, argv[i]);
        }
    } else {
        for (size_t i = 0; i < sizeof(default_scenes) / sizeof(default_scenes[0]); i++) {
            failures += run_scene_check(&arena, default_scenes[i]);
        }
    }

    printf("arena peak usage: %zu / %zu bytes\n", arena.peak, arena.capacity);
    pop_arena_destroy(&arena);
    return failures == 0 ? 0 : 1;
}
