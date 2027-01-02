# Development Roadmap — Infinity: Base Revival

This roadmap breaks **Base Revival** into incremental, verifiable phases. Development starts with the **PS4 Universal USB HID base** (available hardware) and a **Mock Base**, then expands to **Xbox 360** and **Xbox One** transports once the core pipeline is rock-solid.

---

## Phase 0 — Hardware Capture, Protocol Verification & Test Harness *(Completed)*
**Goal:** Lock down exact byte-level behavior on real hardware before touching `DisneyInfinity3.exe`.

- [x] Verify PS4 Base (`0x0E6F:0x0129`) enumeration on Windows via USB HID without any custom drivers.
- [x] Build a minimal diagnostic/capture CLI (`base_diag`) covering:
  - `0x80` Activate
  - `0x90` / `0x92` / `0x93` LED control on all 3 pads
  - `0xAB` Tag Placed / Removed interrupts
  - `0xA1` Get Presence
  - `0xB4` Get UID + `0xA2` Read Block 1
- [x] Verify AES-128 key derivation (SHA-1 seed + byte-swap) against real physical figures & Play Set pieces (`1000203` Ahsoka Tano, `1000200` Anakin Skywalker, `2000202` Twilight of the Republic Play Set).
- [x] Design the `BaseTransport` interface and **Mock Base** simulator so all upper layers can be tested without hardware.

**Exit Criteria:** A standalone CLI diagnostic tool can detect the PS4 base, cycle LEDs, and print decrypted Model IDs for every placed/removed physical toy with 100% accuracy.

---

## Phase 1 — Universal USB HID Transport & Protocol Core *(Completed)*
**Goal:** Production-grade USB transport + protocol state machine for PS3 / PS4 / Wii / Wii U bases.

- [x] Implement `HidTransport` (`0x0E6F:0x0129`) with hot-plug detection and automatic reconnect (`BaseService::start_universal_hid`).
- [x] Implement 32-byte packet framer, sequence counter, checksum validation, and command/response correlation (`BaseClient`).
- [x] Implement Pad State Tracker (`PadStateTracker`) with 200 ms configurable debouncing and stacked-tag tracking (Figure + up to 2 Round Discs; up to 3 Hex Discs).
- [x] Enforce strict read-only NFC policy (`0xA3` Write Block disabled; ID-only Block 1 reads).

**Exit Criteria:** Plugging/unplugging the PS4 base mid-run recovers cleanly; stacking and rapidly swapping figures/discs produces accurate, debounced `ToyEvent` streams.

---

## Phase 2 — Complete SKU Registry & GameDB Mapping *(Completed)*
**Goal:** Map every physical Disney Infinity 1.0 / 2.0 / 3.0 toy to its exact `DisneyInfinity3.exe` internal SKU.

- [x] Extract authoritative SKU list from `Disney Infinity 3.0` (`assets/presentation/virtualreaderpc_data.lua`) via `tools/extract_sku_db.py`.
- [x] Populate `data/sku_database.json` (322 toys) covering:
  - 136 Avatars (1.0, 2.0, 3.0, Crystal, Light FX & modded figures).
  - 4 Play Set pieces & 2 Toy Box Game Discs.
  - 58 Round Power Discs & 122 Hex Power Discs.
  - Default RGB LED theme color & local UI icon key per toy/franchise.
- [x] Implement `SkuRegistry` (`src/registry.rs`) with external JSON override support and graceful handling for modded/custom, wrong-pad, and PC-excluded figures (clear log + amber/red LED feedback).

**Exit Criteria:** Every physical toy placed on the PS4 base resolves to a verified internal game SKU and category.

---

## Phase 3 — `DisneyInfinity3.exe` Game Bridge *(Completed)*
**Goal:** Real-time physical toy spawning and Power Disc equipping inside `Disney Infinity 3.0: Gold Edition`.

- [x] Implement Named Pipe IPC bridge (`src/ipc.rs`, `src/bin/base_bridge.rs`, `run_bridge.bat`) and embed directly inside `ior-app` (`Infinity Online Revival.exe`, zero separate terminal window).
- [x] Implement modular C++ Game Bridge (`mod_online/proxy_dll/base_revival_bridge.h`) wired into `dllmain.cpp` with zero hardcoded RVAs (dynamically resolving `VirtualReaderPC::PlaceCharacter`, `VirtualToyPad**`, `VirtualToyPad::PlaceFigure`, and `VirtualToyPad::RemoveFigure`).
- [x] Support Player 1 & Player 2 physical figure placement, swapping, and authentic hologram/ghost removal (strictly ID-only so PC save progression is used).
- [x] Support Round Power Discs (Pad 2/3), Hex Power Discs (Pad 1), and Play Set / Toy Box Game pieces (Pad 1) via `VirtualToyPad::PlaceFigure` / `RemoveFigure`.
- [x] Real-time flushed diagnostics log (`base_revival_game.log`) and live LED confirmation feedback.

**Exit Criteria:** Playing `Disney Infinity 3.0` on PC with the PS4 base works end-to-end (characters, Power Discs, Play Sets, LEDs, and online multiplayer) with zero crashes and zero disk edits.

---

## Phase 4 — Xbox 360 & Xbox One Base Transports *(Completed — Hardware Verification Pending Owner Hardware)*
**Goal:** Extend hardware support from Universal HID to **all** official Disney Infinity Bases.

- [x] **Shared Dynamic WinUSB Helper (`src/transport/winusb_win.rs`):** Runtime-loaded `winusb.dll` wrapper (zero WDK dependency) with automatic IN/OUT endpoint discovery and PnP driver diagnostics (`diagnose_xbox_bases()`) to detect Xbox bases needing Zadig/WinUSB binding.
- [x] **Xbox 360 Base (`src/transport/xbox360.rs`):** Implemented `Xbox360Transport` behind `BaseTransport` with 34-byte XUSB framing (`[0x0B, 0x20]` + 32-byte payload) and unit tests (`test_xusb_wrap_and_unwrap`).
- [x] **Xbox One / Series Base (`src/transport/xbox_one.rs`):** Implemented `XboxOneTransport` behind `BaseTransport` with Microsoft GIP Power-On handshake (`0x05`) and 36-byte GIP vendor data framing (`0x20`) + unit tests (`test_gip_power_on_and_framing`).
- [x] **Unified Auto-Detect (`open_any_connected_base()` / `BaseService::start_auto_detect()`):** Wired into `base_diag`, `base_bridge`, and `ior-app` so all three hardware families (PS3/PS4/Wii/Wii U HID, Xbox 360, Xbox One) are detected automatically.
- [ ] *(Community/Owner Hardware Check)* Capture live USBPcap traces on physical Xbox 360 (`INF-8032385`) and Xbox One (`INF-8037059`) bases if any revision requires an additional VID/PID or framing tweak.

**Exit Criteria:** PS3/PS4/Wii/Wii U, Xbox 360, and Xbox One bases all work identically through the shared `IBaseTransport` abstraction.

---

## Phase 5 — Polish, LED Choreography & Launcher UI *(Completed)*
**Goal:** Authentic Toys-to-Life polish and effortless UX fully integrated inside `Infinity Online Revival.exe` (`ior-app`).

- [x] Dynamic LED feedback:
  - Per-pad theme RGB color on placement, amber warning on wrong pad / missing PC asset, red on unknown Model ID, subtle Disney Infinity blue idle glow, plus brightness slider and enable/disable toggle.
- [x] **Infinity: Online Revival (`ior-app`) `Infinity Base` UI tab** (see [UI_AND_VISUAL_DESIGN.md](./UI_AND_VISUAL_DESIGN.md)):
  - Added `Infinity Base` tab in `ONLINE MENU` between `Disney Account` and `Options & Proxy` with live active-toy counter badge (`#badgeBase`).
  - Real-time 3-pad visualizer (Hex Pad, Player 1, Player 2) with mirrored RGB LED glow rings and stacked disc chips.
  - Pure-Rust local artwork pipeline (`src/artwork.rs`) decoding `assets/ui/**/*.mtb` -> `assets/textures/<hash>.tbody` (DDS DXT1/DXT3/DXT5/RGBA8) -> cached transparent PNG data URLs (zero bundled Disney assets; supports modded figures automatically).
  - Live toggles for `Authentic` (hologram/ghost on lift) vs. `Seamless` removal mode, LED sync & brightness, `Test LEDs`, and `Re-Scan`.
  - Built-in Xbox 360/One WinUSB/Zadig driver helper banner when an Xbox base is detected without WinUSB bound.

---

## Open Technical Questions to Resolve Early

1. **Host Location of USB Layer:** Should the USB transport live inside `ior-app` (Rust + IPC to `bink2w32.dll`) or directly inside `proxy_dll` (C++ static module, enabling effortless standalone offline builds)?
2. **Exact Xbox 360 & Xbox One USB Traces:** Need community or owner USBPcap captures for Xbox 360 (`INF-8032385`) and Xbox One (`INF-8037059`) bases to confirm every framing byte and handshake packet.
3. **Play Set Piece Mid-Session Behavior:** Confirm the cleanest native UI popup in `DisneyInfinity3.exe` to ask the player before switching worlds when a Play Set piece is placed on the Hex pad.
4. **Modded Character Packs:** Define how `sku_database.json` handles modded PC installations that backport 2016 console wave figures (Finding Dory, Alice, Marvel Battlegrounds).
