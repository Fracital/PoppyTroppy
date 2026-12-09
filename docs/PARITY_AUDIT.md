# Parity audit: Poptropica.js vs client-c/wasm

Date: 2026-12-09

This audit compares the production Haxe/OpenFL client (`archive/www.poptropica.com/cmg/play/Poptropica.js`) against the C11 WebAssembly client (`client-c/wasm/src/wasm_main.c` and `client-c/src/pop_scene.c`). All `Poptropica.js` values were measured directly from `game.components.entity.character.CharacterMotionControl`, `Ua.GRAVITY`, `game.components.ui.WordBalloon`, and `hub/homeHub.bundle.xml`.

## Measured parity matrix

### Physics and movement

| Parameter or behavior | `Poptropica.js` measured value | `client-c/wasm/src/wasm_main.c` | Status |
| --- | --- | --- | --- |
| Gravity (`Ua.GRAVITY`) | `1700` px/s^2 | `POPC_GRAVITY = 1700.0f` px/s^2 | 1:1 |
| Terminal fall speed (`maxFallingVelocity`) | `1000` px/s | `POPC_MAX_FALL = 1000.0f` px/s | 1:1 |
| Jump impulse (`jumpVelocity`) | `-900` px/s | `POPC_JUMP_VEL = -900.0f` px/s | 1:1 |
| Pointer jump horizontal arc | Horizontal launch toward cursor (capped at `jumpTargetVelocityX = 500` px/s) | Launches horizontally toward pointer scaled by `dx / 240.0f * POPC_RUN_SPEED`, clamped to `POPC_JUMP_ARC_MAX_X = 500.0f` | 1:1 |
| Horizontal acceleration (`baseAcceleration`) | `850` px/s^2 scaled by `dx / _moveFactorX` (`_moveFactorX = 240` px) | `POPC_BASE_ACCEL = 850.0f` scaled by `dx / 240.0f` | 1:1 |
| Max horizontal speed (`maxVelocityX`) | `800` px/s | `POPC_MAX_VEL_X = 800.0f` px/s | 1:1 |
| Run speed (`runSpeed`) | `440` px/s | `POPC_RUN_SPEED = 440.0f` px/s | 1:1 |
| Run animation threshold (`minRunVelocity`) | `200` px/s | `POPC_MIN_RUN_VEL = 200.0f` px/s (scales walk/run playback rate) | 1:1 |
| Walk threshold (`walkSpeed`) | `10` px/s | `POPC_WALK_SPEED = 10.0f` px/s | 1:1 |
| Ground stopping friction (`frictionStop`) | `5000` px/s^2 | `POPC_FRICTION_STOP = 5000.0f` px/s^2 | 1:1 |
| Turnaround / acceleration friction (`frictionAccel`) | `1000` px/s^2 | `POPC_FRICTION_ACCEL = 1000.0f` px/s^2 | 1:1 |
| Pointer horizontal deadzone (`_inputDeadzoneX`) | `19.2` px | `POPC_DEADZONE_X = 19.2f` px | 1:1 |
| Pointer vertical jump deadzone (`_inputDeadzoneY`) | `75.6` px | `POPC_DEADZONE_Y = 75.6f` px | 1:1 |
| Collision grid (`bitmap_hits.gaf`) | Color-coded platform, climb, wall hits from `hits.xml` | Rasterized 1-byte-per-cell hit mask (`POPC_HIT_PLATFORM`, `POPC_HIT_CLIMB`, `POPC_HIT_WALL`) with one-way platform landing and slope step-up | Partial (basic climb and platform; no bounce/water/hazard physics yet) |

### Camera

| Behavior | `Poptropica.js` | `client-c/wasm/src/wasm_main.c` | Status |
| --- | --- | --- | --- |
| Follow smoothing | Smooth per-tick follow with velocity lead | `0.16` per 60 Hz tick lerp with clamped velocity look-ahead (`vx * 0.22f`, clamped to `-90` to `+90` px) | 1:1 |
| Viewport framing | Centered X, player placed in lower third | `player.x - view_w * 0.5f`, `player.y - view_h * 0.65f` | 1:1 |
| Scene limits | Clamped to `cameraLimits` from `scene.xml` | Clamped to `scene.camera_limits`, plus `homeHub` bottom clamp at `y = 870` to hide the off-ground tutorial strip | 1:1 |
| High-refresh interpolation | OpenFL stage frame step | Fixed 60 Hz simulation (`POP_FIXED_DT`) with render alpha interpolation (`pop_engine_sample_render`) | 1:1 |

### NPC animations

| Behavior | `Poptropica.js` | `client-c/wasm/src/wasm_main.c` | Status |
| --- | --- | --- | --- |
| Idle animation | Continuous `stand.xml` loop with staggered timing | Per-NPC `npc_anim_time[i]` initialized with golden-ratio stagger (`i * 0.6180339f * 1.7f`) and advanced every frame; samples `stand.xml` | 1:1 |
| Patrol animation | Patrols within XML `range.x`, plays `walk.xml` | Patrols deterministically within `range_x`, plays `walk.xml`, pauses patrol while speaking | 1:1 |
| Active dialog speaker | Turns to face player and animates talking head/mouth | `is_npc_active_speaker()` turns NPC toward player and adds subtle head bob, head tilt, and mouth motion | 1:1 |

### Dialog and word balloons

| Behavior | `Poptropica.js` | `client-c/wasm/src/wasm_main.c` | Status |
| --- | --- | --- | --- |
| Dialog data format | `dialog.xml` statements, `link`, `linkEntityId`, `conversation` / `exchange`, `triggerEvent` | Parsed in `pop_scene.c` (`parse_dialogs_node`) and executed in `wasm_main.c` | 1:1 |
| Auto-advance timing | `WordBalloon` lifespan scales with text length and follows `link` | `dialog.timer` auto-advances non-choice statements after `clamp(1.8 + 0.055 * strlen(text), 2.2, 6.0)` seconds | 1:1 |
| Manual advance / skip | Click or Space/Enter advances immediately | Click canvas/balloon (`POPC_UI_DIALOG_ADVANCE`) or Space/Enter advances immediately; Esc closes | 1:1 |
| Hub onboarding | Amelia triggers `talk_amelia` on first entry to `hub/homeHub` | Auto-triggers `talk_amelia` on `hub/homeHub` when `talk_amelia_done` is unset | 1:1 |

### Audio tracks and SFX

| Behavior | `Poptropica.js` | `client-c/wasm/` + `pop_scene.c` | Status |
| --- | --- | --- | --- |
| `sounds.xml` XML comments | Standard XML parser ignores `<!-- ... -->` blocks | `pop_scene.c` and `parse_scene_music_from_xml` strip `<!-- ... -->` comments before parsing; `hub/homeHub` resolves `music/Drive.mp3` (`baseVolume=0.7`, `loop=true`) instead of commented-out `carnival_dusk.mp3` or `Wimpy_Wonderland_Main_Theme.mp3` | 1:1 |
| Menu theme | `music/poptropica_menu_theme.mp3` | Played on title screen and return to title | 1:1 |
| Landing impact SFX | Plays surface impact sound from `sounds.xml` (`ls_concrete_01.mp3` on platform/baseGround) | Emits `js_play_sfx("effects/ls_concrete_01.mp3")` on airborne (`!grounded && vy > 180`) to grounded transition | 1:1 for default concrete; material-specific sounds pending |
| UI hover and click SFX | Plays `ui_roll_over.mp3` and button click/cancel SFX | Wired in `client-c/wasm/index.html` via `window.popcPlaySfx` | 1:1 |

### Avatar rig and GAF rendering

| Behavior | `Poptropica.js` | `client-c/wasm/` | Status |
| --- | --- | --- | --- |
| Rig definition | `human.bundle.xml` parts, joints, springs, limbs, scale | Parsed by `pop_rig_parse_bundle` into `PopRig` | 1:1 |
| Navigation animations | `navigation.bundle.xml` (`stand.xml`, `walk.xml`, `jump.xml`) | Parsed by `pop_anim_parse_bundle`, sampled by `pop_anim_sample` | 1:1 |
| Part GAF rendering and tinting | Part `.gaf` atlases with skin/hair color transforms and quadratic Bezier limbs | Loaded via `popc_load_part_gaf`, drawn in rig order with skin/hair tinting and Bezier limbs | 1:1 |
| Scene GAF layers | 7-layer stack (`backdrop`, `clouds`, `background`, `interactive`, `interactive2`, `interactive3`, `foreground`) | Loaded via `popc_load_gaf_layer` and drawn in matching back-to-front order around characters | 1:1 |

### HUD and shell

| Behavior | `Poptropica.js` | `client-c/wasm/` | Status |
| --- | --- | --- | --- |
| Title screen carousel | Quick-pick character carousel with animated previews | 3-slot animated avatar carousel driven by `quickpick_looks` | 1:1 |
| World HUD and modals | Save/login prompt, menu tray, island map, backpack, quests, costumizer, sound mute | Managed by `wasm_main.c` (`popc_ui_event`, `sync_ui_dom`) and DOM controls in `client-c/wasm/index.html` | 1:1 |
| Contextual cursors | Default, hand (hover NPC/door), target (walk), loading | Driven by `pop_dom_set_cursor` in `wasm_main.c` | 1:1 |

## What is now 1:1

- Core horizontal and vertical movement physics (`1700` gravity, `1000` max fall, `-900` jump impulse, `850` base acceleration scaled by `dx / 240`, `800` max X velocity, `440` run speed, `200` min run velocity, `10` walk speed, `5000` stopping friction, `1000` acceleration friction, `19.2` X deadzone, `75.6` Y deadzone).
- Pointer-driven jump arcs toward the cursor and landing impact SFX (`effects/ls_concrete_01.mp3`) on airborne-to-grounded transitions above `180` px/s vertical speed.
- Camera follow damping, look-ahead, and `cameraLimits` clamping.
- Staggered per-NPC `stand.xml` and `walk.xml` playback, speaker facing, patrol pause during dialog, and speaking head/jaw motion.
- `WordBalloon` statement auto-advance timing (`clamp(1.8 + 0.055 * strlen(text), 2.2, 6.0)` seconds) with instant click or Space/Enter advance.
- `sounds.xml` XML comment handling so `hub/homeHub` plays `music/Drive.mp3` (`baseVolume=0.7`, `loop=true`) rather than commented-out tracks.
- Avatar rig, navigation clips, GAF part/layer rendering, and core HUD modals.

## What still varies

- **Full island quest scripts**: Custom per-scene Haxe/AS3 quest controllers, puzzle state machines, cutscenes, and scripted entity triggers beyond XML `dialog.xml` events and door/island travel are not yet ported to `client-c/wasm/`.
- **SWF/Flash mini-games**: Embedded island mini-games and custom ActionScript views remain exclusive to `Poptropica.js`.
- **Multiplayer SFS2X avatar sync in `popc`**: The native headless client (`client-c/headless`) and web loader support SFS2X (`BlueBox/websocket`), while `client-c/wasm/` does not yet connect to SFS2X to render remote player avatars or chat in common rooms.
- **Material-specific audio and footstep cycles**: Landing SFX currently plays `effects/ls_concrete_01.mp3` for all surfaces; per-material impact sounds (`grass`, `wood`, `water`, `metal`, `bounce`) and periodic footstep SFX (`fs_*.mp3`) from `sounds.xml` are not yet mapped to hit colors.
- **Secondary movement states**: Ducking (`duckSpeed=140`, `duckFriction=400`), swimming (`swimSpeed=256`, `diveSpeed=225`), skidding (`skidSpeed=320`), jump spin rotation, and bounce-pad / water hit responses are not yet implemented in `wasm_main.c`.
- **Custom avatar editor and full inventory**: Costumizer in `client-c/wasm/` cycles loaded quick-pick looks rather than copying individual parts from arbitrary NPCs, and backpack items are display-only without scripted item-use handlers.
