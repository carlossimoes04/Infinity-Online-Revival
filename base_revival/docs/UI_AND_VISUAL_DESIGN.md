# UI & Visual Design Specification — `Infinity Base` Tab

This document defines the visual layout, user experience, and local artwork pipeline for integrating **Base Revival** into the **Infinity: Online Revival** desktop launcher (`ior-app`, Tauri v2 Web UI).

---

## 1. Navigation Menu Integration (`ONLINE MENU`)

The physical base interface lives inside the existing **`ONLINE MENU`** sidebar of `ior-app`, preserving the authentic *Disney Infinity 3.0* UI theme (deep-blue translucent panels, glossy diagonal blue active highlight, crisp white/light-blue typography, and dark-blue pill badges with yellow counters).

- **Tab Label:** `Infinity Base` *(avoids repeating the word "Portal" from the top `Online Portal` item and matches the official hardware name)*.
- **Position:** Placed between **`Disney Account`** and **`Options & Proxy`** (separating hardware controls from social tabs while keeping it directly above technical settings).
- **Icon:** Stylized hexagonal/circular base emblem matching the existing monochrome light-blue sidebar icon set.
- **Live Badge:**
  - When a base is connected: displays the total count of active toys currently sitting on the base (e.g., `2`, styled identically to the yellow counter badges on `Disney's Toy Boxes`, `Friends`, and `Private Sessions`).
  - When no base is connected: dimmed/muted badge (`--` or subtle status dot) so the user immediately knows the hardware state without opening the tab.

---

## 2. Screen Layout Overview

The `Infinity Base` view is organized into three clean sections:

```text
+-------------------------------------------------------------------+
|  [Status Bar]  ● PS4 / Universal Base Connected (0x0E6F:0x0129)   |
|                [Test LEDs]   [Re-Scan Base]                       |
+-------------------------------------------------------------------+
|                                                                   |
|                      +-------------------+                        |
|                      |    HEX PAD (1)    |                        |
|                      |  [Play Set / Hex] |                        |
|                      |   (Glow Ring)     |                        |
|                      +-------------------+                        |
|                                                                   |
|           +-------------------+   +-------------------+           |
|           |  PLAYER 1 PAD (2) |   |  PLAYER 2 PAD (3) |           |
|           |   [Figure Art]    |   |   [Figure Art]    |           |
|           |  + Round Discs    |   |  + Round Discs    |           |
|           |    (Glow Ring)    |   |    (Glow Ring)    |           |
|           +-------------------+   +-------------------+           |
|                                                                   |
+-------------------------------------------------------------------+
|  [Quick Settings]                                                 |
|  Removal Mode: (•) Seamless  ( ) Authentic    LEDs: [===o=] 80%   |
|  2-Window Routing: [ Single Window (Co-op) v ]                    |
+-------------------------------------------------------------------+
```

---

## 3. Real-Time 3-Pad Visual Representation

### 3.1 Physical Geometry
The central canvas mirrors the physical silhouette of the Disney Infinity Base:
- **Pad 1 (Top / Back — Hexagon):** Displays the active **Play Set piece**, **Toy Box Game Disc**, or **Hex Power Discs** (up to 3 stacked).
- **Pad 2 (Bottom-Left — Circle):** Displays **Player 1's Character Figure** plus up to **2 stacked Round Power Discs** underneath.
- **Pad 3 (Bottom-Right — Circle):** Displays **Player 2's Character Figure** plus up to **2 stacked Round Power Discs** underneath.

### 3.2 Live RGB LED Synchronization
Each pad renders a soft glowing ring (CSS radial gradient / `box-shadow`) that mirrors the exact RGB color currently commanded on the physical base:
- **Idle / Connected:** Subtle Disney Infinity signature blue glow.
- **Toy Placed:** Smoothly transitions to the character/franchise theme color sent to the physical LED.
- **Warning / Incompatible:** Pulses amber or red (e.g., character not allowed in the active Play Set, or PC assets missing for a 2016 console-only figure) alongside a short inline explanation.
- **Disconnected:** Rings dim to neutral dark blue/gray.

### 3.3 Toy Artwork & Stacked Disc Display
- **Primary Slot (Figure / Play Set):** Shows the high-resolution toy artwork centered inside the pad ring, with the toy's display name and category badge underneath.
- **Stacked Discs:**
  - Under **Player 1 / Player 2**, Round Power Discs appear as compact circular thumbnail chips docked along the bottom edge of the pad (1 or 2 slots) with hover tooltips showing each disc's name and effect.
  - On the **Hex Pad**, multiple Hex Power Discs appear as a clean layered/fanned stack of hexagonal thumbnails (up to 3 slots) with their names listed beside or below the pad.
- **Empty Pad State:** Displays a subtle dashed outline and hint label (`Place Figure`, `Place Play Set or Hex Disc`).

---

## 4. Local Artwork Loading Pipeline (`.mtb` Assets)

To keep `Infinity Online Revival.exe` lightweight, avoid redistributing copyrighted Disney artwork, and automatically support modded characters, **Base Revival loads all toy artwork directly from the user's local `Disney Infinity 3.0` installation**.

### 4.1 Source Directories in the Game Folder
`ior-app` already knows the user's `Disney Infinity 3.0` directory (configured in `Options & Proxy`) and reads textures from:
- `assets/ui/virtualreadercharacters/*.mtb` — character portraits (automatically includes modded wave figures if installed, e.g. `ali_alice.mtb`, `ali_MadHatter.mtb`, `ali_time.mtb`).
- `assets/ui/charactericons/*.mtb` — compact character icons.
- `assets/ui/icons/*.mtb` — Power Disc and item icons.
- `assets/ui/worldicons/*.mtb` — Play Set and Toy Box Game icons.

### 4.2 On-Demand Decoding & Caching
1. When a physical toy is decoded to an internal SKU / asset key via `sku_database.json`, the `ior-app` Rust backend locates the corresponding `.mtb` texture file inside the local game folder.
2. The backend strips/parses the `.mtb` container header, decodes the embedded DDS texture to PNG/WebP in memory, and caches the result (in-memory LRU cache + optional local temp cache keyed by file path & mtime).
3. The Tauri WebView loads the cached image cleanly via a custom Tauri asset/command endpoint.
4. **Fallback:** If a physical tag's artwork is not present in the local installation (or the tag is unrecognized), the UI renders a styled vector fallback silhouette (Figure / Hex Disc / Round Disc) together with the toy's name (if known) and raw decrypted **Model ID**.

---

## 5. Hardware Status & Driver Diagnostics Bar

Positioned at the top of the `Infinity Base` view:
- **Connected State:** Green indicator dot, detected hardware family and VID/PID (e.g., `PS4 / Universal USB HID Base — 0x0E6F:0x0129`, `Xbox 360 Base — WinUSB`, `Xbox One Base — GIP`), plus quick utility buttons (`Test LEDs`, `Re-Scan`).
- **Xbox Driver Guidance State:** If an Xbox 360 or Xbox One base is detected on USB without WinUSB bound, displays a clear yellow info banner explaining the one-time Zadig/WinUSB binding step instead of silently failing.
- **No Base Detected State:** Neutral status message confirming that normal digital `VirtualReaderPC` menus remain 100% active.

---

## 6. Quick Controls Panel

A compact card at the bottom of the `Infinity Base` view keeps base-specific preferences easy to reach without cluttering `Options & Proxy`:
- **Figure Removal Behavior:**
  - `Seamless` *(Default)* — keeps the current character active in-game when lifted until another figure is placed.
  - `Authentic` — mirrors console behavior when a figure is removed from the pad.
- **LED Feedback:** Enable/disable toggle + brightness slider (0–100%).
- **2-Window Test Mode Pad Routing:** Choose whether Pad 2 & Pad 3 both target the active window (Local Co-op) or split across **Host (Pad 2)** and **Player 2 (Pad 3)** in Solo 2-Window Test Mode.
- **Mock Base Simulator (Optional / Dev Toggle):** Allows developers or users without a plugged-in base to simulate placing/removing figures and discs directly in the UI for testing.
