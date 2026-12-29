# Disney Infinity 3.0: Gold Edition — Static Analysis (Networking, Multiplayer & UGC)

Baseline project for restoring **Published Worlds (UGC / Toy Box Share)** and **Online Multiplayer (Private Sessions)** in `DisneyInfinity3.exe` (Win32 / x86, ASLR enabled).

---

## 1. Confirmed Addresses in `DisneyInfinity3.exe`

* **Default ImageBase:** `0x00400000`
* **ASLR (`DYNAMIC_BASE`):** **Active** (`DllCharacteristics = 0x8140`) — **never use absolute VAs at runtime**; always compute `moduleBase + RVA`.
* **Analyzed SHA-256:** `2C2A8E211C4E66DC3F5ECB6B002DBBE96A57E15DA9474D0D030F0562631205E4`

### 1.1 Lua Functions / Gold Edition Locks

| Function / Symbol | VA (base `0x400000`) | RVA | Behavior observed in disassembly |
| --- | --- | --- | --- |
| `UI_IsTOGOOfflineGame` | `0x00B3FBA0` | `0x0073FBA0` | Executes `push 1` (`6A 01` at `+0x05`) → `lua_pushboolean(L, 1)` (`0x0130D960`). Changing `6A 01` → `6A 00` makes it return `false`. |
| `UI_IsPlalaGame` | `0x00B3F3E0` | `0x0073F3E0` | Executes `push 0` → `lua_pushboolean(L, 0)`. |
| `IsOnline` (Lua binding) | `0x00B51620` | `0x00751620` | Calls `0x00B42130` (checks whether in `frontend` via `0x015E91F0`) and then `0x0133EAC0` → `0x01332320` → **`0x0132E500`**. |
| `IsOnline` (real impl.) | `0x0132E500` | `0x00F2E500` | Checks `[0x0225C174] != 0` and calls `0x00C472C0`; returns `1` if online, `0` otherwise. |
| `IsMultiplayerAllowed` | `0x00B516C0` | `0x007516C0` | Calls `0x01099BA0` (already returns `al = 1`!) and validates zone flags `MultiplayerLock` and `LevelLock`. |
| `IsInviteAllowed` | `0x00B517D0` | `0x007517D0` | Lua binding for invite verification. |
| `IsSignedIntoDisneyID` | `0x00B51900` | `0x00751900` | Lua binding for Disney ID login state. |
| `IsOnlineContentAllowed` | `0x00B44D10` | `0x00744D10` | Lua binding for online content permission. |
| `UGC_IsUGCAllowed` | `0x0133F920` | `0x00F3F920` | Calls `0x015E91F0` (zone) and reads `byte ptr [esi + 0x1EE]` on the UGC singleton (`[0x0225F108]`). |
| `Network_StartGettingList` | `0x00B4B330` | `0x0074B330` | Used by `sessionmenu.lua` to fetch available sessions. |
| `Network_SetSessionName` | `0x00B65F50` | `0x00765F50` | Sets the session name before joining. |
| `UI_ViewFriends` | `0x00B45050` | `0x00745050` | Opens the friends interface. |
| `UI_InviteToParty` | `0x01832590` | `0x01432590` | Sends an invite to the current session. |
| `lua_pushboolean` | `0x0130D960` | `0x00F0D960` | Internal Lua 5.1 VM function. |
| `VerifyInfSig` (`X-Inf-Sig`) | `0x01330040` | `0x00F30040` | Validates `X-Inf-Sig` (`Mjfw8MKGAJPo7VHc:...`) and `X-Inf-Date` headers in HTTP responses (9 callers). Returns `1`=valid, `2`=expired, `3`=invalid/missing. |

### 1.2 Multiplayer Mode Parser (`0x0142FF45..0x0142FFDF`)

Compares a configuration/argument string against:
* `"SinglePlayer"` → writes `3` to `[ecx+0x20]+0xA0`
* `"MultiPlayer_LAN"` (`0x0142FF5B`) → writes `1` to `[ecx+0x20]+0xA0`
* `"MultiPlayer_Internet"` (`0x0142FF9D`) → writes `2` to `[ecx+0x20]+0xA0`

### 1.3 Complete Disney URL Table (Initializer at `0x01335160`, RVA `0x00F35160`)

The game initializes an internal table of endpoints via `0x01334D90(idx, key, default_url)` using `WINHTTP.dll`:

| Key | Default URL in Binary | Purpose |
| --- | --- | --- |
| *(bootstrap config)* | `https://api.disney.com/coregames/config/v1/infinity3/steam/` | Downloads JSON that overrides all `url_*` keys below |
| `url_cg_did_auth` | `https://api.disney.com/coregames/did/v3/` | Disney ID authentication |
| `url_cg_friends` | `https://api.disney.com/coregames/friends/v1/steam` | Friends list / requests |
| `url_cg_p2p_session` | `https://api.disney.com/coregames/sessions/v1/` | **P2P session signaling (Host / Join)** |
| `url_cg_matchmaking` | `https://api.disney.com/coregames/matchmaking/v1` | Matchmaking |
| `domain_cg_natneg` | `disney.com` | NAT negotiation domain |
| `url_inf_ugc` | `https://api.disney.com/infinity/ugc/v2/steam/` | **Published Worlds (Toy Box Share)** |
| `url_inf_save` | `https://api.disney.com/infinity/save/v1/steam/` | Cloud saves |
| `url_inf_profile` | `https://api.disney.com/infinity/profile/v2/steam/` | Player profile |
| `url_inf_access` | `https://api.disney.com/infinity/access/v1` | Access control / maintenance |
| `url_inf_entitlement` | `https://api.disney.com/infinity/entitlement/v1/steam` | Entitlements |
| `url_inf_ticker` | `https://api.disney.com/infinity/ticker/v1/steam/` | Ticker / news |
| `url_inf_leaderboard` | `https://api.disney.com/infinity/leaderboard/v1/steam/` | Leaderboards |
| `url_inf_moderation` | `https://api.disney.com/infinity/moderation/v1` | Moderation / filters |
| `url_inf_prestige` | `https://api.disney.com/infinity/prestige/v1` | Prestige |
| `url_inf_videolist` | `https://api.disney.com/infinity/videolist/v1/` | Toy Box TV |
| `url_inf_magic_band` | `https://api.disney.com/infinity/magicband/v1/` | MagicBand |
| `url_inf_ums` | `https://api.go.com/UMFrontier/` | User Messaging Service |
| `url_activity_stream_social` | `https://api.disney.com/disneynetwork/activitystream/v2/` | Social feed |
| `url_social_report_player` | `https://api.disney.com/gxtools/report/v2/queue` | Player reports |
| `url_cg_bi` | `https://api.disney.com/datatech/log/v1/batch` | Telemetry / BI |
| `url_cdn_posters` | `https://cdninfinity-a.akamaihd.net/infinity3cdn/posters` | Images / posters |
| `url_prestige_icons` | `https://cdninfinity-a.akamaihd.net/infinity3cdn/prestige` | Prestige icons |

---

## 2. UI Lua Script Flow (`assets/presentation/`)

The `.lua` files in `assets/presentation/` are compiled as **Big-Endian Lua 5.1 bytecode** (`1B 4C 75 61 51 00 00 04 04 04 08 00`), without encryption. The engine also accepts plain-text `.lua` files.

### Where Gold Edition Hides Online Features in the UI
* `UI_IsTOGOOfflineGame` is queried in **19 scripts**, including `pausemenu.lua`, `disney_id.lua`, `disney_id_status.lua`, `levelselectmenu.lua`, `playsetselectmenu.lua`, and `virtualreaderpc*.lua`.
* `pausemenu.lua` (`HasOnlineOptions`, lines 1252–1300) decides whether to show the **Online / Multiplayer** button based on `UI_IsTOGOOfflineGame`, `IsOnline`, `IsMultiplayerAllowed`, and `IsSignedIntoDisneyID`.

### Key Mapped Scripts
* **`ugcbase.lua`** (and `ugcpublic.lua`, `ugcprivate.lua`, `ugcfriends.lua`, `ugcupload.lua`):
  * `onActive`: checks `IsOnline`, `IsSignedIntoDisneyID`, `UGC_IsLegalContentRequest`.
  * `RequestList`: calls `UGC_RequestList` using filters/terms (`UGC_GetSearchCategoryString`, `UGC_GetSearchTerm`).
  * `ConfirmUpload`: calls `UGC_CanSaveNewLocal`, `UGC_CanUploadToCloud`, and triggers upload (`UGC_UploadContent`).
  * `SelectItem`: calls `UGC_RequestContentItemCount` / download / `UGC_LaunchLevel`.
* **`onlinemp_options.lua`**:
  * `BuildList`: checks `IsOnline`, `IsMultiplayerAllowed`, `IsOnlineContentAllowed`, `IsSignedIntoDisneyID`, `IsInviteAllowed`, `UI_GameIsLocked`, `Players_GetHostPlayerID`.
  * `SelectItem`: triggers `UI_ViewFriends`, `UI_ViewInvitations`, `UI_InviteToParty`, `UI_LockGame`, `UI_UnlockGame`, `UI_InitiateDisneyID`, `VirtualReaderPC_ShowInviteUI`.
* **`sessionmenu.lua`**:
  * `StartGettingList` → calls `Network_StartGettingList(handle)`.
  * `SessionListIsReady` → reads list via `UI_GetList` / `UI_GetItemDetails`.
  * `SelectItem` → calls `Network_SetSessionName`, `Network_SetJoinSession`, `NETZ`, `UI_LaunchDefaultLevel`.
* **`social_hub.lua`**:
  * Exposes `GetSocialAuthState`, `InviteFriend`, `JoinFriend`, `KickFriend`, `FindFriend`, `GetChatList`, `RemoveChat`.
* **`activity_invitelist.lua`**:
  * Reads invites via `UI_GetListForPlayer("Invites", playerNum, "")` and opens with `Activity_ShowInvite(invite)`.
* **`buddyscreen.lua`**:
  * Note: in the game's terminology, *Buddy* refers to **Sidekicks** (Toy Box NPC companions), not the online friends list.

---

## 3. How to Test the Proxy DLL + Capture Server

1. **Build the Proxy DLL** (already precompiled at `mod_online/build/bink2w32.dll`, or run `mod_online/proxy_dll/build.bat`).
2. **Back up the original `bink2w32.dll`** in the game root directory:
   * Rename `bink2w32.dll` → **`bink2w32_orig.dll`**
   * Copy `mod_online/build/bink2w32.dll` → game root (`bink2w32.dll`)
   * Copy `mod_online/proxy_dll/di3_online.ini` → game root (`di3_online.ini`)
3. **Start the local capture server:**
   ```powershell
   python .\mod_online\server\server.py
   ```
4. **Launch `DisneyInfinity3.exe`** and inspect:
   * `di3_online.log` (in the game root) — logs all `WinHttp*`, DNS (`getaddrinfo`), and UDP (`WSASendTo`/`WSARecvFrom`) calls.
   * `mod_online/server/captures.jsonl` — logs every received HTTP request with full headers and payloads.
5. **To revert completely:** delete `bink2w32.dll` (proxy) and `di3_online.ini`, and rename `bink2w32_orig.dll` back to `bink2w32.dll`.
