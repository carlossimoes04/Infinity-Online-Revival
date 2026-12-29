# Current Synchronization Issues — Play Set Multiplayer (Coruscant / Twilight of the Republic)

**Date:** 2026-12-29  
**Current proxy version:** Patch 20 (`mod_online/proxy_dll/dllmain.cpp`)  
**Test scenario:** Player 1 (Host, Darth Maul) + Player 2 (Client, Anakin) in `TCW_Coruscant`

---

## 1. Summary of Current Issues

There are **4 visible issues** in Player 2's game (Client) compared to Player 1 (Host):

1. **Regression — Ships and crates on both landing pads disappeared on Player 2**
   - In earlier tests (before Patches 19g/19h), both ships on the circular plaza landing pads (Republic Gunship / Jedi Starfighter) and the crates around them were visible on Player 2.
   - Starting with Patch 19h/19i, both landing pads appear completely empty on Player 2, even when Player 1 and Player 2 are standing in the exact same spot looking at them.

2. **Mission Giver NPCs missing exclamation marks (`!`), light beams, or minimap `!` icons on Player 2**
   - On Player 1, NPCs with available missions display yellow/blue exclamation marks, vertical light beams, and `!` markers on the minimap.
   - On Player 2, the NPCs exist in the world, but **none** have `!`, a light beam, or a minimap marker.

3. **Missing mission object on Player 2 (glass capsule with orange lid)**
   - On the right side of the plaza (side balcony/platform), there is a cylindrical glass capsule with an orange lid in Player 1's game that does not exist in Player 2's game.

4. **Mission Kiosk and Skill Kiosk disappear when Player 2 walks away and reappear when approaching**
   - Both plaza kiosks (`swg_missionkiosk` and `swg_skillkiosk`) vanish on Player 2 beyond a certain distance and reappear when walking closer, whereas on Player 1 they remain visible from afar.

---

## 2. Technical Evidence Collected from Logs and Executable

### 2.1. Serialization Groups (`SerializerMgr`) Still Failing on Client

In the latest logs (`game_session_2.log`), after Patch 19g-2 (`Hook_SerAddCallback`), 52 previously failing groups (`0x00880001..05`, `0x00200013..1A`, `0x003C0001..28`) began deserializing `OK`, but **4 sets of groups still hit `TIMEOUT` (20s)** on Client:

| Group (`gid`) | Client Status | Host vs Client Callbacks | RTTI Classes Identified on Host |
|---|---|---|---|
| `0x001B0001` (`TCW_Coruscant_MASTER`) | `TIMEOUT MISMATCH` | Host has `cbs=51`, Client has `cliCbs=51`, but the BitStream read by Client returns `hostCbs=0` | `Meridian::ActorNode` (6x), `Meridian::RealmAnimateBasic` (2x), `Meridian::DelayNode`, `Meridian::DataVariableNode<int>` |
| `0x001B0002..0D` | `TIMEOUT UNREGISTERED` | `hostCbs=0`, `cliCbs=0` (`idx=-1`) | Subgroups of layer `0x1B` (`TCW_Coruscant_MASTER`) |
| `0x00110002` and `0x00110003` | `TIMEOUT UNREGISTERED` | `hostCbs=14`, `cliCbs=0` (`idx=-1`) | **`Meridian::ColVisToggleNode` (6x)**, `Meridian::AMMoveToPositionNode` (2x), `Meridian::SwitchNode`, `Meridian::DelayNode`, `Meridian::SlaveToNode` (2x) |
| `0x00110004` | `TIMEOUT UNREGISTERED` | `hostCbs=3`, `cliCbs=0` (`idx=-1`) | `Meridian::DataVariableNode<int>` (2x), `Meridian::DataListNode<SmartHandle<Samurai::DataNode>>` (1x) |
| `0x00110008..17`, `0x001C0005..07`, `0x00660002..0C` | `TIMEOUT UNREGISTERED` | `hostCbs=0` (except `0x0066000C` with `hostCbs=2`) | Subgroups not registered on Client |

**Critical observation:**
- `0x00110002` and `0x00110003` contain **6 `Meridian::ColVisToggleNode` nodes** (which toggle visibility and collision of world/mission objects). Because these groups are never registered on Client (`idx=-1`), Client never receives the visibility/position state of those objects.
- `0x001B0001` is Coruscant's master Meridian (`TCW_Coruscant_MASTER`) with 51 callbacks on both sides, but fails in `SerializerMgr::DeserializeGroup` (`0x0068C0D0`) because the first 16 bits read from the BitStream yield `0` instead of `51`.

---

### 2.2. Mission Giver Exclamation Marks (`!`) and Tag Synchronization (`TagManager`)

- In the executable (`0x015D3340` -> `0x015B9AA0`), the `!` icons and light beams depend on actor tags checked via `GetTagByIndex(0x1BA3 / 0x1BA4 / 0x1B9C / 0x1B9D / 0x1B9E / 0x1B9F / 0x1BA0 / 0x1BA5)` (`MissionAvailable_Story`, `MissionAvailableDefault`, etc.).
- Host records in `TagManager::RecordAndSendNetworkTag` (`0x014A9070`) tags such as:
  - `MG_Townsperson1`, `MG_Townsperson2`, `MG_OrnFreeTaa`, `MG_Stonk`, `MG_Youngling_Tuz`, `MG_Youngling_Hodo`, `MG_Youngling_Vurluha` (`ah=0x70064000..06`)
  - `EMP_MG_21B` (`ah=0x44041000..02`)
  - Collectible/object tags `::[1372678818]`, `::[-1761818040]`, etc. (`ah=0x6000E050..66`, `0x9C06C000`, etc.)
- On Client, networked NPCs (`tcw_plokoonmg`, `tcw_aaylasecuramg`, `tcw_macewindumg`, `tcw_stonkmg`, `tcw_ornfreetaamg`, `tcw_youngling_*mg`, `emp_21b`, `emp_mynock`) have their local `MerSpawn` skipped (`Client skipped networked MerSpawn`) and are replicated via Net-Z with local layer `0x0F` `ActorHandle`s (`0xDC00F0xx`), which differ from Host's `ActorHandle`s.
- **Patch 19i result in logs (`01:26:10.355`)**:
  ```
  [PLAYSET-P3-TAG] Patch 19i HostLateJoinTag unpacked 296 tags (appliedNow=186, netMapped=0, queuedForReplication=0)
  ```
  - `netMapped=0` and `queuedForReplication=0` show that the `@DO:<doHandle>|<tag>` mapping **was never recorded/sent** (likely because `NetworkComponent` did not yet have `doHandle != 0` at the moment Host recorded the tag during initial load, or because Host's `TagManager` recorded it before the `DOActor` existed).
  - Additionally, it has not yet been confirmed whether the `MissionAvailable_*` tags (`0x1BA3..0x1BA5`) themselves go through `0x014A9070` or are applied only locally by Client's `MissionManager`.

---

### 2.3. Kiosks (`swg_missionkiosk` and `swg_skillkiosk`) Disappearing at a Distance

- Both are `BaseActor`s (not `DynActor`s) whose `.dnax` files define `ActorShutdownDistance` (`10.0` on `swg_missionkiosk`, `50.0` on `swg_skillkiosk`), `ActorShutdownEnabled`, `DistanceAlphaFadeStart`, and `DistanceAlphaFadeEnd`.
- Their `.sx` scripts run `LoadChoreography("SWG_Kiosk_Mission" / "SWG_Kiosk_Skill")` on start and `KillChoreography` on `Terminate`.
- **What was already tried without fixing it:**
  - Patch 19g-3: `SafeFlushDynActorTransform` (had no effect because they are `BaseActor`s, not `DynActor`s).
  - Patch 19i-2: Setting `[CActor+0x100] |= 0x100` (`NeverShutdown`) and `[CActor+0x10E] = 0` (`ActorShutdownEnabled = 0`) in `DrainDeferredSxScripts`.
- Since the issue persisted unchanged after Patch 19i, the distance disappearance is **not** just `CCast::UpdateShutdown` (`0x00753750`) — it may be caused by:
  - `DistanceAlphaFadeStart` / `DistanceAlphaFadeEnd` or frustum/culling bounds of the anchored choreography (`SWG_Kiosk_Mission` / `SWG_Kiosk_Skill`);
  - Or the `BaseActor` still having its bounding sphere/spatial tree at `(0, 0, 0)` (where it spawned before being moved by deserialization), because `SafeFlushDynActorTransform` only runs for `DynActor`s and the `BaseActor` spatial/render node was never updated.

---

### 2.4. Landing Pad Ships Regression

- Before Patch 19g/19h, both ships and the crates on the landing pads appeared on Player 2.
- After Patch 19g/19h/19i, both pads are completely empty on Player 2.
- The only functional changes introduced in that window were:
  1. **Patch 19g-2 (`Hook_SerAddCallback`)**: began deserializing `0x00880001..05` (`bigbutton`), `0x00200013..1A` (`bigbutton`), and `0x003C0001..28` (40 actors with `SFNetSyncType`).
  2. **Patch 19h-1 (`Hook_TagMgrSendNetTag` -> `HostLateJoinTag`)**: began applying ~93–186 tags in `Hook_TagMgrDeserializeLateJoin` on Client.
- It still needs to be isolated which of these two changes (or whether a specific state in `0x003C0001..28` / `HostLateJoinTag` / `0x001B0001`) hid the landing pad ships and crates.

---

## 3. Open Items for Future Investigation (No Changes Made)

1. **Isolate the ship regression**: test/compare by individually disabling the effect of `Hook_SerAddCallback` (`0x003C0001..28`) vs `Hook_TagMgrDeserializeLateJoin` to identify which one hid the landing pad ships.
2. **Resolve `0x001B0001` and `0x00110002..04` (`ColVisToggleNode`)**: understand why `0x001B0001`'s BitStream reads `0` callbacks on Client when Host serializes `51`, and why the Meridians owning `0x00110002..04` fail to register on Client (likely origin of the missing orange capsule).
3. **Diagnose why `netMapped=0` and `!` markers are missing**: check on Host when `doHandle` becomes available on Mission Givers (`0x70064000..06`, `0xF0038000..02`, `0x44041000..02`) and which exact function creates the `!` icons / light beams at `0x015D3340`.
4. **Diagnose Kiosk culling**: inspect the bounding box / spatial position of the `BaseActor` and the `SWG_Kiosk_Skill` / `SWG_Kiosk_Mission` choreography meshes after `SpawnActorNode::Serialize` moves the actor from `(0,0,0)` to `(-93.7, 39.1, ±10)`.

---

## 4. Root Causes Identified and Fixes Applied (Patch 20)

All fixes below were implemented in `mod_online/proxy_dll/dllmain.cpp` using 100% dynamic AOB/XREF scans (zero hardcoded offsets, no modifications to on-disk game assets):

1. **Patch 20a — Fix for `netMapped=0`, stack corruption, and Mission Givers (`!`, light beams, minimap):**
   - **Root cause:** At `0x00A67D03..0x00A67D1B` (`TagSyncRecv`), `GetTagPoolId` (`0x006FF690`) takes **2 arguments** (`ret 8`) and returns a pool index where **`0` is valid** (`"ActorTag"` is pool `0` on Host; failure = `0xFFFFFFFF`), while `TagManager::GetOrCreateNode` (`0x0148D260`) takes **3 arguments** (`poolId`, `tagStr`, `createFlag`, `ret 0Ch`). Patch 19c/19i declared `g_fnInternTagStr` with 4 arguments and tested `if (internId)` (rejecting `poolId == 0` on Host!), causing `SafeCreateMappedTagNode` to always return `nullptr` (`netMapped=0` on Client) and causing x86 stack imbalance across the 186 calls in `TryApplyClientActorTagNow`.
   - **Fix:** Corrected exact signatures (`PFN_GetTagPoolId` + `PFN_TagMgrGetOrCreateNode`), `poolId != 0xFFFFFFFFu` check, `HostLateJoinTag` deduplication, `g_clientDoAhMap` capacity increased to 1024, `@DO:<doHandle>|<tag>` mapping also for live `MissionTagSync` (`StationCount > 1`), and hook on `TagSyncRecv` (`0x00A67C60`, `ret 0Ch`) to decode and apply/remove `@DO:` tags on Client.

2. **Patch 20b — Fix for all `TIMEOUT UNREGISTERED` groups (`0x00110002..04` with 6x `ColVisToggleNode`, `0x001B0002..0D`, `0x001C0005..07`, `0x00660002..0C`):**
   - **Root cause:** During Loop 1 of `FlushPending`, `SpawnGroupNode::PreDeserialize` (`0x006EEFF0`) calls `Spawn(gid, bs)` -> `Despawn(gid, 0)` -> `SerializerMgr::UnregisterGroup(gid)` (`0x00698530`), removing the group from `serMgr+0x38` right before recreating its child nodes (`ColVisToggleNode`, `AMMoveToPositionNode`, `SlaveToNode`). As a result, all `AddCallback` calls for the new nodes failed and Loop 3 found `idx=-1`.
   - **Fix:** ASLR-safe hooks on `SpawnGroupNode::PreDeserialize` and `SerializerMgr::UnregisterGroup` to preserve the active `gid` entry (clearing `cbVec->count = 0` to discard stale handles before `Despawn` frees the old nodes and resetting `ent[0x22] = 0`) during `PreDeserialize` on Client, allowing clean re-registration of the new callbacks and execution of `SpawnGroupNode::vtable[+0x0C]` (`CCast::FlushPendingSpawns`) + `DeserializeGroup`.

3. **Patch 20c — Expanded diagnostics for `0x001B0001` (`TCW_Coruscant_MASTER`) and landing pad ships/crates:**
   - Eliminating the stack imbalance in `TryApplyClientActorTagNow` (Patch 20a) and recovering the 6x `ColVisToggleNode` in `0x00110002..03` (Patch 20b) directly address the ship/crate regression and the missing glass capsule.
   - Added logging of `compVt`, `bs[12..23]`, and `bs[31]` in case `0x001B0001` still reports `hostCbs=0`, plus a choreography log filter for `Ship`/`StarFighter`/`Gunship`.

4. **Patch 20d — Fix for Kiosks (`swg_missionkiosk` and `swg_skillkiosk`) disappearing at a distance:**
   - **Root cause:** `SafeFlushDynActorTransform` (Patch 19g-3) only ran for `DynActor`s, ignoring `BaseActor`s (such as `swg_missionkiosk`, `swg_skillkiosk`, and `swg_combatkiosk`) whose spatial node/bounds at `0x0189CA90` (`BaseActor::FlushTransform`) were never updated after moving away from `(0,0,0)`. In addition, `CCast::ShutdownActor` (`0x007534C0`) and `ChoreoMgr::StopChoreo` (`0x01451D70`) did not block late stops on kiosks.
   - **Fix:** Direct call to `BaseActor::FlushTransform(actPtr, 1)` (`0x0189CA90`) in `SafeFlushActorTransform`, active protection in `Hook_CCastShutdownActor` (`0x007534C0`) for all protected actors/kiosks (including `swg_combatkiosk` and diagnostics for remaining `ShutdownActor` calls at `loadSt >= 3`), and blocking `ChoreoMgr::StopChoreo` (`0x01451D70`) for kiosk choreographies on Client while the Play Set is active.

---

## 5. Patch 20 Test Results and Fixes Applied (Patch 21)

Logs and screenshots from Patch 20 revealed 4 concrete root causes explaining all remaining symptoms on Player 2:

1. **Patch 21a — Stationary Mission Givers (`!` in the sky, speech bubbles, and minimap) still at `netMapped=0`:**
   - **Evidence:** In Patch 20, Host sent `71` `@DO:<doHandle>|<tag>` tags (including `MG_OrnFreeTaa`, `MG_Stonk`, `MG_Youngling_*`, `MG_Townsperson1/2`, `EMP_MG_21B`, `PloKoon`, `AaylaSecura`, `MaceWindu`), and the `TagSyncRecv`/`GetTagPoolId` stack was successfully fixed. However, on Client, `g_clientDoAhMap` was only populated when an actor received movement packets in `Hook_DODispatchUpd`; since Mission Givers are stationary, they never triggered `Hook_DODispatchUpd`, leaving all 71 tags pending (`netMapped=0`).
   - **Fix:** Dynamic AOB scan for `g_ppCCast` (`CCastRef`) and a new function `ScanClientCastForDoHandles` that walks all 5 active actor linked lists of `*g_ppCCast` (`+0xD8`, `+0x108`, `+0x128`, `+0x138`, `+0x148`) to index `NetComponent[+8]` (`doHandle`) -> `ah` for all live actors (including stationary ones), executed in `Hook_TagMgrDeserializeLateJoin`, `Hook_TagSyncRecv`, and `DrainPendingClientActorTags` (with a 200ms throttle).

2. **Patch 21b — Regression of Ships, Landing Pads, Crates, and Console (`0x00110002` and `0x00110003`):**
   - **Evidence:** Patch 20b preserved the entry in `Hook_SerUnregisterGroup` for *all* SpawnGroups during `PreDeserialize`, including already-spawned groups (`existingCbs > 0`) like `0x00110002` and `0x00110003` (`14` callbacks each: `6x ColVisToggleNode`, `2x AMMoveToPositionNode`, `2x SlaveToNode`, `DelayNode`, `SwitchNode`). This caused `DeserializeGroup` to run on freshly recreated actors, hiding both landing pads, the ships, crates, and console.
   - **Fix:** In `Hook_SerUnregisterGroup`, preserve the group **only** when `existingCbs == 0` (empty/unspawned SpawnGroups such as `0x0065000C`, `0x001B0002..0D`, `0x001C0005..07`, `0x00110008..17`). For already-spawned terrain groups (`existingCbs > 0`, such as `0x00110002..04`), let the original `UnregisterGroup` run normally and record the `gid` in `g_skippedAlreadySpawnedSgGids` so `Hook_SerDeserializeGroup` skips cleanly without a 20s timeout.

3. **Patch 21c — Targeted diagnostics for `0x001B0001` (`TCW_Coruscant_MASTER`, `hostCbs=0` vs `cliCbs=51`):**
   - **Evidence:** The Patch 20 log showed `0x001B0001` entering `Hook_SerDeserializeGroup` already advanced by `+4` raw bytes and `+14` 1-bit reads relative to the start of the block (`bs[5]-bs[4]=4`, `bs[18]=215`, `bs[21]=44`, `bs[20]=2614`).
   - **Fix:** `[PLAYSET-SER-1B]` instrumentation before and after `Hook_SerOnPacketHeader` and at the entry of `Hook_SerDeserializeGroup` (for `0x001B0001` and control `0x001A0001`) to pinpoint exactly where those 14 bits + 4 raw bytes are consumed if the offset mismatch persists.

4. **Patch 21d — Kiosk/BigButton distance fading, disappearing objects, and unstable NPCs:**
   - **Evidence:**
     - `DistFadeFull` sets `SetDistFadeStart(ActorShutdownDistance - 5)` and `SetDistFadeEnd(ActorShutdownDistance)` (`10m` on `swg_missionkiosk`/`swg_combatkiosk`, `50m` on `swg_skillkiosk`, `100m` on `tb_bigbutton`), enabling the `0x80` distance alpha-dither bit on meshes.
     - `SpawnActorNode::Serialize` moves `swg_combatkiosk` and all `tb_bigbutton`s away from `(0,0,0)` with `flush = 0`, leaving their render/culling spatial bounds at `(0,0,0)`.
     - `CCast::ShutdownActor` fired a burst of >30 premature shutdowns ~7 seconds before Player 2's avatar spawned (`loadSt < 3` / avatar not ready yet), affecting the rear kiosk (`0xBC011013`), collectibles (`0x6000E0xx`), and Host-replicated NPCs (`0xDC00F000/0C/10`), conflicting with Host's Net-Z stream.
   - **Fix:**
     - ASLR-safe hook on `SpawnActorNode::Serialize` (`Hook_SpawnActorNodeSer`) to call `SafeFlushActorTransform` on all actors moved from `(0,0,0)` with `flush=0`, plus disable shutdown and distance-fade on kiosks/bigbuttons.
     - ASLR-safe hook on `SetDistFadeStart` (`Hook_SetDistFadeStart`) to force `startDist = 0` (clearing the `0x80` distance-dither bit) when `0 < startDist <= 120` on Play Set Client, complemented by `SafeDisableDistanceFade` in `DrainDeferredSxScripts`.
     - Expanded protection in `Hook_StageInitActor` to include both `kiosk` and `bigbutton` (`tb_bigbutton`, capacity increased to 256).
     - Strengthened `Hook_CCastShutdownActor` on Play Set Client to block `ShutdownActor`: (1) before `loadSt >= 3 && g_clientAvatarReady` (set in `Hook_InfSetPlayerAvatar`), (2) on all protected kiosks/bigbuttons, (3) on all Host-replicated Net-Z actors (`NetComponent[+8] != 0`, protecting NPCs and Mission Givers `0xDC00F0xx`), and (4) on actors still at horizontal origin `(0, y, 0)`.

---

## 6. Patch 22a–22f Results and Current Status (2026-12-29)

### Completed and Verified in Live Testing (2 Windows in `TCW_Coruscant`)
1. **Patch 22a — *Guest Read-Only Save Isolation*:** ASLR-safe hooks on `AutoSaveWorld` (`0xF4FA50`) and `AutoSaveProfile` (`0xF4F760`) prevent Player 2 from overwriting their local save on disk.
2. **Patch 22b/22c/22e — Hybrid TCP/HTTP Snapshot Channel (`ior-server` + `proxy_dll`):**
   - In-RAM `POST` / `GET` / `DELETE /api/v1/sessions/:code/snapshot` endpoints on `ior-server`.
   - Fixed `LockManager::Deserialize` (`0x1212980`) signature to 3 arguments (`ret 0x0C`: `buf, size, 0`).
   - All 8 Host chunks (`LOCK=702 bytes` across 6 chunks + `STAT=7092 bytes` across 2 chunks = `7870 bytes`) are transferred over TCP and applied crash-free on Player 2.
   - **Visual result:** **both ships + crates on both landing pads reappeared on Player 2**.
3. **Patch 22d — *Host-Authoritative Mission/Eval Guard*:**
   - Blocks Client from echoing Host-only broadcasts (`EvalObjectToClients`, `ZoneMasterToClient`, `TargetZoneMasterToClient`, `MissionTagSync`, `WorldMissionSync`, `UpdateUnlockGraph`, etc.) back to Host.
   - **Visual result:** all **`!` markers, yellow/blue beams, and minimap `!` icons on Player 1 (Darth Maul) remain 100% intact** when Player 2 joins.

### Patch 22i Test Results and Complete Map of What Still Needs Syncing
The Patch 22i log revealed exactly what remains across the 4 architecture layers (`PLAYSET_MAP_SYNC_ARCHITECTURE.md`):

1. **Layer 1 — `MissionManager` (`MISS=0`, `MGVR=0`):**
   - While Host loads `TCW_Coruscant` alone (`16:59:17..23`), `MissionManager::BroadcastMsg` (`0x11768F0`) tries to send **`10× msgId=0x08` (`size=16`, zones `0x824/0x81E/0x812`)** and **`8× msgId=0x00` (`size=16`, zones `0x81E/0x817`)** — all discarded because `GetNumStations() <= 1` — and when Player 2 joins it sends **`12+× msgId=0x17` (`size=12`)**, but **`msgId=0x0C` (`SyncMissionGiverRemote`) = 0** and **`HostMissionSync` (`MISS`) = 0**!
   - `DOLevel::LateJoinMissionSync` (`0x65FC00` -> `MissionManager::SendHostMissionSyncToLateJoiner` `0x11D02B0`, which reads `"save/playset/mission/zone%..."`) is intact in the executable, but is never called because `DOLevel::ClientMissionSync` (`0x0043FA50`) was stubbed to `ret 0x0C`.
2. **Layer 2 — 53 `SerializerMgr` Groups in `TIMEOUT MISMATCH` + Zone Save:**
   - `0x001B0001` (`TCW_Coruscant_MASTER`, 51 callbacks, 2614 bytes): `hostCbs=0 cliCbs=51`.
   - `0x00880001..05` (5), `0x00200013..1A` (7), `0x003C0001..28` (40): all `hostCbs=2..3 cliCbs=1`.
   - This explains dozens of missing objects/props/holo-pods on Player 2's map.
3. **Layer 3 — 20 Missing `DO` Actors (`44` on Host vs `24` on Client) + Stubbed `EvalSpawnSendMissionGiver` (`0x0043FA50`):**
   - Explains why the red-haired Mission Giver NPC (and other mission NPCs) did not even exist in Player 2's world.

**Layer-by-Layer Status:**
1. **Layer 1 — Patch 23a (Verified):** `LOCK` (702B) + `STAT` (7092B) via TCP Snapshot + `TargetZoneMasterToClient` (5× zones sent natively by Host via `0x1176546`).
2. **Layer 2 — Patch 23g (VERIFIED!):**
   - `REPLAYED gid=` jumped from **`3` → `52`**! All 52 groups (`0x003C0001..28`, `0x00880001..05`, `0x00200013..1A`) that had been falling into `curGid=0x00110017` now deserialize successfully on Player 2!
3. **Layer 3 — Patch 23g/23h (HISTORIC MILESTONE — YELLOW `!` MARKER APPEARED ON PLAYER 2!):**
   - In Patch 23g, `SafePublishHostUnpublishedDOs` published all **24 Mission Giver `DOCharacter`s** (`ncFl=0x01 -> 0x05`), jumping Client's `doMap` from `24 -> 51`, `netMapped` from `0 -> 22`, and **the yellow `!` marker appeared on Player 2 for the first time!**
   - **Bug fixed in Patch 23h:** `SafePublishHostUnpublishedDOs` restricted to `(doH & 0xFFFFu) < 0x0100u && nc[0x18] == 0x01u` — Player 2 regained full avatar control and **all Mission Giver NPCs exist in Player 2's world** (with the yellow `!` marker visible).
   - **UAF crash fixed in Patch 23j:** `BehaviorComponent::~BehaviorComponent` (`0x1012DD0`) called `[self+8]->vt[2]` at `0x01407535` on a freed pointer ~31s after Client load (`ComponentPool::Destroy` `0x006A6411`). ASLR-safe hook at `0x1012DD0` validates that `*(uintptr_t*)(self+8)` belongs to the executable's `.rdata` before proceeding, nulling `[self+8]` if it points to freed memory.
   - **Next focus after confirming 0-crash stability:** light up the **blue** `!` markers (side missions) on the Mission Givers already present on Player 2 + resolve the last 9 `TIMEOUT MISMATCH` groups (`0x001B0001` + `0x00200013..1A`).
