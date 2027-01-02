# Game Integration — Bridging into `DisneyInfinity3.exe`

This document details how **Base Revival** interacts with **Disney Infinity 3.0: Gold Edition (`DisneyInfinity3.exe`, 32-bit x86)** at runtime, leveraging the reverse-engineering work already proven in `mod_online/proxy_dll/dllmain.cpp`.

---

## 1. Existing Engine Primitives Already Discovered in `mod_online`

A major advantage of building Base Revival alongside `Infinity: Online Revival` is that `mod_online/proxy_dll/dllmain.cpp` **already dynamically resolves** (via ASLR-safe AOB and string XREF scanning — zero hardcoded RVAs) the core `VirtualReader` internals:

| Symbol / Hook | Already in `dllmain.cpp`? | Role in Base Revival |
| :--- | :---: | :--- |
| `g_ppVirtualReader` | Yes | Global pointer to the live `VirtualReader` singleton instance. |
| `VirtualReaderPC::PlaceCharacter(slot, sku, force)` | Yes | Places/spawns a character figure on Virtual ToyPad slot `0` (P1) or `1` (P2). |
| `VirtualReaderPC::OnWorldEnter()` | Yes | Native world-entry handler for initializing the starter/active figure. |
| `VirtualReader::LockReader` / `UnlockReader` | Yes | Tracks when the engine has locked reader changes (loading screens, cutscenes, transitions). |
| `Hook_AvatarSpawnFigure` | Yes | Observes figure spawn completion (useful for triggering LED confirmation effects). |
| `OpenVirtualReaderLoadout` | Yes | Programmatically opens/closes `VirtualReaderPC_Loadout` if needed. |

### Additional Engine Symbols Available in `DisneyInfinity3.exe`

Static string inspection of `DisneyInfinity3.exe` confirms the presence of the remaining `VirtualReaderPC` and `Players_*` functions needed for complete base support:

- **Characters:**
  - `VirtualReaderPC_SetCurrentCharacter`
  - `VirtualReaderPC_GetCurrentCharacter`
  - `VirtualReaderPC_ValidateCurrentCharacter`
  - `VirtualReader_GetCurrentAvatarSku`
  - `Players_ChangeAvatar` / `Players_ForceAvatar`
- **Power Discs (Hex & Round):**
  - `VirtualReaderPC_SetCurrentHexCoin` / `VirtualReaderPC_RemoveHexCoin` / `VirtualReaderPC_GetCurrentHexCoins`
  - `VirtualReaderPC_SetCurrentRoundCoin` / `VirtualReaderPC_RemoveRoundCoin` / `VirtualReaderPC_GetCurrentRoundCoins`
  - `Players_SetHexCoins` / `Players_GetHexCoin`
  - `Players_SetRoundCoins` / `Players_GetRoundCoin`
- **Applying & Querying Loadout:**
  - `VirtualReaderPC_ActivateChanges`
  - `VirtualReaderPC_PlaysetCheckInGame`
  - `VirtualReaderPC_IsItemLocked` / `VirtualReaderPC_IsItemAvatar` / `VirtualReaderPC_IsItemHexCoin` / `VirtualReaderPC_IsItemPlayset`

All additional functions will be resolved using the **same dynamic string-XREF / AOB scanning discipline** used across `mod_online/proxy_dll/dllmain.cpp` — never hardcoded offsets.

---

## 2. Mapping Physical Pads to In-Game Actions

### 2.1 Player 1 Pad (Pad `0x02`, Left Circle)
- **Figure Placed:**
  1. Verify world is loaded (`loadSt == 3`) and `VirtualReader` is not locked by a cutscene or transition.
  2. Validate compatibility (e.g., if inside a Play Set, check whether the figure is allowed in that Play Set; if not, flash Pad 2 LED red/orange and show/log a compatibility notice).
  3. Invoke `VirtualReaderPC::PlaceCharacter(slot=0, sku, ...)` (or set character + `VirtualReaderPC_ActivateChanges`) using **only the resolved SKU/ID**. The game loads the character with the **PC save profile's own level, XP, and skill tree** — no progression data is ever imported from or written back to the physical figure.
  4. Fade Pad 2 LED to the character's theme RGB color.
- **Figure Removed:**
  - Configurable behavior (in `base_revival` settings):
    - **`Authentic` mode:** Despawns/pauses or prompts "Place a figure on the Base" (like console versions).
    - **`Seamless` mode (Default for PC):** Keeps the current character active until another figure is placed (prevents accidental disconnects/despawns if the desk gets bumped).
- **Round Power Disc Placed / Removed (under P1):**
  - Calls `VirtualReaderPC_SetCurrentRoundCoin` / `VirtualReaderPC_RemoveRoundCoin` + `VirtualReaderPC_ActivateChanges` for slot 0 (up to 2 stacked discs).

### 2.2 Player 2 Pad (Pad `0x03`, Right Circle)
- **Local Co-op (Single Instance):**
  - Maps to `slot = 1` (Player 2) when a second controller is active in local co-op.
- **Solo 2-Window Test Mode (`Infinity: Online Revival`):**
  - Optional routing mode: Pad 2 → Window 1 (Host), Pad 3 → Window 2 (Player 2), allowing a single physical base to control both instances during testing!
- **Single-Player Fallback (Optional):**
  - If no Player 2 is active, Pad 3 can optionally be ignored (LED dimmed) or used as a quick-swap pad.

### 2.3 Hex Pad (Pad `0x01`, Back Hexagon)
- **Hex Power Disc Placed / Removed:**
  - Calls `VirtualReaderPC_SetCurrentHexCoin` / `VirtualReaderPC_RemoveHexCoin` + `VirtualReaderPC_ActivateChanges` (up to 3 stacked discs).
  - *Note:* In Play Sets where Hex Power Discs are restricted, ignore placement gracefully and flash Pad 1 amber.
- **Play Set Piece / Toy Box Game Disc Placed:**
  - **At Main Menu / Toy Box Hub:** Triggers the Play Set entry prompt or launches the associated Play Set world (via `VirtualReaderPC_PlaysetCheckInGame` / level launch flow).
  - **Already Inside a Different World:** Displays a confirmation prompt (or requires holding/tapping a hotkey) so accidentally brushing a Play Set piece onto the pad doesn't abort an active session.

---

## 3. State Machine & Safety Guards

Physical NFC readers can emit events at any moment — including during splash screens, loading bars, cutscenes, or network joins. The Game Bridge enforces a strict state guard:

```mermaid
stateDiagram-v2
    [*] --> Idle: Game Starting
    Idle --> Buffering: World Loading / VirtualReader Locked
    Buffering --> Ready: World Active & Reader Unlocked
    Ready --> Buffering: Loading Screen / Cutscene / LockReader()
    Ready --> ApplyingEvent: Pop Debounced ToyEvent
    ApplyingEvent --> Ready: VirtualReaderPC Call Complete + LED Updated
    Buffering --> Buffering: Queue Latest Physical State (Coalesce)
```

### Key Safeguards
1. **Event Coalescing:** If the user swaps 3 figures during a loading screen, the bridge does **not** replay all 3 spawns when loading finishes — it only applies the **current physical state** sitting on the base once `Ready` is reached.
2. **Debounce Window (150–250 ms):** Prevents flickering when a figure is tilted or stacked onto a Round Power Disc.
3. **Reader Lock Respect:** Always checks `VirtualReader`'s lock counter before mutating slots (the same lock state already tracked by Patch 13k in `dllmain.cpp`).
4. **Menu Interop:** If the user opens the digital `VirtualReaderPC_Loadout` menu manually, manual digital selections still work; the next physical placement on the base simply takes precedence again.

---

## 4. Compatibility with `Infinity: Online Revival` (Multiplayer)

Because `Base Revival` goes through the game's own `VirtualReaderPC` pipeline (rather than raw memory teleport/model-swap hacks):
- Character swaps triggered by the physical base automatically fire the game's native Quazal Net-Z replication path, so **remote players see your new character spawn in real time**.
- In **Play Set Online Multiplayer**, Base Revival respects `mod_online`'s Play Set `VirtualReader` synchronization patches (e.g., Patch 13k/13s/13t) and never fights `OnWorldEnter()` during session join.
- Both Host and Client can independently use physical bases (or mix physical base + digital `VirtualReaderPC` menu in the same session).
