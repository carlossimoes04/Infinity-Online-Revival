# NFC Tag Decryption & SKU Mapping

This document describes how physical Disney Infinity figures, Play Set pieces, and Power Discs store their identity on NFC tags, how to decrypt them, and how to map them to `DisneyInfinity3.exe` internal SKUs.

---

## 1. NFC Tag Structure

Every official Disney Infinity toy (1.0, 2.0, and 3.0) contains an **NXP MIFARE Mini (320-byte)** or compatible ISO 14443-A NFC transponder with a **7-byte UID**.

- **Sector 0, Block 0:** Manufacturer block (contains the 7-byte UID and BCC/SAK metadata; read-only).
- **Sector 0, Block 1 (16 bytes, AES-128-ECB encrypted):** Core toy identity record, containing the **Model ID** (also referred to as the Toy SKU / Figure Number), manufacturing date, and checksum/signature fields.
- **Sectors 1–4:** Console save data (figure level, XP, skill tree points, nickname, ownership).

> [!IMPORTANT]
> **Strict ID-Only & Read-Only Policy (Cross-Platform Toy Safety):**
> 1. **ID-Only Reading:** Base Revival reads **only the UID (Block 0) and encrypted Model ID (Sector 0, Block 1)** to identify which toy was placed on the base. It **never** reads or imports the figure's stored level, XP, skill tree, nickname, or ownership data from Sectors 1–4.
> 2. **PC Save Progression Only:** When a figure spawns in `Disney Infinity 3.0`, it always uses the **PC game's own save profile** (level, skill tree, upgrades, and unlocks already managed by the PC game), completely independent of whatever progression is stored on the physical toy.
> 3. **Zero Writes to Physical Tags:** Base Revival **never** writes to or modifies any sector/block of a physical NFC tag (command `0xA3` is permanently disabled). Every physical figure, Play Set piece, and Power Disc remains 100% untouched and fully compatible with original console versions (PS3, PS4, Wii, Wii U, Xbox 360, Xbox One).

---

## 2. AES-128 Key Derivation & Block 1 Decryption

The Disney Infinity Base firmware handles MIFARE sector authentication transparently when responding to command `0xA2` (Read Block), returning the raw **16-byte AES-128-ECB ciphertext** of Block 1.

To decrypt Block 1 on the host:

### Step 1 — Assemble the 38-Byte Key Seed
The key derivation input concatenates a fixed 16-byte Disney Infinity AES prefix, the 15-byte copyright string, and the tag's 7-byte UID (verified on real PS4 base hardware):
- `0xAF, 0x62, 0xD2, 0xEC, 0x04, 0x91, 0x96, 0x8C, 0xC5, 0x2A, 0x1A, 0x71, 0x65, 0xF8, 0x65, 0xFE` (16 bytes)
- `"(c) Disney 2013"` (15 bytes)
- `uid[0..7]` (7 bytes)

### Step 2 — Compute SHA-1 Digest
Compute `digest = SHA1(seed_38_bytes)` (20 bytes).

### Step 3 — Rearrange Bytes into the 16-Byte AES-128 Key
The 16-byte AES-128 key is derived from the first 16 bytes of the SHA-1 digest using **32-bit little-endian word byte-swapping** (reversing each 4-byte chunk):

```text
key[0..4]   = reverse(digest[0..4])
key[4..8]   = reverse(digest[4..8])
key[8..12]  = reverse(digest[8..12])
key[12..16] = reverse(digest[12..16])
```

### Step 4 — Decrypt Block 1
Decrypt the 16 bytes returned by `0xA2 (sector=0, block=1)` using **AES-128-ECB** with `key`.

### Step 5 — Extract the Model ID
In the decrypted 16-byte plaintext of Block 1:
- **Bytes `1..3`** (24-bit big-endian integer, or `0x00` + 3 bytes `plaintext[0..4]` big-endian) hold the **Model ID** (`model_id`):
  - **Figures (Avatars):** typically in the `1,000,000` range (e.g., `1000001`–`1000500+`).
  - **Play Set Pieces & Toy Box Game Discs:** typically in the `2,000,000` range.
  - **Power Discs (Hex & Round):** typically in the `3,000,000`–`4,000,000` range.

---

## 3. Toy Categories & Pad Validation Rules

| Toy Category | Model ID Range (Typical) | Valid Pads | Game Action |
| :--- | :--- | :--- | :--- |
| **Character Figure (Avatar)** | `1000xxx` | Pad 2 (P1), Pad 3 (P2) | Spawn / swap active character for Player 1 or Player 2 |
| **Play Set Piece** | `2000xxx` | Pad 1 (Hex) | Prompt / launch associated Play Set world (or validate Play Set compatibility) |
| **Toy Box Game Disc** | `2000xxx` | Pad 1 (Hex) | Launch Toy Box Takeover / Speedway / Escape from the Kyln / Brave Forest Siege |
| **Round Power Disc** | `4000xxx` | Pad 2 (P1), Pad 3 (P2) | Equip ability/costume/team-up disc on the corresponding player (up to 2 stacked) |
| **Hex Power Disc** | `3000xxx` / `4000xxx` | Pad 1 (Hex) | Activate Sky Dome, Terrain Texture, Vehicle, Pack, or Event Toy (up to 3 stacked) |

### Special Figure Variants
- **Crystal Figures (1.0):** Have distinct Model IDs (e.g., Crystal Sulley, Crystal Buzz, Crystal Mickey) and map to their corresponding `_infinite` / Crystal SKUs in `assets/gamedb`.
- **Light FX Star Wars Figures (3.0):** Share the same gameplay character SKU as their standard counterparts (their internal LEDs are powered inductively by the base's NFC RF field — no special software command is needed to light them up!).
- **Unreleased / PC-Excluded Figures (e.g., Finding Dory, Alice, Mad Hatter, Time, Baloo, Marvel Battlegrounds):**
  - Vanilla *Disney Infinity 3.0: Gold Edition* on PC shipped before the final 2016 console waves, unless modded assets are installed (notice `assets/gateway_dor.lua`, `gateway_mba.lua`, etc. may exist in modded installations!).
  - Base Revival must check whether the resolved SKU exists in the loaded `gamedb` / `VirtualReaderPC` list before attempting to spawn it, logging a clean warning (and flashing the pad LED red/amber) if the figure's assets are not installed.

---

## 4. Mapping Model IDs to `DisneyInfinity3.exe` SKUs

### Authoritative Source: `assets/gamedb` + `VirtualReader_GetList`
Inside `Disney Infinity 3.0`, every playable character, Power Disc, and Play Set has:
- An **internal numeric SKU** (`uint32_t`, e.g., passed to `VirtualReaderPC::PlaceCharacter(slot, sku, ...)`).
- An **internal string name** (e.g., `AV_Anakin`, `AV_BuzzInfinite`, `IGP_PLAYSET_Empire`, `INV_TOY_...`).
- A **physical NFC Model ID**.

### Registry File Format (`sku_database.json`)
Base Revival will ship a human-readable, extensible `sku_database.json` mapping file:

```json
{
  "version": 1,
  "toys": {
    "1000201": {
      "name": "Anakin Skywalker",
      "category": "avatar",
      "game_sku": 1000201,
      "internal_id": "AV_SW_Anakin",
      "led_rgb": [30, 144, 255]
    }
  }
}
```

### Verification & Auto-Discovery
During development, we can cross-check `sku_database.json` against:
1. The live `VirtualReader_GetList` / `VirtualReaderPC` catalog inside `DisneyInfinity3.exe` at runtime.
2. Static inspection of `assets/gamedb` and `assets/gateway*.lua`.
3. Any unrecognized physical tag placed on the base will be logged with its raw `UID` and decrypted `Model ID` so new or custom tags can be added effortlessly.
