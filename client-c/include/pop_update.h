#ifndef POP_UPDATE_H
#define POP_UPDATE_H

#include <stdbool.h>

#ifndef POP_VERSION
#define POP_VERSION "dev"
#endif

#ifndef POP_PLATFORM
#define POP_PLATFORM "unknown"
#endif

#define POP_UPDATE_DEFAULT_MANIFEST_URL \
    "https://github.com/Fracital/PoppyTroppy/releases/download/latest/latest.json"

/* Print "poppytroppy <POP_VERSION> (<POP_PLATFORM>)" to stdout. */
void pop_update_print_version(void);

/* Remove leftover .old binary from a previous Windows self-update (no-op on POSIX). */
void pop_update_cleanup_old(void);

/* Run `poppytroppy update [--check] [--force]`. Returns 0 on success, non-zero on error. */
int pop_update_cmd(bool check_only, bool force);

/* Throttled (once per 6 hours) startup auto-update check for interactive launches. */
void pop_update_auto_check(void);

#endif
