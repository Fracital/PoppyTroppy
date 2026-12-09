# Poppytroppy C11 native client design

Date: 2026-12-09

This document defines the architecture for `client-c/`, a standalone C11 native client foundation for Poptropica's archived 2D data and assets. It replaces the legacy Haxe/OpenFL/Ash ECS runtime (3,099 classes, 7.38 MB minified JS) with a small, deterministic, zero-bloat codebase that stays easy to read and maintain.

## Design goals and constraints

1. **Standard C11, zero external dependencies in core**: The core simulation, arena allocator, XML parser, and scene loader compile with `-std=c11 -O2 -Wall -Wextra -Wpedantic` against only `libc` and `libm`. Platform backends (windowing, GPU, audio, HTTP) attach later behind narrow C interfaces.
2. **Data-driven against real archived files**: Consume the existing `.bundle.xml` scene bundles in `archive/www.poptropica.com/cmg/play/resources/data/scenes/` directly without a conversion pipeline.
3. **Arena-allocated, zero per-frame heap churn**: Eliminate the garbage collection spikes of Ash ECS (`_linkedSystems = []` per frame, linked-list node allocation) and Haxe `Xml` DOM trees. Use two arenas:
   - **Scene arena**: Holds parsed scene metadata, layers, hits, doors, NPCs, and string slices for the lifetime of the active scene. Freed in O(1) on scene transition via `pop_arena_reset()`.
   - **Frame scratch arena**: Holds transient per-frame data (visible draw list, collision queries, UI layout) and resets at the end of every frame.
4. **Fixed-timestep simulation + uncapped interpolated rendering**:
   - Simulation runs at a strict 60 Hz (`POP_FIXED_DT = 1.0 / 60.0`), replacing Flash/Lime's 31 FPS cap and Ash's broken catch-up remainder.
   - Incoming frame delta is clamped to `POP_MAX_FRAME_DT = 0.10` seconds (at most 6 simulation steps per frame) to prevent spiral-of-death lag after OS stalls.
   - Render state interpolates smoothly between `prev` and `curr` transforms using `alpha = accumulator / POP_FIXED_DT`, so 60 Hz, 120 Hz, 144 Hz, and 240 Hz monitors all render tear-free without judder.
5. **No over-engineered ECS**: Poptropica is a 2D side-scrolling platformer with a small, bounded entity count per scene (1 player, 1-25 NPCs, 5-20 doors, 10-40 hit surfaces, 4-10 parallax layers). Flat, fixed-capacity or arena-allocated arrays of plain structs replace 246 Ash systems, 206 component classes, and 185 node classes.

## Module boundaries

```
client-c/
  Makefile
  include/
    pop_arena.h   # Bump-pointer arena allocator + non-owning string slices
    pop_xml.h     # Single-pass, zero-copy XML tokenizer/DOM over an arena
    pop_scene.h   # Poptropica .bundle.xml loader (bounds, layers, hits, doors, NPCs)
    pop_engine.h  # Fixed-timestep 60 Hz simulation + interpolated render loop
  src/
    pop_arena.c
    pop_xml.c
    pop_scene.c
    pop_engine.c
    main.c        # CLI runner: loads .bundle.xml scenes, prints summary, runs sim test
```

### 1. Memory and strings (`pop_arena.h`, `pop_arena.c`)

- `pop_arena_t`: Linear bump allocator backed by a single caller-supplied or `malloc`'d byte buffer (`base`, `capacity`, `offset`, `peak`).
- `pop_arena_alloc(arena, size, align)`: Power-of-two aligned allocation returning zeroed memory, or `NULL` on overflow.
- `pop_arena_reset(arena)`: Resets `offset = 0` in O(1), preserving `peak` for telemetry.
- `pop_str_t`: Non-owning `{ const char *data; size_t len; }` view into the loaded file buffer or arena, with `pop_str_eq`, `pop_str_to_f32`, `pop_str_to_u32`, and `pop_str_dup_cstr` helpers.

### 2. Zero-copy XML parser (`pop_xml.h`, `pop_xml.c`)

Poptropica `.bundle.xml` files wrap multiple XML documents inside `<merged><file path="/...">...</file></merged>`. They contain XML comments inside text nodes (for example `<data>dialog.xml,<!--blimp.xml,-->custom1.xml</data>` in `hub/homeHub.bundle.xml`), self-closing tags, single- and double-quoted attributes, and occasional stray whitespace inside tags.

- `pop_xml_node_t` and `pop_xml_attr_t`: Compact intrusive linked nodes allocated from the scene arena. Tag names, attribute names/values, and text bodies are `pop_str_t` slices pointing into the raw XML buffer (or arena-concatenated when comments split a text node).
- Single linear scan with an explicit parent pointer (no recursion depth limit risk on C stacks).
- Skips `<!-- ... -->` comments, `<? ... ?>` processing instructions, and `<!DOCTYPE ...>` declarations; extracts `<![CDATA[...]]>` verbatim.
- Query helpers: `pop_xml_find_child(node, name)`, `pop_xml_attr(node, name)`, `pop_xml_child_text(node, name)`.

### 3. Scene loader (`pop_scene.h`, `pop_scene.c`)

Parses a `.bundle.xml` file into a flat `pop_scene_t`:

- **Metadata**: `scene_type` (`mainstreet`, `default`, etc.), `bounds` (`left`, `top`, `right`, `bottom`), `camera_limits`, `player_spawn` (`x`, `y`, `facing_left`).
- **Layers (`pop_layer_t[]`)**: `id`, `asset` (`.zip` filename), `event` filter, `offset_x`, `offset_y`, `is_hit` flag.
- **Assets (`pop_str_t[]`)**: Comma-separated `<assets>` list (`bundle.zip`, `backdropFinale.zip`, etc.).
- **Hits (`pop_hit_t[]`)**: `id`, `color` (`0xRRGGBB` parsed from hex), `type` (`platform`, `wall`, `ceiling`, `climb`, etc.), `is_platform` flag.
- **Doors (`pop_door_t[]`)**: Direct children of `<doors>` (ignoring nested `<connectingSceneDoors>`), storing `id`, `target_scene`, `x`, `y`, `direction`, `label_text`, `label_type`.
- **NPCs (`pop_npc_t[]`)**: `id`, `event` filter, `variant`, `x`, `y`, `range_x`, `range_y`, `facing_left`, `skin_color`, `hair_color`.

All arrays are allocated contiguously from the scene arena in a two-pass count-then-fill pattern so the resulting `pop_scene_t` is cache-friendly and requires zero `realloc` calls.

### 4. Simulation and render loop (`pop_engine.h`, `pop_engine.c`)

- `pop_entity_state_t`: Stores `prev_x`, `prev_y`, `x`, `y`, `vx`, `vy`, `grounded` for the player and active NPCs.
- `pop_camera_t`: Tracks `prev_x`, `prev_y`, `x`, `y` clamped to `scene->camera_limits` for a given viewport size (default 960x540 logical, scalable to any native aspect/DPI).
- `pop_engine_t`:
  - `fixed_dt = 1.0 / 60.0`
  - `max_frame_dt = 0.10`
  - `accumulator`
  - `tick_count`, `frame_count`
  - `pop_engine_step(engine, raw_dt, &input)`:
    1. Clamps `raw_dt` to `[0.0, max_frame_dt]`.
    2. Adds `raw_dt` to `accumulator`.
    3. While `accumulator >= fixed_dt`: snapshots `prev = curr`, integrates gravity, horizontal velocity, scene bounds clamping, NPC patrol ranges, and camera follow at `fixed_dt`, then decrements `accumulator -= fixed_dt`.
    4. Computes `alpha = accumulator / fixed_dt` in `[0.0, 1.0)` for interpolated rendering (`render_x = prev_x + (x - prev_x) * alpha`).
- `pop_engine_render_state(engine, &out)`: Produces interpolated player, NPC, and camera coordinates ready for any 2D renderer without mutating simulation state.

## Roadmap beyond the foundation

Once the core foundation in `client-c/` is verified against archived scenes:

1. **SWF-lite `.zip` asset reader**: Add `miniz` (single-file public domain zlib/zip) to unpack `resources/assets/scenes/<island>/<scene>/*.zip` (`library.json` + atlas PNGs) into the scene arena.
2. **2D GPU backend**: Attach an SDL3 + OpenGL 3.3 / WebGPU renderer consuming `pop_render_state_t` with a single instanced textured-quad pipeline, opaque swapchain (`alpha = false`), and native DPI scaling.
3. **Character rig and animation**: Parse `resources/data/entity/character/partKeys.bundle.xml` and animation XMLs into a flat bone/part table.
4. **HTTP state client**: Talk to the custom C11 backend (`server/`) for profiles, inventory, island events, and clubhouse saves, keeping SmartFox multiplayer optional.
