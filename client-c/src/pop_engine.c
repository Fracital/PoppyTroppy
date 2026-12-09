#include "pop_engine.h"

#include <math.h>
#include <string.h>

static float clampf(float v, float lo, float hi) {
    if (v < lo) {
        return lo;
    }
    if (v > hi) {
        return hi;
    }
    return v;
}

static float lerpf(float a, float b, double t) {
    return (float)((double)a + ((double)b - (double)a) * t);
}

static void clamp_camera(pop_camera_t *cam, const pop_rect_t *limits) {
    float max_x = limits->right - cam->view_w;
    float max_y = limits->bottom - cam->view_h;
    if (max_x < limits->left) {
        max_x = limits->left;
    }
    if (max_y < limits->top) {
        max_y = limits->top;
    }
    cam->x = clampf(cam->x, limits->left, max_x);
    cam->y = clampf(cam->y, limits->top, max_y);
}

void pop_engine_init(pop_engine_t *eng, const pop_scene_t *scene, float view_w, float view_h) {
    memset(eng, 0, sizeof(*eng));
    eng->scene = scene;
    eng->fixed_dt = POP_FIXED_DT;
    eng->max_frame_dt = POP_MAX_FRAME_DT;

    eng->player.x = scene->player_spawn_x;
    eng->player.y = scene->player_spawn_y;
    eng->player.prev_x = eng->player.x;
    eng->player.prev_y = eng->player.y;
    eng->player.grounded = true;
    eng->player.facing_left = scene->player_facing_left;

    size_t count = scene->npc_count;
    if (count > POP_MAX_NPCS) {
        count = POP_MAX_NPCS;
    }
    eng->npc_count = count;
    for (size_t i = 0; i < count; i++) {
        pop_npc_sim_t *ns = &eng->npcs[i];
        ns->body.x = scene->npcs[i].x;
        ns->body.y = scene->npcs[i].y;
        ns->body.prev_x = ns->body.x;
        ns->body.prev_y = ns->body.y;
        ns->body.grounded = true;
        ns->body.facing_left = scene->npcs[i].facing_left;
        ns->home_x = scene->npcs[i].x;
        ns->range_x = fabsf(scene->npcs[i].range_x);
        ns->patrol_dir = ns->body.facing_left ? -1.0f : 1.0f;
    }

    eng->camera.view_w = view_w > 0.0f ? view_w : 960.0f;
    eng->camera.view_h = view_h > 0.0f ? view_h : 540.0f;
    eng->camera.x = eng->player.x - eng->camera.view_w * 0.5f;
    eng->camera.y = eng->player.y - eng->camera.view_h * 0.5f;
    clamp_camera(&eng->camera, &scene->camera_limits);
    eng->camera.prev_x = eng->camera.x;
    eng->camera.prev_y = eng->camera.y;
}

static void step_fixed(pop_engine_t *eng, const pop_input_t *input) {
    const float dt = (float)eng->fixed_dt;
    const pop_rect_t *bounds = &eng->scene->bounds;

    /* Snapshot previous transforms for render interpolation. */
    eng->player.prev_x = eng->player.x;
    eng->player.prev_y = eng->player.y;
    eng->camera.prev_x = eng->camera.x;
    eng->camera.prev_y = eng->camera.y;
    for (size_t i = 0; i < eng->npc_count; i++) {
        eng->npcs[i].body.prev_x = eng->npcs[i].body.x;
        eng->npcs[i].body.prev_y = eng->npcs[i].body.y;
    }

    const float run_speed = 360.0f;
    const float jump_vel = -580.0f;
    const float gravity = 1500.0f;

    float mx = input ? clampf(input->move_x, -1.0f, 1.0f) : 0.0f;
    eng->player.vx = mx * run_speed;
    if (mx < -0.01f) {
        eng->player.facing_left = true;
    } else if (mx > 0.01f) {
        eng->player.facing_left = false;
    }

    if (input && input->jump && eng->player.grounded) {
        eng->player.vy = jump_vel;
        eng->player.grounded = false;
    }

    eng->player.vy += gravity * dt;
    eng->player.x += eng->player.vx * dt;
    eng->player.y += eng->player.vy * dt;

    if (eng->player.x < bounds->left) {
        eng->player.x = bounds->left;
        eng->player.vx = 0.0f;
    } else if (eng->player.x > bounds->right) {
        eng->player.x = bounds->right;
        eng->player.vx = 0.0f;
    }

    if (eng->player.y >= bounds->bottom) {
        eng->player.y = bounds->bottom;
        eng->player.vy = 0.0f;
        eng->player.grounded = true;
    } else if (eng->player.y < bounds->top) {
        eng->player.y = bounds->top;
        if (eng->player.vy < 0.0f) {
            eng->player.vy = 0.0f;
        }
    }

    /* Update patrolling NPCs deterministically within their XML patrol range. */
    const float npc_speed = 90.0f;
    for (size_t i = 0; i < eng->npc_count; i++) {
        pop_npc_sim_t *ns = &eng->npcs[i];
        if (ns->range_x <= 0.0f) {
            continue;
        }
        ns->body.x += ns->patrol_dir * npc_speed * dt;
        float lo = ns->home_x - ns->range_x;
        float hi = ns->home_x + ns->range_x;
        if (ns->body.x <= lo) {
            ns->body.x = lo;
            ns->patrol_dir = 1.0f;
            ns->body.facing_left = false;
        } else if (ns->body.x >= hi) {
            ns->body.x = hi;
            ns->patrol_dir = -1.0f;
            ns->body.facing_left = true;
        }
    }

    /* Exponentially damped camera follow clamped to cameraLimits. */
    float target_x = eng->player.x - eng->camera.view_w * 0.5f;
    float target_y = eng->player.y - eng->camera.view_h * 0.65f;
    float follow = 1.0f - expf(-8.0f * dt);
    eng->camera.x += (target_x - eng->camera.x) * follow;
    eng->camera.y += (target_y - eng->camera.y) * follow;
    clamp_camera(&eng->camera, &eng->scene->camera_limits);

    eng->sim_time += eng->fixed_dt;
    eng->tick_count++;
}

uint32_t pop_engine_step(pop_engine_t *eng, double raw_dt, const pop_input_t *input) {
    if (!eng || !eng->scene) {
        return 0;
    }
    if (raw_dt < 0.0) {
        raw_dt = 0.0;
    }
    /* Clamp frame delta so OS stalls cannot cause unbounded catch-up loops. */
    if (raw_dt > eng->max_frame_dt) {
        raw_dt = eng->max_frame_dt;
    }

    eng->accumulator += raw_dt;
    uint32_t ticks = 0;
    while (eng->accumulator >= eng->fixed_dt) {
        step_fixed(eng, input);
        eng->accumulator -= eng->fixed_dt;
        ticks++;
    }
    eng->frame_count++;
    return ticks;
}

void pop_engine_sample_render(const pop_engine_t *eng, pop_render_state_t *out) {
    if (!eng || !out) {
        return;
    }
    double alpha = eng->accumulator / eng->fixed_dt;
    if (alpha < 0.0) {
        alpha = 0.0;
    } else if (alpha > 1.0) {
        alpha = 1.0;
    }

    out->alpha = alpha;
    out->player_x = lerpf(eng->player.prev_x, eng->player.x, alpha);
    out->player_y = lerpf(eng->player.prev_y, eng->player.y, alpha);
    out->camera_x = lerpf(eng->camera.prev_x, eng->camera.x, alpha);
    out->camera_y = lerpf(eng->camera.prev_y, eng->camera.y, alpha);
    out->npc_count = eng->npc_count;
    for (size_t i = 0; i < eng->npc_count; i++) {
        out->npc_x[i] = lerpf(eng->npcs[i].body.prev_x, eng->npcs[i].body.x, alpha);
        out->npc_y[i] = lerpf(eng->npcs[i].body.prev_y, eng->npcs[i].body.y, alpha);
    }
}
