# Play Set Sync — Possible Causes & Proposed Solutions (Hypotheses)

**Status:** Unverified hypotheses derived from logs (Patches 24f/24g) and reverse engineering. No code was changed for this document.
**Scenario:** Player 1 (Host, Darth Maul, level 20) + Player 2 (Client, Anakin, level 0 guest save) in `TCW_Coruscant`.

---

## 1. Interactive Props (ForcePort, Jump Pad, Tooka Capsule)

### Hypothesis A (most likely for ForcePort): Player 2 lacks the Force ability
- Player 2's HUD shows level 0 and 69 coins; Player 1 is level 20.
- Force Wall Panels only react if the character has *Force Pull* unlocked in the skill tree. The Client runs with the guest read-only save (Patch 22a), so Anakin may not have that skill.
- This would explain why the frame appears correctly (right position and rotation) but is not usable.
- **How to confirm:** test with a high-level Client save that has the Force skill unlocked (no code needed).
- **Solution:** also apply the Host's skills/`STAT` to the Client avatar, or force-unlock the ability on the guest. `LOCK`/`STAT` from the snapshot is already applied, but verify it includes the avatar skill tree and not only campaign data.

### Hypothesis B (Jump Pad & Tooka Capsule): visibility is driven by mission state, not position
- On the Client the green jump arc appears but the pad disc does not. This looks like a `Meridian::ColVisToggleNode` toggling mesh/collision based on a graph variable (`DataVariableNode`).
- The Tooka capsule belongs to the side quest `TCW_COR_Side_ReturnTookas`. The Client runs the mission graph locally (`Native start synced Meridian`) but without the Host's state.
- Layer 1 (MissionManager) is still partially unsynced: `msgId=0x08`/`0x00` discarded with a single station, `msgId=0x0C` (`SyncMissionGiverRemote`) at 0, and `ClientMissionSync` (`0x0043FA50`) stubbed with `ret 0x0C`.
- This is likely the same root cause as the missing blue markers (Section 2).
- **How to confirm:** on the Host, log the `DataVariableNode` / `ColVisToggle` values of those choreographies (`TCW_RepulsorPult_9x`, `Derbit_Chute_3x`) and compare with the Client.
- **Solution:** after the Client loads, the Host re-sends the state (`SendHostMissionSyncToLateJoiner` is already called, Patch 23a). The Client must consume it instead of having the handler stubbed. Simpler alternative: on the Client, force the impulse/variable the Host uses to reveal these props.

### Hypothesis C: `XFRM` keyed by `ActorHandle` is fragile
- Layer IDs differ between Host and Client (e.g. `0x14056002` on Host vs `0xC8059001` on Client), so choreography handles only match by luck.
- **Solution:** key `XFRM` by (choreography name, node index), e.g. `TCW_RepulsorPult_95`, instead of `ActorHandle`.

### Hypothesis D: the Client rebuilds the transform incorrectly in deserialize (`0x017E9630`)
- The read branch already calls `PlaceAnchor` (`0x0144E9C0`, at `0x017E9C37`). It reads 6 floats per anchor from the bitstream, and the anchor count comes from `[edi+0x60]`.
- If `[edi+0x60]` is 0 on the Client (anchor list empty because the node was not yet created by `0x017E8680`), the loop never runs and the choreography stays at `(0,0,0)`.
- **How to confirm:** log `[edi+0x60]`, `[edi+0x6C]`, and the call to `0x017E8680` on both Client and Host.
- **Solution:** ensure node/anchor-list creation (`0x017E8680`) runs before deserialize, e.g. via a pre-deserialize hook.

---

## 2. Blue Side-Mission `!` Markers
- Yellow works and blue does not, which points to per-player `MissionRecord` state rather than tags.
- Blue tags (`0x1BA4`, `0x1B9C..0x1BA6`) are applied by `MissionGiverData::UpdateEmoticonAndBeacon` (`0x11D2D80`), which only fires when the `MissionRecord` is "available" **for that player**.
- With a guest save, the local state may be "unavailable" (level 0, unmet prerequisites).
- **Solution:** force side-mission `MissionRecord`s to "available" on the Client (copying Host state via the `MISS` snapshot), or call `UpdateEmoticonAndBeacon` after the state is applied.

---

## 3. NPCs Sliding / Teleporting
- **Sliding:** `[PLAYSET-P3-BH]` logs show `START_IDLE` at speed ≈ 0.03. Animation is chosen by a speed heuristic, while Net-Z dead-reckoning moves the actor without going through the behavior.
  - **Solution:** trigger `Start_Walk` from per-frame position delta (with hysteresis) instead of only on state changes.
- **Teleport loop:** `INSYNC` flips `ret=0/1` and shows `en=0->1!`, typical of threshold snapping (`min=0.15 sq=6.25`). Local Client behavior may also be fighting Net-Z.
  - **Solution:** raise the snap threshold, or disable the movement `BehaviorComponent` on replicated NPCs on the Client.

---

## 4. Kiosk Distance Culling
- Shutdown and alpha-fade are already disabled, so the remaining suspect is cell/VisRegion culling. `P2-CELL` logs show `av=0` for most zones.
- **Solution:** force `kForceAllCellsVisible` on the Client only, or re-register the actor in the spatial tree (`remove + add`) after it leaves `(0,0,0)`, instead of only calling `FlushTransform`.

---

## Suggested Cheap Test Order
1. Hypothesis A: test with a high-level Client save (zero code).
2. Log `ColVisToggle` / `DataVariable` state on missing props, Host vs Client (Hypothesis B).
3. Log `[edi+0x60]` and the `0x017E8680` call in deserialize (Hypothesis D).

## Disclaimer by the Author (not AI)
1. When a player joins the host's session, the Play Set becomes an exact replica of the host's world, featuring the same map, NPCs, objects, interactive props, and mission markers.
2. Progress is always tied to the host: missions, side quests, and objectives are completed and updated solely within the host's save file. 
3. Other players participate and view everything in real time, but their own save files are never altered or overwritten. 
4. The only changes that occur for other players relate to factors such as the number of Sparks collected, their level, and so on.
