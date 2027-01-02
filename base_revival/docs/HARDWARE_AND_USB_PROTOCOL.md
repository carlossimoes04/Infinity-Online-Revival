# Hardware & USB Protocol Specification

This document specifies all official **Disney Infinity Base** hardware variants, their USB transport differences, driver requirements on Windows, and the shared 32-byte Infinity Base command/response protocol.

---

## 1. Hardware Variants Matrix

Disney Infinity shipped **three distinct USB hardware families** (manufactured by Performance Designed Products / PDP and Logic3). Although all three share the same core NFC reader hardware and high-level command semantics, they differ in **USB class, framing, and console authentication**.

| Hardware Family | Compatible Consoles | USB Class / Protocol | Known VID : PID | Windows Driver | Priority |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **Universal Base** *(Dev Reference: PS4)* | PS3, PS4, Wii, Wii U | Standard USB HID (Interrupt IN/OUT, 32-byte reports) | `0x0E6F : 0x0129` | Built-in Windows `hidusb` (Plug & Play, zero setup) | **Tier 1 (Primary)** |
| **Xbox 360 Base** | Xbox 360 (`INF-8032385`) | Proprietary XUSB (Vendor-specific endpoints + Xbox 360 security chip) | `0x24C6 : 0xFA00` *(verify other revisions during capture)* | Requires **WinUSB** / **libusbK** (via Zadig) or custom filter; not exposed as standard HID | **Tier 2** |
| **Xbox One Base** | Xbox One / Series X\|S (`INF-8037059`) | Proprietary Microsoft **GIP** (Gaming Input Protocol over USB) | Vendor-specific PDP/Microsoft GIP ID *(capture exact VID/PID)* | Requires **WinUSB** / **libusb** (via Zadig) + GIP framing/init | **Tier 2** |
| **Mock / Virtual Base** | PC Software Only | In-memory / IPC | N/A | None | **Tier 1 (Testing)** |

> **Note on PS4 vs. PS3 / Wii / Wii U:** Sony and Nintendo consoles all use the **exact same Universal USB HID base** (`0x0E6F:0x0129`). Implementing and testing on a **PS4 base** automatically covers PS3, Wii, and Wii U bases as well.

---

## 2. Physical Pad Layout

Every Disney Infinity Base has **3 independent NFC/LED zones**:

| Pad Index (Protocol) | Physical Location | Shape | Intended Toys | Max Simultaneous Tags |
| :---: | :--- | :--- | :--- | :---: |
| **`0x01`** | Back / Top | **Hexagon** | Play Set piece, Toy Box Game Disc, or Hex Power Discs | Up to 3 stacked (Hex discs) |
| **`0x02`** | Left | **Circle** | **Player 1** Figure + Round Power Discs | 1 Figure + up to 2 Round Discs |
| **`0x03`** | Right | **Circle** | **Player 2** Figure + Round Power Discs | 1 Figure + up to 2 Round Discs |

*Note: For LED commands, platform/pad index `0x00` addresses **all three pads simultaneously**.*

---

## 3. Transport Backend Specifications

### 3.1 Universal USB HID Backend (PS3 / PS4 / Wii / Wii U)
- **VID/PID:** `0x0E6F : 0x0129`
- **Endpoints:** Standard HID Interrupt IN (32 bytes) and Interrupt OUT (32 bytes).
- **Windows Access:** Opened via `hidapi` (`hid_open(0x0E6F, 0x0129, NULL)`) or native Win32 `SetupDi*` + `CreateFile` + `HidD_*` / `ReadFile` / `WriteFile`.
- **Report ID Prefix:** On Windows HID writes, prepend a single `0x00` Report ID byte (33 bytes total passed to `hid_write` / `WriteFile`); the device receives the 32-byte payload.
- **No Admin / No Zadig Needed:** Works out of the box for any Windows user.

### 3.2 Xbox 360 Backend (XUSB)
- **Why it's different:** Microsoft required an Xbox 360 Security Method (`XSM3`) chip on all wired Xbox 360 peripherals. Windows does not bind a generic HID driver to this device.
- **Driver Setup:** User binds the device to **WinUSB** (e.g., via Zadig or an automated helper in the launcher).
- **Framing & Handshake:**
  - Uses raw USB Interrupt IN/OUT endpoints (not HID reports).
  - Outgoing/incoming packets on Xbox 360 portals typically wrap the standard 32-byte Infinity Base payload with a short **XUSB header** (commonly a 2-byte prefix such as `0x0B 0x20` or endpoint-specific framing — **must be confirmed via USBPcap/Wireshark capture on real Xbox 360 hardware**).
  - The Xbox 360 security challenge is normally initiated by the console; on PC, most XUSB portals still respond to NFC/LED commands on their data endpoints once the interface is claimed and activated, **provided** the host sends the expected XUSB framing and initialization sequence.
- **Verification Requirement:** Before finalizing the Xbox 360 backend, capture a clean USB trace (using Wireshark + USBPcap) of enumeration, activation, LED set, and tag read on an Xbox 360 base.

### 3.3 Xbox One Backend (GIP — Gaming Input Protocol)
- **Why it's different:** Xbox One accessories speak Microsoft's **GIP** over USB (vendor-specific USB class `0xFF`, subclass `0x47`, protocol `0xD0`).
- **Driver Setup:** Bind the GIP interface to **WinUSB** (via Zadig) so user-space `libusb` / `rusb` can claim the interface and exchange bulk/interrupt packets.
- **GIP Framing:**
  - Every GIP packet begins with a 4-byte header: `[Command, Flags, Sequence, Length]` followed by payload bytes.
  - On connect, the device emits a GIP **Announce** packet (`0x02`); the host responds with GIP **Power On / Init** (`0x05`) to wake the peripheral before sending vendor-specific data packets carrying the Infinity Base 32-byte commands.
- **Verification Requirement:** Capture a USBPcap trace of an Xbox One base during initialization and tag placement to lock down exact VID/PID, GIP command IDs, and payload offset.

### 3.4 Mock / Virtual Base Backend (Developer & CI Testing)
- Exposes the exact same `IBaseTransport` interface without any physical USB device.
- Controlled via a local CLI, JSON script, or debug UI panel to simulate:
  - Placing/removing any Model ID on Pad 1, 2, or 3.
  - Rapid swapping and stacking of Power Discs.
  - USB disconnect/reconnect faults.

---

## 4. Shared 32-Byte Infinity Base Protocol

Once transport framing is stripped, all Infinity Bases speak the same **32-byte command/response protocol**.

### 4.1 Packet Frame Structure

Every message is padded with `0x00` to **32 bytes**:

```text
Byte 0       : Direction / Type
               0xFF = Host -> Base (Command)
               0xAA = Base -> Host (Response to a Command)
               0xAB = Base -> Host (Unsolicited Event: Tag Placed / Removed)
Byte 1       : Payload Length (N) — number of bytes from Byte 2 through Byte (2 + N - 1)
Byte 2       : Command ID (for 0xFF) OR Sequence Number (for 0xAA) OR Pad Index (for 0xAB)
Byte 3..     : Command Arguments / Response Data
Byte (2 + N) : Checksum = (Sum of Bytes 0 .. (2 + N - 1)) & 0xFF
Remaining    : Zero padding (0x00) up to Byte 31
```

#### Checksum Formula
$$\text{checksum} = \left(\sum_{i=0}^{1 + N} \text{packet}[i]\right) \bmod 256$$

---

### 4.2 Core Host-to-Base Commands (`0xFF`)

| Command ID | Name | Format (`[0xFF, Len, Cmd, Seq, ...]`) | Purpose |
| :---: | :--- | :--- | :--- |
| **`0x80`** | **Activate** | `FF 11 80 <seq> 28 63 29 20 44 69 73 6E 65 79 20 32 30 31 33 <chk>` | Wakes the base and enables NFC scanning & LEDs. Payload string is ASCII `"(c) Disney 2013"`. |
| **`0x81`** | **Seed** | `FF 09 81 <seq> <8-byte seed> <chk>` | Seeds the base's internal PRNG (used by retail console verification; optional for basic reads). |
| **`0x83`** | **Next** | `FF 02 83 <seq> <chk>` | Requests next PRNG value from base. |
| **`0x90`** | **Set Color** | `FF 06 90 <seq> <pad> <R> <G> <B> <chk>` | Immediately sets LED RGB color (`0x00`–`0xFF`) on `<pad>` (`0`=all, `1`=hex, `2`=P1, `3`=P2). |
| **`0x92`** | **Fade Color** | `FF 08 92 <seq> <pad> <ticks> <count> <R> <G> <B> <chk>` | Smoothly fades `<pad>` LED to RGB over `<ticks>` (unit ≈ 50–100 ms) for `<count>` pulses. |
| **`0x93`** | **Flash Color** | `FF 09 93 <seq> <pad> <on_ticks> <off_ticks> <count> <R> <G> <B> <chk>` | Flashes `<pad>` LED with RGB color. |
| **`0xA1`** | **Get Presence** | `FF 02 A1 <seq> <chk>` | Lists all tags currently sitting on all pads (returns list of `(pad_and_type, tag_index)` pairs). Useful on startup/reconnect. |
| **`0xA2`** | **Read Block** | `FF 05 A2 <seq> <tag_index> <sector> <block> <chk>` | Reads 16 bytes from the specified NFC `<sector>` and `<block>` of `<tag_index>`. (Sector `0`, Block `1` contains the encrypted Model ID.) |
| **`0xA3`** | **Write Block** | `FF 15 A3 <seq> <tag_index> <sector> <block> <16 bytes> <chk>` | Writes 16 bytes to an NFC block (not needed for read-only PC play; disabled by default for toy safety!). |
| **`0xB4`** | **Get Tag UID** | `FF 03 B4 <seq> <tag_index> <chk>` | Returns the 7-byte NFC UID of `<tag_index>` (required to derive the AES-128 decryption key). |

> **Toy Safety Rule:** Command `0xA3` (**Write Block**) must be **disabled by default** in Base Revival so physical figures and Power Discs are treated strictly as **read-only** and can never be corrupted.

---

### 4.3 Unsolicited Tag Events (`0xAB`)

Whenever a toy is placed on or lifted from any pad, the base autonomously emits an `0xAB` interrupt packet:

```text
Byte 0 : 0xAB (Event marker)
Byte 1 : 0x04 (Length)
Byte 2 : Pad Index (0x01 = Hex, 0x02 = P1 Left, 0x03 = P2 Right)
Byte 3 : Tag Type (0x09 = MIFARE Mini / Disney Infinity NFC tag)
Byte 4 : Tag Index (slot handle assigned by base firmware, used in 0xB4 and 0xA2 commands)
Byte 5 : Action (0x00 = Tag Placed / Arrived, 0x01 = Tag Removed / Departed)
Byte 6 : Checksum
```

### 4.4 Standard Tag Identification Sequence

1. Host receives `0xAB` with `Action = 0x00` (Placed), `Pad`, and `TagIndex`.
2. Host sends **`0xB4` (Get Tag UID)** for `TagIndex` → receives 7-byte `UID`.
3. Host sends **`0xA2` (Read Block)** for `TagIndex`, `Sector = 0`, `Block = 1` → receives 16-byte encrypted block.
4. Host derives the AES-128 key from `UID` and decrypts Block 1 (see [NFC_AND_SKU_MAPPING.md](./NFC_AND_SKU_MAPPING.md)).
5. Host extracts the **Model ID**, resolves the **Game SKU**, and emits `ToyEvent::Placed(Pad, TagIndex, SKU)`.
6. When `0xAB` arrives with `Action = 0x01` (Removed), Host looks up `(Pad, TagIndex)` in its active table and emits `ToyEvent::Removed(Pad, TagIndex, SKU)`.
