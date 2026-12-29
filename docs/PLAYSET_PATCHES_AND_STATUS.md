# Infinity: Online Revival — Play Set Multiplayer Patches & Current Status

**Target Binary:** `DisneyInfinity3.exe` (Steam PC, Gold Edition, x86, `TimeDateStamp = 0x5851C5D1`, `ImageBase = 0x00400000`)  
**Components:**
- Proxy DLL: `mod_online/proxy_dll/dllmain.cpp` → `mod_online/build/bink2w32.dll` (100% ASLR-safe dynamic AOB/XREF hooks; zero on-disk asset modifications; offline and Toy Box modes untouched)
- Backend Server: `mod_online/infinity_online_revival/crates/ior-server` (signaling + in-memory Hybrid TCP/HTTP Play Set Snapshot cache)
- Desktop Launcher: `mod_online/infinity_online_revival/crates/ior-app` → `mod_online/dist/Infinity Online Revival.exe`

**Primary Test Scenario:** 2-window Solo Test Mode in *Star Wars: Twilight of the Republic* (`TCW_Coruscant`), Player 1 = Host (Darth Maul), Player 2 = Joining Client (Anakin).

---

## 1. Architecture Overview (4-Layer Sync Model)

Based on `PLAYSET_MAP_SYNC_ARCHITECTURE.md` and `netz_reference.md`, Play Set online synchronization is organized into four layers:

1. **Layer 1 — Campaign & Progression:** `LockManager` (`HostLockSync`), `StatsManager` (`HostStatSync`), and `MissionManager` (`HostMissionSync` / `TargetZoneMasterToClient`) transferred over a reliable **Hybrid TCP/HTTP Snapshot channel** (`POST/GET/DELETE /api/v1/sessions/:code/snapshot`) plus native Net-Z sync.
2. **Layer 2 — Zone / Meridian / Placed Object State:** `SerializerMgr` group packets (`TCW_Coruscant_MASTER`, `TERRAIN`, `CITY`, `BigButton`s, `StaticFeature`s, `ColVisToggleNode`s, `.sx` scripts, and choreographies).
3. **Layer 3 — Networked Actors & Mission Givers:** Quazal Net-Z `DOCharacter` / `DOActor` publication (`NetworkComponent[+0x18]` bit `0x04` + `CActor::PublishNetActor`), `TagManager` `@DO:<doHandle>|<tag>` mapping, and Mission Giver `!` beacons/minimap icons.
4. **Layer 4 — Live Gameplay & Stability:** Player avatar control, movement/DeadReckoning interpolation, NPC animations, Guest Read-Only Save Isolation, and crash/UAF protection.

---

## 2. Complete Patch Reference

### Foundation Patches (Online Revival & Play Set Session Entry)
- **Online Services & UI Unlock:**
  - `UI_IsTOGOOfflineGame = false`, `UI_CheckCCSignIn -> UI_InitiateDisneyID`, `ForceIsOnline` (AOB), `AcceptCustomServerSig` (`X-Inf-Sig` XREF), `FixWinHttpAsyncRace`, and in-memory `onlinemp_options.lua` patch (`Scn_View_Friends` in Pause Menu).
  - `Game_AcceptGameInvite` / `Game_DeclineGameInvite` and `Hook_LuaGCheckCode` hooks.
- **Play Set Multiplayer Session & Zone Sync Unlock:**
  - `Hook_ZoneMgrGetBoolProp`: selectively overrides Play Set networking gates where required while preserving Play Set behavior.
  - `Hook_NetMgrIsReplicationEnabled` (`vtable[0x44]`): enables Net-Z object replication inside Play Sets.
  - `SyncZoneData` required state `15 -> 9`: prevents infinite hang waiting for Toy Box sync state `0x0F`.
  - `PlaysetNetReplicationReady`: NOPs `WorldIsPlayset` check that skipped `g_netMgr->vtable[0x2C](1)` in `StandAloneLoop`.
  - `Hook_NeedsClientZoneSync` & `Hook_ClientSyncZones`: forces joining Client to load the exact Host `DOZone` set (`TCW_Master`, `TCW_Missions_MASTER`, `TCW_Coruscant_MASTER`, `TCW_Coruscant_CITY`, `TCW_Coruscant_TERRAIN`, `TCW_Coruscant_SPACE`).
  - `Hook_ExecuteZoneRule`: skips local `ExecuteZoneRule` on Client so Host's `DOZoneMap` remains authoritative.
  - `HostSubZoneActionPropReply`: NOPs two `activeZoneId` `JNE` checks so Host replies to sub-zone property queries.
  - `PlaysetState11Timeout`: relaxes state 11 wait to 3s and NOPs `IsToyBox` gate.

---

### Patch 13 Series — Client Spawn, Camera, Cutscenes, Controls & Virtual Reader
- **Patch 13k / 13s / 13t:** Unlocks `VirtualReaderPC` on joining Client after `loadSt == 3` (`Hook_VRUnlockReader` / `Hook_VRLockReader`), auto-opens/toggles `VirtualReaderPC_Loadout` when no figure is placed, and hooks `Hook_VRPCPlaceCharacter`.
- **Patch 13l:** Blocks `HideGameplayElements` on Play Set Client so HUD, Pause menu, and Character Select UI never vanish permanently.
- **Patch 13m:** Hooks `BeginCutscene` to prevent joining Client from getting trapped in `IsInCutscene() == true`.
- **Patch 13o / 13p:** Hooks `CamPush` to block hijacking `EyeCameraPropertySet` (`prio = 0xB`, space/intro ship camera) on Play Set Client and resolves `GameUIState`, `HudMgr`, `HudHidden`, and `GameTime`.
- **Patch 13u:** Blocks `LockPlayerControls` and `CarboniteTeleport` on Play Set Client and ensures controller mapping when `firstPl > 0`.
- **Patch 13x:** Resolves `DirectSetPosRot` (`SetManifestTransform` → `GetOrCreateXformSubcomp` → `XformApply10`) for safe Client teleportation near Host.

---

### Patch 14 Series — SpaceTravel Guard, Spawn-Near-Host & Net-Z Movement
- **Patch 14a:** Continuous Play Set Client Spawn-Near-Host guard once `loadSt >= 1 && allLoaded == 1`.
- **Patch 14b:** Hooks all `SpaceTravel::Manager` abduction paths (`OnSpaceMidGameJoin`, `EnterSpace`, `PlaceAvatar`, `PlanetToCloud`, `SpaceToCloud`, `PlaceAtNode4/8`, `Node4Action`) so joining Client is not pulled into Space intro; reads live world position directly from `Actor*` (`+0x268` DynActor / `+0x2C` BaseActor).
- **Patch 14c:** Dynamic AOB hooks on `DeadReckoning::IsInSync`, `DO6B0_OnExtract`, `MasterMovSend`, and `DO_DispatchUpd` for Phase 2 movement/DeadReckoning auditing and sync.
- **Patch 14d (`PlaysetStageNetUpdate`):** NOPs the `WorldIsPlayset` check in `CStage::Update` that skipped `CCast::UpdateNetwork` / `NetworkComponent::Update` in Play Sets.

---

### Patch 15 Series — Meridian Graphs, Local Props, NPC Animations & Choreographies
- **Patch 15a:** Allows Host-synced Play Set Meridian graphs (`flgCC & 0x40`, including `*__missiongraph`) to activate natively in `Hook_MeridianActivate`; suppresses `*_SPACE` graphs during initial load (`loadSt < 3`) and promotes non-SPACE graphs still missing `0x40` after 1.5s.
- **Patch 15b:** Allows `UseSpaceTravelManager` on Client so planet-travel ships in Coruscant Plaza initialize natively (while Patch 14b blocks abduction).
- **Patch 15c:** Hooks `MissionManager::SetSelectedMission` (via `"SelectedMissionSet"` XREF).
- **Patch 15d (`15d-1` / `15d-2`):** Enables `Meridian_Spawner` on Play Set Client exclusively for non-networked local props (filtering networked NPCs via `Hook_StageInitActor`), and resolves Blockhead/Movement component IDs + `SendAnimTreeEventStr`.
- **Patch 15f:** Drives smooth walk/idle `AnimTree` transitions on non-player Client NPC duplicas directly from `Hook_DODispatchUpd`.
- **Patch 15g:** Relaxes `LoadChoreography` preload strictness on Play Set Client and adds `StartSxScript` / `BigButtonNetCb` hooks and diagnostics.

---

### Patch 16 Series — `SerializerMgr` Deferred Deserialization & NPC DeadReckoning
- **Patch 16a:** Immediately promotes bit `0x40` on Frame 0 for local script-loaded choreographies (`zone == 0x0000`, e.g. `SWG_Kiosk_Skill`, `SWG_Kiosk_Mission`, `SWG_Lightsaber_Door`, benches) so Frame-0 `ChoreoMgr::FireImpulse` calls are not dropped.
- **Patch 16b:** Hooks `SerializerMgr::SerializeGroup` and `SerializerMgr::DeserializeGroup` to defer Client groups whose callbacks are not yet registered, retrying them from `Hook_MeridianActivate`.
- **Patch 16d:** Tightens loose Play Set NPC DeadReckoning thresholds on Host so moving NPCs transmit smooth position updates.

---

### Patch 17 Series — Packet Deferral, Anchors & DeadReckoning Tuning
- **Patch 17a:** Hooks `BigButton::Serialize` (`0x00BB8700`) and extracts `BigButton::Activate`.
- **Patch 17b:** Further refines Host NPC DeadReckoning thresholds.
- **Patch 17c:** Resolves `NetMgr::GetLocalStationId` via `ClientInvSync` send site.
- **Patch 17d:** Hooks `SerializerMgr::OnPacketRecv` (`0x295D70`) to defer incoming packets whose `groupKey` (`AsyncSpawn` actor) is not yet registered in `*g_ppSerCompMap`, preventing silent drops in `OnPacketHeader`.
- **Patch 17e:** Hooks `Choreo::PlaceAnchor` (`0x0144E9C0`) and `ChoreoMgr::FireImpulse` to verify Kiosk/Door anchor placement.

---

### Patch 18 Series — Deferred `.sx` Scripts, Late-Join Tags & Anti-Teleport Smoothing
- **Patch 18a:** Defers `.sx` script startup (`Hook_StartSxScript`) on Play Set Client when an actor is still at `(0,0,0)` before `SerializerMgr` moves it to its real world position (fixing `swg_skillkiosk.sx` and `swg_missionkiosk.sx` spawning at origin).
- **Patch 18b:** Reverts Patch 17a's forced `BigButton::Activate` (`state1C=0` is DOWN, `2/3` is UP).
- **Patch 18c:** Hooks `SerializerMgr::OnPacketHeader` call site to trace drops; adds `ClientLateJoinTag` trigger at `RequestSerializedData` plus a post-`loadSt == 3` refresh.
- **Patch 18d:** Smooths `SlaveMovementComponent::Update2` (`0x018A2F30`) to prevent sub-6m hard teleports on Client NPCs and drives Blockhead walk/idle transitions.
- **Patch 18e:** Cleans up `ChoreoMgr::FireImpulse` trace (removes invalid `cho+0x4C` dereference).

---

### Patch 19 Series — Live `ScriptComponent`, `SpawnActorNode`, Compaction & Tag Sync
- **Patch 19a:** Extracts `g_pScriptCompId` and always re-fetches the live `ScriptComponent*` from `item.ah` when replaying deferred `.sx` scripts (fixing `SWG_Kiosk_Mission` returning `ret=0` due to pool reallocation).
- **Patch 19b (`19b-1` / `19b-2`):** Enables `SpawnActorNode::OnSpawn` (`KeepActorAlive`) for non-networked local props on Client; detects in-flight async `SpawnActorNode`s during `Hook_SerDeserializeGroup` and supports Meridian callback compaction when `cliCbs > hostCbs`.
- **Patch 19c:** Fixes `Hook_MsgDispSend` string dereference (`data` is already `const char*`); suppresses background collectible/feat missions (`TCW_COR_Collect*`) from hijacking selected mission; introduces `TagManager` late-join (`HostLateJoinTag`) & live tag sync hooks.
- **Patch 19d (`19d-1` / `19d-2` / `19d-3`):** Prevents `.sx` scripts from clearing `MovementSync (+0x24 bit 0)` or `MovUpdCfg (+0x38)` on networked NPCs; refines idle/walk hysteresis (`&&` condition).
- **Patch 19f:** Restricts dormant `SpawnActorNode` wait to small spawned-actor groups.
- **Patch 19g (`19g-2` / `19g-3`):** Hooks `SerializerMgr::AddCallback` (`0x294CA0`) to temporarily clear `comp[8]` for deferred `groupKey`s so late async-spawned actors can register; flushes `DynActor` transforms after deferred `.sx` replay.
- **Patch 19h / 19i (`19i-1` / `19i-2`):** Introduces `@DO:<doHandle>|<tag>` encoding for networked actors in `Hook_TagMgrSendNetTag` and `DOHandle -> Client ActorHandle` mapping; sets `NeverShutdown` (`+0x100 |= 0x100`) and `ActorShutdownEnabled = 0` (`+0x10E = 0`) on kiosks.

---

### Patch 20 Series — `TagManager` Pool Fix, `SpawnGroup` Preservation & `BaseActor` Flush
- **Patch 20a:** Fixes `GetTagPoolId` (2-arg `ret 8`, where pool ID `0` = `"ActorTag"` is valid, failure = `0xFFFFFFFF`) and `TagManager::GetOrCreateNode` (3-arg `ret 0x0C`), eliminating x86 stack imbalance in `TryApplyClientActorTagNow`; hooks `TagSyncRecv` (`0x00A67C60`) to decode live `@DO:` tags on Client.
- **Patch 20b:** Hooks `SpawnGroupNode::PreDeserialize` (`0x2EEFF0`) and `SerializerMgr::UnregisterGroup` (`0x298530`) to prevent `Despawn()` from deleting serializer groups right before recreating child nodes.
- **Patch 20c:** Adds diagnostic logging for `0x001B0001` (`TCW_Coruscant_MASTER`) `BitStream` state and ship choreographies.
- **Patch 20d:** Calls `BaseActor::FlushTransform(actPtr, 1)` (`0x0189CA90`) for `BaseActor`s (kiosks/bigbuttons); blocks `CCast::ShutdownActor` (`0x007534C0`) and `ChoreoMgr::StopChoreo` (`0x01451D70`) on protected kiosks.

---

### Patch 21 Series — `CCast` DO Scan, Landing Pad Ship Fix & Distance Fade Guards
- **Patch 21a:** Scans `*g_ppCCast`'s 5 active actor linked lists (`+0xD8, +0x108, +0x128, +0x138, +0x148`) to index `NetComponent[+8]` (`doHandle`) → `ah` for stationary replicated actors (not just moving ones hitting `Hook_DODispatchUpd`).
- **Patch 21b:** Restricts Patch 20b's `UnregisterGroup` preservation to **empty/unspawned** `SpawnGroup`s (`existingCbs == 0`); lets already-spawned terrain `SpawnGroup`s (`existingCbs > 0`, e.g. `0x00110002` & `0x00110003` Coruscant landing pads + starfighters + crates) unregister cleanly without stale-handle `ColVisToggleNode` corruption.
- **Patch 21c:** Adds `[PLAYSET-SER-1B]` before/after `OnPacketHeader` and `DeserializeGroup` diagnostics on `0x001B0001` vs `0x001A0001`.
- **Patch 21d:** Hooks `SpawnActorNode::Serialize` to flush transforms for actors moved from `(0,0,0)` with `flush = 0`; hooks `SetDistFadeStart` to force `0` for `startDist <= 120` on Client; strengthens `Hook_CCastShutdownActor` to block premature shutdowns before `loadSt >= 3 && g_clientAvatarReady`, on kiosks/bigbuttons, on Net-Z replicated actors, and at `(0, y, 0)`.

---

### Patch 22 Series — Guest Save Isolation, Hybrid TCP/HTTP Snapshots & Mission Authority
- **Patch 22a (Guest Read-Only Save Isolation):** ASLR-safe 1-hit AOB hooks on `AutoSaveWorld` (`0xF4FA50`, `ret 0x1C`) and `AutoSaveProfile` (`0xF4F760`, `ret 0x18`) suppress disk save writes on joining Play Set Clients.
- **Patch 22b / 22c / 22e (Hybrid TCP/HTTP Campaign Snapshot Pipeline):**
  - Added in-memory `PlaySetSnapshot` cache (`POST`, `GET ?since=<gen>`, `DELETE /api/v1/sessions/:code/snapshot`, 16 MiB cap, 64-room LRU) to `ior-server`.
  - Host captures multi-chunk `HostLockSync` (6 chunks, 702 bytes) and `HostStatSync` (2 chunks, 7092 bytes) into an `IOR1` TLV binary blob and uploads via HTTP/TCP; Client downloads in `SignalingPollThreadProc` and applies on main thread via `LockManager::Deserialize` (`0x1212980`, fixed to 3-arg `ret 0x0C`) and `StatsManager` deserializers (`0x10B7340`, `0x10A0DC0`).
  - **Result:** Both landing pad ships (Republic Gunship + Jedi Starfighter) and crates reliably reappeared on Player 2!
  - Patch 22c also hooked `SetDistFadeEnd` (`0x146A020`) alongside `SetDistFadeStart`.
- **Patch 22d (Host-Authoritative Mission/Eval Guard):** Blocks joining Play Set Client in `Hook_MsgDispSend` from broadcasting Host-only mission/eval messages (`EvalObjectToClients`, `ZoneMasterToClient`, `TargetZoneMasterToClient`, `MissionTagSync`, `EvalSpawnSendMissionGiver`, `SyncMissionGiverRemote`, `UpdateUnlockGraph`, `HostMissionSync`, `WorldMissionSync`, `MissEventSync`, `MissEvalSync`, `MissionContext_SetState`, `SyncControlledMissionState`) back to Host.
  - **Result:** Player 1's yellow & blue `!` beams and minimap `!` icons remain 100% intact when Player 2 joins!
- **Patch 22e / 22f / 22g / 22h (`MBIT` Mission Giver BitMask Investigation):** Resolved `GetBitMaskByIndex` (`0x30F700`), `CustomBitMask::TestState` (`0x1469200`), `SetState` (`0x1461110`), `ClearState` (`0x1461140`), and `CCast` traversal (`*(node+4)` → `cactor`, `*(cactor+4)` → `ah`, `*(node+0x18)` → `next`). Proved that `0x1B9C..0x1BA6` bits live on `MissionGiverData`'s internal `CustomBitMask`, not on `CCast` `CActor`s.
- **Patch 22i (`MissionManager::BroadcastMsg` & `SyncMissionGiverRemote`):** Discovered the **only 3 stubbed `DOLevel` handlers** (`vt[3] == 0x0043FA50`, `ret 0x0C`) in `DisneyInfinity3.exe`: `SessionOpened`, `ClientMissionSync`, and `EvalSpawnSendMissionGiver`. Hooked `MissionManager::BroadcastMsg` (`0x11768F0`) on Host before its `GetNumStations() <= 1` early-out to capture `SyncMissionGiverRemote` (`msgId=0x0C`) and log all mission broadcasts (`0x00`, `0x08`, `0x17`); removed `LateJoinMissionSync` (a Client→Host request) from Patch 22d's block list.

---

### Patch 23 Series — Layer-by-Layer Sync Breakthroughs & Crash Hardening
- **Patch 23a (Layer 1 — `SendHostMissionSyncToLateJoiner`):** Resolves `MissionManager::SendHostMissionSyncToLateJoiner` (`0x11D02B0`, `ret 0x18`, 6 args) and triggers `mode = 1` (live in-memory mission state serialization) on Host for all active mission zones (`0x824`, `0x81E`, `0x812`, `0x817`) when Client joins. Confirmed Host natively sends `TargetZoneMasterToClient` for all loaded zones via `0x1176546`.
- **Patch 23b / 23c / 23d (Layer 2 & Layer 3 Diagnostics):**
  - Proved all 52 `TIMEOUT MISMATCH` groups (`0x003C0001..28` `StaticFeature` `0x01504330`, `0x00880001..05` & `0x00200013..1A` `BigButton` `0x00BB8700`) **were** spawning on Client, but calling `SerializerMgr::AddCallback(..., groupId=0)` while `GetCurrentGroupId()` (`0x283F50`) was stuck on `0x00110017`, dumping all 52 callbacks into the wrong group!
  - Diffed Host's 40 `DO`s vs Client's 24 `DO`s (`SafeDumpCastDOs`) and discovered the exact **1-byte root cause** of all 24 missing Mission Giver NPCs: every replicated ambient NPC has `NetComp[+0x18] = 0x0D` (`0x01 | 0x04 | 0x08`) and Darth Maul has `0x05` (`0x01 | 0x04`), whereas all **24 missing Mission Givers** (`0x70064000..06`, `0xF0038000..02`, `0x44041000..02`, `0x9C06C000..0x4809F000`) already had `DOCharacter` (`0x01CD53E4`) in `dZ = 0x812` but were stuck at **`nc[0x18] = 0x01` (missing bit `0x04` — never published to Net-Z!)**.
- **Patch 23e / 23f / 23g (Layer 2 `curGid` Redirect + Layer 3 `CActor::PublishNetActor`):**
  - **Layer 2:** Redirects `AddCallback(..., groupId=0)` on Client whenever `curGid != exactGid` (deriving `exactGid = ((ah & 0x000FF000) << 4) | ((ah & 0xFFF) + 1)`), boosting `REPLAYED gid=` from **3 → 47–52**!
  - **Layer 3:** Resolves `CActor::PublishNetActor` (`0x345680` → `NetworkComponent::Publish` `0x14670F0`) and publishes Host's 24 unpublished Mission Giver `DOCharacter`s (`nc[0x18] |= 0x04; CActor::PublishNetActor(cact)`).
  - **Result:** Client `doMap` jumped from **24 → 51**, `netMapped` jumped from **0 → 22**, **all Mission Giver NPCs (including the red-haired Twi'lek NPC) appeared in Player 2's world**, and the **yellow Story `!` marker appeared on Player 2 for the first time!**
- **Patch 23h (Client Avatar Authority Guard):** Fixed a bug in Patch 23g where `SafePublishHostUnpublishedDOs` also published the Host's remote Duplica of Player 2's own avatar (`doH = 0x0E000101`, Anakin), stealing authority back to Host and freezing Player 2 in place. Restricted publication strictly to Host-owned DOs (`(doH & 0xFFFFu) < 0x0100u && nc[0x18] == 0x01u`), restoring full Player 2 movement.
- **Patch 23i:** Removed the fuzzy `slotHi` fallback in `Hook_SerAddCallback` (which could place two different `BigButton`s into `0x00200014`), keeping only exact `exactGid` redirects (`47` groups `REPLAYED OK`, only `9` remaining timeouts).
- **Patch 23j / 23k / 23l (`BehaviorComponent` UAF Crash Guard — VERIFIED!):** Identified a reproducible Client crash ~31s after load at `0x01407535` (`ComponentPool::Destroy` `0x006A6411` → `BehaviorComponent::~BehaviorComponent` `0x01412DFD` → `0x01407535`: indirect virtual call `[sub]->vt[2](-7, arg)` on freed heap memory `[esi+8]`). Patch 23k caught the freed `BehSub` at `0x01407528`, but fell through to `0x01407572` (second virtual call `sub->vt[0x2C/4]` on the nulled `[esi+8]`, crashing with `READ @ 0x00000000`). **Patch 23l** changes `SafeBehSubRelease` to return `1` (valid) or `0` (freed) and updates the 13-byte stub at `0x01407528` to execute `test eax, eax; jz 0x01407591` (dynamic `pBS[6] - 10`), cleanly jumping to the original `[esi+8] == NULL` exit and bypassing `0x01407572`. **Verified in live 2-window test: 0 crashes!**

### Patch 24 Series — Closing Remaining `SerializerMgr` Timeouts (Layer 2)
- **Patch 24a (Diagnostics — Verified):** Confirmed the 3rd callback in `hostCbs=3` groups (`0x00880002`, `0x00200014`, `0x00200017`) is `fn=0x00680FC0` (`vt=0x0272F704`), firing immediately after `fn=0x00BB8700` inside the same `StageInitActor` call; and that `SpawnActorNode + 0x34` is not populated yet during `StageInitActor`. Also confirmed Host `0x001B0001` writes `cbs=51, raw=187/4096, bytes=392, tot=2614`.
- **Patch 24b (1:1 FIFO `BigButton` + `0x00680FC0` 3rd-Callback Redirect — VERIFIED!):**
  - For `fn=0x00BB8700` (`BigButton`) when `exactGid` doesn't match, safely matches the next deferred group in the same `slotHi` with `curCbs == 1` (guaranteed 1:1 FIFO — never places two `BigButton`s in the same group), fixing all 7 `0x00200013..0x0020001A` groups.
  - Pairs `fn=0x00680FC0` with the immediately preceding `g_lastRedirectedBigBtnGid` (cleared at the end of `Hook_StageInitActor`), fixing all 3 `hostCbs=3` groups (`0x00880002`, `0x00200014`, `0x00200017`).
  - **Verified in live 2-window test:** All 8 `BigButton` groups (`0x00880002` + `0x00200013..0x0020001A`) now deserialize `REPLAYED OK`! Remaining `SerializerMgr` timeouts dropped from **9 → 1** (only `0x001B0001` remains), with **0 crashes**.
- **Patch 24c (Interactive Choreography Props Diagnostic — Verified):** Confirmed `placeAnchorTotal = 30` on both Host and Client, and proved that interactive choreography props (e.g. `TCW_RepulsorPult` `ah=0xC8059002`) share **identical `ActorHandle`s** on Host and Client, but sit at their real plaza world position on Host (`(78.6, -16.4, -13.6)`) while remaining stuck at world origin `(0.0, 0.0, 0.0)` / `(0.0, 0.9, 0.1)` on Client!
- **Patch 24d (Play Set-Agnostic `XFRM` Transform Sync via Hybrid TCP Snapshot — Partial Success):**
  - Host captures `(ah, pos[3], quat[4])` for all non-networked (`doHandle == 0`, `layer >= 0x10`) actors positioned away from origin (`r > 2m`) into a new `XFRM` TLV chunk inside the existing `IOR1` Hybrid TCP/HTTP Snapshot (`ior-server`).
  - Client decodes `XFRM` and in `DrainPendingClientXfrms()` moves matching actors stuck near origin (`r < 2m`) to Host's `(pos, quat)` via `DirectSetPosRot` + `FlushTransform`.
  - **Live test result:** Moved **164** stuck choreography props (`TCW_COR_ForcePort_01`, `TCW_RepulsorPult`, etc.) — `TCW_COR_ForcePort_01` appeared on Player 2 for the first time! However, two bugs were revealed:
    1. **Wrong rotation:** `SafeScanHostLocalXfrms` used `g_fnGetTransformPos` (`RespawnComponent::GetSafePos`), which does not exist on props, so all 343 entries fell back to identity quaternion `{0,0,0,1}` (causing `ForcePort` to stick sideways out of the wall).
    2. **Still-missing Jump Pads (`TCW_RepulsorPult`) & Tooka capsule / empty `ForcePort`:** Logs proved Patch 24d **did** move `TCW_RepulsorPult` (`0xB005B000..03`, `0x8005C000..03`, etc.) to their real plaza coordinates, but the exact millisecond Anakin spawned (`g_clientAvatarReady = true`), `CCast::ShutdownActor(mode=1)` immediately shut them all down (`flC = 0xC0000000`) and never woke them back up when Player 2 walked over!
- **Patch 24e (True `BaseActor`/`DynActor` Quaternions + Client Distance-Shutdown Fix — Partial Success):**
  - Added `SafeGetActorWorldPosRot` reading real world quaternions directly from `BaseActor + 0x1C` (verified via `BaseActor::SetPosRot` `RVA 0x00346420`) and `DynActor + 0x258` / `+ 0x17C` (verified via `DynActor::SetPosRot` `RVA 0x0149D3B0`), lowered `XFRM` layer filter to `>= 0x01` (cap `2048`), and increased Client `DrainPendingClientXfrms` passes to `12` while marking moved actors `NeverShutdown`.
  - Updated `Hook_CCastShutdownActor` to block broken distance-based shutdowns (`shutMode == 1`, `ActorShutdownEnabled`) on Play Set Client (setting `NeverShutdown` `+0x100 |= 0x100`, `+0x10E = 0`).
  - **Live test result:**
    - **Fixed:** Force Wall Panels (`TCW_COR_ForcePort_01`) now appear on Player 2 in the **exact right position and rotation** (Host captured `466` real unit quaternions; Client moved `161` props cleanly and blocked `dist-shutdown`).
    - **Still remaining:**
      1. Force Wall Panels are **not usable** (moving the mesh actors after the choreography already started at `(0,0,0)` leaves the choreography's internal anchor/trigger/`forcemoveableitem` state at origin).
      2. Jump Pads (`TCW_RepulsorPult`) and the Tooka side-quest glass capsule (`TCW_Coruscant_Derbit_Chute`) **still do not appear** — logs revealed **dynamic layer-ID drift** between Host and Client (e.g. `0x00410002` spawned on `lyr=0x21` in one run and `lyr=0x47` in the next), leaving `23` Host actors `pendingMissing` in `XFRM` because their Client `ActorHandle`s differ from Host's!
    - **Root Cause Identified:** `TCW_COR_ForcePort_01`, `TCW_RepulsorPult`, and `TCW_Coruscant_Derbit_Chute` are all placed via `Meridian::ChoreographyReferenceNode` (`0x00410001..20`, `0x00200002..0E`, etc.) which spawns them on Client at `(0,0,0)` instead of applying the node's world transform — fixing placement at the choreography level (instead of post-hoc per-actor `XFRM` by `ActorHandle`) will fix position, rotation, visibility, AND interactivity together.
- **Patch 24f (Choreo Launcher & Missing/Origin Actor Diagnostic — Verified):**
  - Dumped Host callback vtables for `0x00410001` (`TCW_COR_ForcePort_01` launcher: `cb[0]` = `Meridian::ChoreographyReferenceNode` `vt=0x01DF880C`, `vt[0x60]=0x017E9630` `"chOn"`, `cb[1]` = `"mint"` `0x014692B0`), `0x0041001E` (`TCW_Coruscant_Derbit_Chute` launcher: `cb[0]` = `"MAct"` `0x01466400`), `0x00200002` (`vt=0x01DF880C`), and `0x00550002` (`cb[0]` = `"Expl"` `0x0151FB20`, `cb[1]` = `forcemoveableitem` `0x00B94A80`).
  - **Key finding:** On pass #3, **zero** choreography actors remained stuck at `(0,0,0)` on Client — proving the final `23` `pendingMissing` Host actors at pass #4 were **never spawned** in Client's `CCast` (not stuck at origin). Also confirmed `0xB8023000..01` (`lyr=0x23`, right at the Jump Pad area `(-97.6, 40.0, -23.4)`) and `0x74046000..03` (`lyr=0x46`, ForcePort + `forcemoveableitem`) were moved cleanly on Client.
- **Patch 24g (Pass #5 Final Missing Actors + Host vs Client `lyr=0x23`/`0x46` Flags Diagnostic — Verified):**
  - **Live test result & definitive root-cause proof:**
    1. **ALL 14 remaining `pendingMissing` Host actors at pass #5 are `lyr=0x07` (`0x300070xx`)** — Darth Maul's lightsaber (`0x30007019`, `0x3000701F`), ambient sky ships (`0x30007011..17` at `y=206..212`), and 3 `TechTerminal`s (`0x3000700E..10`, which Client spawns on `lyr=0xA0` as `0x880A0015..17`). **Zero** non-`lyr=0x07` `CCast` choreography actors are missing on Client, and **zero** remain at `(0,0,0)`.
    2. **Host vs Client `BaseActor` state is 100% identical** for both `lyr=0x23` (`0xB8023000..01` at `(-97.6, 40.0..42.1, -23.4)`) and `lyr=0x46` (`TCW_COR_ForcePort_01` `0x74046000..03` at `(-9.9, 30.9..31.9, -99.2..-98.8)`): identical `tid=420`, identical `aFlC=0x00000008`, and identical `(pos, quat)`.
    3. **Why ForcePort is NOT usable and Jump Pads / Tooka Capsule do NOT appear:**
       - `Patch 24e`'s `XFRM` moves `CCast` `BaseActor`s **after** `Meridian::ChoreographyReferenceNode::Serialize` (`0x017E9630`, `vt=0x01DF880C`) has already started the choreography at `(0,0,0)` on Client.
       - Moving `BaseActor` (`BaseActor::SetPosRot` + `FlushTransform(1)`) only updates the `BaseActor`'s visual render matrix — it does **not** move the choreography's own anchor/driver transform, Havok physics/collision bodies, `ForcePull` trigger volumes, VFX emitters, or **non-`CCast` choreography-driven `Prop`/`Model`/`StaticFeature` meshes** (such as the round yellow/red Jump Pad mesh in `TCW_RepulsorPult`, the glowing purple core & trigger in `TCW_COR_ForcePort_01`, and the glass capsule in `TCW_Coruscant_Derbit_Chute`), all of which remain stuck at `(0,0,0)`!
       - **Note on `Derbit_Chute`:** `0x0041001E..20` uses `"MAct"` (`vt=0x01DB7E84`, `vt[0x60]=0x01466400`), while `TCW_RepulsorPult` (`TCW_RepulsorPult_91..99`) starts as a zone-level synced Meridian (`Patch 15a`) whose pad mesh/choreography is not a `CCast` `BaseActor`.

---

## 3. What Currently Works (Verified in Live 2-Window Tests)

- Online Play Set join & zone sync (`TCW_Coruscant` loads all 6 zones cleanly to state 15).
- Full Player 1 & Player 2 character movement, animation, and combat sync.
- Guest Read-Only Save Isolation (Player 2 never overwrites local save files).
- Hybrid TCP/HTTP Campaign Snapshot (`LOCK = 702B`, `STAT = 7092B` applied cleanly) — **both landing pad ships (Republic Gunship + Jedi Starfighter) and crates are visible on Player 2**.
- Host-Authoritative Mission Guard — **Player 1 keeps 100% of its yellow & blue `!` beams and minimap icons when Player 2 joins**.
- **All 24 Mission Giver NPCs** now replicate to Player 2 (`doMap = 51`), and the **yellow Story `!` marker** is visible on Player 2.
- **55 of 56 previously failing `SerializerMgr` groups** now deserialize cleanly (`REPLAYED OK` — only `0x001B0001` remains).
- **0-crash stability** verified with Patch 23l (`BehaviorComponent` UAF guard).

---

## 4. Current Remaining Problems & Next Steps

### 0. Interactive Choreography Props (Active Priority — ForcePort Unusable, Jump Pad & Tooka Capsule Missing)
- **Symptoms (verified after Patch 24e/24g):**
  1. **Force Wall Panels (`TCW_COR_ForcePort_01`):** Outer frame appears at the exact right position and rotation on Player 2, **but is not usable** (no Force-pull interaction / glowing inner core).
  2. **Jump Pads (`TCW_RepulsorPult`):** Green jump arc appears on Player 2, **but the round yellow/red jump pad itself does not appear**.
  3. **Tooka Side-Quest Glass Capsule (`TCW_Coruscant_Derbit_Chute`):** **Does not appear** on Player 2.
- **Proven Root Cause (Patch 24f + 24g):**
  - All `CCast` `BaseActor`s (`tid=420`, `aFlC=0x00000008`) for `lyr=0x23` and `lyr=0x46` exist on Client with identical handles, flags, and `(pos, quat)` as Host; the only 14 `pendingMissing` Host entries at pass #5 are `lyr=0x07` (`0x300070xx` Host-local lightsaber, sky ships, and 3 `TechTerminal`s that Client spawns on `lyr=0xA0`).
  - Therefore, post-hoc `BaseActor::SetPosRot` (`Patch 24e`) is **architecturally insufficient**: because `Meridian::ChoreographyReferenceNode::Serialize` (`0x017E9630`, `vt=0x01DF880C`, `"chOn"`) starts choreographies on Client at `(0,0,0)` (with `[edi+0x60]` anchor count = 0 and `arg3=1` passed to `StartChoreography` `0x017E65C0`), all **choreography-driven non-`CCast` meshes, Havok collision/physics shapes, trigger volumes, `ForcePull` targets, and animation tracks** stay permanently at `(0,0,0)`.
- **Required Fix Direction (for next patch):**
  - Fix placement **at the Choreography / Meridian launcher level** rather than post-hoc per-actor `XFRM`:
    1. Trace where Host obtains the world transform for `ChoreographyReferenceNode` (`0x017E9510` / `0x017E65C0` -> `0x01451BF0` -> `0x01450D90`, `&node->field_30`, or parent locator `key=0xBC011002` / `0xBC01102E`) and apply that transform to the choreography **when Client starts/deserializes it** in `0x017E9630` (or via `Choreography::PlaceAnchor` / `DriverOffset` `0x0144EBE0`).
    2. Separately check `TCW_Coruscant_Derbit_Chute` (`0x0041001E..20`, `"MAct"` `0x01466400`) and `TCW_RepulsorPult_91..99` (zone-level synced Meridian) to ensure their choreography/actor placement or spawn isn't gated by an `IsHost()` check on Client.

### 1. Blue Side-Mission `!` Markers Missing on Player 2 (NPCs Exist, Yellow `!` Works)
- **Symptom:** Player 2 sees all Mission Giver NPCs (including the red-haired side-mission NPC) and sees the **yellow Story `!` marker**, but **none of the blue Side-Mission `!` beams or minimap `!` icons**.
- **Technical Context:**
  - `MISSION_AVAILABLE_MESSAGE` already fires on Player 2 for all side missions (`TCW_COR_Side_AssembleBand`, `TCW_COR_Side_PestControl`, `TCW_COR_Side_ReturnTookas`, `TCW_COR_Side_RogueDroids`).
  - `HostLateJoinTag` (`Patch 20a`) currently only delivers `tag="[-1761818040]:4"` to 11 replicated Mission Givers, and `MissionManager::BroadcastMsg` (`0x11768F0`) on Host sends `10× msgId=0x08` + `8× msgId=0x00` while Host is alone (`GetNumStations() <= 1`, discarded) and `0× msgId=0x0C` (`SyncMissionGiverRemote`).
  - `DOLevel::EvalSpawnSendMissionGiver` (`0x18D2FB4`) is stubbed to `ret 0x0C` (`0x0043FA50`).
- **Next Step:** Trace why Story (`0x1BA3` yellow) activates `MissionGiverData::UpdateEmoticonAndBeacon` (`0x11D2D80`) on Player 2 while Side missions (`0x1BA4`/`0x1B9C..0x1BA6` blue) do not — specifically check whether `msgId=0x00` / `0x08` (mission state/context broadcasts discarded before Player 2 joins) or `MissionRecord` MissionGiver assignment (`MissionRecord+0x160`) is missing for side missions on Client.

### 2. Remaining 1 `SerializerMgr` Group in `TIMEOUT MISMATCH` (Layer 2)
- **`0x001B0001` (`TCW_Coruscant_MASTER`, 51 callbacks, 2614 bytes):** `OnPacketHeader` leaves `BitStream` at `raw=0/4, bits=105, bytes=14, tot=2614`; Loop 1 (`PreDeserializeGroup` `0x294770`) advances it to `raw=4/4, bits=215, bytes=44`, and Loop 3 (`DeserializeGroup` `0x28C0D0`) reads `hostCbs = 0` instead of `51` (`cliCbs = 51`).
- *(Fixed in Patch 24b: `0x00880002` and all 7 `0x00200013..0x0020001A` `BigButton` groups now deserialize `REPLAYED OK`!)*

### 3. NPC Replication Artifacts on Player 2 (Sliding Without Animation & Teleport Loops)
- **Symptoms (reported after Patch 23l live test):**
  1. Some ambient/moving NPCs slide across the ground without playing a walk animation (likely missing/overridden `AnimTree` walk event or `Blockhead` state in Patch 15f/18d).
  2. Some NPCs stand in one spot, abruptly teleport away, reappear back at their original spot, and repeat in a loop (classic authority/position fighting: either local Client AI/choreo/behavior script moving the NPC while Host Net-Z `DeadReckoning` / `SlaveMovementComponent` snaps it back, or Host sending stale/origin coordinates alternating with real ones).

### 4. Kiosk Distance Culling (`swg_missionkiosk` / `swg_skillkiosk`)
- Both kiosks spawn and work up close, and `SetDistFadeStart` / `SetDistFadeEnd` (`0x146A020`) + `BaseActor::FlushTransform` (`0x0189CA90`) are hooked, but kiosks still cull at medium/long distance on Player 2.
- **Next Suspect:** VisRegion / cell visibility culling (`kEnableVisRegionCulling` `0xCCAD30`, `kForceAllCellsVisible` `0x1DAECB9` from `rva_reference.md`) or choreography bounding-sphere culling.
