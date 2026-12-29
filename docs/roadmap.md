# Infinity: Online Revival — Implementation Roadmap

Persistent list of upcoming features planned for the project.

---

## 🎯 1. Online Multiplayer in Play Sets *(Primary Goal!)*
- **Status:** `[~] In development (Phases 1 & 2 completed → Phase 3 active)`
- **Goal:** Enable playing Play Sets (*Star Wars: Twilight of the Republic*, *Rise Against the Empire*, *The Force Awakens*, *Inside Out*, *Finding Dory*, *Marvel Battlegrounds*) in **online multiplayer across 2 separate PCs** (each player on their own full screen).

### Phase 1 — Proof of Concept (Quazal Net-Z in Play Sets)
- **Status:** `[x] Completed and verified in Solo Test Mode`
- **Recommended effort:** `Medium` *(escalate to `High` only if an unexpected block/crash arises)*
- **What it does:** Bypasses the `WorldIsPlayset` and `NetworkMultiplayerAllowed` network locks in memory (without modifying on-disk game files) so the game opens the Quazal Net-Z UDP port inside a Play Set and allows a 2nd player to connect via NATNeg/Relay (just like in Toy Boxes).
- **Test milestone:** See both players together inside the same Play Set (e.g. *Twilight of the Republic* or *Inside Out*) across 2 separate windows/PCs, and observe what the Avalanche/Quazal engine already replicates natively vs. what needs additional synchronization.

### Phase 2 — Entity & Combat Synchronization (Host-Authoritative)
- **Status:** `[x] Completed and verified in Solo Test Mode (movement, attacks, NPCs, and droid combat synced across both screens!)`
- **Recommended effort:** `High` *(analysis/reverse engineering)* → `Medium` *(implementation/build/testing)*
- **What it does:** Prevents enemies, bosses, destructible objects, and spawners from being spawned in duplicate (one independent set on Host and another on Client), making Host authoritative for spawns, position/AI, HP, damage, and deaths.
- **Test milestone:** Both players fighting the same enemies and bosses in sync, seeing the same damage and deaths.

### Phase 3 — Mission & Progress Synchronization (`MissionManager`)
- **Status:** `[~] In development (analyzing native mission sync channels)`
- **Recommended effort:** `High` *(analysis/architecture)* → `Medium` *(implementation/testing)*
- **What it does:** Intercepts `MissionManager` events and story/objective triggers to synchronize accepted missions, completed objectives, unlocked doors/barriers, and rewards between Host and Client without corrupting either player's save.
- **Test milestone:** Accept and complete a story mission together with objectives and doors updating on both PCs.

### Phase 4 — Cutscenes & Dialogues
- **Status:** `[ ] Pending`
- **Recommended effort:** `Medium`
- **What it does:** Coordinates `CameraCutscene` and `CutsceneEnded` events (and NPC dialogues) using the existing synchronization channel, preventing softlocks on Client (stuck camera or loss of control when Host triggers a cutscene).
- **Test milestone:** Trigger and complete a story cutscene without softlocking either player.

### Phase 5 — Planet / Sub-Zone Transitions (`ZoneEvents`)
- **Status:** `[ ] Pending`
- **Recommended effort:** `High` *(Net-Z session analysis during loading)* → `Medium` *(implementation/testing)*
- **What it does:** Synchronizes `ZoneEvents` (`LoadZone` / `UnloadZone`) and keeps the Quazal Net-Z / Relay session alive across loading screens so that when Host changes areas or travels to another planet, Client follows the transition automatically.
- **Test milestone:** Travel between two zones or planets with both players arriving together at the destination without disconnecting.

### Phase 6 — Late-Join (Joining Mid-Campaign)
- **Status:** `[ ] Pending`
- **Recommended effort:** `Medium`
- **What it does:** When a friend joins a Play Set where Host has already progressed through the story, sends an initial campaign state snapshot (current zone, active/completed missions, and campaign locks) so Client spawns fully synchronized.
- **Test milestone:** Host is partway through a Play Set and Player 2 joins the session directly in the right map with mission progress synced.

---

## 🧸 2. Unlock All Toys in Toy Box (No Sparks Needed)
- **Status:** `[x] Completed and released (v0.1.2)`
- **Goal:** Toggleable launcher option (under *Options & Proxy*) to unlock all Toy Box toys, pieces, vehicles, skies, and themes without needing to buy them with Sparks.
- **Implementation notes:**
  - Read-only hooks (`InventoryItem::GetState` via `"GetItemState"` XREF and `Lock::GetState` via `"Lock_IsLocked"` XREF) in `bink2w32.dll` (zero hardcoded RVAs, 100% in-memory).
  - **Never writes to or modifies the player's save** (disabling the option restores the original save state; Play Set story locks also remain protected).
  - Controlled by the **Unlock All Toys in Toy Box (no Sparks needed — reversible, does not alter your save)** setting in *Options & Proxy* (off by default).

---

## 📝 Future Ideas
*(Add new ideas here whenever you like — this list will be kept up to date.)*
