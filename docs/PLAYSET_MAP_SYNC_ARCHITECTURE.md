# Play Set Multiplayer: Clean Host-to-Client World & Map Synchronization

## Overview

In *Disney Infinity 3.0*, Toy Boxes were designed for online multiplayer, whereas Play Sets were only designed for local co-op (split-screen). Because of this, enabling online networking inside a Play Set naturally causes desynchronization: the joining Client loads its own local view of the world while the Host is already running an active campaign state.

To synchronize a Play Set cleanly, the Host **must** send its world and campaign data to the joining Client—but there is no single "map file" to transfer. A Play Set's state is split across **four distinct layers**, and synchronization only works reliably when each layer is sent at the **exact right moment** in the loading lifecycle.

---

## 1. What Data Must Be Sent? (The 4 State Layers)

### Layer 1: Campaign & Progression State (Global Slot Data)
This is the persistent progression of the Host's Play Set save slot:
- **Locks:** Unlocked doors, barriers, regions, collectibles, and progression flags.
- **Play Set Stats:** Counters, currency/sparks progression, and Play Set-specific stats.
- **Mission Graph:** Completed, active, and available missions (which also drives Mission Giver `!` markers, beacons, and minimap icons).
- **Persistent World Variables:** Saved Meridian/logic graph variables, building lots, and unlocked planets/zones.

> **Why it desyncs:** If the Client loads its own local Play Set save (or starts from a fresh empty slot), its locks, mission states, and world triggers will immediately diverge from the Host's world.

### Layer 2: Zone Save & Placed Object State
This represents the saved state of the active zone (and its global zone state), plus any dynamically placed objects, property overrides, and logic connections/routers in that zone.

### Layer 3: Live Logic Graph & Spawner State
Even if both players start from the same save data, a running Play Set mutates in RAM over time:
- Visibility and collision toggles (e.g., landing platforms, ships, mission props, barriers).
- Spawn groups (which groups are active, despawned, or awaiting triggers).
- Runtime script variables, timers, switches, and moving/animated objects.

### Layer 4: Real-Time Dynamic Entities & Actor Tags
- **Replicated Entities:** Players, NPCs, enemies, vehicles, and projectiles managed by the Host over the real-time network layer (Quazal Net-Z).
- **Actor Tags:** Dynamic tags attached to actors (such as mission-available tags on NPCs). Because local actor handles differ between Host and Client, tags must always be mapped using a **stable network ID** rather than a raw local actor handle.

---

## 2. When to Send the Data (The Loading Lifecycle)

Most Play Set desyncs happen because data arrives **too early** (before the Client's zone/logic graphs exist) or **too late** (after the Client's local scripts, spawners, and distance-shutdown systems have already modified the world).

The cleanest solution is to use the **loading screen as a strict synchronization barrier** and transfer the four layers in phases:

```mermaid
sequenceDiagram
    participant Host as Host (Authoritative, In-Game)
    participant Relay as Server / Relay (Optional TCP/HTTP)
    participant Client as Joining Client (Behind Loading Screen)

    Note over Client: 1. Session Handshake (Before Zone Load)
    Client->>Host: Join Play Set Session
    Host->>Client: Active Play Set ID + Target Zone + Guest Read-Only Mode
    Note over Client: Block local Play Set save load & disk writes

    Note over Host,Client: 2. Campaign & Zone Snapshot (During Zone Sync)
    Host->>Host: Pull current campaign + zone state into RAM (no disk write)
    Host->>Relay: Upload compressed World Snapshot (Locks, Stats, Missions, Zone Data)
    Relay->>Client: Reliable TCP download of World Snapshot
    Client->>Client: Apply Snapshot into RAM before local logic graphs initialize

    Note over Host,Client: 3. Live Graph & Entity Barrier (Finalizing Zone)
    Host->>Client: Live Logic/Spawner State Snapshot (Visibility, Switches, Vars)
    Host->>Client: Initial Replicated Entities (NPCs, Enemies, Vehicles)
    Host->>Client: Network-mapped Actor Tags (via stable Network IDs)
    Client->>Client: Flush transforms & bounds, resolve pending tags

    Note over Host,Client: 4. Enter Play (In-Game)
    Client->>Client: Dismiss Loading Screen & Spawn P2 Avatar near Host
    Host<<->>Client: Real-Time Deltas Only (Movement, Combat, Mission Events, Cutscenes)
```

### Phase Breakdown

1. **Phase 1 — Pre-Load Handshake (Before Loading the Zone)**
   - The Host tells the Client which Play Set and exact zone/sub-zones to load.
   - The Client enters **Guest Read-Only Save Mode** so it never loads its own solo Play Set progress and never writes the Host's progress over its own local save files.
   - Global campaign state (Locks, Play Set Stats, Mission Graph) is applied first so the Client evaluates zone initialization with the same progression flags as the Host.

2. **Phase 2 — Zone Save Snapshot (While the Zone Is Initializing)**
   - The Client waits until the Host is fully in-game (all Host spawners and initial buildouts finished).
   - The Host captures an in-memory snapshot of the current zone's save state (without touching the Host's disk save) and sends it to the Client.
   - The Client injects this snapshot into memory **before** its local zone logic graphs and scripts finish initializing.

3. **Phase 3 — Live Graph & Entity Reconciliation (Finalizing, Still Behind Loading Screen)**
   - Synchronize the live state of all active logic/spawner groups (visibility toggles, moving platforms, runtime variables).
   - Ensure initial replicated entities (Mission Givers, enemies, vehicles) are spawned and indexed by their stable network IDs.
   - Apply all network-mapped actor tags (including stationary NPCs that don't send movement updates) and flush spatial/render bounds for moved actors so they don't get culled or faded out.
   - Keep distance-shutdown and local cleanup scripts paused on the Client until this barrier is complete and the Client's avatar is spawned.

4. **Phase 4 — In-Game (Real-Time Deltas Only)**
   - Once the loading screen drops, **never** resend full world snapshots during normal play.
   - Only broadcast incremental events: entity movement/combat (UDP), lock changes, mission state transitions, cutscenes/dialogues, and zone/planet transitions (which cleanly trigger Phases 2–3 again for the new zone).

---

## 3. How to Implement It Cleanly

### Choose the Right Transport: Hybrid (TCP/HTTP Snapshot + UDP Real-Time)
A full Play Set snapshot (campaign locks + mission graph + zone save data) can easily reach tens or hundreds of kilobytes. Pushing large blobs over a real-time UDP game protocol often causes packet loss, head-of-line blocking, or 20-second serialization timeouts.

A clean hybrid approach separates the two workloads:
- **Reliable Out-of-Band Channel (HTTP/TCP) for Initial Snapshots:**
  - When a Client joins (or transitions to a new planet/zone), the Host serializes the snapshot in memory, compresses it (e.g., `zlib` or `zstd`), and posts it to the session room on the server/relay with a version/generation ID.
  - The Client downloads it reliably over TCP while still on the loading screen, verifies its integrity, and feeds the raw buffers into the game's in-memory deserializers.
- **Real-Time Game Channel (UDP / Net-Z) for Live Play:**
  - Used exclusively for low-latency gameplay: player/NPC transforms, combat, physics, live logic-node deltas, and mission/cutscene triggers.

*(If staying 100% peer-to-peer without a relay server, the snapshot must still use a reliable, chunked, acknowledged buffer transfer with explicit sequence numbers and completion ACKs before the Client exits the loading screen.)*

### Architectural Rules to Prevent Desyncs & Save Corruption

1. **Strict Guest Save Isolation (Read-Only on Disk)**
   - A joining Client must treat the Host's campaign data as **ephemeral RAM-only state**.
   - Block all Play Set save-to-disk operations on the Client for the duration of the online session, and restore the Client's own local save context when disconnecting.

2. **Single Source of Truth (Host-Authoritative)**
   - The Host owns all enemy spawns, mission state transitions, objective completions, visibility toggles, and collectible states.
   - The Client should suppress local duplicate spawns and local progression triggers, acting strictly on replicated state and events from the Host.

3. **Stable Network Identifiers (Never Raw Local Handles)**
   - Local actor/entity handles are allocated independently on each machine and will not match.
   - Always reference entities across the network by their replicated **network object ID**, and reference logic/spawner groups by deterministic **(zone/portion ID + group ID)** pairs.

4. **Atomic Barrier Before Gameplay Scripts Run**
   - Do not let local actor scripts, distance-culling/shutdown timers, or trigger volumes run on the Client while the world is half-loaded.
   - Gate gameplay activation on a clear readiness checklist: `CampaignSynced && ZoneSnapshotApplied && LiveGraphsDeserialized && AvatarReady`.

5. **Late-Join & Zone Transitions Use the Exact Same Pipeline**
   - By making the snapshot transfer a reusable **Zone Sync Pipeline** (Phases 2–3), both **mid-campaign late-joining** and **planet/sub-zone transitions** work with the exact same code path: whenever the Host enters a new zone, the Client loads the zone, fetches the fresh snapshot for that zone behind the loading screen, and resumes real-time deltas.
