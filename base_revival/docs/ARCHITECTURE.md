# System Architecture — Infinity: Base Revival

## 1. Design Philosophy

`Disney Infinity 3.0: Gold Edition` on PC removed the console USB base driver and replaced it with a purely digital **`VirtualReaderPC`** menu. Rather than patching out `VirtualReaderPC` or relying on an external mod loader (like CrabeLoader), **Base Revival** acts as a **Hardware-to-VirtualReader Bridge**:

1. A hardware-agnostic **Base Service** talks to any supported physical Disney Infinity Base over USB (or a software Mock Base for testing).
2. A **Protocol & NFC Decoder** translates raw USB packets into high-level semantic events (`TagPlaced`, `TagRemoved`, `BaseConnected`, `BaseDisconnected`) containing the resolved game SKU and pad slot.
3. A **Game Bridge** inside `DisneyInfinity3.exe` translates those events into native `VirtualReaderPC` / `Players_*` calls on the game's main thread and sends LED feedback back to the base.

---

## 2. Layered Architecture

```mermaid
flowchart TD
    subgraph Hardware["Physical / Virtual Hardware"]
        H1["PS3 / PS4 / Wii / Wii U Base\n(USB HID 0x0E6F:0x0129)"]
        H2["Xbox 360 Base\n(XUSB / WinUSB)"]
        H3["Xbox One Base\n(GIP / WinUSB)"]
        H4["Mock / Virtual Base\n(Test Harness)"]
    end

    subgraph Transport["1. Transport Abstraction Layer (IBaseTransport)"]
        T1["HidTransport\n(hidapi / Windows HID)"]
        T2["Xbox360Transport\n(WinUSB / libusb)"]
        T3["XboxOneTransport\n(GIP / WinUSB)"]
        T4["MockTransport\n(JSON / CLI Simulator)"]
    end

    subgraph Protocol["2. Infinity Base Protocol & Crypto Engine"]
        P1["Packet Framer & Checksum\n(32-byte messages + seq IDs)"]
        P2["Pad State Tracker\n(Slots: Hex=1, P1=2, P2=3)"]
        P3["NFC Decryptor\n(SHA-1 Seed -> AES-128-ECB)"]
        P4["LED Controller\n(Set / Fade / Flash RGB)"]
    end

    subgraph Mapping["3. Toy & SKU Registry"]
        M1["Model ID -> Game SKU Resolver\n(Characters, Power Discs, Play Sets)"]
        M2["assets/gamedb Metadata\n(Type, Compatibility, LED Color)"]
    end

    subgraph Bridge["4. Game Bridge (Inside DisneyInfinity3.exe)"]
        B1["Main-Thread Event Queue"]
        B2["Dynamic AOB/XREF Resolver\n(VirtualReaderPC & Players_*)"]
        B3["State Guard\n(LockReader / World State / MP Sync)"]
    end

    H1 --> T1
    H2 --> T2
    H3 --> T3
    H4 --> T4

    T1 & T2 & T3 & T4 --> P1
    P1 --> P2
    P1 --> P3
    P4 --> P1

    P2 & P3 --> M1
    M2 --> M1

    M1 -->|"Semantic Toy Events"| B1
    B1 --> B3
    B3 --> B2
    B2 -->|"Game Events (Spawn / Hit / State)"| P4
```

### Layer Responsibilities

1. **Transport Abstraction Layer (`IBaseTransport`)**
   - Isolates all platform/console-specific USB I/O behind a uniform interface:
     - `enumerate_devices()` — discovers all attached bases and identifies their hardware family.
     - `open()` / `close()` — handles device claiming, interface setup, and Xbox-specific initialization handshakes.
     - `write_frame(payload)` — wraps a standard Infinity Base command payload in the hardware's required USB framing (HID report vs. XUSB/GIP header).
     - `read_frame(timeout)` — strips hardware-specific framing and returns raw Infinity Base response/interrupt payloads.
   - Guarantees that **every layer above Transport is 100% identical** regardless of whether the user plugged in a PS4, PS3, Wii U, Xbox 360, or Xbox One base.

2. **Infinity Base Protocol & Crypto Engine**
   - Manages sequence numbers (`0x00`–`0xFF`), checksums, command/response matching, and unsolicited tag arrival/removal interrupts.
   - Reads NFC tag UIDs and encrypted blocks (`Block 1`), derives the per-tag AES-128 key from the UID, and decrypts the Toy Model ID.
   - Tracks stacked tags on each pad (up to 1 figure + 2 Round Power Discs on P1/P2; up to 3 Hex Power Discs or 1 Play Set / Toy Box Game Disc on the Hex pad).
   - Drives LED animations (solid color, smooth fade, flash) with rate-limiting so USB writes never starve tag reads.

3. **Toy & SKU Registry**
   - Maps numeric physical Model IDs (e.g., `1000201` for Anakin Skywalker) to internal `DisneyInfinity3.exe` SKUs, asset names, toy categories (`Avatar`, `RoundDisc`, `HexDisc`, `PlaySet`, `ToyBoxGame`), and default RGB LED themes.
   - Supports external JSON/TOML overrides so community-added custom figures or modded SKUs can be mapped without recompiling.

4. **Game Bridge**
   - Lives inside the `DisneyInfinity3.exe` process (32-bit x86).
   - Resolves `VirtualReader`, `VirtualReaderPC`, and `Players_*` functions dynamically via AOB/XREF scanning (zero hardcoded RVAs).
   - Queues incoming hardware events from a background worker/IPC thread and applies them safely on the game's main simulation/UI thread.

---

## 3. Deployment Modes

Base Revival is designed so the exact same core logic supports two deployment modes:

### Mode A: Integrated with `Infinity: Online Revival` (Recommended)
- **USB & Protocol Layer** runs in either:
  - `ior-app` (Rust, using `hidapi` / `rusb`), which already manages the launcher UI, settings, and local server; it exposes a lightweight local IPC channel (Named Pipe `\\.\pipe\IOR_BaseRevival` or local WebSocket/HTTP on `127.0.0.1`) to the Proxy DLL; **OR**
  - Directly inside `mod_online/proxy_dll` (`bink2w32.dll`) as a compiled static library/module.
- **Advantages:**
  - Single `bink2w32.dll` proxy — zero DLL injection conflicts.
  - The launcher UI can show a live visual representation of the physical base (connected model, pad LEDs, detected figures/discs, driver diagnostics for Xbox bases).
  - Works seamlessly in **Online Multiplayer** and **Solo 2-Window Test Mode** (e.g., Pad 1 routed to Host window, Pad 2 optionally routed to Player 2 window or local co-op).

### Mode B: Standalone Proxy DLL (Offline / Pure Base Mode)
- A self-contained x86 DLL (`bink2w32.dll` or `dinput8.dll` proxy) that embeds the C++ Transport + Protocol + Game Bridge directly, configured via a simple `di3_base.ini` file.
- **Advantages:**
  - Zero launcher required; drop into the game folder for users who only want physical base support offline.
  - Easy to toggle on/off without touching `Infinity: Online Revival`.

> **Recommended Implementation Strategy:** Build the core protocol, crypto, and transport logic as a **clean, self-contained library** (either Rust FFI/IPC with `ior-app` or C++ static lib shared with `proxy_dll`) so Mode A works immediately and Mode B requires minimal glue.

---

## 4. Threading & Concurrency Model

The game engine (`DisneyInfinity3.exe`) is **not thread-safe** for `VirtualReader` or UI/actor spawning calls. Calling game functions directly from a USB interrupt thread will cause crashes or heap corruption.

```mermaid
sequenceDiagram
    participant USB as USB Reader Thread (Background)
    participant Core as Protocol & SKU Resolver
    participant Queue as Lock-Free / Mutex Event Queue
    participant Main as Game Main Thread (Hooked Tick)
    participant Game as VirtualReaderPC / Engine

    USB->>Core: Interrupt Packet (Tag Placed on Pad 2)
    Core->>USB: Send Read-UID & Read-Block-1 Commands
    USB-->>Core: Raw UID + Encrypted Block 1
    Core->>Core: AES-128 Decrypt -> Model ID -> Game SKU
    Core->>Queue: Push ToyEvent{Pad2, Placed, SKU}
    Note over Main: Next Frame / Tick Hook
    Main->>Queue: Pop Pending ToyEvents
    Main->>Game: Check World State & VirtualReader Lock
    Main->>Game: VirtualReaderPC::PlaceCharacter(slot=0, sku)
    Main->>Core: Request LED Update (Pad 2 -> Character RGB)
    Core->>USB: Send LED Fade Command
```

### Thread Safety Rules
1. **USB I/O Thread:** Handles hot-plug detection, blocking/timed reads, command retries, and LED writes. Never touches game memory.
2. **Event Queue:** Thread-safe ring buffer or mutex-protected `std::deque` with debouncing (e.g., 150–250 ms settle window to ignore brief NFC contact bounces when placing/stacking discs).
3. **Game Main Thread:** Consumes queued events inside a hooked per-frame tick (already available in `proxy_dll/dllmain.cpp`), validates that the game is in an active, unlocked state, and executes `VirtualReaderPC` calls safely.

---

## 5. Error Handling & Hot-Plug Resilience

- **Hot-Plug & Reconnect:** Unplugging the USB cable mid-game must never crash `DisneyInfinity3.exe`. The transport thread detects I/O errors, transitions to `Disconnected`, optionally notifies the user (toast/log), and polls for reconnection every 1–2 seconds.
- **Re-Sync on Reconnect:** Upon reconnecting, the base is re-activated, all currently present tags are re-enumerated (`Presence` command), and the bridge reconciles physical pad state with the active in-game loadout.
- **Graceful Fallback:** If no physical base is connected, `VirtualReaderPC` continues working 100% normally via keyboard/gamepad menus.
