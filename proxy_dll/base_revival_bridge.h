#pragma once
// ============================================================================
// Infinity: Base Revival — In-Process Game Bridge (Phase 3)
//
// Connects `DisneyInfinity3.exe` (x86 `bink2w32.dll`) to the `base_revival`
// Rust service (`base_bridge` / `ior-app`) over Windows Named Pipe:
//   \\.\pipe\IOR_BaseRevival  (or override via env var IOR_BASE_PIPE)
//
// Safety Guarantees:
// - 100% ASLR-safe: uses only dynamically resolved VirtualReaderPC pointers.
// - Main-thread safe: pipe I/O runs on a background thread; all engine calls
//   execute strictly inside `Hook_PeekMessageW` on the game's main thread.
// - Coalesced state: swaps during loading screens or VirtualReader locks never
//   replay stale spawns — only the latest physical state is applied once ready.
// - Strict ID-only: only numeric SKUs are passed to VirtualReaderPC so PC save
//   progression (level, XP, skill tree) is always used.
// - Vanilla-safe: if no pipe server is running, zero game memory is touched.
// ============================================================================

#include <windows.h>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace BaseRevival {

using PFN_PlaceChar = void(__thiscall*)(void* vrpc2, int slot, uint32_t sku, uint8_t force);
using PFN_VRRemoveFigure = void(__thiscall*)(void* toyPad, uint32_t sku, int slot);
using PFN_VRPlaceFigure = void(__thiscall*)(
    void* toyPad,
    uint32_t sku,
    uint32_t zero1,
    uint32_t uidOrSku,
    uint32_t padZone,
    uint32_t z4,
    uint32_t z5,
    uint32_t z6,
    uint32_t z7,
    uint32_t z8);
using PFN_Log = void (*)(const char* fmt, ...);

struct PendingSlotAvatar {
    bool dirty = false;
    bool placed = false; // true = place SKU, false = removed
    uint32_t sku = 0;
    bool authenticRemoval = false;
    std::string name;
};

struct PendingMiscEvent {
    std::string kind; // ROUND_DISC_PLACED, ROUND_DISC_REMOVED, HEX_DISC_PLACED, HEX_DISC_REMOVED, PLAYSET_PLACED, PLAYSET_REMOVED
    int slot = 0;
    uint32_t sku = 0;
    std::string name;
};

struct BridgeState {
    std::atomic<bool> stop{false};
    HANDLE thread = nullptr;
    std::mutex mu;
    HANDLE pipeHandle = INVALID_HANDLE_VALUE;
    bool connected = false;
    PFN_Log logFn = nullptr;

    // Coalesced desired avatar state for Player 1 (slot 0) and Player 2 (slot 1)
    PendingSlotAvatar slots[2]{};
    uint32_t lastAppliedSku[2] = {0, 0};

    // Queued Power Disc / Play Set events
    std::vector<PendingMiscEvent> miscEvents;
    PFN_VRRemoveFigure fnRemoveFigure = nullptr;
    PFN_VRPlaceFigure fnPlaceFigure = nullptr;
    void** ppVRToyPad = nullptr;
    FILE* brLogFile = nullptr;
};

inline BridgeState& State() {
    static BridgeState s;
    return s;
}

#define g_br (BaseRevival::State())

inline void BrLog(const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf_s(buf, sizeof(buf), _TRUNCATE, fmt, ap);
    va_end(ap);
    if (g_br.logFn) {
        g_br.logFn("%s", buf);
    }
    if (g_br.brLogFile) {
        SYSTEMTIME st{};
        GetLocalTime(&st);
        fprintf(g_br.brLogFile, "[%02u:%02u:%02u.%03u] %s\n",
                st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, buf);
        fflush(g_br.brLogFile);
    }
}

inline void SendFeedbackLine(const std::string& line) {
    std::lock_guard<std::mutex> lk(g_br.mu);
    if (!g_br.connected || g_br.pipeHandle == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(g_br.pipeHandle, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
}

inline void HandleWireLine(const std::string& line) {
    if (line.empty()) return;

    char cmd[64]{};
    if (sscanf_s(line.c_str(), "%63s", cmd, static_cast<unsigned>(sizeof(cmd))) != 1) {
        return;
    }

    std::lock_guard<std::mutex> lk(g_br.mu);

    if (strcmp(cmd, "AVATAR_PLACED") == 0) {
        int slot = 0;
        unsigned int sku = 0;
        char nameBuf[128]{};
        if (sscanf_s(line.c_str(), "%*s %d %u %127[^\r\n]", &slot, &sku, nameBuf,
                     static_cast<unsigned>(sizeof(nameBuf))) >= 2) {
            if (slot >= 0 && slot < 2 && sku != 0) {
                g_br.slots[slot].dirty = true;
                g_br.slots[slot].placed = true;
                g_br.slots[slot].sku = sku;
                g_br.slots[slot].name = nameBuf[0] ? nameBuf : "Unknown";
                BrLog("[BASE-REVIVAL] Queued AVATAR_PLACED slot=%d sku=%u (%s)",
                      slot, sku, g_br.slots[slot].name.c_str());
            }
        }
    } else if (strcmp(cmd, "AVATAR_REMOVED") == 0) {
        int slot = 0;
        unsigned int sku = 0;
        char modeBuf[32]{};
        if (sscanf_s(line.c_str(), "%*s %d %u %31s", &slot, &sku, modeBuf,
                     static_cast<unsigned>(sizeof(modeBuf))) >= 2) {
            if (slot >= 0 && slot < 2) {
                bool authentic = (strcmp(modeBuf, "authentic") == 0);
                if (authentic) {
                    g_br.slots[slot].dirty = true;
                    g_br.slots[slot].placed = false;
                    g_br.slots[slot].sku = sku;
                    g_br.slots[slot].authenticRemoval = true;
                }
                BrLog("[BASE-REVIVAL] AVATAR_REMOVED slot=%d sku=%u mode=%s",
                      slot, sku, authentic ? "authentic" : "seamless (keeping active)");
            }
        }
    } else if (strcmp(cmd, "ROUND_DISC_PLACED") == 0 || strcmp(cmd, "ROUND_DISC_REMOVED") == 0) {
        int slot = 0;
        unsigned int sku = 0;
        char nameBuf[128]{};
        if (sscanf_s(line.c_str(), "%*s %d %u %127[^\r\n]", &slot, &sku, nameBuf,
                     static_cast<unsigned>(sizeof(nameBuf))) >= 2) {
            PendingMiscEvent ev;
            ev.kind = cmd;
            ev.slot = slot;
            ev.sku = sku;
            ev.name = nameBuf;
            g_br.miscEvents.push_back(std::move(ev));
        }
    } else if (strcmp(cmd, "HEX_DISC_PLACED") == 0 || strcmp(cmd, "HEX_DISC_REMOVED") == 0 ||
               strcmp(cmd, "PLAYSET_PLACED") == 0 || strcmp(cmd, "PLAYSET_REMOVED") == 0) {
        unsigned int sku = 0;
        char nameBuf[128]{};
        if (sscanf_s(line.c_str(), "%*s %u %127[^\r\n]", &sku, nameBuf,
                     static_cast<unsigned>(sizeof(nameBuf))) >= 1) {
            PendingMiscEvent ev;
            ev.kind = cmd;
            ev.slot = 0;
            ev.sku = sku;
            ev.name = nameBuf;
            g_br.miscEvents.push_back(std::move(ev));
        }
    } else if (strcmp(cmd, "BASE_STATUS") == 0) {
        BrLog("[BASE-REVIVAL] %s", line.c_str());
    }
}

inline DWORD WINAPI PipeClientThreadProc(LPVOID) {
    wchar_t pipeName[256] = L"\\\\.\\pipe\\IOR_BaseRevival";
    wchar_t envPipe[256]{};
    DWORD envLen = GetEnvironmentVariableW(L"IOR_BASE_PIPE", envPipe, 256);
    if (envLen > 0 && envLen < 256) {
        wcsncpy_s(pipeName, envPipe, _TRUNCATE);
    }

    std::string rxPartial;
    char buf[1024];

    while (!g_br.stop.load()) {
        HANDLE h = CreateFileW(
            pipeName,
            GENERIC_READ | GENERIC_WRITE,
            0,
            nullptr,
            OPEN_EXISTING,
            0,
            nullptr);

        if (h == INVALID_HANDLE_VALUE) {
            // Silent backoff — zero noise when `base_bridge` / `ior-app` is not running.
            for (int i = 0; i < 15 && !g_br.stop.load(); ++i) {
                Sleep(100);
            }
            continue;
        }

        {
            std::lock_guard<std::mutex> lk(g_br.mu);
            g_br.pipeHandle = h;
            g_br.connected = true;
        }
        BrLog("[BASE-REVIVAL] Connected to Base Revival Named Pipe!");
        rxPartial.clear();

        while (!g_br.stop.load()) {
            DWORD avail = 0;
            if (!PeekNamedPipe(h, nullptr, 0, nullptr, &avail, nullptr)) {
                break; // Pipe closed / broken
            }
            if (avail == 0) {
                Sleep(20);
                continue;
            }
            DWORD toRead = (avail < sizeof(buf)) ? avail : static_cast<DWORD>(sizeof(buf));
            DWORD bytesRead = 0;
            if (!ReadFile(h, buf, toRead, &bytesRead, nullptr) || bytesRead == 0) {
                break;
            }
            rxPartial.append(buf, bytesRead);
            size_t nl = std::string::npos;
            while ((nl = rxPartial.find('\n')) != std::string::npos) {
                std::string line = rxPartial.substr(0, nl);
                rxPartial.erase(0, nl + 1);
                while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
                    line.pop_back();
                }
                BrLog("[BASE-REVIVAL] RX: %s", line.c_str());
                HandleWireLine(line);
            }
        }

        {
            std::lock_guard<std::mutex> lk(g_br.mu);
            g_br.connected = false;
            g_br.pipeHandle = INVALID_HANDLE_VALUE;
        }
        CloseHandle(h);
        BrLog("[BASE-REVIVAL] Disconnected from Base Revival Named Pipe (will retry).");
        Sleep(500);
    }

    return 0;
}

inline void Start(PFN_Log logFn) {
    g_br.logFn = logFn;
    g_br.brLogFile = _wfsopen(L"base_revival_game.log", L"w", _SH_DENYNO);
    BrLog("[BASE-REVIVAL] Bridge starting...");
    g_br.stop.store(false);
    g_br.thread = CreateThread(nullptr, 0, PipeClientThreadProc, nullptr, 0, nullptr);
}

inline void Stop() {
    g_br.stop.store(true);
    {
        std::lock_guard<std::mutex> lk(g_br.mu);
        if (g_br.pipeHandle != INVALID_HANDLE_VALUE) {
            CancelIoEx(g_br.pipeHandle, nullptr);
        }
    }
    if (g_br.thread) {
        WaitForSingleObject(g_br.thread, 500);
        CloseHandle(g_br.thread);
        g_br.thread = nullptr;
    }
    if (g_br.brLogFile) {
        fclose(g_br.brLogFile);
        g_br.brLogFile = nullptr;
    }
}

/// Called strictly on the game's main thread (from `Hook_PeekMessageW`).
/// Updates VirtualReaderPC's virtual pad state; the engine's own VirtualReader queue
/// safely defers spawning during cutscenes/loads and immediately dismisses missing-figure
/// prompts when a new figure is placed.
inline void OnMainThreadTick(
    PFN_PlaceChar fnPlaceCharacter,
    void** ppVRPC2,
    void** ppVRPC3,
    void** /*ppVirtualReader*/) {
    if (!fnPlaceCharacter || !ppVRPC2 || !*ppVRPC2) return;

    PendingSlotAvatar toApply[2]{};
    std::vector<PendingMiscEvent> miscBatch;
    {
        std::lock_guard<std::mutex> lk(g_br.mu);
        for (int s = 0; s < 2; ++s) {
            if (g_br.slots[s].dirty) {
                toApply[s] = g_br.slots[s];
                g_br.slots[s].dirty = false;
            }
        }
        if (!g_br.miscEvents.empty()) {
            miscBatch.swap(g_br.miscEvents);
        }
    }

    // 1. Apply coalesced Player 1 & Player 2 physical figure placements (ID-only -> PC save progression)
    for (int s = 0; s < 2; ++s) {
        if (!toApply[s].dirty) continue;
        if (toApply[s].placed) {
            uint32_t prevSku = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(*ppVRPC2) + 0x2C);
            if (prevSku == toApply[s].sku && g_br.lastAppliedSku[s] == toApply[s].sku) continue;
            if (s == 0 && ppVRPC3 && *ppVRPC3) {
                *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(*ppVRPC3) + 0xB0) =
                    toApply[s].sku;
            }
            BrLog("[BASE-REVIVAL] Spawning physical figure on slot %d via VirtualReaderPC::PlaceCharacter(sku=%u / 0x%X, prev=0x%X, \"%s\")",
                  s, toApply[s].sku, toApply[s].sku, prevSku, toApply[s].name.c_str());
            fnPlaceCharacter(*ppVRPC2, s, toApply[s].sku, 1);
            uint32_t afterSku = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(*ppVRPC2) + 0x2C);
            g_br.lastAppliedSku[s] = toApply[s].sku;

            char fb[128];
            int padIdx = (s == 0) ? 2 : 3;
            _snprintf_s(fb, sizeof(fb), _TRUNCATE, "ACK SPAWN slot=%d sku=%u prev=%u after=%u\nLED %d 30 144 255\n",
                        s, toApply[s].sku, prevSku, afterSku, padIdx);
            SendFeedbackLine(fb);
        } else if (toApply[s].authenticRemoval) {
            uint32_t curSku = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(*ppVRPC2) + 0x2C);
            if (g_br.fnRemoveFigure && g_br.ppVRToyPad && *g_br.ppVRToyPad && curSku != 0) {
                g_br.fnRemoveFigure(*g_br.ppVRToyPad, curSku, s);
                *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(*ppVRPC2) + 0x2C) = 0;
            }
            BrLog("[BASE-REVIVAL] Authentic removal on slot %d (sku=%u, curSku=%u, toyPad=%p)",
                  s, toApply[s].sku, curSku, (g_br.ppVRToyPad ? *g_br.ppVRToyPad : nullptr));
            g_br.lastAppliedSku[s] = 0;
            char fb[96];
            _snprintf_s(fb, sizeof(fb), _TRUNCATE, "ACK REMOVE slot=%d sku=%u\n", s, curSku);
            SendFeedbackLine(fb);
        }
    }

    // 2. Apply Round Power Discs, Hex Power Discs, and Play Set pieces via VirtualToyPad
    for (const auto& ev : miscBatch) {
        if (!g_br.ppVRToyPad || !*g_br.ppVRToyPad) {
            BrLog("[BASE-REVIVAL] %s slot=%d sku=%u (%s) [skipped: toyPad unavailable]",
                  ev.kind.c_str(), ev.slot, ev.sku, ev.name.c_str());
            continue;
        }
        void* toyPad = *g_br.ppVRToyPad;

        if (ev.kind == "ROUND_DISC_PLACED") {
            if (g_br.fnPlaceFigure) {
                uint32_t padZone = (ev.slot == 0) ? 0u : 1u;
                BrLog("[BASE-REVIVAL] Equipping Round Power Disc on slot %d (sku=%u, \"%s\")",
                      ev.slot, ev.sku, ev.name.c_str());
                g_br.fnPlaceFigure(toyPad, ev.sku, 0, ev.sku, padZone, 0, 0, 0, 0, 0);
                char fb[96];
                _snprintf_s(fb, sizeof(fb), _TRUNCATE, "ACK ROUND_PLACED slot=%d sku=%u\n", ev.slot, ev.sku);
                SendFeedbackLine(fb);
            }
        } else if (ev.kind == "ROUND_DISC_REMOVED") {
            if (g_br.fnRemoveFigure) {
                BrLog("[BASE-REVIVAL] Removing Round Power Disc from slot %d (sku=%u)", ev.slot, ev.sku);
                g_br.fnRemoveFigure(toyPad, ev.sku, 0);
                char fb[96];
                _snprintf_s(fb, sizeof(fb), _TRUNCATE, "ACK ROUND_REMOVED slot=%d sku=%u\n", ev.slot, ev.sku);
                SendFeedbackLine(fb);
            }
        } else if (ev.kind == "HEX_DISC_PLACED") {
            if (g_br.fnPlaceFigure) {
                BrLog("[BASE-REVIVAL] Activating Hex Power Disc (sku=%u, \"%s\")", ev.sku, ev.name.c_str());
                g_br.fnPlaceFigure(toyPad, ev.sku, 0, ev.sku, 2u, 0, 0, 0, 0, 0);
                char fb[96];
                _snprintf_s(fb, sizeof(fb), _TRUNCATE, "ACK HEX_PLACED sku=%u\nLED 1 255 140 0\n", ev.sku);
                SendFeedbackLine(fb);
            }
        } else if (ev.kind == "HEX_DISC_REMOVED") {
            if (g_br.fnRemoveFigure) {
                BrLog("[BASE-REVIVAL] Removing Hex Power Disc (sku=%u)", ev.sku);
                g_br.fnRemoveFigure(toyPad, ev.sku, 0);
                char fb[96];
                _snprintf_s(fb, sizeof(fb), _TRUNCATE, "ACK HEX_REMOVED sku=%u\n", ev.sku);
                SendFeedbackLine(fb);
            }
        } else if (ev.kind == "PLAYSET_PLACED") {
            // Note: PC Gold Edition stubbed out the hardware ToyPad Play Set handler (calling
            // VirtualToyPad::PlaceFigure with a 2000xxx Play Set SKU shows a false "Play Set
            // Inaccessible" popup on PC). Acknowledge cleanly and light up the Hex Pad gold.
            BrLog("[BASE-REVIVAL] Play Set / Toy Box Game detected on Hex Pad (sku=%u, \"%s\")",
                  ev.sku, ev.name.c_str());
            char fb[96];
            _snprintf_s(fb, sizeof(fb), _TRUNCATE, "ACK PLAYSET_PLACED sku=%u\nLED 1 255 190 0\n", ev.sku);
            SendFeedbackLine(fb);
        } else if (ev.kind == "PLAYSET_REMOVED") {
            BrLog("[BASE-REVIVAL] Play Set / Toy Box Game removed from Hex Pad (sku=%u)", ev.sku);
            char fb[96];
            _snprintf_s(fb, sizeof(fb), _TRUNCATE, "ACK PLAYSET_REMOVED sku=%u\n", ev.sku);
            SendFeedbackLine(fb);
        }
    }
}

} // namespace BaseRevival

#undef g_br
