/*
 * pt_core.h: Internal interface shared between standalone poppytroppy-server
 * (main.c) and the holyWisp hw_app_module_v1 plugin (hw_module.c).
 */
#ifndef POPPYTROPPY_PT_CORE_H
#define POPPYTROPPY_PT_CORE_H

#include <stddef.h>
#include <stdint.h>

#define MAX_REQ_BYTES (256 * 1024)
#define MAX_PARAMS    128

typedef struct PtCore PtCore;

typedef struct {
    char *key;
    char *val;
} Param;

typedef struct {
    Param items[MAX_PARAMS];
    int count;
} Params;

typedef void (*PtRespWriteFn)(void *ud, int code, const char *status, const char *ctype,
                              const char *origin, const char *body, size_t body_len);

typedef struct {
    PtRespWriteFn write_fn;
    void         *ud;
} PtRespWriter;

void pt_params_parse(Params *ps, const char *qs);
void pt_params_free(Params *ps);

PtCore *pt_core_create(const char *db_path, const char *snap_dir, char *err, size_t err_cap);
int     pt_core_reload(PtCore *core, char *err, size_t err_cap);
int     pt_core_health(PtCore *core, char *detail, size_t detail_cap);
void    pt_core_destroy(PtCore *core);

void    pt_core_handle_api(PtCore *core, const char *path, const Params *ps,
                           const char *origin, const PtRespWriter *writer);

#endif /* POPPYTROPPY_PT_CORE_H */
