#ifndef POP_ENGINE_H
#define POP_ENGINE_H

#include "pop_scene.h"

#define POP_FIXED_HZ      60.0
#define POP_FIXED_DT      (1.0 / POP_FIXED_HZ)
#define POP_MAX_FRAME_DT  0.10
#define POP_MAX_NPCS      64

typedef struct pop_input {
    float move_x; /* -1.0 left, +1.0 right */
    bool jump;
} pop_input_t;

typedef struct pop_body {
    float prev_x;
    float prev_y;
    float x;
    float y;
    float vx;
    float vy;
    bool grounded;
    bool facing_left;
} pop_body_t;

typedef struct pop_npc_sim {
    pop_body_t body;
    float home_x;
    float range_x;
    float patrol_dir;
} pop_npc_sim_t;

typedef struct pop_camera {
    float prev_x;
    float prev_y;
    float x;
    float y;
    float view_w;
    float view_h;
} pop_camera_t;

typedef struct pop_render_state {
    double alpha;
    float player_x;
    float player_y;
    float camera_x;
    float camera_y;
    size_t npc_count;
    float npc_x[POP_MAX_NPCS];
    float npc_y[POP_MAX_NPCS];
} pop_render_state_t;

typedef struct pop_engine {
    const pop_scene_t *scene;
    pop_body_t player;
    pop_npc_sim_t npcs[POP_MAX_NPCS];
    size_t npc_count;
    pop_camera_t camera;

    double fixed_dt;
    double max_frame_dt;
    double accumulator;
    double sim_time;
    uint64_t tick_count;
    uint64_t frame_count;
} pop_engine_t;

void pop_engine_init(pop_engine_t *eng, const pop_scene_t *scene, float view_w, float view_h);

/*
 * Advance fixed-timestep simulation by raw_dt seconds (clamped to max_frame_dt).
 * Returns the number of fixed 60 Hz ticks executed on this frame.
 */
uint32_t pop_engine_step(pop_engine_t *eng, double raw_dt, const pop_input_t *input);

/*
 * Compute interpolated render coordinates for uncapped display refresh rates.
 */
void pop_engine_sample_render(const pop_engine_t *eng, pop_render_state_t *out);

#endif
