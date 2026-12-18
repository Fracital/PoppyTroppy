#ifndef POP_ASSETS_H
#define POP_ASSETS_H

#include <stdbool.h>
#include <stddef.h>

#define POP_ASSETS_DEFAULT_BASE_URL  "https://pages.eli.gift/pop"
#define POP_ASSETS_FALLBACK_BASE_URL "https://fracital.github.io/Poptropica"

/* Resolve and create the per-user on-demand asset cache directory.
 * POSIX:   $XDG_CACHE_HOME/poppytroppy/assets or $HOME/.cache/poppytroppy/assets
 * Windows: %LOCALAPPDATA%\PoppyTroppy\assets
 * Returns buf on success, or NULL if the buffer is too small or invalid.
 */
const char *pop_assets_default_cache_dir(char *buf, size_t cap);

/* Ensure <assets_dir>/<rel_path> exists on disk as a non-empty regular file.
 * If missing and POPPYTROPPY_OFFLINE != 1, downloads it on demand via curl
 * from POPPYTROPPY_ASSET_BASE (or pages.eli.gift with GitHub Pages fallback).
 * Failed relative paths are cached in memory to prevent repeat fetches.
 */
bool pop_assets_ensure_file(const char *assets_dir,
                            const char *rel_path,
                            char *out_path,
                            size_t out_cap);

/* Convenience wrapper for full paths rooted under assets_dir. */
bool pop_assets_ensure_path(const char *assets_dir, const char *full_path);

#endif /* POP_ASSETS_H */
