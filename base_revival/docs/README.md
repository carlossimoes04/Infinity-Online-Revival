# Infinity: Base Revival — Documentation

**Base Revival** is a sub-project under `mod_online` designed to restore full, native-feeling **physical Disney Infinity Base** (Toys-to-Life portal) support to **Disney Infinity 3.0: Gold Edition (PC)** — without relying on third-party mod loaders (such as CrabeLoader) and with first-class compatibility with **Infinity: Online Revival**.

> **Status:** Planning & Documentation Phase (no implementation code yet).  
> **Primary Reference Hardware:** PlayStation 4 Disney Infinity Base (Universal USB HID).  
> **Target Hardware Scope:** All official Disney Infinity Bases (PS3, PS4, Wii, Wii U, Xbox 360, Xbox One) plus a Virtual/Mock Base transport for automated testing.

---

## Project Objectives

1. **Universal Physical Base Support on PC**
   - Support the Universal USB HID base (**PS3 / PS4 / Wii / Wii U**) out of the box with zero custom driver installation on Windows.
   - Support **Xbox 360** and **Xbox One** bases through pluggable USB transport backends (handling their distinct USB framing, security/initialization handshakes, and WinUSB/libusb driver paths).
2. **Full Toys-to-Life Gameplay Parity**
   - **Player 1 & Player 2 Pads:** Instant character spawning, swapping, and removal; Round Power Disc stacking beneath figures.
   - **Hex Pad:** Play Set pieces, Toy Box Game Discs, and Hex Power Discs (sky domes, textures, vehicles, packs, event toys).
   - **Dynamic LED Feedback:** Real-time RGB pad lighting synchronized with placement events, character colors, damage/low-health cues, and connection status.
3. **Zero Third-Party Loader Dependency & Vanilla Safety**
   - No hardcoded memory RVAs (100% dynamic ASLR-safe AOB and string XREF scanning).
   - Zero permanent modifications to vanilla game files on disk.
   - Designed to run either **integrated into `Infinity: Online Revival`** (`bink2w32.dll` + `ior-app`) or as a **clean standalone module** without hook conflicts.
4. **Multiplayer Compatibility**
   - Physical figure and disc changes seamlessly propagate over `Infinity: Online Revival`'s online sessions (Toy Box and Play Sets) without breaking session state or `VirtualReader` locks.
5. **ID-Only Reading & 100% Physical Toy Preservation (Strict Read-Only)**
   - Placing a figure on the base reads **only its toy ID (Model ID / SKU)** to spawn it in-game.
   - All character progression (**level, XP, skill tree, unlocks, etc.**) comes strictly from the **PC game's own save profile**, never from the data stored inside the physical figure's NFC chip.
   - **Zero writes are ever performed on physical NFC tags** — figures, Play Sets, and Power Discs remain 100% untouched so they continue working seamlessly on all console platforms (PS3, PS4, Wii, Wii U, Xbox 360, Xbox One).

---

## Non-Goals (Initial Scope)

- Re-enabling Disney's discontinued retail microtransaction/DLC entitlement checks (Gold Edition already unlocks all content locally).
- Modifying or cracking proprietary console firmware on Xbox bases; where Windows requires a user-space driver (e.g., WinUSB via Zadig), the project will document and automate detection cleanly rather than shipping unsigned kernel drivers.
- Supporting Disney Infinity 1.0 or 2.0 PC binaries in v1 (though the hardware/protocol layer will remain completely game-agnostic so future support is trivial).

---

## External Reference & Ecosystem Context

- **Primary Technical Reference:** [LucasLhomme/DisneyInfinityPortal](https://github.com/LucasLhomme/DisneyInfinityPortal) — reference implementation for physical Disney Infinity Base communication and PC game integration (adapted here to remove any third-party loader dependency such as CrabeLoader and support all base hardware families).
- **Parent Ecosystem:** **Base Revival** is directly tied to **Infinity: Online Revival** (`mod_online`), sharing its dynamic AOB/XREF `VirtualReader` hooks, `bink2w32.dll` proxy architecture, launcher (`ior-app`), and online multiplayer compatibility (Toy Box & Play Sets).

---

## Documentation Index

| Document | Description |
| :--- | :--- |
| [ARCHITECTURE.md](./ARCHITECTURE.md) | High-level system design, layered architecture, deployment modes (integrated vs. standalone), threading model, and state management. |
| [HARDWARE_AND_USB_PROTOCOL.md](./HARDWARE_AND_USB_PROTOCOL.md) | USB VID/PID matrix, Universal HID vs. Xbox 360 vs. Xbox One transport backends, 32-byte packet framing, command reference, and LED control. |
| [NFC_AND_SKU_MAPPING.md](./NFC_AND_SKU_MAPPING.md) | NFC tag structure, UID-based AES-128 decryption, Model ID extraction, and mapping physical toys to `DisneyInfinity3.exe` internal SKUs (`assets/gamedb`). |
| [GAME_INTEGRATION.md](./GAME_INTEGRATION.md) | Bridging physical base events into `DisneyInfinity3.exe` via `VirtualReader` / `VirtualReaderPC` and `Players_*`, reusing dynamic hooks from `mod_online/proxy_dll/dllmain.cpp`. |
| [UI_AND_VISUAL_DESIGN.md](./UI_AND_VISUAL_DESIGN.md) | Visual design of the `Infinity Base` tab inside `ior-app`'s `ONLINE MENU`, real-time 3-pad LED visualizer, and local `.mtb` toy artwork loading pipeline. |
| [ROADMAP.md](./ROADMAP.md) | Phased development plan, milestones, hardware verification checklist, and open technical questions. |
| [PHASE_LOG.md](./PHASE_LOG.md) | Detailed log of each completed phase: what was implemented, problems encountered, tests run, and conclusions. |
