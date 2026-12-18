#include "pop_arena.h"
#include "pop_assets.h"
#include "pop_cli.h"
#include "pop_update.h"
#ifdef POP_HAVE_GTK3
#include "pop_gui.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static bool dir_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static const char *resolve_default_assets(char *buf, size_t cap) {
    const char *env = getenv("POPPYTROPPY_ASSETS");
    if (env && env[0]) {
        return env;
    }
    if (dir_exists(POP_CLI_DEFAULT_ASSETS)) {
        return POP_CLI_DEFAULT_ASSETS;
    }
#ifdef _WIN32
    const char *user_profile = getenv("USERPROFILE");
    if (user_profile && user_profile[0]) {
        int n = snprintf(buf, cap, "%s\\src\\poppytroppy\\archive\\www.poptropica.com\\cmg\\play", user_profile);
        if (n > 0 && (size_t)n < cap && dir_exists(buf)) {
            return buf;
        }
    }
#else
    const char *home = getenv("HOME");
    if (home && home[0]) {
        int n = snprintf(buf, cap, "%s/src/poppytroppy/archive/www.poptropica.com/cmg/play", home);
        if (n > 0 && (size_t)n < cap && dir_exists(buf)) {
            return buf;
        }
    }
#endif
    const char *cache_dir = pop_assets_default_cache_dir(buf, cap);
    if (cache_dir && cache_dir[0]) {
        return cache_dir;
    }
    return POP_CLI_DEFAULT_ASSETS;
}

static bool prog_is_legacy_client(const char *argv0) {
    if (!argv0) {
        return false;
    }
    const char *s1 = strrchr(argv0, '/');
    const char *s2 = strrchr(argv0, '\\');
    const char *slash = (s1 && s2) ? (s1 > s2 ? s1 : s2) : (s1 ? s1 : s2);
    const char *base = slash ? (slash + 1) : argv0;
    return strcmp(base, "poppytroppy-client") == 0 ||
           strcmp(base, "poppytroppy-client.exe") == 0;
}

static bool has_gui_display(void) {
    const char *disp = getenv("DISPLAY");
    if (disp && disp[0]) {
        return true;
    }
    const char *wdisp = getenv("WAYLAND_DISPLAY");
    return wdisp && wdisp[0];
}

static bool is_launch_flag(const char *arg) {
    return strcmp(arg, "--scene") == 0 ||
           strcmp(arg, "--assets") == 0 ||
           strcmp(arg, "--tui") == 0 ||
           strcmp(arg, "--screenshot") == 0 ||
           strcmp(arg, "--no-update") == 0;
}

int main(int argc, char **argv) {
    static const char *const default_scenes[] = {
        "/home/dev/src/poppytroppy/archive/www.poptropica.com/cmg/play/resources/data/scenes/carrot/mainStreet.bundle.xml",
        "/home/dev/src/poppytroppy/archive/www.poptropica.com/cmg/play/resources/data/scenes/hub/homeHub.bundle.xml"
    };

    pop_update_cleanup_old();

    const char *prog = (argc > 0 && argv[0]) ? argv[0] : "poppytroppy";

    if (argc >= 2 && (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0 ||
                      strcmp(argv[1], "help") == 0)) {
        pop_cli_print_usage(prog);
        return 0;
    }

    if (argc >= 2 && (strcmp(argv[1], "version") == 0 ||
                      strcmp(argv[1], "--version") == 0 ||
                      strcmp(argv[1], "-v") == 0)) {
        pop_update_print_version();
        return 0;
    }

    if (argc >= 2 && strcmp(argv[1], "completion") == 0) {
        const char *shell = (argc >= 3) ? argv[2] : "bash";
        return pop_cli_cmd_completion(shell);
    }

    if (argc >= 2 && strcmp(argv[1], "update") == 0) {
        bool check_only = false;
        bool force = false;
        for (int i = 2; i < argc; i++) {
            if (strcmp(argv[i], "--check") == 0) {
                check_only = true;
            } else if (strcmp(argv[i], "--force") == 0) {
                force = true;
            } else {
                fprintf(stderr, "error: unknown option for update: %s\n", argv[i]);
                return 1;
            }
        }
        return pop_update_cmd(check_only, force);
    }

    char assets_buf[512];
    const char *default_assets = resolve_default_assets(assets_buf, sizeof(assets_buf));

    /* Top-level interactive launch: `poppytroppy` with no args, or --scene/--tui/--screenshot/--no-update. */
    if (!prog_is_legacy_client(prog) && (argc == 1 || is_launch_flag(argv[1]))) {
        const char *assets_dir = default_assets;
        const char *initial_scene = "hub/homeHub";
        const char *screenshot_path = NULL;
        bool scene_explicit = false;
        bool force_tui = false;
        bool no_update = false;

        for (int i = 1; i < argc; i++) {
            if (strcmp(argv[i], "--scene") == 0 && i + 1 < argc) {
                initial_scene = argv[++i];
                scene_explicit = true;
            } else if (strcmp(argv[i], "--assets") == 0 && i + 1 < argc) {
                assets_dir = argv[++i];
            } else if (strcmp(argv[i], "--tui") == 0) {
                force_tui = true;
            } else if (strcmp(argv[i], "--no-update") == 0) {
                no_update = true;
            } else if (strcmp(argv[i], "--screenshot") == 0 && i + 1 < argc) {
                screenshot_path = argv[++i];
            } else {
                fprintf(stderr, "error: unknown option: %s\n", argv[i]);
                return 1;
            }
        }

        if (screenshot_path) {
#ifdef POP_HAVE_GTK3
            return pop_gui_screenshot(assets_dir, initial_scene, screenshot_path);
#else
            fprintf(stderr, "error: --screenshot requires GTK3/Cairo support (compiled with HAVE_GTK3=0)\n");
            return 1;
#endif
        }

        if (!no_update) {
            pop_update_auto_check();
        }

#ifdef POP_HAVE_GTK3
        if (!force_tui && has_gui_display()) {
            return pop_gui_run(assets_dir, initial_scene, !scene_explicit);
        }
#else
        (void)scene_explicit;
        (void)force_tui;
        (void)has_gui_display;
#endif

        pop_arena_t tui_arena;
        if (!pop_arena_init(&tui_arena, 4u * 1024u * 1024u)) {
            fprintf(stderr, "error: failed to allocate 4 MiB scene arena\n");
            return 1;
        }
        int tui_rc = pop_cli_cmd_play(&tui_arena, assets_dir, initial_scene);
        pop_arena_destroy(&tui_arena);
        return tui_rc;
    }

    pop_arena_t arena;
    if (!pop_arena_init(&arena, 4u * 1024u * 1024u)) {
        fprintf(stderr, "error: failed to allocate 4 MiB scene arena\n");
        return 1;
    }

    int rc = 0;

    if (argc == 1) {
        /* Legacy poppytroppy-client no-arg invocation. */
        int failures = 0;
        for (size_t i = 0; i < sizeof(default_scenes) / sizeof(default_scenes[0]); i++) {
            failures += pop_cli_run_legacy_check(&arena, default_scenes[i]);
        }
        printf("arena peak usage: %zu / %zu bytes\n", arena.peak, arena.capacity);
        rc = (failures == 0) ? 0 : 1;
    } else if (strcmp(argv[1], "inspect") == 0) {
        if (argc < 3) {
            fprintf(stderr, "usage: %s inspect <bundle.xml>\n", prog);
            rc = 1;
        } else {
            rc = pop_cli_cmd_inspect(&arena, argv[2]);
        }
    } else if (strcmp(argv[1], "verify-all") == 0) {
        const char *assets_dir = default_assets;
        for (int i = 2; i < argc; i++) {
            if (strcmp(argv[i], "--assets") == 0 && i + 1 < argc) {
                assets_dir = argv[++i];
            } else {
                fprintf(stderr, "error: unknown option for verify-all: %s\n", argv[i]);
                pop_arena_destroy(&arena);
                return 1;
            }
        }
        rc = pop_cli_cmd_verify_all(&arena, assets_dir);
    } else if (strcmp(argv[1], "playthrough") == 0) {
        if (argc < 3) {
            fprintf(stderr, "usage: %s playthrough <island|all> [--assets <dir>]\n", prog);
            rc = 1;
        } else {
            const char *island_arg = argv[2];
            const char *assets_dir = default_assets;
            for (int i = 3; i < argc; i++) {
                if (strcmp(argv[i], "--assets") == 0 && i + 1 < argc) {
                    assets_dir = argv[++i];
                } else {
                    fprintf(stderr, "error: unknown option for playthrough: %s\n", argv[i]);
                    pop_arena_destroy(&arena);
                    return 1;
                }
            }
            rc = pop_cli_cmd_playthrough(&arena, island_arg, assets_dir);
        }
    } else if (strcmp(argv[1], "play") == 0) {
        const char *assets_dir = default_assets;
        const char *initial_scene = "hub/homeHub";
        for (int i = 2; i < argc; i++) {
            if (strcmp(argv[i], "--assets") == 0 && i + 1 < argc) {
                assets_dir = argv[++i];
            } else if (strcmp(argv[i], "--scene") == 0 && i + 1 < argc) {
                initial_scene = argv[++i];
            } else {
                fprintf(stderr, "error: unknown option for play: %s\n", argv[i]);
                pop_arena_destroy(&arena);
                return 1;
            }
        }
        rc = pop_cli_cmd_play(&arena, assets_dir, initial_scene);
    } else {
        /* Legacy behavior: treat arguments as .bundle.xml paths. */
        int failures = 0;
        for (int i = 1; i < argc; i++) {
            failures += pop_cli_run_legacy_check(&arena, argv[i]);
        }
        printf("arena peak usage: %zu / %zu bytes\n", arena.peak, arena.capacity);
        rc = (failures == 0) ? 0 : 1;
    }

    pop_arena_destroy(&arena);
    return rc;
}
