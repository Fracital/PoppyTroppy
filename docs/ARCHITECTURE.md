# Poptropica HTML5 codebase architecture

This document maps the unpacked Coolmath Games Haxe/OpenFL HTML5 build of Poptropica archived from `https://www.poptropica.com/cmg/play/` (framed by `https://poptropicagame.com/`).

## Build overview

- **Entry wrapper**: `archive/poptropicagame.com/index.html` (792 bytes) embeds `https://www.poptropica.com/cmg/play/coolmath.html?cmg_iframe=1?` in a 960x540 `<iframe>`.
- **Game shell**: `archive/www.poptropica.com/cmg/play/coolmath.html` loads:
  - `js/campaigncmg.js` (ad video overlay helpers)
  - `sfs2x-api.js` (SmartFoxServer 2X JS client for multiplayer common rooms)
  - `Poptropica.js` (7,385,753 bytes, minified Haxe/OpenFL/Lime bundle, Last-Modified 2024-08-29)
  - `fonts.css` + 39 font files in `fonts/` (Alternate Gothic No1 D, Billy Bold, Billy Serif, CreativeBlock BB, GrilledCheese BTN Wide, Modern Destronic, Arial variants, GhostKid AOE)
  - `manifest/default.json` (Lime/OpenFL preloader manifest listing embedded fonts and `assets/Default-Landscape.png`)
- **Canvas boot**: `DOMContentLoaded` calls `lime.embed("Poptropica", "haxeContent", 960, 540, { parameters: { isMobile } })`.

## Unpacked source layout

`Poptropica.js` registers **3,099 Haxe classes** (`h["pkg.ClassName"]=ident;`). The unpacker splits them into:

- `unpacked/preamble.js`: Haxe runtime bootstrap and Lime/OpenFL prelude before the first registered class.
- `unpacked/class_index.json`: full index of all 3,099 classes with minified identifier, package, and byte size.
- `unpacked/packages/*.js`: 110 package-grouped source files (`game.scenes.js`, `game.data.js`, `game.managers.js`, `game.proxy.js`, `com.poptropica.js`, `com.smartfoxserver.js`, `openfl.display.js`, etc.).
- `unpacked/key_classes/*.js`: individual extracts of core networking, scene loading, shell boot, and SmartFox classes.

### Top-level package breakdown

| Package | Classes | Role |
| --- | --- | --- |
| `game.scenes` | 1,027 | Island scenes, popups, cutscenes, minigames (304 `groupPrefix` values) |
| `game.data` | 427 | Scene/island/character/animation/item XML parsers and data models |
| `game.systems` | 246 | Ash-style ECS systems (motion, hits, dialog, audio, rendering, AI) |
| `game.components` | 206 | ECS components attached to entities |
| `game.nodes` | 185 | ECS node lists binding components to systems |
| `com.smartfoxserver` | 128 | SmartFoxServer 2X protocol bindings |
| `org.flintparticles` | 110 | Particle emitters and actions |
| `openfl.*` / `lime.*` | 200+ | Flash-compatible display list, SWF-lite, audio, input, and WebGL/Canvas runtime |
| `game.ui` | 64 | HUD, inventory, costumizer, map, save game, settings, store, friends |
| `game.scene` | 62 | Base `PlatformerGameScene`, `IslandDownloadGroup`, templates |
| `com.poptropica` | 35 | Shell boot pipeline (`shellSteps.shared.*`, `shellSteps.mobile.*`) |
| `game.managers` | 32 | `ServerCallManager`, `SceneDataManager`, `FileManager`, `SmartFoxManager`, `ProfileManager`, `IslandManager` |

## Boot sequence

The Haxe shell executes a linear chain of `com.poptropica.shellSteps.*` steps:

1. `ConfigureGame`: loads `resources/data/style.bundle.xml` (`toolTip.xml` and `styles.xml`).
2. `CreatePartKeys`: loads `resources/data/entity/character/partKeys.bundle.xml`, mapping legacy numeric frame indices to named avatar part IDs across every part slot (`hair`, `shirt`, `pants`, `facial`, `marks`, `mouth`, `item`, `pack`, `overshirt`, `overpants`, `foot`, `hand`, `head`, `body`).
3. Site proxy host setup (`secureHost`): derives `https://<location.host>` from `cc.applicationUrl`. If `isLocalServer()` matches (`localhost` or RFC1918 `172.16-31.*`), it falls back to `https://www.poptropica.com`. The custom loader overrides this in `pop-shim.js`.
4. `FileIO` and `ProfileManager`: restores local profile state from `SharedObject` (`localStorage`) or starts guest/login flow.
5. `GetFirstScene`: loads the start screen (`scenes/start/`) or the active island's `firstScene` from `resources/data/scenes/<island>/island.bundle.xml`.

## Resource and asset pipeline

All runtime assets live under `contentPrefix = "resources/"`:

- `resources/data/`: XML configs and merged `.bundle.xml` files.
  - `FileManager.loadXmlBundle(paths)` computes the common directory prefix `m` of an XML array and fetches `m + ".bundle.xml"` (a `<merged><file path="/...">...</file></merged>` document), then populates its in-memory cache for each child path.
  - `SceneDataManager.loadSceneConfiguration("scene.xml", groupPrefix)` rewrites `<groupPrefix>/scene.xml` to `<groupPrefix>.bundle.xml` (with a special case for `deepestOcean` -> `deepestOceanNew.bundle.xml`).
  - Character variants load `resources/data/entity/character/variants/<variant>.bundle.xml` (`human`, `creature`, `pet_babyquad`, `ape`, `biped`, `head`, `mannequin`).
  - Character animations load 177 individual XMLs under `resources/data/entity/character/animation/<type>/<anim>.xml`.
- `resources/assets/`: OpenFL SWF-lite `.zip` bundles (each containing `library.json` + vector/bitmap atlas PNGs) and standalone `.png`/`.jpg` textures.
  - Scene art: `resources/assets/scenes/<island>/<scene>/bundle.zip` (plus `background.zip`, `interactive.zip`, `backdrop.zip`, `foreground.zip`, `hits.zip`).
  - Character parts: `resources/assets/entity/character/<slot>/<partName>.zip` (2,812 archived parts) paired with metadata XML in `resources/data/entity/character/parts/<slot>/<partName>.xml`.
  - Items: `resources/assets/items/<island|store|pets|limited>/<item>.zip` and `resources/data/items/<cat>/<item>.xml`.
  - Map icons: `resources/assets/scenes/map/map/islands/<island>/island.zip` and `resources/data/scenes/map/map/islands/<island>/island.xml`.
  - UI overlays: `resources/assets/ui/<area>/*.zip`.
- `resources/sound/`: `.ogg` and `.mp3` audio under `music/`, `effects/`, `ambient/`, and `speech/` (2,299 archived files).
- `island_zips/<island>.zip`: 25 pre-packaged island bundles listed in `resources/data/island_checksums.xml` (233.75 MB total), each extracting directly into `resources/`.

## Islands included in this build

From `resources/data/map/browser.xml` and `resources/data/island_checksums.xml`:

- **Core / Hub**: `hub` (Home Island), `start`, `map`, `clubhouse`, plus sidequest events (`grapplePap`, `baronEvent`, `hoptropica`, `candyGameEvent`).
- **20 playable islands**: `jadeScarab`, `fairytale`, `goofball`, `deepDive1`, `deepDive2`, `survival1`, `survival2`, `survival3`, `survival4`, `con1`, `con2`, `con3`, `arab1`, `arab2`, `time`, `myth`, `carrot`, `timmy`, `prison`, `zomberry2`.

## Multiplayer (SmartFoxServer 2X)

`game.managers.SmartFoxManager` connects to `sfs2.poptropica.com` via `sfs2x-api.js` for real-time common rooms and head-to-head minigames. Single-player island quests, store, inventory, costumizer, avatar saving, and clubhouse decorations all run purely over HTTP through `game.managers.ServerCallManager` and do not require SmartFox2X to play.
