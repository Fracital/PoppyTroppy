# SFS2X binary wire protocol and undocumented Poptropica networking

This document covers the SmartFoxServer 2X (SFS2X) WebSocket binary protocol, every Poptropica multiplayer extension command and variable, and all HTTP or browser-bridge network calls outside `game.managers.ServerCallManager`.

Sources inspected:
- `archive/www.poptropica.com/cmg/play/sfs2x-api.js` (SmartFoxServer 2X HTML5/JavaScript API v1.7.15)
- `unpacked/key_classes/game.managers.SmartFoxManager.js` (`game.managers.SmartFoxManager`, minified `Vd`)
- `archive/www.poptropica.com/cmg/play/Poptropica.js` (compiled Haxe/OpenFL client containing both `com.smartfoxserver.v2.*` and `game.*`)

## SFS2X WebSocket transport and framing

### Connection endpoint

Both `sfs2x-api.js` (`SocketEngine.connect`) and `Poptropica.js` (`com.smartfoxserver.v2.bitswarm.wsocket.WSClient`, minified `TP`) connect over RFC 6455 WebSocket using binary frames (`binaryType = "arraybuffer"`):

- URL format: `ws://<host>:<port>/BlueBox/websocket` or `wss://<host>:<port>/BlueBox/websocket`
- Production host (`SmartFoxManager.connectSmartFox`): `wss://sfs2.poptropica.com:8443/BlueBox/websocket`
- Local test host (`SmartFoxManager.SFS_LOCAL_TEST == true`): `ws://127.0.0.1:8080/BlueBox/websocket`
- Override host (`SmartFoxManager.set_OverrideHost`): accepted only when the suffix is `.poptropica.com` (15 characters).
- Default zone (`cc.multiplayerZone`): `"Poptropica_20200323"`

### Binary packet header

Every WebSocket binary frame carries one SFS2X packet (defined in `sfs2x-api.js` protocol codec `onPacketRead` / `onPacketWrite`):

| Offset | Size | Type | Description |
| --- | --- | --- | --- |
| 0 | 1 byte | `uint8` | Header flags byte. Bit 7 (`0x80`) is always set (binary protocol). Bit 5 (`0x20`) = zlib-compressed payload. Bit 3 (`0x08`) = 4-byte length field (`big_size`); clear = 2-byte length field. |
| 1 | 2 or 4 bytes | `uint16` BE or `uint32` BE | Payload byte length. Uses `uint32` BE when `(flags & 0x08) != 0` (client sets this when payload > 65335 bytes); otherwise `uint16` BE. |
| 3 or 5 | N bytes | `bytes` | Serialized root `SFSObject` (if `(flags & 0x20) != 0`, inflate with zlib first). |

Uncompressed packets under 65336 bytes use header byte `0x80` followed by a big-endian `uint16` length. Default client limits before handshake: `compressionThreshold = 1024`, `maxMessageSize = 10000`. The handshake response overrides both via `ct` and `ms`.

### Root envelope SFSObject

The root `SFSObject` of every packet contains three keys:

| Key | SFSDataType | Description |
| --- | --- | --- |
| `"c"` | `BYTE` (2) | Target controller ID: `0` = `SystemController`, `1` = `ExtensionController`. |
| `"a"` | `SHORT` (3) | Action ID (request or server event ID). |
| `"p"` | `SFS_OBJECT` (18) | Action payload parameters. |

## SFSDataType binary serialization

Defined in `SFSDataSerializer` (`sfs2x-api.js`) and `com.smartfoxserver.v2.entities.data.SFSDataType` (`Poptropica.js`). All multi-byte integers and IEEE-754 floats are big-endian.

| Tag | Constant | Wire layout after the 1-byte type tag |
| --- | --- | --- |
| 0 | `NULL` | 0 bytes |
| 1 | `BOOL` | 1 byte (`0x00` = false, `0x01` = true) |
| 2 | `BYTE` | 1 byte (`uint8`) |
| 3 | `SHORT` | 2 bytes (`int16` BE) |
| 4 | `INT` | 4 bytes (`int32` BE) |
| 5 | `LONG` | 8 bytes (`int64` BE: signed high `int32` + unsigned low `uint32`) |
| 6 | `FLOAT` | 4 bytes (IEEE-754 `float32` BE) |
| 7 | `DOUBLE` | 8 bytes (IEEE-754 `float64` BE) |
| 8 | `UTF_STRING` | `uint16` BE byte length + UTF-8 bytes (no NUL terminator) |
| 9 | `BOOL_ARRAY` | `uint16` BE count + `count` bytes (`0x00` or `0x01`) |
| 10 | `BYTE_ARRAY` | `int32` BE length + `length` raw bytes |
| 11 | `SHORT_ARRAY` | `uint16` BE count + `count` `int16` BE values |
| 12 | `INT_ARRAY` | `uint16` BE count + `count` `int32` BE values |
| 13 | `LONG_ARRAY` | `uint16` BE count + `count` `int64` BE values |
| 14 | `FLOAT_ARRAY` | `uint16` BE count + `count` `float32` BE values |
| 15 | `DOUBLE_ARRAY` | `uint16` BE count + `count` `float64` BE values |
| 16 | `UTF_STRING_ARRAY` | `uint16` BE count + `count` entries of (`uint16` BE len + UTF-8 bytes) |
| 17 | `SFS_ARRAY` | `int16` BE element count + `count` typed items (each begins with its 1-byte tag) |
| 18 | `SFS_OBJECT` | `int16` BE key count + `count` pairs of (`uint16` BE key len + UTF-8 key bytes + typed value) |
| 20 | `TEXT` | `int32` BE byte length + UTF-8 bytes |

Note on `SFSObject` keys: key names have NO type tag; they are encoded directly as `uint16` BE length + UTF-8 bytes, immediately followed by the value's 1-byte `SFSDataType` tag and value bytes.

## SystemController and ExtensionController wire payloads

Action IDs are verified against both `sfs2x-api.js` (`SystemController._initMessageHandlers`) and `Poptropica.js` (`com.smartfoxserver.v2.controllers.SystemController`, minified `UP`).

### Complete action ID table

| Controller `c` | Action `a` | Name | Direction |
| --- | --- | --- | --- |
| 0 | 0 | `Handshake` | Client <-> Server |
| 0 | 1 | `Login` | Client <-> Server |
| 0 | 2 | `Logout` | Client <-> Server |
| 0 | 4 | `JoinRoom` | Client <-> Server |
| 0 | 6 | `CreateRoom` | Client <-> Server |
| 0 | 7 | `GenericMessage` | Client <-> Server |
| 0 | 11 | `SetRoomVariables` / `RoomVariablesUpdate` | Client <-> Server |
| 0 | 12 | `SetUserVariables` / `UserVariablesUpdate` | Client <-> Server |
| 0 | 14 | `LeaveRoom` | Client -> Server |
| 0 | 29 | `PingPong` | Client <-> Server |
| 0 | 1000 | `UserEnterRoom` | Server -> Client |
| 0 | 1001 | `UserCountChange` | Server -> Client |
| 0 | 1002 | `UserLost` | Server -> Client |
| 0 | 1003 | `RoomLost` | Server -> Client |
| 0 | 1004 | `UserExitRoom` | Server -> Client |
| 0 | 1005 | `ClientDisconnection` | Server -> Client |
| 1 | 13 | `CallExtension` / `ExtensionResponse` | Client <-> Server |

Note on `UserVariablesUpdate` and `UserExitRoom`: in the real SFS2X wire protocol, `UserVariablesUpdate` uses `c=0, a=12` (same action ID as `SetUserVariables`), and `UserExitRoom` uses `c=0, a=1004`. Action `a=1001` is `UserCountChange` and `a=1005` is `ClientDisconnection`. Sending `a=1005` to a real SFS2X client disconnects the socket.

### Entity SFSArray layouts

**SFSRoom (`SFSRoom.fromSFSArray`)**:
- `[0]` `INT`: room ID
- `[1]` `UTF_STRING`: room name
- `[2]` `UTF_STRING`: group ID (e.g. `"default"`)
- `[3]` `BOOL`: `isGame`
- `[4]` `BOOL`: `isHidden`
- `[5]` `BOOL`: `isPasswordProtected`
- `[6]` `SHORT`: `userCount`
- `[7]` `SHORT`: `maxUsers`
- `[8]` `SFS_ARRAY`: room variables list (each element is an `SFSRoomVariable` SFSArray)
- If `isGame == true`: `[9]` `SHORT` `specCount`, `[10]` `SHORT` `maxSpectators`

**SFSUser (`SFSUser.fromSFSArray`)**:
- `[0]` `INT`: user ID
- `[1]` `UTF_STRING`: username
- `[2]` `SHORT`: `privilegeId` (`0`=Guest, `1`=Standard, `2`=Moderator, `3`=Administrator)
- `[3]` `SHORT`: `playerId` in room (`0` for non-game rooms)
- `[4]` `SFS_ARRAY`: user variables list (each element is an `SFSUserVariable` SFSArray)

**SFSUserVariable (`SFSUserVariable.fromSFSArray` / `toSFSArray`)**:
- `[0]` `UTF_STRING`: variable name
- `[1]` `BYTE`: `VariableType` (`0`=NULL, `1`=BOOLEAN, `2`=INT, `3`=DOUBLE, `4`=STRING, `5`=SFSOBJECT, `6`=SFSARRAY)
- `[2]` typed value matching `[1]` (`NULL`, `BOOL`, `INT`, `DOUBLE`, `UTF_STRING`, `SFS_OBJECT`, or `SFS_ARRAY`)
- `[3]` `BOOL` (optional): `isPrivate`

**SFSRoomVariable (`SFSRoomVariable.fromSFSArray` / `toSFSArray`)**:
- `[0]` `UTF_STRING`: variable name
- `[1]` `BYTE`: `VariableType` (0..6)
- `[2]` typed value matching `[1]`
- `[3]` `BOOL`: `isPrivate`
- `[4]` `BOOL`: `isPersistent`

### Handshake (`c=0, a=0`)

Client request `p`:
- `"api"` (`UTF_STRING`): client API version (e.g. `"1.7.15"` or `"1.6.0"`)
- `"cl"` (`UTF_STRING`): client platform details (e.g. `"JavaScript"`)

Server response `p`:
- `"tk"` (`UTF_STRING`): session token string
- `"ct"` (`INT`): compression threshold in bytes (e.g. `1000000`)
- `"ms"` (`INT`): max message size in bytes (e.g. `500000`)

On error, server returns `"ec"` (`SHORT` error code) and optional `"ep"` (`UTF_STRING_ARRAY` error params).

### Login (`c=0, a=1`)

Client request `p`:
- `"zn"` (`UTF_STRING`): zone name (Poptropica sends `"Poptropica_20200323"`)
- `"un"` (`UTF_STRING`): username (Poptropica sends active profile `guid`, or `""`)
- `"pw"` (`UTF_STRING`): password (Poptropica sends `""`)
- `"p"` (`SFS_OBJECT`, optional): custom login params. Poptropica sends `{"V": "BROWSER" | appVersionNumber, "S_CAP": bool}`.

Server response `p`:
- `"id"` (`INT`): assigned unique user ID
- `"un"` (`UTF_STRING`): confirmed username
- `"zn"` (`UTF_STRING`): zone name
- `"pi"` (`SHORT`): privilege ID (`1` = Standard)
- `"rs"` (`SHORT`): reconnection seconds (`0`)
- `"rl"` (`SFS_ARRAY`): array of `SFSRoom` SFSArrays (default rooms such as `Hub_Common`, `Carrot_Common`, `Fairytale_Common`, `Time_Common`, `Myth_Common`)
- `"p"` (`SFS_OBJECT`, optional): custom login response data

### Logout (`c=0, a=2`)

Client request `p`: empty `SFSObject`.

Server response `p`:
- `"zn"` (`UTF_STRING`): zone name

### JoinRoom (`c=0, a=4`)

Client request `p`:
- `"i"` (`INT`, optional): room ID (if joining by ID)
- `"n"` (`UTF_STRING`, optional): room name (if joining by name)
- `"p"` (`UTF_STRING`, optional): room password
- `"rl"` (`INT`, optional): room ID to leave
- `"sp"` (`BOOL`, optional): join as spectator

Server response `p` (to joining client):
- `"r"` (`SFS_ARRAY`): `SFSRoom` SFSArray for the joined room
- `"ul"` (`SFS_ARRAY`): array of `SFSUser` SFSArrays currently in the room (including self)

Server broadcast to other peers in the room (`UserEnterRoom`, `c=0, a=1000`):
- `"r"` (`INT`): room ID
- `"u"` (`SFS_ARRAY`): `SFSUser` SFSArray of the entering user

### LeaveRoom (`c=0, a=14`) and UserExitRoom (`c=0, a=1004`)

Client request `p` (`c=0, a=14`):
- `"r"` (`INT`): room ID to leave

Server broadcast (`c=0, a=1004`, sent to remaining room peers and the leaving client; on socket disconnect, sent to remaining room peers):
- `"r"` (`INT`): room ID
- `"u"` (`INT`): exiting user ID

### GenericMessage (`c=0, a=7`)

Message types (`GenericMessageType`, key `"t"` `BYTE`):
- `0` = `PUBLIC_MSG`
- `1` = `PRIVATE_MSG`
- `2` = `MODERATOR_MSG`
- `3` = `ADMING_MSG`
- `4` = `OBJECT_MSG`
- `5` = `BUDDY_MSG`

PublicMessage (`t = 0`) client request `p`:
- `"t"` (`BYTE`): `0`
- `"r"` (`INT`): target room ID
- `"m"` (`UTF_STRING`): chat message text
- `"p"` (`SFS_OBJECT`, optional): extra parameters

PublicMessage (`t = 0`) server broadcast `p` (to all peers in room, including sender):
- `"t"` (`BYTE`): `0`
- `"r"` (`INT`): room ID
- `"u"` (`INT`): sender user ID
- `"m"` (`UTF_STRING`): chat message text
- `"p"` (`SFS_OBJECT`, optional): extra parameters

ObjectMessage (`t = 4`) client request `p`:
- `"t"` (`BYTE`): `4`
- `"r"` (`INT`): room ID
- `"p"` (`SFS_OBJECT`): payload object
- `"rc"` (`INT_ARRAY`, optional): recipient user IDs

ObjectMessage (`t = 4`) server broadcast `p`:
- `"t"` (`BYTE`): `4`
- `"u"` (`INT`): sender user ID
- `"p"` (`SFS_OBJECT`): payload object

### SetUserVariables (`c=0, a=12`)

Client request `p`:
- `"vl"` (`SFS_ARRAY`): array of `SFSUserVariable` SFSArrays (`[name, varType, value, isPrivate]`)

Server broadcast `p` (`c=0, a=12`, to all peers in the user's room(s), including sender):
- `"u"` (`INT`): user ID
- `"vl"` (`SFS_ARRAY`): array of updated `SFSUserVariable` SFSArrays

### SetRoomVariables (`c=0, a=11`)

Client request `p`:
- `"r"` (`INT`): room ID
- `"vl"` (`SFS_ARRAY`): array of `SFSRoomVariable` SFSArrays (`[name, varType, value, isPrivate, isPersistent]`)

Server broadcast `p` (`c=0, a=11`, to room peers):
- `"r"` (`INT`): room ID
- `"vl"` (`SFS_ARRAY`): array of updated `SFSRoomVariable` SFSArrays

### ExtensionRequest (`c=1, a=13`)

Client request `p`:
- `"c"` (`UTF_STRING`): extension command name
- `"r"` (`INT`): room ID, or `-1` for zone-level extension
- `"p"` (`SFS_OBJECT`): command parameters

Server response `p` (`c=1, a=13`):
- `"c"` (`UTF_STRING`): extension command name
- `"p"` (`SFS_OBJECT`): response parameters
- `"r"` (`INT`, optional): room ID

## Poptropica SFS2X commands, variables, and zones

### Zone and room conventions

- Zone name: `"Poptropica_20200323"` (`cc.multiplayerZone`).
- Common room naming: `<Island>_Common` (for example `Hub_Common`, `Carrot_Common`, `Fairytale_Common`, `Time_Common`, `Myth_Common`).
- Common room scene join uses `ExtensionRequest("joinScene", ...)` with `type = "S_PUB"`, `island = <island + party>`, `scene = <sceneName>`.

### UserVariables and RoomVariables used by Poptropica

**UserVariables** (read via `user.getVariable(...)` in `Poptropica.js`):
- `"char_look"` (`STRING`): serialized Poptropica avatar look string (`LookConverter.getLookStringFromLookData`).
- `"char_abilities"` (`SFSARRAY` or `UTF_STRING_ARRAY`): active special ability IDs.
- `"char_name"` (`STRING`): avatar full name (`avatarFirstName + " " + avatarLastName`), sent in `UC` extension request.

**RoomVariables** (read via `room.getVariable(...)` / `containsVariable(...)`):
- `"type"` (`STRING`): checked by `SFSceneGroup.get_inSFScene()` to confirm the joined room is an active scene room.
- `"scoreP1"` (`INT`): Starcade multiplayer game player 1 score.
- `"scoreP2"` (`INT`): Starcade multiplayer game player 2 score.

### Poptropica ExtensionRequest commands

| Command (`c`) | Scope | Client params (`p`) | Server response (`p`) | Source class |
| --- | --- | --- | --- | --- |
| `"UC"` | Zone | `char_look` (str), `char_name` (str), `char_abilities` (str array) | Empty or ack `SFSObject`; dispatches `SmartFoxManager.charUpdated` | `game.managers.SmartFoxManager` |
| `"GS"` | Zone | None | `T_P` (int total players), `T_R` (int total rooms), `T_M` (int migrations), `MPS` (int migrations/sec) | `game.managers.SmartFoxManager` |
| `"A_R"` | Zone | (Admin/debug) | `A_RT` (`"activate"`/`"deactivate"`), `A_N`, `A_UN`, `A_UT` (ints) | `game.managers.SmartFoxManager` |
| `"joinScene"` | Zone | `type` (`"S_PUB"`), `island` (str), `scene` (str) | Server joins client to scene room (`JoinRoom` `c=0, a=4`) | `game.scene.template.SFSceneGroup` |
| `"F"` | Room | None | Initial room state / clock sync (`"T"` command) | `game.scene.template.SFSceneGroup` |
| `"T"` | Room (S->C) | - | `T` (long server epoch ms), `F` (int update frequency ms) | `game.scene.template.SFSceneGroup` |
| `"U"` | Room | `t` (long client ms), `s` (`{x, y}` floats), `m` (`{x, y, a, b}` floats), `g` (`{x, y, t}` floats, `m` bool) | `T` (long), `F` (bool priority), `U_<username>` (`SFSObject` with `s`, `m`, `g`, `t`, `R`) | `game.systems.smartFox.SFScenePlayerSystem` / `SFSceneStateSystem` |
| `"A"` | Room | `t` (long), `AT` (action type str), plus action-specific keys (`TU_ID`, `M`, `CM_ID`, `G_Obj`) | Broadcast `SFSObject` with `T` (long), `U_ID` (int), `AT` (str), and payload fields | `game.scene.template.SFSceneGroup` / `Chat` / `Emotes` |
| `"S_CHG"` | Room (S->C) | - | `S_CLS` (str scene class name to load) | `game.scene.template.SFSceneGroup` |
| `"C"` | Room | Optional `C_KW` (`SFSArray` keywords) | `CC` (`SFSArray` of `{chat_keyword_name, chat_keyword_id}`) | `game.ui.multiplayer.chat.Chat` |
| `"CM"` | Room | `CC_ID` (int category ID) | `CMM` (`SFSArray` of `{chat_message, chat_message_id}`) | `game.ui.multiplayer.chat.Chat` |
| `"CR"` | Room | `CM_ID` (int message ID) | `CMM` (`SFSArray` of `{chat_message, chat_message_id}`) | `game.ui.multiplayer.chat.Chat` |
| `"PR"` | Room | None | Ping/ready echo (`"PR"`) | Starcade multiplayer base scene |
| `"playstarLink"` / `"playballoons"` / `"playskydive"` | Zone | Empty `SFSObject` | Matchmaking join + `"startGame"` (`whosTurn` int) + `"concludeGame"` (`winnerId` int) | `game.scenes.hub.chooseGame.ChooseGame` / `SmartFoxGroup` |
| `"FB"` | Room | `B_C` (int column) | `C` (`{PID, B_C, B_R}`), optional `WC` win condition | `game.scenes.hub.balloons.*` |
| `"countdownSet"` | Room | None | Syncs skydive countdown | `game.scenes.hub.skydive.*` |
| `"changePlayerState"` | Room | `playerId` (int), `newState` (str: `"start"`, `"fall"`, `"deployChute"`, `"lose"`, `"playAgainClicked"`) | Broadcasts `playerId` and `newState` | `game.scenes.hub.skydive.*` |
| `"markLine"` | Room | `lineId` (str) | `line` (`{id, playerId}`), `boxes` (`SFSArray` of `{id, playerId}`) | `game.scenes.hub.starLink.*` |

### Action types (`AT` field in `"A"` extension packets)

Defined as static constants on `game.scene.template.SFSceneGroup` (`Cd`):
- `"E"` (`TYPE_PLAYER_EMOTE`): emote animation (`M` = emote name, e.g. `"Laugh"`).
- `"C"` (`TYPE_PLAYER_CHAT`): canned chat message (`CM_ID` = message ID, `TU_ID` = target user ID).
- `"PA"` (`TYPE_PLAYER_ABILITY`): trigger special ability.
- `"MS"` (`TYPE_PLAYER_MSG_STRING`): raw message string.
- `"PSO"` (`TYPE_PLAYER_SHARED_OBJ`): shared generic object (`G_Obj` = `SFSObject`, optional `TU_ID`).
- `"S"` (`TYPE_PLAYER_STATEMENT`): statement bubble.
- `"T"` (`TYPE_PLAYER_THINK`): thinking/chat-menu-open indicator (`TU_ID` = self user ID).
- `"CA"` (`TYPE_PLAYER_CANCEL`): cancel active chat/emote/icon (`TU_ID` optional).
- `"GA"` (`TYPE_PLAYER_GAME_ADV`): game advertisement.
- `"GI"` (`TYPE_PLAYER_GAME_INV`): game invitation.

## Undocumented HTTP endpoints and browser-bridge calls

Items below are either absent from `game.managers.ServerCallManager` or differ from `docs/API_PROTOCOL.md`:

### Feature status response mismatch

`POST /interface/Features/getStatus` (`ServerCallManager.getFeatureStatus`):
- `SmartFoxManager` calls this with `feature = "smartfox_test"` on construct and `feature = "smartfox"` on `connect()`.
- `SmartFoxManager.onLiveStatus` and `onTestStatus` parse JSON and check `a.feature_status == "on"` (NOT `status: true`). Returning `{"answer":"ok","feature_status":"on","status":true}` satisfies both conventions.

### Non-ServerCallManager HTTP requests in Poptropica.js

| Method and URL / path | Caller class | Purpose |
| --- | --- | --- |
| `HEAD <configured url>` (every 30000 ms) | `com.poptropica.NetworkMonitor` (`q4`) | Polls network availability; sets `networkAvailable = (status > 0 && status < 400)`. |
| `GET resources/data/localAdData.xml` | Ad manager (`URLLoader` + `URLRequest`) | Loads local ad configuration XML when not recording. |
| `GET /brain/track.php?...` | `game.proxy.TrackingManager` (`KP`) | Telemetry event tracking (`_brainName = "PoptropicaHAXE"`). |
| `POST /crash-record.php` | `game.proxy.FENErrorLogger` (`t4`) | Client crash and uncaught exception stack reporting. |
| `POST https://<sfsHost>:<httpsPort><TARGET_SERVLET>` | `com.smartfoxserver.v2.bitswarm.bbox.*` | SFS2X BlueBox HTTP tunnel fallback (`sfsHttp=<encoded>`) and HTTPS session token exchange. |
| `GET https://server.cpmstar.com/action.aspx?advertiserid=6625&gif=1` | `game.proxy.browser.AdProxyUtils` (`Og`) | Third-party ad conversion tracking pixel. |
| `GET <assetHost>/...` (`*.zip`, XML bundles, audio) | `GafBundleLoader` (`$3`), `IslandZipLoader` (`CT`), `FileManager` | Island zip packs, scene XML bundles, `scenes/hub/starcade/signal/signal.zip`, and audio assets. |

### Browser navigation targets (`navigateToURL`)

Called from `game.proxy.DataStoreProxy` / site proxy methods when running in browser:
- `/` (home / exit game)
- `/login-page.html` (`returnToLogin`)
- `/haxe/` (`navigateToPopHaxe`)
- External help/legal pages (`_blank`): `https://www.poptropica.com/about/help.html`, `https://www.poptropica.com/privacy`, `https://www.poptropica.com/privacy/terms-of-use.html`, `https://www.poptropica.com/blog/2021/06/new-monthly-costume-contests-are-here`.

### ExternalInterface JS bridge calls (`openfl.external.ExternalInterface.call`)

`Poptropica.js` invokes these global window functions when present in the host page:
- Analytics: `GATrackEvent(category, action, label, value, dimensions)`, `GATrackPageView("/island/" + island + "/" + scene)`, `sendTrackingPixels(urls)`, `completedRegistration(profile)`
- Ad wrappers: `loadPWWrappers()`, `refreshWrapper(name)`, `startAd(x, y)`, `stopAd()`, `moveAd(x, y)`, `showAd()`, `hideAd()`, `showVideoOverlay(campaign, ...)`, `playwireVideo("true")`, `showQuiz(id)`
- Diagnostics: `dbug(msg)`, `alert(msg)`
