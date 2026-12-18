#ifndef POP_GUI_H
#define POP_GUI_H

#include <stdbool.h>

/*
 * Launch the interactive GTK3 + Cairo desktop window starting at
 * initial_scene (e.g. "hub/homeHub"), or at the Pick A Character title screen
 * when start_at_title is true.
 * Returns 0 on clean exit, non-zero on error.
 */
int pop_gui_run(const char *assets_dir, const char *initial_scene, bool start_at_title);

/*
 * Render a single scene offscreen via Cairo (1280x720) and write it to out_png.
 * Does not require a display server.
 * Returns 0 on success, non-zero on error.
 */
int pop_gui_screenshot(const char *assets_dir,
                       const char *scene_spec,
                       const char *out_png);

#endif
