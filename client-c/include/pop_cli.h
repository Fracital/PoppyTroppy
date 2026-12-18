#ifndef POP_CLI_H
#define POP_CLI_H

#include "pop_arena.h"
#include "pop_scene.h"

#include <stdbool.h>
#include <stddef.h>

#define POP_CLI_DEFAULT_ASSETS "./archive/www.poptropica.com/cmg/play"

typedef struct pop_door_target {
    char island[64];
    char scene[128];
    bool is_map;
    bool is_dest_placeholder;
    bool valid;
} pop_door_target_t;

typedef struct pop_island_entry {
    const char *island;
    const char *entry_scene;
} pop_island_entry_t;

/* Resolve a Poptropica door <scene> string into island + scene path. */
bool pop_cli_parse_door_target(const char *raw, pop_door_target_t *out);

/* Build the on-disk .bundle.xml path for (assets_dir, island, scene). */
bool pop_cli_resolve_bundle_path(const char *assets_dir,
                                 const char *island,
                                 const char *scene,
                                 char *out_path,
                                 size_t out_cap);

/* Print detailed inspection of a single .bundle.xml scene file. */
int pop_cli_cmd_inspect(pop_arena_t *arena, const char *bundle_path);

/* Verify all playable .bundle.xml scenes under <assets_dir>/resources/data/scenes/. */
int pop_cli_cmd_verify_all(pop_arena_t *arena, const char *assets_dir);

/* Run end-to-end BFS gameplay playthrough for one island or "all". */
int pop_cli_cmd_playthrough(pop_arena_t *arena, const char *island_arg, const char *assets_dir);

/* Interactive native terminal REPL for playing/debugging any scene. */
int pop_cli_cmd_play(pop_arena_t *arena, const char *assets_dir, const char *initial_scene);

/* Legacy single-scene summary check used by poppytroppy-client. */
int pop_cli_run_legacy_check(pop_arena_t *arena, const char *bundle_path);

/* Print shell completion script ("bash" or "zsh"), or install it ("install"). */
int pop_cli_cmd_completion(const char *shell);

/* Write bash completion file to user bash-completion dir (POSIX only). */
bool pop_cli_install_bash_completion(char *out_path, size_t out_cap);

/* Print CLI usage help. */
void pop_cli_print_usage(const char *prog);

#endif
