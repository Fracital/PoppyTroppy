# Poptropica HTML5 backend API protocol

Every backend HTTP call in `Poptropica.js` goes through `game.managers.ServerCallManager` (`unpacked/key_classes/game.managers.ServerCallManager.js`), with two auxiliary telemetry classes (`game.proxy.TrackingManager` and `game.proxy.FENErrorLogger`).

## Transport and response conventions

- **Base URL**: `siteProxy.secureHost + "/" + endpoint`.
- **Method**: HTTP `POST` with `Content-Type: application/x-www-form-urlencoded` (except `/brain/track.php`, which uses `GET`).
- **Auth fields** (`getAuthorizationParams`):
  - `login`: username string
  - `pass_hash`: MD5 hex hash of lowercase password (`Tk.encode(password.toLowerCase())`)
  - `dbid`: integer user ID
- **Response decoding** (`ServerCallManager.receive`):
  - Most endpoints return URL-encoded form strings (`answer=ok&...`) or JSON (`{"answer":"ok",...}`).
  - If a response contains `answer=ok` and `json=<urlencoded-json>`, `receive()` strips everything up to `json=` and URL-decodes the JSON payload before invoking the caller callback.
  - If a response contains `answer=` without `answer=ok`, `receive()` turns the payload into `null` (except for `login`, `reguser`, `status`, `friends/add_friend`, and `store/cancel`).

## Endpoints implemented by the custom C server

### Public / catalog endpoints (no auth required)

| Endpoint | Request params | Response format |
| --- | --- | --- |
| `POST /get_avatar_parts.php` | none | JSON object `{"M": {...}, "F": {...}}` (served from live snapshot `archive/api_snapshots/get_avatar_parts.php`) |
| `POST /list_redeemable_items.php` | `all_active=Y`, `cats=...` | `items_info={<catId>: [{id, name, price, pri, date, cpick, mem_only, pop}, ...]}` (served from live snapshot) |
| `POST /generate_names.php` | `count=N` | `answer=ok&names=["First Last",...]` (or JSON array of generated Poptropica names) |
| `POST /get_country_code.php` | none | 2-letter ISO code (`US`) |
| `POST /time.php` | none | Unix epoch seconds as plain integer |
| `POST /npcs.php` | none | JSON array of login screen NPCs |
| `POST /get_campaigns_have_cap.php` | none | `answer=ok&json=[]` |
| `POST /get_haxe_campaigns_have_xml.php` | none | `answer=ok&json=[]` |
| `POST /get_campaign_list_game.php` | `age`, `gender`, `platform`, `island`, `types[]` | `answer=ok&on_main=[]&off_main=[]` |
| `POST /grant-me-access.php` | none | `answer=ok` |
| `POST /interface/Features/getStatus` | `feature` | `{"answer":"ok","status":true}` |
| `GET /brain/track.php` | telemetry query params | `200 OK` empty body |
| `POST /crash-record.php` | `stack`, error info | `200 OK` `ok` |

### Account and authentication

| Endpoint | Request params | Response format |
| --- | --- | --- |
| `POST /reguser.php` | `login`, `pass_hash`, `fname`, `lname`, `age`, `gender`, `look`, `picked_name` | URL-encoded: `answer=ok&dbid=<id>&login=<login>&pass_hash=<hash>&fname=<f>&lname=<l>&look=<look>&credits=500&memstatus=active-renew` |
| `POST /login.php` | `login`, `pass_hash`, `midnight_t` (or `logout=1`) | URL-encoded: `answer=ok&dbid=<id>&login=<login>&pass_hash=<hash>&fname=<f>&lname=<l>&age=<age>&look=<look>&credits=<c>&memstatus=active-renew&island=<isl>&last_room=<room>&lastx=<x>&lasty=<y>&json=<profile_json>` |
| `POST /status.php` | auth | `answer=ok&credits=<c>&memstatus=active-renew` |
| `POST /get_mem_status.php` | auth | `answer=ok&memstatus=active-renew&memdate=2099-12-31` |
| `POST /updateuser.php` | auth, `fname`, `lname` (or `action=delete`) | `answer=ok` |
| `POST /change_password.php` | auth, `pass_hash_new`, `new_password` | `answer=ok` |
| `POST /change_look.php` | auth, `look` | `answer=ok` |
| `POST /get_embedInfo.php` | auth, `a` | `answer=ok&look=<look>&fname=<f>&lname=<l>&credits=<c>` |
| `POST /store/password_recovery.php` | auth, `action`, `parent_email` | `answer=ok&has_parent_email=0` |

### Progression, inventory, credits, and scenes

| Endpoint | Request params | Response format |
| --- | --- | --- |
| `POST /save_event.php` | auth, `event_name` | `answer=ok` |
| `POST /delete_user_events.php` | auth, `events[]` | `answer=ok` |
| `POST /add_item.php` | auth, `item_id` | `answer=ok` |
| `POST /remove_item.php` | auth, `item_id` | `answer=ok` |
| `POST /list_items.php` | auth, `island` | `answer=ok&json={...}` |
| `POST /get_credits.php` | auth | `answer=ok&credits=<c>` |
| `POST /redeem_credits.php` | auth, `item_id` | `answer=ok&credits=<c>` |
| `POST /started_islands.php` | auth, `islands[<name>]=<ts>` | `answer=ok` |
| `POST /finished_islands.php` | auth, `islands[<name>]=<ts>` | `answer=ok` |
| `POST /reset_island.php` | auth, `island` | `answer=ok` |
| `POST /visit_scene.php` | auth, `island`, `lastRoom`, `lastx`, `lasty` | `answer=ok` |
| `POST /interface/PopUser/getIslandInfo` | auth, `islands[]` | `{"answer":"ok","islands":{...}}` (events and items per island) |
| `POST /interface/PopScene/getLastVisitedScenes` | auth | `{"answer":"ok","scenes":{...}}` |
| `POST /set_user_field.php` | auth, `field`, `value` | `answer=ok` |
| `POST /interface/PopUserField/getFields` | auth, `fields[]`, `islandName` | `{"answer":"ok","fields":{...}}` |

### Social, closet, clubhouse, promos, and high scores

| Endpoint | Request params | Response format |
| --- | --- | --- |
| `POST /lookCloset/get_look_closet.php` | auth, `quantity`, `offset` | `answer=ok&json=[...]` |
| `POST /lookCloset/save_user_look.php` | auth, `look`, `look_type` | `answer=ok&look_item_id=<id>` |
| `POST /lookCloset/delete_user_look.php` | auth, `look_item_id` | `answer=ok` |
| `POST /interface/Decorations/get` | auth, `scene_id`, `lookup_user` | `{"answer":"ok","stickers":"[]"}` |
| `POST /interface/Decorations/list` | auth, `scene_id` | `{"answer":"ok","items":[]}` |
| `POST /interface/Decorations/save` | auth, `scene_id`, `stickers` | `{"answer":"ok"}` |
| `POST /interface/Decorations/getUsageByIsland` | auth, `island_id` | `{"answer":"ok","usage":{}}` |
| `POST /interface/PopPromos/getAutoLoginPromoInfo` | auth, `nth_low`, `nth_high` | `{"answer":"ok","promos":[]}` |
| `POST /friends/get_friends_list.php` | auth, `lookup_user`, `limit` | `answer=ok&json=[]` |
| `POST /friends/get_friends_list2.php` | auth, `lookup_user`, `limit` | `answer=ok&json=[]` |
| `POST /friends/add_friend.php` | auth, `friend_login` | `answer=ok` |
| `POST /friends/remove_friend.php` | auth, `friend_login` | `answer=ok` |
| `POST /get_friend_requests.php` | auth, `lookup_user` | `answer=ok&json=[]` |
| `POST /set_friend_request.php` | auth, `lookup_user`, `value` | `answer=ok` |
| `POST /get_join_room_requests2.php` | auth, `lookup_users[]` | `answer=ok&json=[]` |
| `POST /set_join_room_request.php` | auth, `lookup_user`, `value` | `answer=ok` |
| `POST /games/interface/submit_game.php` | auth, `gamename`, `score` | `answer=ok&credits=25` |
| `POST /games/interface/get_highscores.php` | `gamename`, `count` | `answer=ok&json=[...]` |
