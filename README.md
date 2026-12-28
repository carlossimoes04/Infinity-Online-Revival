# Infinity: Online Revival

An unofficial open-source desktop launcher, custom backend server, and conditional x86 Proxy DLL that restores online services, Community Toy Boxes, Friends, and online multiplayer for **Disney Infinity 3.0: Gold Edition** (PC).

> **100% Vanilla Offline Preserved:** Online mode only activates when you launch *Disney Infinity 3.0* through **Infinity: Online Revival**. Launching the game normally through Steam or a regular shortcut runs completely untouched and offline, with zero hooks or patches applied.

---

## Features

- **Single-Executable Desktop App (Rust + Tauri v2):** `Infinity Online Revival.exe` bundles the custom Disney Infinity-styled UI, an embedded local server, and the conditional x86 Proxy DLL (`bink2w32.dll`) with automatic backup and one-click restore of `bink2w32_orig.dll`.
- **Community Toy Boxes (`Submit to Disney`):** Upload, download, browse, search, like, and share Toy Boxes (including DDS screenshots and playable level data) directly inside the game's native **Community Content** menus or from the launcher.
- **Online Multiplayer (Quazal Net-Z + GameSpy NATNeg v4 + UDP Relay):** Play together in Toy Boxes over LAN, virtual LANs (Radmin VPN, ZeroTier, Tailscale), or over the Internet via a dedicated server. The built-in transparent UDP relay traverses NAT/CGNAT with no router port forwarding needed on player PCs.
- **Native In-Game Pause Menu Friends & Invites:**
  - Unlocks the native **Pause (`ESC`) → Online/Multiplayer → Friends** button on PC in memory (zero game files modified on disk).
  - Send **1-click invites** directly from the **Friends** tab without sharing room codes.
  - Invited players receive the game's real native **`GameInvitePopup`** right inside *Disney Infinity 3.0* (and in the app) to accept or decline (or press `F10` as a quick shortcut).
  - Native **Lock Game / Unlock Game** buttons sync directly with the session room.
- **Private Sessions & Modpack Parity:** Create private rooms with short invite codes (e.g., `K7M-4PX`), lock/unlock rooms, and verify Modpack Hash compatibility between host and joining players.
- **Solo 2-Window Test Mode:** Test online multiplayer on a single PC with two side-by-side windows (`Host` on the left, isolated `Player2` with separate saves on the right).
- **Dynamic ASLR-Safe Patching:** Zero hardcoded memory offsets and zero disk edits to game assets — all hooks and patches resolve dynamically via AOB and string XREF scanning.
- **Auto-Login with Launcher Tokens:** Automatically signs your selected account into the game's Disney ID flow without ever sending your actual password to the game binary.

---

## Current Progress
- I am working on getting online multiplayer up and running in the Play Sets. I have managed to get two players into the same session; however, the second player is not spawning in the correct location. I am currently fixing bugs and issues. I still need to address the synchronization of NPCs, players, cutscenes, missions, objectives, and so on.

- Fixed Player 2's spawn location and camera in Play Sets, so both players now spawn next to each other with full controls and HUD. Real-time player movement, attacks, and NPCs are now synced between both players! Next up: syncing missions, objectives, cutscenes, and zone/planet transitions.

- Right now, I’ve run into a tricky issue. While testing online multiplayer in the *Twilight of the Republic* play set, a second player can join the host's session and both are mostly synced; however, some objects appear for the first player but not the second, and certain NPCs are still having sync issues.
My current roadmap for Play Set online multiplayer:
  - [x] **Phase 1** - Proof of Concept (Quazal Net-Z in Play Sets)
  - [~] **Phase 2** - Entity and Combat Synchronization (Host-Authoritative) *(currently finishing up)*
  - [~] **Phase 3** - Mission and Progress Synchronization (`MissionManager`) *(currently working on this)*
  - [ ] **Phase 4** - Cutscenes and Dialogue
  - [ ] **Phase 5** - Planet / Sub-zone Transitions (`ZoneEvents`)
  - [ ] **Phase 6** - Late-Join (Joining mid-campaign)

---

## Quick Start (Players)

1. Download **`Infinity Online Revival.exe`** from the [Releases](https://github.com/carlossimoes04/Infinity-Online-Revival/releases) page.
2. Run **`Infinity Online Revival.exe`**.
3. Open **Options & Proxy** and verify it detected your *Disney Infinity 3.0* folder (the folder containing `DisneyInfinity3.exe`).
4. In **Disney Account**, use the default profile or create your own account.
5. Go to **Online Portal** and click **▶ PLAY ONLINE**. The app automatically installs the conditional Proxy DLL (backing up `bink2w32_orig.dll`), starts the server, and launches the game.

---

## Playing Multiplayer with Friends

### Option A: LAN / Radmin VPN / ZeroTier / Tailscale (Easiest)
1. **Host:** Open **Options & Proxy**, enable **Allow LAN / VPN connections (`0.0.0.0`)**, and click **Save & Apply Settings**.
2. Copy one of the auto-detected share URLs shown below (e.g., `http://26.x.x.x:28080` for Radmin VPN or `http://192.168.x.x:28080` for LAN) and send it to your friend.
   - Make sure Windows Firewall allows incoming traffic on `28080/TCP`, `28081/UDP`, and `28100-28200/UDP`.
3. **Friend:** Open **Options & Proxy**, switch **Server Mode** to **Remote Server**, paste the Host's URL, and click **Save & Apply Settings**.
4. **Friend:** Create or sign in to an account under **Disney Account**, then click **▶ PLAY ONLINE** and stay at the Main Menu.
5. **Host:** Launch the game, enter any Toy Box, then either:
   - Press **`ESC` → `Online/Multiplayer` → `Friends`** (or open the app's **Friends** tab) and click **✉ Invite to Toy Box**; **or**
   - Create a room in **Private Sessions** and share the room code (`XXX-XXX`).

### Option B: Dedicated Server (VPS / Self-Hosted)
Download **`ior-server.exe`** from [Releases](https://github.com/carlossimoes04/Infinity-Online-Revival/releases) (or build it from source) and run it on your server:

```powershell
$env:IOR_HOST = "0.0.0.0"
$env:IOR_PORT = "28080"
$env:IOR_NATNEG_PORT = "28081"
$env:IOR_RELAY_PORT_START = "28100"
$env:IOR_RELAY_PORT_END = "28200"
# Optional: set if behind a reverse proxy or custom domain
# $env:IOR_PUBLIC_HOST = "your.domain.or.ip"
.\ior-server.exe
```

Open these ports in your server firewall:
- **`28080/TCP`** — HTTP API & game bootstrap/UGC/friends/signaling
- **`28081/UDP`** — GameSpy NATNeg v4 server
- **`28100-28200/UDP`** — Transparent UDP Relay range for Quazal Net-Z gameplay packets

All players then point **Options & Proxy → Remote Server** to `http://<your-server-ip>:28080` (or `https://<your-domain>` behind a reverse proxy).

---

## Project Structure

```text
.
├── proxy_dll/                  # Conditional x86 C++ Proxy DLL (bink2w32.dll)
│   ├── dllmain.cpp             # WinHTTP/WinSock hooks, dynamic AOB/XREF patches, Lua/UI hooks
│   ├── bink2w32.def            # Forwarded exports to bink2w32_orig.dll
│   └── build.bat               # MSVC x86 build script
└── infinity_online_revival/    # Rust workspace
    ├── crates/ior-server/      # Embedded & standalone server (Axum, SQLite, UGC, NATNeg v4, UDP Relay)
    └── crates/ior-app/         # Tauri v2 desktop launcher + Disney Infinity 3.0-styled Web UI
```

---

## Building from Source

### Prerequisites (Windows)
- **Visual Studio 2022** with the **Desktop development with C++** workload (both x86 and x64 MSVC toolchains)
- **Rust** toolchain (`rustup`, `cargo`, `x86_64-pc-windows-msvc`)

### Steps
1. **Build the x86 Proxy DLL** (must be built first because `ior-app` embeds `build/bink2w32.dll` at compile time):
   ```powershell
   cd proxy_dll
   .\build.bat
   ```
   This outputs `build\bink2w32.dll`.

2. **Build the Rust Desktop App & Dedicated Server:**
   ```powershell
   cd ..\infinity_online_revival
   cargo build --release
   ```
   Outputs:
   - `infinity_online_revival\target\release\infinity-online-revival.exe`
   - `infinity_online_revival\target\release\ior-server.exe`

---

## About & Acknowledgments

This project was built with **Antigravity** using **Gemini Neon Extra High**.

Even as a Computer Engineering student, there were low-level areas involved in reviving this game — binary reverse-engineering, x86 hooking, Lua 5.1 bytecode patching, and implementing the GameSpy NATNeg v4 / Quazal Net-Z UDP relay — that I didn't know how to pull off on my own. Being able to finally play multiplayer in *Disney Infinity 3.0* is something I had always wanted, so I'm sharing this openly in case it helps other fans enjoy the game together again.

---

## Disclaimer

This is an unofficial, non-commercial fan project created for preservation and educational purposes. It is **not** affiliated with, endorsed by, or connected to Disney Interactive or Avalanche Software.

- This repository does **not** include or redistribute any proprietary game files, binaries, or assets.
- This project does **not** connect to, modify, or interfere with any official Disney servers; all redirected traffic stays strictly on your own local PC or a private community server you choose.
- A legitimate copy of *Disney Infinity 3.0: Gold Edition* is required.

## License

Released under the [MIT License](LICENSE).
