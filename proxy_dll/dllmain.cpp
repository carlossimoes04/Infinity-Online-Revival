#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>
#include <d3d11.h>

#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <mutex>
#include <share.h>
#include <string>
#include <unordered_map>
#include <vector>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "winhttp.lib")

namespace {

constexpr uint8_t kNatNegMagic[6] = {0xFD, 0xFC, 0x1E, 0x66, 0x6A, 0xB2};

struct Config {
    bool enableLog = true;
    bool enableConsole = false;
    bool logSockets = true;

    bool redirectEnabled = true;
    std::wstring serverHost = L"127.0.0.1";
    INTERNET_PORT serverPort = 28080;
    bool useHttps = false;

    std::wstring natnegHost = L"127.0.0.1";
    uint16_t natnegPort = 28081;

    bool patchTogoOffline = true;
    bool enableDisneyIdSignIn = true;
    bool forceIsOnline = true;
    bool acceptCustomServerSig = true;

    bool autoLogin = true;
    bool unlockAllToys = false;
    std::wstring logPathOverride;
    std::string accountUser = "Player1";
    std::string accountPass = "devpass";

    // Multi-instance / Display Mode configuration
    uint32_t instanceId = 1;
    bool windowed = false;
    bool borderless = false;
    int winX = 0;
    int winY = 0;
    int winW = 960;
    int winH = 720;
    std::string appDataOverride;
};

struct SectionSpan {
    uint8_t* start = nullptr;
    size_t size = 0;
};

struct PendingMpCmd {
    enum class Kind { HostAccept, JoinSession, ShowInvitePopup };
    Kind kind = Kind::HostAccept;
    uint32_t cookie = 0;
    uint32_t inviteId = 0;
    std::string hostIp;
    uint16_t hostPort = 0;
    std::string peerName;
    std::string sessionCode;
    std::string sessionName;
    std::string mode;
};

struct OutboundHttpPost {
    std::string path;
    std::string jsonBody;
};

Config g_cfg;
std::mutex g_logMutex;
FILE* g_logFile = nullptr;

std::mutex g_httpMapMutex;
std::unordered_map<HINTERNET, std::wstring> g_connOrigHost;
std::unordered_map<HINTERNET, std::wstring> g_reqInfo;
std::atomic<uint64_t> g_udpLogCount{0};
std::atomic<uint64_t> g_natnegLogCount{0};
std::atomic<uint16_t> g_netzUdpPort{0};
std::atomic<uintptr_t> g_netzSocket{static_cast<uintptr_t>(INVALID_SOCKET)};

std::mutex g_mpCmdMutex;
std::deque<PendingMpCmd> g_mpCmdQueue;
std::mutex g_outPostMutex;
std::deque<OutboundHttpPost> g_outPostQueue;
std::atomic<uint32_t> g_lastShownInviteId{0};

std::mutex g_dnsCacheMutex;
uint32_t g_cachedNatNegIpv4Net = 0; // network byte order

// Dynamically scanned game function pointers (ZERO hardcoded RVAs)
using PFN_LuaCFunc = int (__stdcall*)(void*);
using PFN_SendAuthenticateRequest = int (__cdecl*)(int playerIndex, const char* jsonBody);
using PFN_GetDIDLoginState = int (__cdecl*)();
using PFN_SetSignedIntoDisneyID = void (__thiscall*)(void* onlineMgr, uint32_t signedIn, uint32_t playerIndex);
using PFN_HandleNatNegCookie = void (__cdecl*)(int cookie, void* userdata);
using PFN_DirectJoin = void (__stdcall*)(const void* hostIpCString, uint32_t hostPort, uint32_t natCookie);
using PFN_CStringCtor = void* (__thiscall*)(void* self, const char* s);
using PFN_CStringDtor = void (__thiscall*)(void* self);
using PFN_CStringAssign = void* (__thiscall*)(void* self, const char* s);
using PFN_LuaToInteger = int (__cdecl*)(void* L, int idx);
using PFN_LuaTableCtor = void* (__thiscall*)(void* tbl, int arg0);
using PFN_LuaTableSetStr = void (__thiscall*)(void* tbl, const char* key, const char* val);
using PFN_LuaTableSetInt = void (__thiscall*)(void* tbl, const char* key, int val);
using PFN_ScreenDescCtor = void* (__thiscall*)(void* desc);
using PFN_ScreenDescDtor = void (__thiscall*)(void* desc);
using PFN_UIMgrAddScreen = int (__thiscall*)(void* mgr, void* desc);
using PFN_UIMgrCallScreenFunc = void (__thiscall*)(void* mgr, void* retRefOut, int handle, const char* fnName, void* argTbl, int extra0);
using PFN_LuaUnref = void (__cdecl*)(void* L, int ref);
using PFN_LuaGCheckCode = int (__cdecl*)(void* proto);
using PFN_InvItemGetState = uint8_t (__thiscall*)(void* invItem);
using PFN_LockGetState = uint8_t (__thiscall*)(void* lockObj, int playerSlot, uint8_t a2, uint8_t a3);

PFN_LuaCFunc g_fnInitiateDisneyID = nullptr;
PFN_LuaCFunc g_fnLuaReturnTrue = nullptr;
PFN_LuaCFunc g_origIsInviteAllowed = nullptr;
PFN_LuaCFunc g_origIsMultiplayerAllowed = nullptr;
PFN_LuaCFunc g_origLockGame = nullptr;
PFN_LuaCFunc g_origUnlockGame = nullptr;
PFN_LuaGCheckCode g_fnOrigLuaGCheckCode = nullptr;
PFN_LuaToInteger g_fnLuaToInteger = nullptr;
void** g_ppLockManager = nullptr;
PFN_InvItemGetState g_origInvItemGetState = nullptr;
PFN_LockGetState g_origLockGetState = nullptr;

uint8_t __fastcall Hook_InvItemGetState(void* self, void* /*edx*/) {
    uint8_t st = g_origInvItemGetState ? g_origInvItemGetState(self) : 0;
    if (g_cfg.unlockAllToys && st >= 1 && st <= 5) {
        return 6; // LockState_AVAILABLE (read-only virtual unlock; never writes to save)
    }
    return st;
}

uint8_t __fastcall Hook_LockGetState(void* self, void* /*edx*/, int playerSlot, uint8_t a2, uint8_t a3) {
    uint8_t st = g_origLockGetState ? g_origLockGetState(self, playerSlot, a2, a3) : 0;
    if (!g_cfg.unlockAllToys || st < 1 || st > 5) {
        return st;
    }
    // Preserve Play Set story/mission locks while inside a Play Set
    if (g_ppLockManager && *g_ppLockManager) {
        uint8_t inPlayset = *(reinterpret_cast<uint8_t*>(*g_ppLockManager) + 0x8D);
        uint32_t lockPlaysetHash = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(self) + 0x40);
        if (inPlayset != 0 && lockPlaysetHash != 0) {
            return st;
        }
    }
    return 6; // LockState_AVAILABLE (read-only virtual unlock; never writes to save)
}
PFN_SendAuthenticateRequest g_fnSendAuth = nullptr;
PFN_GetDIDLoginState g_fnGetDidState = nullptr;
void** g_ppOnlineManager = nullptr;
PFN_SetSignedIntoDisneyID g_fnSetSignedIntoDisneyID = nullptr;
PFN_HandleNatNegCookie g_fnHandleNatNegCookie = nullptr;
PFN_DirectJoin g_fnDirectJoin = nullptr;
PFN_CStringCtor g_fnCStringCtor = nullptr;
PFN_CStringDtor g_fnCStringDtor = nullptr;

// Dynamically scanned native GameInvitePopup UI helpers (ZERO hardcoded RVAs)
void** g_ppUIMgr = nullptr;
PFN_LuaTableCtor g_fnLuaTableCtor = nullptr;
PFN_LuaTableSetStr g_fnLuaTableSetStr = nullptr;
PFN_LuaTableSetInt g_fnLuaTableSetInt = nullptr;
PFN_ScreenDescCtor g_fnScreenDescCtor = nullptr;
PFN_ScreenDescDtor g_fnScreenDescDtor = nullptr;
PFN_CStringAssign g_fnCStringAssign = nullptr;
PFN_UIMgrAddScreen g_fnUIMgrAddScreen = nullptr;
PFN_UIMgrCallScreenFunc g_fnUIMgrCallScreenFunc = nullptr;
PFN_LuaUnref g_fnLuaUnref = nullptr;

bool g_modActive = false;
std::atomic<bool> g_stopThreads{false};
std::atomic<bool> g_reqStartLogin{false};
std::atomic<bool> g_waitAuthComplete{false};
std::atomic<uint64_t> g_configSeenTick{0};
std::atomic<bool> g_autoLoginTriggered{false};
std::atomic<int> g_autoLoginRetries{0};
std::atomic<int> g_crashLogCount{0};
std::atomic<HWND> g_gameHwnd{nullptr};
HMODULE g_exeModule = nullptr;
HANDLE g_hotkeyThread = nullptr;
HANDLE g_signalingThread = nullptr;

// Original IAT function pointers
using PFN_PeekMessageW     = decltype(&PeekMessageW);
using PFN_CreateWindowExW  = decltype(&CreateWindowExW);
using PFN_SetWindowPos     = decltype(&SetWindowPos);
using PFN_ShowWindow       = decltype(&ShowWindow);
using PFN_RegQueryValueExA = decltype(&RegQueryValueExA);
using PFN_CreateMutexA     = decltype(&CreateMutexA);
using PFN_GetProcAddress   = decltype(&GetProcAddress);
using PFN_SHGetFolderPathA = HRESULT (WINAPI*)(HWND, int, HANDLE, DWORD, LPSTR);
using PFN_D3D11CreateDeviceAndSwapChain = decltype(&D3D11CreateDeviceAndSwapChain);
using PFN_SwapChainSetFullscreenState = HRESULT (STDMETHODCALLTYPE*)(IDXGISwapChain*, BOOL, IDXGIOutput*);
using PFN_SwapChainGetFullscreenState = HRESULT (STDMETHODCALLTYPE*)(IDXGISwapChain*, BOOL*, IDXGIOutput**);

using PFN_WinHttpConnect     = decltype(&WinHttpConnect);
using PFN_WinHttpOpenRequest = decltype(&WinHttpOpenRequest);
using PFN_WinHttpSendRequest = decltype(&WinHttpSendRequest);
using PFN_WinHttpCloseHandle = decltype(&WinHttpCloseHandle);

using PFN_getaddrinfo   = INT (WSAAPI*)(PCSTR, PCSTR, const ADDRINFOA*, PADDRINFOA*);
using PFN_gethostbyname = hostent* (WSAAPI*)(const char*);
using PFN_bind          = int (WSAAPI*)(SOCKET, const sockaddr*, int);
using PFN_closesocket   = int (WSAAPI*)(SOCKET);
using PFN_sendto        = int (WSAAPI*)(SOCKET, const char*, int, int, const sockaddr*, int);
using PFN_recvfrom      = int (WSAAPI*)(SOCKET, char*, int, int, sockaddr*, int*);
using PFN_WSASendTo     = int (WSAAPI*)(SOCKET, LPWSABUF, DWORD, LPDWORD, DWORD, const sockaddr*, int, LPWSAOVERLAPPED, LPWSAOVERLAPPED_COMPLETION_ROUTINE);

PFN_PeekMessageW     orig_PeekMessageW = nullptr;
PFN_CreateWindowExW  orig_CreateWindowExW = nullptr;
PFN_SetWindowPos     orig_SetWindowPos = nullptr;
PFN_ShowWindow       orig_ShowWindow = nullptr;
PFN_RegQueryValueExA orig_RegQueryValueExA = nullptr;
PFN_CreateMutexA     orig_CreateMutexA = nullptr;
PFN_GetProcAddress   orig_GetProcAddress = nullptr;
PFN_SHGetFolderPathA orig_SHGetFolderPathA = nullptr;
PFN_D3D11CreateDeviceAndSwapChain orig_D3D11CreateDeviceAndSwapChain = nullptr;
PFN_SwapChainSetFullscreenState orig_SwapChainSetFullscreenState = nullptr;
PFN_SwapChainGetFullscreenState orig_SwapChainGetFullscreenState = nullptr;
std::atomic<bool> g_spoofedFullscreen{false};
std::atomic<int> g_fsBlockLogCount{0};

PFN_WinHttpConnect     orig_WinHttpConnect = nullptr;
PFN_WinHttpOpenRequest orig_WinHttpOpenRequest = nullptr;
PFN_WinHttpSendRequest orig_WinHttpSendRequest = nullptr;
PFN_WinHttpCloseHandle orig_WinHttpCloseHandle = nullptr;

PFN_getaddrinfo   orig_getaddrinfo = nullptr;
PFN_gethostbyname orig_gethostbyname = nullptr;
PFN_bind          orig_bind = nullptr;
PFN_closesocket   orig_closesocket = nullptr;
PFN_sendto        orig_sendto = nullptr;
PFN_recvfrom      orig_recvfrom = nullptr;
PFN_WSASendTo     orig_WSASendTo = nullptr;

void Logf(const char* fmt, ...);

std::string WideToUtf8(const wchar_t* ws) {
    if (!ws || !*ws) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, ws, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) return {};
    std::string out(static_cast<size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws, -1, &out[0], len, nullptr, nullptr);
    return out;
}

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    if (len <= 1) return {};
    std::wstring out(static_cast<size_t>(len - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &out[0], len);
    return out;
}

std::wstring ToLowerW(std::wstring s) {
    for (auto& ch : s) {
        if (ch >= L'A' && ch <= L'Z') ch = static_cast<wchar_t>(ch + (L'a' - L'A'));
    }
    return s;
}

std::string ToLowerA(std::string s) {
    for (auto& ch : s) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
    }
    return s;
}

std::string UrlEncode(const std::string& s) {
    static const char* kHex = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() * 2);
    for (unsigned char c : s) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[(c >> 4) & 0xF]);
            out.push_back(kHex[c & 0xF]);
        }
    }
    return out;
}

void FormatAddress(uintptr_t addr, char* out, size_t outSize) {
    HMODULE mod = nullptr;
    if (GetModuleHandleExA(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCSTR>(addr), &mod) && mod) {
        char path[MAX_PATH]{};
        GetModuleFileNameA(mod, path, MAX_PATH);
        const char* baseName = strrchr(path, '\\');
        baseName = baseName ? (baseName + 1) : path;
        uintptr_t rva = addr - reinterpret_cast<uintptr_t>(mod);
        if (mod == g_exeModule) {
            snprintf(out, outSize, "0x%08X (%s+0x%08X | StaticVA=0x%08X)",
                     static_cast<uint32_t>(addr), baseName,
                     static_cast<uint32_t>(rva), static_cast<uint32_t>(0x00400000u + rva));
        } else {
            snprintf(out, outSize, "0x%08X (%s+0x%08X)",
                     static_cast<uint32_t>(addr), baseName, static_cast<uint32_t>(rva));
        }
    } else {
        snprintf(out, outSize, "0x%08X", static_cast<uint32_t>(addr));
    }
}

void LogFatalException(const char* source, EXCEPTION_POINTERS* ep) {
    if (!ep || !ep->ExceptionRecord || !ep->ContextRecord) return;
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    bool isFatal = (code == EXCEPTION_ACCESS_VIOLATION ||
                    code == EXCEPTION_ILLEGAL_INSTRUCTION ||
                    code == EXCEPTION_INT_DIVIDE_BY_ZERO ||
                    code == EXCEPTION_STACK_OVERFLOW ||
                    code == EXCEPTION_PRIV_INSTRUCTION ||
                    code == EXCEPTION_ARRAY_BOUNDS_EXCEEDED ||
                    code == 0xC0000409u);
    if (!isFatal) return;
    if (g_crashLogCount.fetch_add(1) >= 5) return;

    const CONTEXT* c = ep->ContextRecord;
    char eipBuf[160]{};
    FormatAddress(static_cast<uintptr_t>(c->Eip), eipBuf, sizeof(eipBuf));

    Logf("================ [CRASH %s] ================", source);
    Logf("Code=0x%08lX | Thread=%lu | EIP=%s", code, GetCurrentThreadId(), eipBuf);
    if (code == EXCEPTION_ACCESS_VIOLATION && ep->ExceptionRecord->NumberParameters >= 2) {
        const char* op = (ep->ExceptionRecord->ExceptionInformation[0] == 0) ? "READ" :
                         (ep->ExceptionRecord->ExceptionInformation[0] == 1) ? "WRITE" : "EXEC";
        Logf("AccessViolation: %s @ 0x%08X", op, static_cast<uint32_t>(ep->ExceptionRecord->ExceptionInformation[1]));
    }
    Logf("EAX=0x%08lX EBX=0x%08lX ECX=0x%08lX EDX=0x%08lX", c->Eax, c->Ebx, c->Ecx, c->Edx);
    Logf("ESI=0x%08lX EDI=0x%08lX EBP=0x%08lX ESP=0x%08lX", c->Esi, c->Edi, c->Ebp, c->Esp);

    uintptr_t ebp = static_cast<uintptr_t>(c->Ebp);
    for (int f = 0; f < 12 && ebp >= 0x10000; ++f) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery(reinterpret_cast<void*>(ebp), &mbi, sizeof(mbi)) ||
            mbi.State != MEM_COMMIT ||
            (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) ||
            ebp + 8 > reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize) {
            break;
        }
        uint32_t nextEbp = *reinterpret_cast<uint32_t*>(ebp);
        uint32_t retAddr = *reinterpret_cast<uint32_t*>(ebp + 4);
        char retBuf[160]{};
        FormatAddress(retAddr, retBuf, sizeof(retBuf));
        Logf("  Frame[%d]: %s", f, retBuf);
        if (nextEbp <= ebp || nextEbp - ebp > 0x100000) break;
        ebp = nextEbp;
    }

    uintptr_t esp = static_cast<uintptr_t>(c->Esp);
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(reinterpret_cast<void*>(esp), &mbi, sizeof(mbi)) &&
        mbi.State == MEM_COMMIT &&
        !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) {
        uintptr_t end = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        for (int i = 0; i < 32 && esp + (i + 1) * 4 <= end; ++i) {
            uint32_t val = *reinterpret_cast<uint32_t*>(esp + i * 4);
            HMODULE mod = nullptr;
            if (val > 0x10000 &&
                GetModuleHandleExA(
                    GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                    reinterpret_cast<LPCSTR>(static_cast<uintptr_t>(val)), &mod) && mod) {
                char sBuf[160]{};
                FormatAddress(val, sBuf, sizeof(sBuf));
                Logf("  Stack[+0x%02X]: %s", i * 4, sBuf);
            }
        }
    }
    Logf("============================================");
}

LONG WINAPI VectoredCrashLogger(EXCEPTION_POINTERS* ep) {
    LogFatalException("VEH", ep);
    return EXCEPTION_CONTINUE_SEARCH;
}

LONG WINAPI UnhandledCrashLogger(EXCEPTION_POINTERS* ep) {
    LogFatalException("UEF", ep);
    return EXCEPTION_CONTINUE_SEARCH;
}

std::string EscapeJson(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '\\' || c == '"') out.push_back('\\');
        if (static_cast<unsigned char>(c) >= 0x20) out.push_back(c);
    }
    return out;
}

// Tiny zero-dependency JSON helpers for /api/v1/client/poll responses
std::string JsonExtractString(const std::string& json, const char* key) {
    std::string needle = std::string("\"") + key + "\"";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return {};
    pos = json.find(':', pos + needle.size());
    if (pos == std::string::npos) return {};
    pos = json.find('"', pos + 1);
    if (pos == std::string::npos) return {};
    std::string out;
    for (size_t i = pos + 1; i < json.size(); ++i) {
        if (json[i] == '\\' && i + 1 < json.size()) {
            out.push_back(json[++i]);
        } else if (json[i] == '"') {
            break;
        } else {
            out.push_back(json[i]);
        }
    }
    return out;
}

uint32_t JsonExtractUInt(const std::string& json, const char* key) {
    std::string needle = std::string("\"") + key + "\"";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return 0;
    pos = json.find(':', pos + needle.size());
    if (pos == std::string::npos) return 0;
    ++pos;
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '"')) ++pos;
    return static_cast<uint32_t>(strtoul(json.c_str() + pos, nullptr, 10));
}

uint32_t ResolveNatNegIpv4Net();

void EnqueueOutboundPost(std::string path, std::string jsonBody) {
    std::lock_guard<std::mutex> lk(g_outPostMutex);
    if (g_outPostQueue.size() < 32) {
        g_outPostQueue.push_back({std::move(path), std::move(jsonBody)});
    }
}

bool ShowNativeGameInvitePopup(const std::string& hostName, uint32_t inviteId) {
    if (!g_ppUIMgr || !*g_ppUIMgr || !g_fnLuaTableCtor || !g_fnLuaTableSetStr ||
        !g_fnLuaTableSetInt || !g_fnScreenDescCtor || !g_fnCStringAssign ||
        !g_fnUIMgrAddScreen || !g_fnUIMgrCallScreenFunc || !g_fnScreenDescDtor || !g_fnLuaUnref) {
        Logf("[INVITE] AVISO: Helpers nativos de GameInvitePopup indisponiveis (mgr=%p).", g_ppUIMgr);
        return false;
    }
    void* uiMgr = *g_ppUIMgr;
    uint8_t tbl[32]{};
    uint8_t desc[256]{};
    uint32_t retRef[2]{};

    g_fnLuaTableCtor(tbl, 0);
    g_fnLuaTableSetStr(tbl, "gameName", hostName.c_str());
    g_fnLuaTableSetInt(tbl, "gameID", static_cast<int>(inviteId));

    g_fnScreenDescCtor(desc);
    g_fnCStringAssign(desc + 0x40, "GameInvitePopup");
    *reinterpret_cast<int*>(desc + 0x6C) = 0; // playerNum = 0

    int handle = g_fnUIMgrAddScreen(uiMgr, desc);
    g_fnUIMgrCallScreenFunc(uiMgr, retRef, handle, "SetBody", tbl, 0);

    if (retRef[0]) {
        g_fnLuaUnref(reinterpret_cast<void*>(static_cast<uintptr_t>(retRef[0])),
                     static_cast<int>(retRef[1]));
    }
    g_fnScreenDescDtor(desc);
    uint32_t tblL = *reinterpret_cast<uint32_t*>(tbl);
    uint32_t tblR = *reinterpret_cast<uint32_t*>(tbl + 4);
    if (tblL) {
        g_fnLuaUnref(reinterpret_cast<void*>(static_cast<uintptr_t>(tblL)),
                     static_cast<int>(tblR));
    }

    g_lastShownInviteId.store(inviteId);
    Logf("[INVITE] GameInvitePopup NATIVO aberto no jogo! (de='%s', id=%u, handle=%d)",
         hostName.c_str(), inviteId, handle);
    return true;
}

// Native Pause Menu / Friends / Invite Lua Hooks (run on game's main UI thread)
void TriggerNativeOpenInvitePicker(const char* sourceName) {
    Logf("[INVITE-UI] Botao nativo '%s' clicado dentro do jogo! (user=%s, inst=%u)",
         sourceName, g_cfg.accountUser.c_str(), g_cfg.instanceId);
    std::string body = "{\"user\":\"" + EscapeJson(g_cfg.accountUser) +
                       "\",\"instance\":" + std::to_string(g_cfg.instanceId) +
                       ",\"action\":\"open_invite_picker\"}";
    EnqueueOutboundPost("/api/v1/client/ui_action", std::move(body));
}

int __stdcall Hook_UI_ViewFriends(void*) {
    TriggerNativeOpenInvitePicker("UI_ViewFriends");
    return 0;
}

int __stdcall Hook_UI_MakeOnlineInvite(void*) {
    TriggerNativeOpenInvitePicker("UI_MakeOnlineInvite");
    return 0;
}

int __stdcall Hook_UI_InviteToParty(void*) {
    TriggerNativeOpenInvitePicker("UI_InviteToParty");
    return 0;
}

int __stdcall Hook_UI_ViewInvitations(void*) {
    TriggerNativeOpenInvitePicker("UI_ViewInvitations");
    return 0;
}

int __stdcall Hook_UI_LockGame(void* L) {
    int rc = g_origLockGame ? g_origLockGame(L) : 0;
    Logf("[INVITE-UI] Botao nativo 'UI_LockGame' clicado -> sincronizando sala trancada com servidor...");
    std::string body = "{\"user\":\"" + EscapeJson(g_cfg.accountUser) +
                       "\",\"instance\":" + std::to_string(g_cfg.instanceId) +
                       ",\"action\":\"sync_lock\",\"locked\":true}";
    EnqueueOutboundPost("/api/v1/client/ui_action", std::move(body));
    return rc;
}

int __stdcall Hook_UI_UnlockGame(void* L) {
    int rc = g_origUnlockGame ? g_origUnlockGame(L) : 0;
    Logf("[INVITE-UI] Botao nativo 'UI_UnlockGame' clicado -> sincronizando sala desbloqueada com servidor...");
    std::string body = "{\"user\":\"" + EscapeJson(g_cfg.accountUser) +
                       "\",\"instance\":" + std::to_string(g_cfg.instanceId) +
                       ",\"action\":\"sync_lock\",\"locked\":false}";
    EnqueueOutboundPost("/api/v1/client/ui_action", std::move(body));
    return rc;
}

int __stdcall Hook_IsInviteAllowed(void* L) {
    if (g_fnLuaReturnTrue && g_netzUdpPort.load() > 0) {
        return g_fnLuaReturnTrue(L);
    }
    return g_origIsInviteAllowed ? g_origIsInviteAllowed(L) : 0;
}

int __stdcall Hook_IsMultiplayerAllowed(void* L) {
    if (g_fnLuaReturnTrue && g_netzUdpPort.load() > 0) {
        return g_fnLuaReturnTrue(L);
    }
    return g_origIsMultiplayerAllowed ? g_origIsMultiplayerAllowed(L) : 0;
}

// Intercepts Lua 5.1 luaU_undump -> luaG_checkcode(Proto* pt) right after LoadCode
// to unlock Scn_View_Friends ("Friends") in Pause -> Online/Multiplayer on PC IN MEMORY
// (zero modifications to game files on disk, so vanilla offline launches remain 100% untouched).
int __cdecl Hook_LuaGCheckCode(void* proto) {
    if (proto) {
        auto* raw = static_cast<uint8_t*>(proto);
        auto* code = *reinterpret_cast<uint32_t**>(raw + 0x0C);
        int sizecode = *reinterpret_cast<int*>(raw + 0x2C);
        if (code && sizecode >= 195 && sizecode <= 1024) {
            static const uint32_t kOnlineMpFriendsGate[6] = {
                0x00054285u, // GETGLOBAL R10 'build'
                0x0548C017u, // EQ 0 R10 'TOYBOX_TOGO'
                0x80014016u, // JMP +5 -> pc=178
                0x00020285u, // GETGLOBAL R10 'platform'
                0x05490057u, // EQ 1 R10 'TARGET_WIN32'
                0x80044016u, // JMP +17 -> pc=193 (skips Scn_View_Friends on PC)
            };
            for (int i = 0; i + 6 <= sizecode; ++i) {
                if (code[i] == kOnlineMpFriendsGate[0] &&
                    code[i + 1] == kOnlineMpFriendsGate[1] &&
                    code[i + 2] == kOnlineMpFriendsGate[2] &&
                    code[i + 3] == kOnlineMpFriendsGate[3] &&
                    code[i + 4] == kOnlineMpFriendsGate[4] &&
                    code[i + 5] == kOnlineMpFriendsGate[5]) {
                    code[i + 5] = 0x80008016u; // JMP +3 -> pc=178 (allow Scn_View_Friends!)
                    Logf("[PATCH] OK onlinemp_options.lua in-memory (pc=%d): Scn_View_Friends desbloqueado no Menu de Pausa!", i);
                    break;
                }
            }
        }
    }
    return g_fnOrigLuaGCheckCode ? g_fnOrigLuaGCheckCode(proto) : 1;
}

int __fastcall Hook_Game_AcceptGameInvite(void*, void*, void* L) {
    uint32_t invId = 0;
    if (L && g_fnLuaToInteger) {
        int raw = g_fnLuaToInteger(L, 1);
        if (raw > 0) invId = static_cast<uint32_t>(raw);
    }
    if (invId == 0) invId = g_lastShownInviteId.load();
    g_lastShownInviteId.store(0);
    Logf("[INVITE-UI] Jogador clicou SIM no GameInvitePopup nativo! Aceitando convite #%u...", invId);
    if (invId > 0) {
        std::string body = "{\"client_username\":\"" + EscapeJson(g_cfg.accountUser) +
                           "\",\"client_instance\":" + std::to_string(g_cfg.instanceId) +
                           ",\"relay_mode\":\"auto\",\"force_modpack\":true}";
        EnqueueOutboundPost("/api/v1/invites/" + std::to_string(invId) + "/accept", std::move(body));
    }
    return 0;
}

int __fastcall Hook_Game_DeclineGameInvite(void*, void*, void* L) {
    uint32_t invId = 0;
    if (L && g_fnLuaToInteger) {
        int raw = g_fnLuaToInteger(L, 1);
        if (raw > 0) invId = static_cast<uint32_t>(raw);
    }
    if (invId == 0) invId = g_lastShownInviteId.load();
    g_lastShownInviteId.store(0);
    Logf("[INVITE-UI] Jogador clicou NAO no GameInvitePopup nativo! Recusando convite #%u...", invId);
    if (invId > 0) {
        EnqueueOutboundPost("/api/v1/invites/" + std::to_string(invId) + "/decline", "{}");
    }
    return 0;
}

void ExecutePendingMultiplayerCmd() {
    PendingMpCmd cmd;
    bool hasCmd = false;
    {
        std::lock_guard<std::mutex> lk(g_mpCmdMutex);
        if (!g_mpCmdQueue.empty()) {
            cmd = std::move(g_mpCmdQueue.front());
            g_mpCmdQueue.pop_front();
            hasCmd = true;
        }
    }
    if (!hasCmd) return;

    if (cmd.kind == PendingMpCmd::Kind::HostAccept) {
        if (!g_fnHandleNatNegCookie) {
            Logf("[MP] ERRO: HandleNatNegCookie nao encontrado no executavel.");
            return;
        }
        Logf("[MP] MainThread -> HostAccept(cookie=%u, peer=%s, sala=%s) @ %p",
             cmd.cookie, cmd.peerName.c_str(), cmd.sessionCode.c_str(),
             reinterpret_cast<void*>(g_fnHandleNatNegCookie));
        g_fnHandleNatNegCookie(static_cast<int>(cmd.cookie), nullptr);
        Logf("[MP] HandleNatNegCookie disparado com sucesso!");
    } else if (cmd.kind == PendingMpCmd::Kind::JoinSession) {
        if (!g_fnDirectJoin || !g_fnCStringCtor || !g_fnCStringDtor) {
            Logf("[MP] ERRO: DirectJoin/CString nao encontrados (join=%p ctor=%p dtor=%p).",
                 reinterpret_cast<void*>(g_fnDirectJoin),
                 reinterpret_cast<void*>(g_fnCStringCtor),
                 reinterpret_cast<void*>(g_fnCStringDtor));
            return;
        }
        std::string targetIp = cmd.hostIp;
        // Remote-mode safety net: if connected to a remote NATNeg server and server sent 127.0.0.1,
        // substitute the resolved remote server IPv4 so DirectJoin never loops back to self.
        if ((targetIp == "127.0.0.1" || targetIp == "::1") &&
            !g_cfg.natnegHost.empty() &&
            g_cfg.natnegHost != L"127.0.0.1" &&
            _wcsicmp(g_cfg.natnegHost.c_str(), L"localhost") != 0) {
            in_addr resolved{};
            resolved.S_un.S_addr = ResolveNatNegIpv4Net();
            char ipBuf[INET_ADDRSTRLEN]{};
            if (inet_ntop(AF_INET, &resolved, ipBuf, sizeof(ipBuf)) && strcmp(ipBuf, "127.0.0.1") != 0) {
                Logf("[MP] Substituido targetIp loopback -> servidor remoto %s", ipBuf);
                targetIp = ipBuf;
            }
        }
        Logf("[MP] MainThread -> JoinSession(host=%s:%u, cookie=%u, sala=%s, modo=%s) @ %p",
             targetIp.c_str(), cmd.hostPort, cmd.cookie,
             cmd.sessionCode.c_str(), cmd.mode.c_str(),
             reinterpret_cast<void*>(g_fnDirectJoin));
        uint32_t hostStr[4]{};
        g_fnCStringCtor(hostStr, targetIp.c_str());
        g_fnDirectJoin(hostStr, static_cast<uint32_t>(cmd.hostPort), cmd.cookie);
        g_fnCStringDtor(hostStr);
        Logf("[MP] DirectJoin disparado com sucesso!");
    } else if (cmd.kind == PendingMpCmd::Kind::ShowInvitePopup) {
        if (g_configSeenTick.load() == 0) {
            // Game is still on boot splash; re-queue briefly until main UI is ready
            std::lock_guard<std::mutex> lk(g_mpCmdMutex);
            g_mpCmdQueue.push_back(std::move(cmd));
            return;
        }
        ShowNativeGameInvitePopup(cmd.peerName, cmd.inviteId);
    }
}

BOOL WINAPI Hook_PeekMessageW(LPMSG lpMsg, HWND hWnd, UINT wMsgFilterMin, UINT wMsgFilterMax, UINT wRemoveMsg) {
    // Runs on the game's main UI thread — safe for DID Auth, HandleNatNegCookie, and DirectJoin.
    if (g_cfg.autoLogin && !g_autoLoginTriggered.load() && g_fnSendAuth) {
        uint64_t cfgTick = g_configSeenTick.load();
        if (cfgTick > 0 && (GetTickCount64() - cfgTick) >= 1200) {
            if (!g_autoLoginTriggered.exchange(true)) {
                Logf("[AUTH] Auto-Login disparado apos config bootstrap...");
                g_reqStartLogin.store(true);
            }
        }
    }

    if (g_reqStartLogin.exchange(false) && g_fnSendAuth) {
        std::string json = "{\"grant_type\":\"password\",\"username\":\"" + EscapeJson(g_cfg.accountUser) +
                           "\",\"password\":\"" + EscapeJson(g_cfg.accountPass) + "\",\"language\":\"en-US\"}";
        Logf("[AUTH] MainThread -> SendAuthenticateRequest(0, user=%s)", g_cfg.accountUser.c_str());
        int rc = g_fnSendAuth(0, json.c_str());
        Logf("[AUTH] SendAuthenticateRequest retornou rc=%d (0=enviado)", rc);
        if (rc == 0) {
            g_waitAuthComplete.store(true);
        } else if (g_cfg.autoLogin && g_autoLoginRetries.fetch_add(1) < 5) {
            g_configSeenTick.store(GetTickCount64());
            g_autoLoginTriggered.store(false);
        }
    } else if (g_waitAuthComplete.load() && g_fnGetDidState) {
        int st = g_fnGetDidState();
        if (st == 2) {
            g_waitAuthComplete.store(false);
            if (g_ppOnlineManager && *g_ppOnlineManager && g_fnSetSignedIntoDisneyID) {
                Logf("[AUTH] DID LoginState=2 (SUCESSO)! Chamando OnlineManager::SetSignedIntoDisneyID(1, 0) (mgr=%p fn=%p)",
                     *g_ppOnlineManager, reinterpret_cast<void*>(g_fnSetSignedIntoDisneyID));
                g_fnSetSignedIntoDisneyID(*g_ppOnlineManager, 1, 0);
                Logf("[AUTH] OK IsSignedIntoDisneyID(0) ativado! Online pronto.");
            } else {
                Logf("[AUTH] AVISO: OnlineManager ou SetSignedIntoDisneyID nulo (ppMgr=%p fn=%p)",
                     g_ppOnlineManager, reinterpret_cast<void*>(g_fnSetSignedIntoDisneyID));
            }
        } else if (st == 3) {
            g_waitAuthComplete.store(false);
            Logf("[AUTH] ERRO: DID LoginState=3 (falha no login)");
        }
    }

    ExecutePendingMultiplayerCmd();

    return orig_PeekMessageW(lpMsg, hWnd, wMsgFilterMin, wMsgFilterMax, wRemoveMsg);
}

void Logf(const char* fmt, ...) {
    if (!g_cfg.enableLog && !g_cfg.enableConsole) return;

    SYSTEMTIME st{};
    GetLocalTime(&st);

    char msg[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    char line[4200];
    snprintf(line, sizeof(line), "[%02u:%02u:%02u.%03u] %s\n",
             st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, msg);

    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_logFile) {
        static constexpr size_t kMaxLogBytes = 2 * 1024 * 1024; // 2 MB hard safety cap
        static size_t s_logBytesWritten = 0;
        static bool s_logCapped = false;
        if (!s_logCapped) {
            size_t len = strlen(line);
            if (s_logBytesWritten + len > kMaxLogBytes) {
                fputs("[LOG] File size cap (2 MB) reached; suppressing further file logs.\n", g_logFile);
                fflush(g_logFile);
                s_logCapped = true;
            } else {
                fwrite(line, 1, len, g_logFile);
                fflush(g_logFile);
                s_logBytesWritten += len;
            }
        }
    }
    if (g_cfg.enableConsole) {
        fputs(line, stdout);
        fflush(stdout);
    }
}

std::wstring GetExeDirectory() {
    wchar_t buf[MAX_PATH]{};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    std::wstring p(buf);
    size_t pos = p.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? L"." : p.substr(0, pos);
}

bool GetEnvW(const wchar_t* name, std::wstring& out) {
    wchar_t buf[1024]{};
    DWORD n = GetEnvironmentVariableW(name, buf, 1024);
    if (n == 0 || n >= 1024) return false;
    out.assign(buf, n);
    return true;
}

void LoadConfigFromEnv() {
    std::wstring val;
    if (GetEnvW(L"IOR_BRIDGE_HOST", val) && !val.empty()) g_cfg.serverHost = val;
    if (GetEnvW(L"IOR_BRIDGE_PORT", val) && !val.empty()) {
        int p = _wtoi(val.c_str());
        if (p > 0 && p <= 65535) g_cfg.serverPort = static_cast<INTERNET_PORT>(p);
    }
    // Default NATNeg target follows bridge host + (port + 1), overridden explicitly for Remote Mode
    g_cfg.natnegHost = g_cfg.serverHost;
    g_cfg.natnegPort = static_cast<uint16_t>(g_cfg.serverPort + 1);
    if (GetEnvW(L"IOR_NATNEG_HOST", val) && !val.empty()) g_cfg.natnegHost = val;
    if (GetEnvW(L"IOR_NATNEG_PORT", val) && !val.empty()) {
        int p = _wtoi(val.c_str());
        if (p > 0 && p <= 65535) g_cfg.natnegPort = static_cast<uint16_t>(p);
    }

    if (GetEnvW(L"IOR_USE_HTTPS", val))       g_cfg.useHttps      = (val == L"1");
    if (GetEnvW(L"IOR_AUTO_LOGIN", val))      g_cfg.autoLogin     = (val != L"0");
    if (GetEnvW(L"IOR_UNLOCK_ALL_TOYS", val)) g_cfg.unlockAllToys = (val == L"1");
    if (GetEnvW(L"IOR_DEBUG_CONSOLE", val))   g_cfg.enableConsole = (val == L"1");
    if (GetEnvW(L"IOR_ENABLE_LOG", val))    g_cfg.enableLog     = (val != L"0");
    if (GetEnvW(L"IOR_LOG_PATH", val) && !val.empty()) g_cfg.logPathOverride = val;
    if (GetEnvW(L"IOR_ACCOUNT_USER", val) && !val.empty())  g_cfg.accountUser = WideToUtf8(val.c_str());
    if (GetEnvW(L"IOR_ACCOUNT_TOKEN", val) && !val.empty()) g_cfg.accountPass = WideToUtf8(val.c_str());

    if (GetEnvW(L"IOR_INSTANCE_ID", val) && !val.empty()) {
        int id = _wtoi(val.c_str());
        if (id >= 1 && id <= 16) g_cfg.instanceId = static_cast<uint32_t>(id);
    }
    if (GetEnvW(L"IOR_WINDOWED", val)) g_cfg.windowed = (val == L"1");
    if (GetEnvW(L"IOR_BORDERLESS", val)) g_cfg.borderless = (val == L"1");
    if (GetEnvW(L"IOR_WIN_X", val) && !val.empty()) g_cfg.winX = _wtoi(val.c_str());
    if (GetEnvW(L"IOR_WIN_Y", val) && !val.empty()) g_cfg.winY = _wtoi(val.c_str());
    if (GetEnvW(L"IOR_WIN_W", val) && !val.empty()) {
        int w = _wtoi(val.c_str());
        if (w >= 320) g_cfg.winW = w;
    }
    if (GetEnvW(L"IOR_WIN_H", val) && !val.empty()) {
        int h = _wtoi(val.c_str());
        if (h >= 240) g_cfg.winH = h;
    }
    if (GetEnvW(L"IOR_APPDATA_OVERRIDE", val) && !val.empty()) {
        g_cfg.appDataOverride = WideToUtf8(val.c_str());
    }
}

bool IsProcessAlive(DWORD pid) {
    if (pid == 0) return false;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    DWORD exitCode = 0;
    BOOL ok = GetExitCodeProcess(h, &exitCode);
    CloseHandle(h);
    return ok && exitCode == STILL_ACTIVE;
}

// Single-use, short-lived launch ticket used ONLY when DisneyInfinity3.exe requires UAC elevation.
// Supports simultaneous Slot 1 / Slot 2 tickets (.ior_launch_ticket_2, _1, or default).
bool TryConsumeLaunchTicket(const std::wstring& exeDir) {
    const wchar_t* kNames[] = {
        L"\\.ior_launch_ticket_2",
        L"\\.ior_launch_ticket_1",
        L"\\.ior_launch_ticket",
    };

    std::wstring ticketPath;
    ULONGLONG bestTime = 0;
    for (const wchar_t* suffix : kNames) {
        std::wstring cand = exeDir + suffix;
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (GetFileAttributesExW(cand.c_str(), GetFileExInfoStandard, &fad)) {
            ULARGE_INTEGER uli{};
            uli.LowPart = fad.ftLastWriteTime.dwLowDateTime;
            uli.HighPart = fad.ftLastWriteTime.dwHighDateTime;
            if (ticketPath.empty() || uli.QuadPart >= bestTime) {
                bestTime = uli.QuadPart;
                ticketPath = cand;
            }
        }
    }
    if (ticketPath.empty()) return false;

    wchar_t expBuf[64]{};
    GetPrivateProfileStringW(L"Ticket", L"ExpiresAt", L"0", expBuf, 64, ticketPath.c_str());
    int64_t expiresAt = _wcstoi64(expBuf, nullptr, 10);
    DWORD launcherPid = static_cast<DWORD>(GetPrivateProfileIntW(L"Ticket", L"LauncherPid", 0, ticketPath.c_str()));

    wchar_t hostBuf[256]{};
    wchar_t nnHostBuf[256]{};
    wchar_t logBuf[MAX_PATH]{};
    wchar_t userBuf[128]{};
    wchar_t tokBuf[256]{};
    wchar_t appDataBuf[MAX_PATH]{};

    GetPrivateProfileStringW(L"Ticket", L"Host", L"127.0.0.1", hostBuf, 256, ticketPath.c_str());
    int port       = GetPrivateProfileIntW(L"Ticket", L"Port", 28080, ticketPath.c_str());
    GetPrivateProfileStringW(L"Ticket", L"NatNegHost", hostBuf, nnHostBuf, 256, ticketPath.c_str());
    int nnPort     = GetPrivateProfileIntW(L"Ticket", L"NatNegPort", port + 1, ticketPath.c_str());
    int useHttps      = GetPrivateProfileIntW(L"Ticket", L"UseHTTPS", 0, ticketPath.c_str());
    int autoLogin     = GetPrivateProfileIntW(L"Ticket", L"AutoLogin", 1, ticketPath.c_str());
    int unlockAllToys = GetPrivateProfileIntW(L"Ticket", L"UnlockAllToys", 0, ticketPath.c_str());
    int dbgConsole    = GetPrivateProfileIntW(L"Ticket", L"DebugConsole", 0, ticketPath.c_str());
    int enableLog  = GetPrivateProfileIntW(L"Ticket", L"EnableLog", 1, ticketPath.c_str());
    int instId     = GetPrivateProfileIntW(L"Ticket", L"InstanceId", 1, ticketPath.c_str());
    int windowed   = GetPrivateProfileIntW(L"Ticket", L"Windowed", 0, ticketPath.c_str());
    int borderless = GetPrivateProfileIntW(L"Ticket", L"Borderless", 0, ticketPath.c_str());
    int winX       = static_cast<int>(GetPrivateProfileIntW(L"Ticket", L"WinX", 0, ticketPath.c_str()));
    int winY       = static_cast<int>(GetPrivateProfileIntW(L"Ticket", L"WinY", 0, ticketPath.c_str()));
    int winW       = static_cast<int>(GetPrivateProfileIntW(L"Ticket", L"WinW", 960, ticketPath.c_str()));
    int winH       = static_cast<int>(GetPrivateProfileIntW(L"Ticket", L"WinH", 720, ticketPath.c_str()));

    GetPrivateProfileStringW(L"Ticket", L"LogPath", L"", logBuf, MAX_PATH, ticketPath.c_str());
    GetPrivateProfileStringW(L"Ticket", L"User", L"Player1", userBuf, 128, ticketPath.c_str());
    GetPrivateProfileStringW(L"Ticket", L"Token", L"", tokBuf, 256, ticketPath.c_str());
    GetPrivateProfileStringW(L"Ticket", L"AppDataOverride", L"", appDataBuf, MAX_PATH, ticketPath.c_str());

    // Immediately consume (delete) this ticket so subsequent direct game launches stay 100% vanilla offline.
    DeleteFileW(ticketPath.c_str());

    int64_t nowUnix = static_cast<int64_t>(std::time(nullptr));
    if (expiresAt <= 0 || nowUnix > expiresAt || !IsProcessAlive(launcherPid)) {
        return false;
    }

    if (hostBuf[0]) g_cfg.serverHost = hostBuf;
    if (port > 0 && port <= 65535) g_cfg.serverPort = static_cast<INTERNET_PORT>(port);
    g_cfg.natnegHost = nnHostBuf[0] ? std::wstring(nnHostBuf) : g_cfg.serverHost;
    g_cfg.natnegPort = (nnPort > 0 && nnPort <= 65535)
        ? static_cast<uint16_t>(nnPort)
        : static_cast<uint16_t>(g_cfg.serverPort + 1);
    g_cfg.useHttps        = (useHttps != 0);
    g_cfg.autoLogin       = (autoLogin != 0);
    g_cfg.unlockAllToys   = (unlockAllToys != 0);
    g_cfg.enableConsole   = (dbgConsole != 0);
    g_cfg.enableLog       = (enableLog != 0);
    g_cfg.logPathOverride = logBuf;
    if (userBuf[0]) g_cfg.accountUser = WideToUtf8(userBuf);
    if (tokBuf[0])  g_cfg.accountPass = WideToUtf8(tokBuf);
    if (instId >= 1 && instId <= 16) g_cfg.instanceId = static_cast<uint32_t>(instId);
    g_cfg.windowed = (windowed != 0);
    g_cfg.borderless = (borderless != 0);
    g_cfg.winX = winX;
    g_cfg.winY = winY;
    if (winW >= 320) g_cfg.winW = winW;
    if (winH >= 240) g_cfg.winH = winH;
    if (appDataBuf[0]) g_cfg.appDataOverride = WideToUtf8(appDataBuf);
    return true;
}

bool ShouldRedirectHost(const std::wstring& host) {
    std::wstring h = ToLowerW(host);
    return h.find(L"disney.com") != std::wstring::npos ||
           h.find(L"akamaihd.net") != std::wstring::npos ||
           h.find(L"go.com") != std::wstring::npos;
}

bool ShouldRedirectDnsA(const char* host) {
    if (!host || !*host) return false;
    std::string h = ToLowerA(host);
    return h.find("natneg") != std::string::npos ||
           h.find("revival.local") != std::string::npos ||
           h.find("gamespy") != std::string::npos ||
           h.find("disney.com") != std::string::npos ||
           h.find("go.com") != std::string::npos;
}

uint32_t ResolveNatNegIpv4Net() {
    {
        std::lock_guard<std::mutex> lk(g_dnsCacheMutex);
        if (g_cachedNatNegIpv4Net != 0) return g_cachedNatNegIpv4Net;
    }
    std::string hostUtf8 = WideToUtf8(g_cfg.natnegHost.c_str());
    if (hostUtf8.empty()) hostUtf8 = "127.0.0.1";

    in_addr addr{};
    if (inet_pton(AF_INET, hostUtf8.c_str(), &addr) == 1) {
        uint32_t netIp = addr.S_un.S_addr;
        std::lock_guard<std::mutex> lk(g_dnsCacheMutex);
        g_cachedNatNegIpv4Net = netIp;
        return netIp;
    }

    if (orig_gethostbyname) {
        hostent* he = orig_gethostbyname(hostUtf8.c_str());
        if (he && he->h_addrtype == AF_INET && he->h_addr_list && he->h_addr_list[0]) {
            uint32_t netIp = 0;
            memcpy(&netIp, he->h_addr_list[0], 4);
            std::lock_guard<std::mutex> lk(g_dnsCacheMutex);
            g_cachedNatNegIpv4Net = netIp;
            return netIp;
        }
    }

    return htonl(INADDR_LOOPBACK);
}

// ---------------------------------------------------------------------------
// PE Section & Pattern / String-XREF Scanners (version-independent, ASLR-safe)
// ---------------------------------------------------------------------------
SectionSpan GetSectionSpan(HMODULE hMod, const char* secName) {
    auto* base = reinterpret_cast<uint8_t*>(hMod);
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return {};
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return {};

    auto* sec = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        char name[9]{};
        memcpy(name, sec->Name, 8);
        if (strcmp(name, secName) == 0) {
            return { base + sec->VirtualAddress, sec->Misc.VirtualSize };
        }
    }
    return {};
}

uint8_t* FindNullTerminatedString(const SectionSpan& sec, const char* str) {
    if (!sec.start || !str) return nullptr;
    size_t len = strlen(str);
    if (sec.size < len + 2) return nullptr;
    for (size_t i = 1; i + len < sec.size; ++i) {
        if (sec.start[i - 1] == 0 &&
            sec.start[i + len] == 0 &&
            memcmp(sec.start + i, str, len) == 0) {
            return sec.start + i;
        }
    }
    return nullptr;
}

uint8_t* FindPattern(const SectionSpan& sec, const uint8_t* pat, const char* mask) {
    if (!sec.start || !pat || !mask) return nullptr;
    size_t len = strlen(mask);
    if (sec.size < len) return nullptr;
    for (size_t i = 0; i + len <= sec.size; ++i) {
        bool ok = true;
        for (size_t j = 0; j < len; ++j) {
            if (mask[j] == 'x' && sec.start[i + j] != pat[j]) {
                ok = false;
                break;
            }
        }
        if (ok) return sec.start + i;
    }
    return nullptr;
}

uint32_t* FindLuaBindingSlot(const SectionSpan& textSec, const SectionSpan& rdataSec, const char* luaName) {
    uint8_t* strPtr = FindNullTerminatedString(rdataSec, luaName);
    if (!strPtr) return nullptr;
    uint32_t strAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(strPtr));

    for (size_t i = 8; i + 5 <= textSec.size; ++i) {
        if (textSec.start[i] == 0x68) {
            uint32_t imm = 0;
            memcpy(&imm, textSec.start + i + 1, 4);
            if (imm != strAddr) continue;

            if (textSec.start[i - 7] == 0xB8 &&
                textSec.start[i - 2] == 0x50 &&
                textSec.start[i - 1] == 0x56) {
                return reinterpret_cast<uint32_t*>(textSec.start + i - 6);
            }
            if (i >= 10 &&
                textSec.start[i - 9] == 0xB8 &&
                textSec.start[i - 4] == 0x51 &&
                textSec.start[i - 3] == 0x51 &&
                textSec.start[i - 2] == 0x50 &&
                textSec.start[i - 1] == 0x56) {
                return reinterpret_cast<uint32_t*>(textSec.start + i - 8);
            }
        }
    }
    return nullptr;
}

uint32_t* FindMemberLuaBindingSlot(const SectionSpan& textSec, const SectionSpan& rdataSec, const char* luaName) {
    uint8_t* strPtr = FindNullTerminatedString(rdataSec, luaName);
    if (!strPtr) return nullptr;
    uint32_t strAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(strPtr));

    for (size_t i = 16; i + 20 <= textSec.size; ++i) {
        if (textSec.start[i] != 0x68) continue;
        uint32_t imm = 0;
        memcpy(&imm, textSec.start + i + 1, 4);
        if (imm != strAddr) continue;

        // Pattern A (e.g. Game_AcceptGameInvite): push str; lea ecx,[esp+40h]; mov dword ptr [esp+3Ch], <fn>
        if (textSec.start[i + 5] == 0x8D && textSec.start[i + 6] == 0x4C && textSec.start[i + 7] == 0x24 &&
            textSec.start[i + 9] == 0xC7 && textSec.start[i + 10] == 0x44 && textSec.start[i + 11] == 0x24) {
            return reinterpret_cast<uint32_t*>(textSec.start + i + 13);
        }
        // Pattern B (e.g. Game_DeclineGameInvite): mov dword ptr [esp+38h], <fn>; mov [esp+30h], edx; push str
        if (textSec.start[i - 12] == 0xC7 && textSec.start[i - 11] == 0x44 && textSec.start[i - 10] == 0x24) {
            return reinterpret_cast<uint32_t*>(textSec.start + i - 8);
        }
    }
    return nullptr;
}

bool WriteProtectedBytes(void* addr, const void* data, size_t len) {
    DWORD oldProt = 0;
    if (!VirtualProtect(addr, len, PAGE_EXECUTE_READWRITE, &oldProt)) {
        return false;
    }
    memcpy(addr, data, len);
    FlushInstructionCache(GetCurrentProcess(), addr, len);
    VirtualProtect(addr, len, oldProt, &oldProt);
    return true;
}

// ---------------------------------------------------------------------------
// WinHTTP IAT Hooks (never hook async ReadData/ReceiveResponse)
// ---------------------------------------------------------------------------
HINTERNET WINAPI Hook_WinHttpConnect(
    HINTERNET hSession,
    LPCWSTR pswzServerName,
    INTERNET_PORT nServerPort,
    DWORD dwReserved)
{
    std::wstring origHost = pswzServerName ? pswzServerName : L"";
    LPCWSTR targetHost = pswzServerName;
    INTERNET_PORT targetPort = nServerPort;
    bool redirected = false;

    if (g_cfg.redirectEnabled && ShouldRedirectHost(origHost)) {
        targetHost = g_cfg.serverHost.c_str();
        targetPort = g_cfg.serverPort;
        redirected = true;
    }

    HINTERNET hConn = orig_WinHttpConnect(hSession, targetHost, targetPort, dwReserved);
    if (hConn) {
        std::lock_guard<std::mutex> lk(g_httpMapMutex);
        g_connOrigHost[hConn] = origHost;
    }

    Logf("[HTTP] Connect %s:%u -> %s%s:%u (handle=%p)",
         WideToUtf8(origHost.c_str()).c_str(), nServerPort,
         redirected ? "[REDIRECT] " : "",
         WideToUtf8(targetHost).c_str(), targetPort, hConn);
    return hConn;
}

HINTERNET WINAPI Hook_WinHttpOpenRequest(
    HINTERNET hConnect,
    LPCWSTR pwszVerb,
    LPCWSTR pwszObjectName,
    LPCWSTR pwszVersion,
    LPCWSTR pwszReferrer,
    LPCWSTR* ppwszAcceptTypes,
    DWORD dwFlags)
{
    std::wstring origHost;
    {
        std::lock_guard<std::mutex> lk(g_httpMapMutex);
        auto it = g_connOrigHost.find(hConnect);
        if (it != g_connOrigHost.end()) origHost = it->second;
    }

    DWORD flags = dwFlags;
    bool redirected = g_cfg.redirectEnabled && ShouldRedirectHost(origHost);
    if (redirected && !g_cfg.useHttps) {
        flags &= ~WINHTTP_FLAG_SECURE;
    }

    HINTERNET hReq = orig_WinHttpOpenRequest(
        hConnect, pwszVerb, pwszObjectName, pwszVersion, pwszReferrer, ppwszAcceptTypes, flags);

    if (hReq) {
        std::wstring verb = pwszVerb ? pwszVerb : L"GET";
        std::wstring path = pwszObjectName ? pwszObjectName : L"/";
        {
            std::lock_guard<std::mutex> lk(g_httpMapMutex);
            g_reqInfo[hReq] = verb + L" " + origHost + path;
        }
        if (redirected && !origHost.empty()) {
            std::wstring hdr = L"X-DI3-Orig-Host: " + origHost + L"\r\n";
            WinHttpAddRequestHeaders(hReq, hdr.c_str(), static_cast<DWORD>(-1L), WINHTTP_ADDREQ_FLAG_ADD);
        }
        if (ToLowerW(path).find(L"/coregames/config/") != std::wstring::npos && g_configSeenTick.load() == 0) {
            g_configSeenTick.store(GetTickCount64());
        }
        Logf("[HTTP] OpenRequest %s %s%s (flags=0x%08lX -> 0x%08lX, hReq=%p)",
             WideToUtf8(verb.c_str()).c_str(),
             WideToUtf8(origHost.c_str()).c_str(),
             WideToUtf8(path.c_str()).c_str(),
             dwFlags, flags, hReq);
    }
    return hReq;
}

BOOL WINAPI Hook_WinHttpSendRequest(
    HINTERNET hRequest,
    LPCWSTR lpszHeaders,
    DWORD dwHeadersLength,
    LPVOID lpOptional,
    DWORD dwOptionalLength,
    DWORD dwTotalLength,
    DWORD_PTR dwContext)
{
    std::string reqDesc;
    {
        std::lock_guard<std::mutex> lk(g_httpMapMutex);
        auto it = g_reqInfo.find(hRequest);
        if (it != g_reqInfo.end()) reqDesc = WideToUtf8(it->second.c_str());
    }

    std::string preview;
    if (lpOptional && dwOptionalLength > 0) {
        size_t n = (dwOptionalLength > 256) ? 256 : dwOptionalLength;
        preview.assign(reinterpret_cast<const char*>(lpOptional), n);
        for (char& c : preview) {
            if (static_cast<unsigned char>(c) < 32 || static_cast<unsigned char>(c) > 126) c = '.';
        }
    }

    Logf("[HTTP] SendRequest (%s) totalLen=%lu optLen=%lu body=\"%s\"",
         reqDesc.c_str(), dwTotalLength, dwOptionalLength, preview.c_str());

    return orig_WinHttpSendRequest(
        hRequest, lpszHeaders, dwHeadersLength, lpOptional, dwOptionalLength, dwTotalLength, dwContext);
}

BOOL WINAPI Hook_WinHttpCloseHandle(HINTERNET hInternet) {
    {
        std::lock_guard<std::mutex> lk(g_httpMapMutex);
        g_connOrigHost.erase(hInternet);
        g_reqInfo.erase(hInternet);
    }
    return orig_WinHttpCloseHandle(hInternet);
}

// ---------------------------------------------------------------------------
// WinSock IAT Hooks (DNS + NATNeg v4 Redirect + Quazal Net-Z UDP Tracking)
// ---------------------------------------------------------------------------
hostent* WSAAPI Hook_gethostbyname(const char* name) {
    if (name && ShouldRedirectDnsA(name)) {
        static thread_local hostent tl_he{};
        static thread_local in_addr tl_addr{};
        static thread_local char* tl_addrList[2]{};
        static thread_local char* tl_aliases[1]{};
        static thread_local char tl_name[256]{};

        uint32_t netIp = ResolveNatNegIpv4Net();
        tl_addr.S_un.S_addr = netIp;
        strncpy_s(tl_name, sizeof(tl_name), name, _TRUNCATE);
        tl_aliases[0] = nullptr;
        tl_addrList[0] = reinterpret_cast<char*>(&tl_addr);
        tl_addrList[1] = nullptr;

        tl_he.h_name = tl_name;
        tl_he.h_aliases = tl_aliases;
        tl_he.h_addrtype = AF_INET;
        tl_he.h_length = 4;
        tl_he.h_addr_list = tl_addrList;

        char ipStr[INET_ADDRSTRLEN]{};
        inet_ntop(AF_INET, &tl_addr, ipStr, sizeof(ipStr));
        Logf("[DNS] gethostbyname \"%s\" -> [REDIRECT] %s", name, ipStr);
        return &tl_he;
    }
    if (g_cfg.logSockets && name) {
        Logf("[DNS] gethostbyname \"%s\"", name);
    }
    return orig_gethostbyname(name);
}

INT WSAAPI Hook_getaddrinfo(PCSTR pNodeName, PCSTR pServiceName, const ADDRINFOA* pHints, PADDRINFOA* ppResult) {
    std::string targetHost;
    PCSTR actualNode = pNodeName;
    if (pNodeName && ShouldRedirectDnsA(pNodeName)) {
        targetHost = WideToUtf8(g_cfg.natnegHost.c_str());
        if (targetHost.empty()) targetHost = "127.0.0.1";
        actualNode = targetHost.c_str();
        Logf("[DNS] getaddrinfo \"%s\" -> [REDIRECT] \"%s\" service=\"%s\"",
             pNodeName, actualNode, pServiceName ? pServiceName : "");
    } else if (g_cfg.logSockets) {
        Logf("[DNS] getaddrinfo host=\"%s\" service=\"%s\"",
             pNodeName ? pNodeName : "", pServiceName ? pServiceName : "");
    }
    return orig_getaddrinfo(actualNode, pServiceName, pHints, ppResult);
}

int WSAAPI Hook_bind(SOCKET s, const sockaddr* name, int namelen) {
    int rc = orig_bind(s, name, namelen);
    if (rc == 0 && name && namelen >= static_cast<int>(sizeof(sockaddr_in)) && name->sa_family == AF_INET) {
        const auto* sin = reinterpret_cast<const sockaddr_in*>(name);
        uint16_t port = ntohs(sin->sin_port);
        if (port == 0) {
            sockaddr_in actual{};
            int alen = sizeof(actual);
            if (getsockname(s, reinterpret_cast<sockaddr*>(&actual), &alen) == 0) {
                port = ntohs(actual.sin_port);
            }
        }
        int sockType = 0;
        int optLen = sizeof(sockType);
        getsockopt(s, SOL_SOCKET, SO_TYPE, reinterpret_cast<char*>(&sockType), &optLen);

        static std::atomic<int> s_bindLogCnt{0};
        if (s_bindLogCnt.fetch_add(1) < 30) {
            Logf("[NET] bind(sock=0x%X, type=%d, port=%u) -> OK",
                 static_cast<unsigned>(s), sockType, port);
        }
        // Quazal Net-Z binds UDP in 9104..9603 (with fallback retries up to ~9750)
        if (sockType == SOCK_DGRAM && port >= 9100 && port <= 9750) {
            g_netzUdpPort.store(port);
            g_netzSocket.store(static_cast<uintptr_t>(s));
            Logf("[NET-Z] Socket Quazal Net-Z UDP aberto na porta :%u (sock=0x%X)",
                 port, static_cast<unsigned>(s));
        }
    }
    return rc;
}

int WSAAPI Hook_closesocket(SOCKET s) {
    if (s != INVALID_SOCKET && static_cast<uintptr_t>(s) == g_netzSocket.load()) {
        uint16_t oldPort = g_netzUdpPort.exchange(0);
        g_netzSocket.store(static_cast<uintptr_t>(INVALID_SOCKET));
        if (oldPort > 0) {
            Logf("[NET-Z] Socket Quazal Net-Z UDP fechado (porta :%u)", oldPort);
        }
    }
    return orig_closesocket(s);
}

int WSAAPI Hook_sendto(SOCKET s, const char* buf, int len, int flags, const sockaddr* to, int tolen) {
    if (to && tolen >= static_cast<int>(sizeof(sockaddr_in)) && to->sa_family == AF_INET) {
        const auto* sin = reinterpret_cast<const sockaddr_in*>(to);
        uint16_t dstPort = ntohs(sin->sin_port);
        if (dstPort == 27901) {
            sockaddr_in redir = *sin;
            redir.sin_addr.S_un.S_addr = ResolveNatNegIpv4Net();
            redir.sin_port = htons(g_cfg.natnegPort);
            uint8_t ptype = (buf && len >= 8) ? static_cast<uint8_t>(buf[7]) : 0xFF;
            if (g_natnegLogCount.fetch_add(1) < 120) {
                char ip[INET_ADDRSTRLEN]{};
                inet_ntop(AF_INET, &redir.sin_addr, ip, sizeof(ip));
                Logf("[NATNEG] sendto :27901 -> [REDIRECT] %s:%u (len=%d, type=0x%02X)",
                     ip, g_cfg.natnegPort, len, ptype);
            }
            return orig_sendto(s, buf, len, flags, reinterpret_cast<const sockaddr*>(&redir), sizeof(redir));
        }
        if (buf && len >= 12 && memcmp(buf, kNatNegMagic, 6) == 0 && g_natnegLogCount.fetch_add(1) < 120) {
            char ip[INET_ADDRSTRLEN]{};
            inet_ntop(AF_INET, const_cast<in_addr*>(&sin->sin_addr), ip, sizeof(ip));
            Logf("[NATNEG] sendto peer/relay -> %s:%u (len=%d, type=0x%02X)",
                 ip, dstPort, len, static_cast<uint8_t>(buf[7]));
        }
    }
    return orig_sendto(s, buf, len, flags, to, tolen);
}

int WSAAPI Hook_recvfrom(SOCKET s, char* buf, int len, int flags, sockaddr* from, int* fromlen) {
    int n = orig_recvfrom(s, buf, len, flags, from, fromlen);
    if (n >= 12 && buf && memcmp(buf, kNatNegMagic, 6) == 0 &&
        from && fromlen && *fromlen >= static_cast<int>(sizeof(sockaddr_in)) && from->sa_family == AF_INET) {
        auto* sin = reinterpret_cast<sockaddr_in*>(from);
        uint16_t srcPort = ntohs(sin->sin_port);
        uint8_t ptype = static_cast<uint8_t>(buf[7]);
        if (g_natnegLogCount.fetch_add(1) < 120) {
            char ip[INET_ADDRSTRLEN]{};
            inet_ntop(AF_INET, &sin->sin_addr, ip, sizeof(ip));
            Logf("[NATNEG] recvfrom %s:%u (len=%d, type=0x%02X)", ip, srcPort, n, ptype);
        }
        // Rewrite server source port back to 27901 so GameSpy SDK accepts server replies seamlessly
        if (srcPort == g_cfg.natnegPort && ptype != 0x07) {
            sin->sin_port = htons(27901);
        }
    }
    return n;
}

int WSAAPI Hook_WSASendTo(
    SOCKET s, LPWSABUF lpBuffers, DWORD dwBufferCount, LPDWORD lpNumberOfBytesSent,
    DWORD dwFlags, const sockaddr* lpTo, int iTolen, LPWSAOVERLAPPED lpOverlapped,
    LPWSAOVERLAPPED_COMPLETION_ROUTINE lpCompletionRoutine)
{
    if (lpTo && iTolen >= static_cast<int>(sizeof(sockaddr_in)) && lpTo->sa_family == AF_INET) {
        const auto* sin = reinterpret_cast<const sockaddr_in*>(lpTo);
        uint16_t dstPort = ntohs(sin->sin_port);
        if (dstPort == 27901) {
            sockaddr_in redir = *sin;
            redir.sin_addr.S_un.S_addr = ResolveNatNegIpv4Net();
            redir.sin_port = htons(g_cfg.natnegPort);
            return orig_WSASendTo(s, lpBuffers, dwBufferCount, lpNumberOfBytesSent, dwFlags,
                                  reinterpret_cast<const sockaddr*>(&redir), sizeof(redir),
                                  lpOverlapped, lpCompletionRoutine);
        }
        if (g_cfg.logSockets) {
            uint64_t idx = g_udpLogCount.fetch_add(1);
            if (idx < 60 || (idx % 200) == 0) {
                char ip[INET_ADDRSTRLEN]{};
                inet_ntop(AF_INET, const_cast<in_addr*>(&sin->sin_addr), ip, sizeof(ip));
                DWORD totalBytes = 0;
                for (DWORD i = 0; i < dwBufferCount; ++i) totalBytes += lpBuffers[i].len;
                Logf("[UDP] WSASendTo #%llu -> %s:%u (%lu bytes)",
                     static_cast<unsigned long long>(idx), ip, dstPort, totalBytes);
            }
        }
    }
    return orig_WSASendTo(s, lpBuffers, dwBufferCount, lpNumberOfBytesSent, dwFlags, lpTo, iTolen, lpOverlapped, lpCompletionRoutine);
}

// ---------------------------------------------------------------------------
// Solo 2-Instance Isolation & Side-by-Side Windowed Mode Hooks
// ---------------------------------------------------------------------------
HANDLE WINAPI Hook_CreateMutexA(LPSECURITY_ATTRIBUTES lpMutexAttributes, BOOL bInitialOwner, LPCSTR lpName) {
    if (g_cfg.instanceId > 1 && lpName && *lpName) {
        // Isolate ALL named single-instance mutexes created by DisneyInfinity3.exe
        // (both "OctaneApp" and the second GUID mutex "Infinity-...") per instance/PID
        // so 2 instances can run side-by-side in Solo Test Mode without colliding.
        char uniqueName[260]{};
        snprintf(uniqueName, sizeof(uniqueName), "%.200s_IOR_%u_%lu",
                 lpName, g_cfg.instanceId, static_cast<unsigned long>(GetCurrentProcessId()));
        HANDLE h = orig_CreateMutexA(lpMutexAttributes, bInitialOwner, uniqueName);
        DWORD err = GetLastError();
        if (!h) {
            h = orig_CreateMutexA(nullptr, FALSE, nullptr);
            err = ERROR_SUCCESS;
        }
        Logf("[SOLO-2X] CreateMutexA(\"%s\") -> \"%s\" (h=%p err=%lu)", lpName, uniqueName, h, err);
        SetLastError(err);
        return h;
    }
    return orig_CreateMutexA(lpMutexAttributes, bInitialOwner, lpName);
}

HRESULT WINAPI Hook_SHGetFolderPathA(HWND hwnd, int csidl, HANDLE hToken, DWORD dwFlags, LPSTR pszPath) {
    int baseId = csidl & 0xFF;
    // CSIDL_APPDATA = 0x001A (where DI3 stores saves/settings)
    if (g_cfg.instanceId > 1 && !g_cfg.appDataOverride.empty() && baseId == 0x1A && pszPath) {
        CreateDirectoryA(g_cfg.appDataOverride.c_str(), nullptr);
        strncpy_s(pszPath, MAX_PATH, g_cfg.appDataOverride.c_str(), _TRUNCATE);
        static std::atomic<int> s_logCnt{0};
        if (s_logCnt.fetch_add(1) < 5) {
            Logf("[SOLO-2X] SHGetFolderPathA(CSIDL=0x%X) -> isolado em \"%s\"", csidl, pszPath);
        }
        return S_OK;
    }
    return orig_SHGetFolderPathA(hwnd, csidl, hToken, dwFlags, pszPath);
}

HRESULT STDMETHODCALLTYPE Hook_SwapChainSetFullscreenState(
    IDXGISwapChain* self,
    BOOL Fullscreen,
    IDXGIOutput* pTarget)
{
    if (g_cfg.windowed) {
        if (Fullscreen) {
            g_spoofedFullscreen.store(true);
            if (g_fsBlockLogCount.fetch_add(1) < 3) {
                Logf("[DISPLAY] Intercepted SetFullscreenState(TRUE) -> keeping %s windowed swapchain!",
                     g_cfg.borderless ? "Borderless" : "Windowed");
            }
            return S_OK;
        } else {
            g_spoofedFullscreen.store(false);
            return S_OK;
        }
    }
    return orig_SwapChainSetFullscreenState
        ? orig_SwapChainSetFullscreenState(self, Fullscreen, pTarget)
        : S_OK;
}

HRESULT STDMETHODCALLTYPE Hook_SwapChainGetFullscreenState(
    IDXGISwapChain* self,
    BOOL* pFullscreen,
    IDXGIOutput** ppTarget)
{
    if (g_cfg.windowed && g_spoofedFullscreen.load()) {
        if (pFullscreen) *pFullscreen = TRUE;
        if (ppTarget) {
            *ppTarget = nullptr;
            if (self) {
                self->GetContainingOutput(ppTarget);
            }
        }
        return S_OK;
    }
    return orig_SwapChainGetFullscreenState
        ? orig_SwapChainGetFullscreenState(self, pFullscreen, ppTarget)
        : S_OK;
}

BOOL WINAPI Hook_ShowWindow(HWND hWnd, int nCmdShow) {
    if (g_cfg.windowed && g_cfg.borderless && hWnd && hWnd == g_gameHwnd.load()) {
        if (nCmdShow == SW_MINIMIZE || nCmdShow == SW_SHOWMINIMIZED ||
            nCmdShow == SW_SHOWMINNOACTIVE || nCmdShow == SW_FORCEMINIMIZE) {
            static std::atomic<int> s_showWinLogCount{0};
            if (s_showWinLogCount.fetch_add(1) < 5) {
                Logf("[DISPLAY] Blocked ShowWindow(nCmdShow=%d) minimize on Borderless window!", nCmdShow);
            }
            return TRUE;
        }
    }
    return orig_ShowWindow ? orig_ShowWindow(hWnd, nCmdShow) : ShowWindow(hWnd, nCmdShow);
}

HRESULT WINAPI Hook_D3D11CreateDeviceAndSwapChain(
    IDXGIAdapter* pAdapter,
    D3D_DRIVER_TYPE DriverType,
    HMODULE Software,
    UINT Flags,
    const D3D_FEATURE_LEVEL* pFeatureLevels,
    UINT FeatureLevels,
    UINT SDKVersion,
    const DXGI_SWAP_CHAIN_DESC* pSwapChainDesc,
    IDXGISwapChain** ppSwapChain,
    ID3D11Device** ppDevice,
    D3D_FEATURE_LEVEL* pFeatureLevel,
    ID3D11DeviceContext** ppImmediateContext)
{
    DXGI_SWAP_CHAIN_DESC descCopy{};
    const DXGI_SWAP_CHAIN_DESC* useDesc = pSwapChainDesc;
    if (g_cfg.windowed && pSwapChainDesc) {
        descCopy = *pSwapChainDesc;
        if (!descCopy.Windowed) {
            g_spoofedFullscreen.store(true);
        }
        descCopy.Windowed = TRUE;
        if (g_cfg.winW >= 320 && g_cfg.winH >= 240) {
            if (g_cfg.borderless) {
                descCopy.BufferDesc.Width = static_cast<UINT>(g_cfg.winW);
                descCopy.BufferDesc.Height = static_cast<UINT>(g_cfg.winH);
            } else if (descCopy.BufferDesc.Width > static_cast<UINT>(g_cfg.winW) ||
                       descCopy.BufferDesc.Height > static_cast<UINT>(g_cfg.winH)) {
                descCopy.BufferDesc.Width = static_cast<UINT>(g_cfg.winW);
                descCopy.BufferDesc.Height = static_cast<UINT>(g_cfg.winH);
            }
        }
        useDesc = &descCopy;
        if (descCopy.OutputWindow) {
            g_gameHwnd.store(descCopy.OutputWindow);
        }
        Logf("[DISPLAY] D3D11CreateDeviceAndSwapChain -> Windowed=TRUE, Borderless=%d (%ux%u, outHwnd=%p)",
             g_cfg.borderless ? 1 : 0, descCopy.BufferDesc.Width, descCopy.BufferDesc.Height, descCopy.OutputWindow);
    }
    HRESULT hr = orig_D3D11CreateDeviceAndSwapChain(
        pAdapter, DriverType, Software, Flags, pFeatureLevels, FeatureLevels,
        SDKVersion, useDesc, ppSwapChain, ppDevice, pFeatureLevel, ppImmediateContext);
    if (SUCCEEDED(hr) && g_cfg.windowed && ppSwapChain && *ppSwapChain) {
        // Hook BOTH SetFullscreenState (vtable[10]) AND GetFullscreenState (vtable[11])
        // so the swapchain stays truly windowed without making the engine's render loop spin!
        auto** vtable = *reinterpret_cast<void***>(*ppSwapChain);
        if (vtable) {
            DWORD oldProt = 0;
            if (VirtualProtect(&vtable[10], sizeof(void*) * 2, PAGE_READWRITE, &oldProt)) {
                if (vtable[10] != reinterpret_cast<void*>(&Hook_SwapChainSetFullscreenState)) {
                    if (!orig_SwapChainSetFullscreenState) {
                        orig_SwapChainSetFullscreenState =
                            reinterpret_cast<PFN_SwapChainSetFullscreenState>(vtable[10]);
                    }
                    vtable[10] = reinterpret_cast<void*>(&Hook_SwapChainSetFullscreenState);
                }
                if (vtable[11] != reinterpret_cast<void*>(&Hook_SwapChainGetFullscreenState)) {
                    if (!orig_SwapChainGetFullscreenState) {
                        orig_SwapChainGetFullscreenState =
                            reinterpret_cast<PFN_SwapChainGetFullscreenState>(vtable[11]);
                    }
                    vtable[11] = reinterpret_cast<void*>(&Hook_SwapChainGetFullscreenState);
                }
                VirtualProtect(&vtable[10], sizeof(void*) * 2, oldProt, &oldProt);
                Logf("[DISPLAY] Hooked IDXGISwapChain SetFullscreenState=%p GetFullscreenState=%p",
                     reinterpret_cast<void*>(orig_SwapChainSetFullscreenState),
                     reinterpret_cast<void*>(orig_SwapChainGetFullscreenState));
            }
        }
    }
    return hr;
}

FARPROC WINAPI Hook_GetProcAddress(HMODULE hModule, LPCSTR lpProcName) {
    FARPROC orig = orig_GetProcAddress(hModule, lpProcName);
    if (!orig || !lpProcName || reinterpret_cast<uintptr_t>(lpProcName) <= 0xFFFFu) {
        return orig;
    }
    if (g_cfg.instanceId > 1 && !g_cfg.appDataOverride.empty() && strcmp(lpProcName, "SHGetFolderPathA") == 0) {
        orig_SHGetFolderPathA = reinterpret_cast<PFN_SHGetFolderPathA>(orig);
        Logf("[SOLO-2X] GetProcAddress(\"SHGetFolderPathA\") interceptado -> isolamento de saves ativo!");
        return reinterpret_cast<FARPROC>(&Hook_SHGetFolderPathA);
    }
    if (g_cfg.windowed && strcmp(lpProcName, "D3D11CreateDeviceAndSwapChain") == 0) {
        orig_D3D11CreateDeviceAndSwapChain = reinterpret_cast<PFN_D3D11CreateDeviceAndSwapChain>(orig);
        Logf("[SOLO-2X] GetProcAddress(\"D3D11CreateDeviceAndSwapChain\") interceptado -> modo janela forcado!");
        return reinterpret_cast<FARPROC>(&Hook_D3D11CreateDeviceAndSwapChain);
    }
    return orig;
}

LSTATUS WINAPI Hook_RegQueryValueExA(
    HKEY hKey, LPCSTR lpValueName, LPDWORD lpReserved,
    LPDWORD lpType, LPBYTE lpData, LPDWORD lpcbData)
{
    if (g_cfg.windowed && lpValueName && lpData && lpcbData && *lpcbData >= sizeof(DWORD)) {
        DWORD spoof = 0;
        bool match = false;
        if (_stricmp(lpValueName, "window pos x") == 0) {
            spoof = static_cast<DWORD>(g_cfg.winX);
            match = true;
        } else if (_stricmp(lpValueName, "window pos y") == 0) {
            spoof = static_cast<DWORD>(g_cfg.winY);
            match = true;
        } else if (_stricmp(lpValueName, "window width") == 0) {
            spoof = static_cast<DWORD>(g_cfg.winW);
            match = true;
        } else if (_stricmp(lpValueName, "window height") == 0) {
            spoof = static_cast<DWORD>(g_cfg.winH);
            match = true;
        } else if (_stricmp(lpValueName, "save size and position") == 0) {
            spoof = 0; // Never overwrite the user's normal Registry coordinates during Solo 2-Instance
            match = true;
        } else if (_stricmp(lpValueName, "fullscreen") == 0) {
            spoof = 0;
            match = true;
        }
        if (match) {
            if (lpType) *lpType = REG_DWORD;
            memcpy(lpData, &spoof, sizeof(DWORD));
            *lpcbData = sizeof(DWORD);
            return ERROR_SUCCESS;
        }
    }
    return orig_RegQueryValueExA(hKey, lpValueName, lpReserved, lpType, lpData, lpcbData);
}

HWND WINAPI Hook_CreateWindowExW(
    DWORD dwExStyle, LPCWSTR lpClassName, LPCWSTR lpWindowName, DWORD dwStyle,
    int X, int Y, int nWidth, int nHeight, HWND hWndParent, HMENU hMenu, HINSTANCE hInstance, LPVOID lpParam)
{
    if (g_cfg.windowed && hWndParent == nullptr && lpWindowName) {
        std::wstring titleW(lpWindowName);
        std::wstring lowerTitle = ToLowerW(titleW);
        if (lowerTitle.find(L"infinity") != std::wstring::npos || lowerTitle.find(L"disney") != std::wstring::npos) {
            std::wstring customTitle = (g_cfg.instanceId > 1)
                ? (L"Disney Infinity 3.0 — [" + Utf8ToWide(g_cfg.accountUser) +
                   L"] (Instance " + std::to_wstring(g_cfg.instanceId) + L")")
                : titleW;
            DWORD newExStyle = dwExStyle & ~WS_EX_TOPMOST;
            DWORD newStyle = g_cfg.borderless
                ? (WS_POPUP | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN)
                : ((dwStyle & ~WS_POPUP) | WS_OVERLAPPEDWINDOW | WS_VISIBLE);
            HWND hwnd = orig_CreateWindowExW(
                newExStyle, lpClassName, customTitle.c_str(), newStyle,
                g_cfg.winX, g_cfg.winY, g_cfg.winW, g_cfg.winH,
                hWndParent, hMenu, hInstance, lpParam);
            if (hwnd) {
                g_gameHwnd.store(hwnd);
                Logf("[DISPLAY] CreateWindowExW (%s) -> (%d,%d %dx%d) hwnd=%p",
                     g_cfg.borderless ? "Borderless" : "Windowed",
                     g_cfg.winX, g_cfg.winY, g_cfg.winW, g_cfg.winH, hwnd);
            }
            return hwnd;
        }
    }
    return orig_CreateWindowExW(dwExStyle, lpClassName, lpWindowName, dwStyle, X, Y, nWidth, nHeight, hWndParent, hMenu, hInstance, lpParam);
}

BOOL WINAPI Hook_SetWindowPos(HWND hWnd, HWND hWndInsertAfter, int X, int Y, int cx, int cy, UINT uFlags) {
    if (g_cfg.windowed && hWnd && hWnd == g_gameHwnd.load()) {
        if (g_cfg.borderless) {
            if (hWndInsertAfter == HWND_TOPMOST) hWndInsertAfter = HWND_NOTOPMOST;
            if (!(uFlags & SWP_NOSIZE) || !(uFlags & SWP_NOMOVE)) {
                X = g_cfg.winX;
                Y = g_cfg.winY;
                cx = g_cfg.winW;
                cy = g_cfg.winH;
            }
        } else {
            int scrW = GetSystemMetrics(SM_CXSCREEN);
            int scrH = GetSystemMetrics(SM_CYSCREEN);
            // Prevent exclusive-fullscreen takeover; keep normal windowed drag/move working
            if ((!(uFlags & SWP_NOSIZE) && (cx >= scrW - 16 || cy >= scrH - 40)) ||
                hWndInsertAfter == HWND_TOPMOST) {
                hWndInsertAfter = HWND_NOTOPMOST;
                X = g_cfg.winX;
                Y = g_cfg.winY;
                cx = g_cfg.winW;
                cy = g_cfg.winH;
                uFlags &= ~(SWP_NOSIZE | SWP_NOMOVE);
            }
        }
    }
    return orig_SetWindowPos(hWnd, hWndInsertAfter, X, Y, cx, cy, uFlags);
}

// ---------------------------------------------------------------------------
// Generic IAT Patcher (supports BOTH import-by-name AND import-by-ordinal, e.g. WS2_32.dll!)
// ---------------------------------------------------------------------------
bool HookIAT(HMODULE hMod, const char* targetDll, const char* targetFunc, void* hookFn, void** origOut) {
    if (!hMod) return false;
    auto* base = reinterpret_cast<uint8_t*>(hMod);
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;

    auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return false;

    HMODULE hTargetDll = GetModuleHandleA(targetDll);
    void* targetProc = hTargetDll ? reinterpret_cast<void*>(GetProcAddress(hTargetDll, targetFunc)) : nullptr;

    auto* desc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress);
    for (; desc->Name != 0; ++desc) {
        const char* dllName = reinterpret_cast<const char*>(base + desc->Name);
        if (_stricmp(dllName, targetDll) != 0) continue;

        auto* origThunk = reinterpret_cast<IMAGE_THUNK_DATA*>(
            base + (desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk));
        auto* firstThunk = reinterpret_cast<IMAGE_THUNK_DATA*>(base + desc->FirstThunk);

        for (; origThunk->u1.AddressOfData != 0; ++origThunk, ++firstThunk) {
            bool matched = false;
            if (IMAGE_SNAP_BY_ORDINAL(origThunk->u1.Ordinal)) {
                if (targetProc) {
                    if (reinterpret_cast<void*>(firstThunk->u1.Function) == targetProc) {
                        matched = true;
                    } else if (hTargetDll) {
                        WORD ord = static_cast<WORD>(IMAGE_ORDINAL(origThunk->u1.Ordinal));
                        void* ordProc = reinterpret_cast<void*>(GetProcAddress(hTargetDll, MAKEINTRESOURCEA(ord)));
                        if (ordProc == targetProc) matched = true;
                    }
                }
            } else {
                auto* imp = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + origThunk->u1.AddressOfData);
                if (strcmp(reinterpret_cast<const char*>(imp->Name), targetFunc) == 0) {
                    matched = true;
                }
            }
            if (!matched) continue;

            DWORD oldProt = 0;
            if (!VirtualProtect(&firstThunk->u1.Function, sizeof(void*), PAGE_READWRITE, &oldProt)) {
                return false;
            }
            if (origOut) *origOut = reinterpret_cast<void*>(firstThunk->u1.Function);
            firstThunk->u1.Function = reinterpret_cast<ULONG_PTR>(hookFn);
            VirtualProtect(&firstThunk->u1.Function, sizeof(void*), oldProt, &oldProt);
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// Dynamic Pattern/XREF Runtime Patches (ZERO hardcoded RVAs)
// ---------------------------------------------------------------------------
void ApplyDynamicPatches(HMODULE exeMod) {
    SectionSpan textSec  = GetSectionSpan(exeMod, ".text");
    SectionSpan rdataSec = GetSectionSpan(exeMod, ".rdata");
    if (!textSec.start || !rdataSec.start) {
        Logf("[PATCH] ERRO: secoes .text/.rdata nao encontradas.");
        return;
    }

    // 1. UI_IsTOGOOfflineGame -> redirect registration pointer to UI_IsPlalaGame's return-false handler
    if (g_cfg.patchTogoOffline) {
        uint32_t* plalaSlot = FindLuaBindingSlot(textSec, rdataSec, "UI_IsPlalaGame");
        uint32_t* togoSlot  = FindLuaBindingSlot(textSec, rdataSec, "UI_IsTOGOOfflineGame");
        if (plalaSlot && togoSlot) {
            uint32_t fnFalse = *plalaSlot;
            uint32_t oldFn   = *togoSlot;
            if (WriteProtectedBytes(togoSlot, &fnFalse, sizeof(fnFalse))) {
                Logf("[PATCH] OK UI_IsTOGOOfflineGame=false (slot=%p: 0x%08X -> 0x%08X)", togoSlot, oldFn, fnFalse);
            }
        } else {
            Logf("[PATCH] SKIP UI_IsTOGOOfflineGame: binding nao encontrado");
        }
    }

    // 2. UI_CheckCCSignIn -> redirect stub to UI_InitiateDisneyID
    if (g_cfg.enableDisneyIdSignIn) {
        uint32_t* initDidSlot = FindLuaBindingSlot(textSec, rdataSec, "UI_InitiateDisneyID");
        uint32_t* checkCcSlot = FindLuaBindingSlot(textSec, rdataSec, "UI_CheckCCSignIn");
        if (initDidSlot) {
            g_fnInitiateDisneyID = reinterpret_cast<PFN_LuaCFunc>(static_cast<uintptr_t>(*initDidSlot));
        }
        if (initDidSlot && checkCcSlot) {
            uint32_t fnInitDid = *initDidSlot;
            uint32_t oldFn     = *checkCcSlot;
            if (WriteProtectedBytes(checkCcSlot, &fnInitDid, sizeof(fnInitDid))) {
                Logf("[PATCH] OK UI_CheckCCSignIn -> UI_InitiateDisneyID (slot=%p: 0x%08X -> 0x%08X)", checkCcSlot, oldFn, fnInitDid);
            }
        } else {
            Logf("[PATCH] SKIP UI_CheckCCSignIn: binding nao encontrado");
        }
    }

    // 3. IsOnlineCore via AOB pattern
    if (g_cfg.forceIsOnline) {
        const uint8_t pat[] = {
            0x83, 0x3D, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x74, 0x0F,
            0xE8, 0x00, 0x00, 0x00, 0x00,
            0x84, 0xC0,
            0x74, 0x06,
            0xB8, 0x01, 0x00, 0x00, 0x00,
            0xC3,
            0x33, 0xC0,
            0xC3
        };
        const char* mask = "xx????xxxx????xxxxxxxxxxxxx";
        uint8_t* fn = FindPattern(textSec, pat, mask);
        if (fn) {
            const uint8_t repl[] = {0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3};
            if (WriteProtectedBytes(fn, repl, sizeof(repl))) {
                Logf("[PATCH] OK ForceIsOnline (AOB) @ %p", fn);
            }
        } else {
            Logf("[PATCH] SKIP ForceIsOnline: AOB nao encontrado");
        }
    }

    // 4. VerifyInfSig via "X-Inf-Sig" string XREF
    if (g_cfg.acceptCustomServerSig && g_cfg.redirectEnabled) {
        uint8_t* sigStr = FindNullTerminatedString(rdataSec, "X-Inf-Sig");
        uint8_t* verifyFn = nullptr;
        if (sigStr) {
            uint32_t strAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(sigStr));
            for (size_t i = 0x80; i + 5 <= textSec.size; ++i) {
                if (textSec.start[i] == 0x68) {
                    uint32_t imm = 0;
                    memcpy(&imm, textSec.start + i + 1, 4);
                    if (imm != strAddr) continue;
                    for (size_t back = 16; back <= 0x80; ++back) {
                        uint8_t* p = textSec.start + i - back;
                        if (p[0] == 0x64 && p[1] == 0xA1 && p[2] == 0x00 && p[3] == 0x00 &&
                            p[6] == 0x6A && p[7] == 0xFF && p[8] == 0x68 &&
                            p[13] == 0x50 && p[14] == 0x64 && p[15] == 0x89 && p[16] == 0x25) {
                            verifyFn = p;
                            break;
                        }
                    }
                    if (verifyFn) break;
                }
            }
        }
        if (verifyFn) {
            const uint8_t repl[] = {0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3};
            if (WriteProtectedBytes(verifyFn, repl, sizeof(repl))) {
                Logf("[PATCH] OK AcceptCustomServerSig (X-Inf-Sig XREF -> %p)", verifyFn);
            }
        } else {
            Logf("[PATCH] SKIP AcceptCustomServerSig: VerifyInfSig nao encontrado via XREF");
        }
    }

    // 5. Locate SendAuthenticateRequest dynamically via "%sauthenticate" XREF
    {
        uint8_t* authStr = FindNullTerminatedString(rdataSec, "%sauthenticate");
        uint8_t* authFn = nullptr;
        if (authStr) {
            uint32_t strAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(authStr));
            for (size_t i = 0x140; i + 5 <= textSec.size; ++i) {
                if (textSec.start[i] == 0x68) {
                    uint32_t imm = 0;
                    memcpy(&imm, textSec.start + i + 1, 4);
                    if (imm != strAddr) continue;
                    for (size_t back = 16; back <= 0x140; ++back) {
                        uint8_t* p = textSec.start + i - back;
                        if (p[0] == 0x64 && p[1] == 0xA1 && p[2] == 0x00 && p[3] == 0x00 &&
                            p[6] == 0x6A && p[7] == 0xFF && p[8] == 0x68 &&
                            p[13] == 0x50 && p[14] == 0x64 && p[15] == 0x89 && p[16] == 0x25) {
                            authFn = p;
                            break;
                        }
                    }
                    if (authFn) break;
                }
            }
        }
        if (authFn) {
            g_fnSendAuth = reinterpret_cast<PFN_SendAuthenticateRequest>(authFn);
            Logf("[SCAN] OK SendAuthenticateRequest (%sauthenticate XREF -> %p)", "%s", authFn);
        } else {
            Logf("[SCAN] SKIP SendAuthenticateRequest nao encontrado via XREF");
        }
    }

    // 6. Locate GetDIDLoginState, OnlineManager**, and OnlineManager::SetSignedIntoDisneyID
    {
        uint8_t* strPtr = FindNullTerminatedString(rdataSec, "UI_CheckForLoginResult");
        uint8_t* fnCheck = nullptr;
        if (strPtr) {
            uint32_t strAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(strPtr));
            for (size_t i = 8; i + 5 <= textSec.size; ++i) {
                if (textSec.start[i] == 0x68) {
                    uint32_t imm = 0;
                    memcpy(&imm, textSec.start + i + 1, 4);
                    if (imm != strAddr) continue;
                    if (textSec.start[i - 7] == 0xB8 && textSec.start[i - 2] == 0x33 && textSec.start[i - 1] == 0xC9) {
                        uint32_t fnAddr = 0;
                        memcpy(&fnAddr, textSec.start + i - 6, 4);
                        fnCheck = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(fnAddr));
                        break;
                    }
                }
            }
        }
        if (fnCheck && fnCheck >= textSec.start && fnCheck + 0x850 < textSec.start + textSec.size) {
            if (fnCheck[0x1B] == 0xE8) {
                int32_t rel = 0;
                memcpy(&rel, fnCheck + 0x1C, 4);
                uintptr_t getStateAddr = reinterpret_cast<uintptr_t>(fnCheck + 0x1B + 5) + rel;
                g_fnGetDidState = reinterpret_cast<PFN_GetDIDLoginState>(getStateAddr);
            }
            for (size_t k = 0; k < 0x850; ++k) {
                if (fnCheck[k] == 0x8B && fnCheck[k + 1] == 0x0D &&
                    fnCheck[k + 6] == 0x53 && fnCheck[k + 7] == 0x6A &&
                    fnCheck[k + 8] == 0x01 && fnCheck[k + 9] == 0xE8) {
                    uint32_t mgrPtr = 0;
                    int32_t rel = 0;
                    memcpy(&mgrPtr, fnCheck + k + 2, 4);
                    memcpy(&rel, fnCheck + k + 10, 4);
                    g_ppOnlineManager = reinterpret_cast<void**>(static_cast<uintptr_t>(mgrPtr));
                    uintptr_t setAddr = reinterpret_cast<uintptr_t>(fnCheck + k + 9 + 5) + rel;
                    g_fnSetSignedIntoDisneyID = reinterpret_cast<PFN_SetSignedIntoDisneyID>(setAddr);
                    break;
                }
            }
            Logf("[SCAN] OK LoginResult: Check=%p GetState=%p OnlineMgr**=%p SetSignedIn=%p",
                 fnCheck, g_fnGetDidState, g_ppOnlineManager, reinterpret_cast<void*>(g_fnSetSignedIntoDisneyID));
        } else {
            Logf("[SCAN] SKIP UI_CheckForLoginResult nao encontrado");
        }
    }

    // 7. Fix Avalanche engine WinHTTP async race
    {
        const uint8_t pat[] = {
            0x8B, 0xC8,
            0xE8, 0x00, 0x00, 0x00, 0x00,
            0x8B, 0xF0,
            0x83, 0x7E, 0x18, 0x00,
            0x74, 0x00,
            0x83, 0x7E, 0x38, 0xFF
        };
        const char* mask = "xxx????xxxxxxx?xxxx";
        uint8_t* m = FindPattern(textSec, pat, mask);
        if (m) {
            uint8_t* patchSite  = m + 7;
            uint8_t* resumeSite = m + 15;
            uint8_t* jzTarget   = resumeSite + static_cast<int8_t>(m[14]);
            auto* cave = reinterpret_cast<uint8_t*>(
                VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
            if (cave) {
                auto writeRel32 = [](uint8_t* dst, uint8_t* nextIp, uint8_t* target) {
                    int32_t rel = static_cast<int32_t>(
                        reinterpret_cast<intptr_t>(target) - reinterpret_cast<intptr_t>(nextIp));
                    memcpy(dst, &rel, 4);
                };
                cave[0]  = 0x8B; cave[1] = 0xF0;
                cave[2]  = 0x85; cave[3] = 0xF6;
                cave[4]  = 0x0F; cave[5] = 0x84; writeRel32(cave + 6,  cave + 10, jzTarget);
                cave[10] = 0x83; cave[11] = 0x7E; cave[12] = 0x18; cave[13] = 0x00;
                cave[14] = 0x0F; cave[15] = 0x84; writeRel32(cave + 16, cave + 20, jzTarget);
                cave[20] = 0xE9;                  writeRel32(cave + 21, cave + 25, resumeSite);
                FlushInstructionCache(GetCurrentProcess(), cave, 32);

                uint8_t jmpPatch[8] = {0xE9, 0, 0, 0, 0, 0x90, 0x90, 0x90};
                writeRel32(jmpPatch + 1, patchSite + 5, cave);
                if (WriteProtectedBytes(patchSite, jmpPatch, sizeof(jmpPatch))) {
                    Logf("[PATCH] OK FixWinHttpAsyncRace @ %p -> cave=%p", patchSite, cave);
                }
            }
        } else {
            Logf("[PATCH] SKIP FixWinHttpAsyncRace: AOB nao encontrado");
        }
    }

    // 8. Locate Client DirectJoin + CString::ctor + CString::dtor dynamically via "The Game of Games" XREF
    {
        uint8_t* gogStr = FindNullTerminatedString(rdataSec, "The Game of Games");
        if (gogStr) {
            uint32_t strAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(gogStr));
            for (size_t i = 0x140; i + 0x40 <= textSec.size; ++i) {
                if (textSec.start[i] != 0x68) continue;
                uint32_t imm = 0;
                memcpy(&imm, textSec.start + i + 1, 4);
                if (imm != strAddr) continue;

                // Walk backwards up to 0x140 bytes for SEH prologue: 6A FF 68 ?? ?? ?? ?? 64 A1 00 00 00 00 50 64 89 25
                uint8_t* joinFn = nullptr;
                for (size_t back = 16; back <= 0x140; ++back) {
                    uint8_t* p = textSec.start + i - back;
                    if (p[0] == 0x6A && p[1] == 0xFF && p[2] == 0x68 &&
                        p[7] == 0x64 && p[8] == 0xA1 && p[9] == 0x00 && p[10] == 0x00 &&
                        p[13] == 0x50 && p[14] == 0x64 && p[15] == 0x89 && p[16] == 0x25) {
                        joinFn = p;
                        break;
                    }
                }
                if (!joinFn) continue;

                // Extract CString::ctor right after `68 <strAddr>; 8D 4C 24 08 ... E8 <rel32>`
                uint8_t* site = textSec.start + i;
                uint8_t* ctorFn = nullptr;
                uint8_t* dtorFn = nullptr;
                if (site[5] == 0x8D && site[6] == 0x4C && site[7] == 0x24 && site[8] == 0x08) {
                    for (size_t off = 9; off <= 16; ++off) {
                        if (site[off] == 0xE8) {
                            int32_t rel = 0;
                            memcpy(&rel, site + off + 1, 4);
                            ctorFn = site + off + 5 + rel;
                            break;
                        }
                    }
                }
                // Extract CString::dtor right after `8D 4C 24 04 E8 <rel32>` within +0x18..+0x38
                for (size_t off = 0x14; off <= 0x38; ++off) {
                    if (site[off] == 0x8D && site[off + 1] == 0x4C && site[off + 2] == 0x24 &&
                        site[off + 3] == 0x04 && site[off + 4] == 0xE8) {
                        int32_t rel = 0;
                        memcpy(&rel, site + off + 5, 4);
                        dtorFn = site + off + 9 + rel;
                        break;
                    }
                }

                if (joinFn && ctorFn && dtorFn) {
                    g_fnDirectJoin  = reinterpret_cast<PFN_DirectJoin>(joinFn);
                    g_fnCStringCtor = reinterpret_cast<PFN_CStringCtor>(ctorFn);
                    g_fnCStringDtor = reinterpret_cast<PFN_CStringDtor>(dtorFn);
                    Logf("[SCAN] OK DirectJoin @ %p | CString::ctor=%p | CString::dtor=%p",
                         joinFn, ctorFn, dtorFn);
                    break;
                }
            }
        }
        if (!g_fnDirectJoin) {
            Logf("[SCAN] SKIP DirectJoin nao encontrado via 'The Game of Games' XREF");
        }
    }

    // 9. Locate Host HandleNatNegCookie dynamically via "Got natneg cookie: %d\n" XREF
    {
        uint8_t* nnStr = FindNullTerminatedString(rdataSec, "Got natneg cookie: %d\n");
        if (nnStr) {
            uint32_t strAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(nnStr));
            for (size_t i = 0x30; i + 5 <= textSec.size; ++i) {
                if (textSec.start[i] != 0x68) continue;
                uint32_t imm = 0;
                memcpy(&imm, textSec.start + i + 1, 4);
                if (imm != strAddr) continue;

                // Walk back up to 0x30 bytes for prologue: 51 56 8D 4C 24 04 E8
                for (size_t back = 8; back <= 0x30; ++back) {
                    uint8_t* p = textSec.start + i - back;
                    if (p[0] == 0x51 && p[1] == 0x56 &&
                        p[2] == 0x8D && p[3] == 0x4C && p[4] == 0x24 && p[5] == 0x04 &&
                        p[6] == 0xE8) {
                        g_fnHandleNatNegCookie = reinterpret_cast<PFN_HandleNatNegCookie>(p);
                        Logf("[SCAN] OK HandleNatNegCookie @ %p", p);
                        break;
                    }
                }
                if (g_fnHandleNatNegCookie) break;
            }
        }
        if (!g_fnHandleNatNegCookie) {
            Logf("[SCAN] SKIP HandleNatNegCookie nao encontrado via 'Got natneg cookie' XREF");
        }
    }

    // 10. Hook Native Pause Menu Friends / Invite / Lock buttons & Accept/Decline Game Invite (ZERO hardcoded RVAs)
    {
        auto patchLuaSlot = [&](const char* name, void* hookFn, PFN_LuaCFunc* origOut) -> bool {
            uint32_t* slot = FindLuaBindingSlot(textSec, rdataSec, name);
            if (!slot) {
                Logf("[PATCH] SKIP %s: binding Lua nao encontrado", name);
                return false;
            }
            uint32_t oldFn = *slot;
            if (origOut) *origOut = reinterpret_cast<PFN_LuaCFunc>(static_cast<uintptr_t>(oldFn));
            uint32_t newFn = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(hookFn));
            if (WriteProtectedBytes(slot, &newFn, sizeof(newFn))) {
                Logf("[PATCH] OK %s -> %p (slot=%p, old=0x%08X)", name, hookFn, slot, oldFn);
                return true;
            }
            return false;
        };

        PFN_LuaCFunc origViewFriends = nullptr;
        if (patchLuaSlot("UI_ViewFriends", reinterpret_cast<void*>(&Hook_UI_ViewFriends), &origViewFriends) && origViewFriends) {
            // Dynamically extract lua_tointeger from original UI_ViewFriends (+4: 6A 01 50 E8 <rel32>)
            auto* vf = reinterpret_cast<uint8_t*>(origViewFriends);
            if (vf[4] == 0x6A && vf[5] == 0x01 && vf[6] == 0x50 && vf[7] == 0xE8) {
                int32_t rel = 0;
                memcpy(&rel, vf + 8, 4);
                g_fnLuaToInteger = reinterpret_cast<PFN_LuaToInteger>(vf + 12 + rel);
                Logf("[SCAN] OK lua_tointeger @ %p (via UI_ViewFriends)", reinterpret_cast<void*>(g_fnLuaToInteger));
            }
        }
        patchLuaSlot("UI_MakeOnlineInvite", reinterpret_cast<void*>(&Hook_UI_MakeOnlineInvite), nullptr);
        patchLuaSlot("UI_InviteToParty", reinterpret_cast<void*>(&Hook_UI_InviteToParty), nullptr);
        patchLuaSlot("UI_ViewInvitations", reinterpret_cast<void*>(&Hook_UI_ViewInvitations), nullptr);
        patchLuaSlot("UI_LockGame", reinterpret_cast<void*>(&Hook_UI_LockGame), &g_origLockGame);
        patchLuaSlot("UI_UnlockGame", reinterpret_cast<void*>(&Hook_UI_UnlockGame), &g_origUnlockGame);

        // Unlock native Pause -> Online/Multiplayer -> Friends button on PC:
        // Borrow UI_IsSteamGame's native return-true Lua C function dynamically (ZERO hardcoded RVAs).
        if (uint32_t* steamSlot = FindLuaBindingSlot(textSec, rdataSec, "UI_IsSteamGame")) {
            g_fnLuaReturnTrue = reinterpret_cast<PFN_LuaCFunc>(static_cast<uintptr_t>(*steamSlot));
            Logf("[SCAN] OK LuaReturnTrue @ %p (via UI_IsSteamGame)", reinterpret_cast<void*>(g_fnLuaReturnTrue));
            patchLuaSlot("IsInviteAllowed", reinterpret_cast<void*>(&Hook_IsInviteAllowed), &g_origIsInviteAllowed);
            patchLuaSlot("IsMultiplayerAllowed", reinterpret_cast<void*>(&Hook_IsMultiplayerAllowed), &g_origIsMultiplayerAllowed);
        }

        // Hook Lua 5.1 LoadFunction -> call luaG_checkcode dynamically via "bad code" XREF
        // to patch onlinemp_options.lua in memory so Scn_View_Friends is visible on PC!
        if (uint8_t* badCodeStr = FindNullTerminatedString(rdataSec, "bad code")) {
            uint32_t strAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(badCodeStr));
            bool hookedCheckCode = false;
            for (size_t i = 16; i + 5 <= textSec.size; ++i) {
                if (textSec.start[i] != 0xB8) continue;
                uint32_t imm = 0;
                memcpy(&imm, textSec.start + i + 1, 4);
                if (imm != strAddr) continue;

                uint8_t* site = textSec.start + i;
                // Pattern: push ebx (53); call luaG_checkcode (E8 xx xx xx xx); add esp,8 (83 C4 08); pop edi (5F); test eax,eax (85 C0); jnz (75 ??)
                if (site[-14] == 0x53 && site[-13] == 0xE8 &&
                    site[-8] == 0x83 && site[-7] == 0xC4 && site[-6] == 0x08 &&
                    site[-5] == 0x5F && site[-4] == 0x85 && site[-3] == 0xC0 && site[-2] == 0x75) {
                    uint8_t* callInstr = site - 13;
                    int32_t origRel = 0;
                    memcpy(&origRel, callInstr + 1, 4);
                    g_fnOrigLuaGCheckCode = reinterpret_cast<PFN_LuaGCheckCode>(callInstr + 5 + origRel);
                    int32_t newRel = static_cast<int32_t>(
                        reinterpret_cast<intptr_t>(&Hook_LuaGCheckCode) -
                        reinterpret_cast<intptr_t>(callInstr + 5));
                    if (WriteProtectedBytes(callInstr + 1, &newRel, sizeof(newRel))) {
                        Logf("[PATCH] OK Hook_LuaGCheckCode @ %p (orig=%p)", callInstr, reinterpret_cast<void*>(g_fnOrigLuaGCheckCode));
                        hookedCheckCode = true;
                    }
                    break;
                }
            }
            if (!hookedCheckCode) {
                Logf("[PATCH] SKIP Hook_LuaGCheckCode: XREF 'bad code' nao correspondeu ao padrao");
            }
        }

        if (uint32_t* accSlot = FindMemberLuaBindingSlot(textSec, rdataSec, "Game_AcceptGameInvite")) {
            uint32_t oldFn = *accSlot;
            uint32_t newFn = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&Hook_Game_AcceptGameInvite));
            if (WriteProtectedBytes(accSlot, &newFn, sizeof(newFn))) {
                Logf("[PATCH] OK Game_AcceptGameInvite -> %p (slot=%p, old=0x%08X)",
                     reinterpret_cast<void*>(&Hook_Game_AcceptGameInvite), accSlot, oldFn);
            }
        }
        if (uint32_t* decSlot = FindMemberLuaBindingSlot(textSec, rdataSec, "Game_DeclineGameInvite")) {
            uint32_t oldFn = *decSlot;
            uint32_t newFn = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&Hook_Game_DeclineGameInvite));
            if (WriteProtectedBytes(decSlot, &newFn, sizeof(newFn))) {
                Logf("[PATCH] OK Game_DeclineGameInvite -> %p (slot=%p, old=0x%08X)",
                     reinterpret_cast<void*>(&Hook_Game_DeclineGameInvite), decSlot, oldFn);
            }
        }
    }

    // 11. Scan native GameInvitePopup UI helpers dynamically via "GameInvitePopup" string XREF
    {
        uint8_t* popStr = FindNullTerminatedString(rdataSec, "GameInvitePopup");
        if (popStr) {
            uint32_t strAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(popStr));
            auto followRelCall = [](uint8_t* callInstr) -> uintptr_t {
                if (!callInstr || callInstr[0] != 0xE8) return 0;
                int32_t rel = 0;
                memcpy(&rel, callInstr + 1, 4);
                return reinterpret_cast<uintptr_t>(callInstr + 5) + rel;
            };
            for (size_t i = 0x50; i + 0x90 <= textSec.size; ++i) {
                if (textSec.start[i] != 0x68) continue;
                uint32_t imm = 0;
                memcpy(&imm, textSec.start + i + 1, 4);
                if (imm != strAddr) continue;

                uint8_t* site = textSec.start + i;
                // Verify surrounding opcode anchors around push "GameInvitePopup"
                if (site[-0x3B] == 0xE8 && site[-0x20] == 0xE8 && site[-0x0E] == 0xE8 &&
                    site[-0x05] == 0xE8 && site[0x14] == 0xE8 &&
                    site[0x20] == 0x8B && site[0x21] == 0x0D &&
                    site[0x2D] == 0xE8 && site[0x53] == 0xE8 &&
                    site[0x66] == 0xE8 && site[0x7A] == 0xE8) {
                    uint32_t uiMgrPtr = 0;
                    memcpy(&uiMgrPtr, site + 0x22, 4);
                    g_ppUIMgr              = reinterpret_cast<void**>(static_cast<uintptr_t>(uiMgrPtr));
                    g_fnLuaTableCtor       = reinterpret_cast<PFN_LuaTableCtor>(followRelCall(site - 0x3B));
                    g_fnLuaTableSetStr     = reinterpret_cast<PFN_LuaTableSetStr>(followRelCall(site - 0x20));
                    g_fnLuaTableSetInt     = reinterpret_cast<PFN_LuaTableSetInt>(followRelCall(site - 0x0E));
                    g_fnScreenDescCtor     = reinterpret_cast<PFN_ScreenDescCtor>(followRelCall(site - 0x05));
                    g_fnCStringAssign      = reinterpret_cast<PFN_CStringAssign>(followRelCall(site + 0x14));
                    g_fnUIMgrAddScreen     = reinterpret_cast<PFN_UIMgrAddScreen>(followRelCall(site + 0x2D));
                    g_fnUIMgrCallScreenFunc = reinterpret_cast<PFN_UIMgrCallScreenFunc>(followRelCall(site + 0x53));
                    g_fnLuaUnref           = reinterpret_cast<PFN_LuaUnref>(followRelCall(site + 0x66));
                    g_fnScreenDescDtor     = reinterpret_cast<PFN_ScreenDescDtor>(followRelCall(site + 0x7A));
                    Logf("[SCAN] OK Native GameInvitePopup UI: UIMgr**=%p AddScreen=%p CallFunc=%p",
                         g_ppUIMgr, reinterpret_cast<void*>(g_fnUIMgrAddScreen),
                         reinterpret_cast<void*>(g_fnUIMgrCallScreenFunc));
                    break;
                }
            }
        }
        if (!g_fnUIMgrAddScreen) {
            Logf("[SCAN] SKIP Native GameInvitePopup UI nao encontrado");
        }
    }

    // 12. Optional non-destructive (read-only) Unlock All Toys hooks (ZERO hardcoded RVAs, never modifies save)
    if (g_cfg.unlockAllToys) {
        auto InstallTrampolineHook = [](uint8_t* target, size_t stealLen, void* detour) -> void* {
            uint8_t* tramp = static_cast<uint8_t*>(
                VirtualAlloc(nullptr, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
            if (!tramp) return nullptr;
            memcpy(tramp, target, stealLen);
            tramp[stealLen] = 0xE9;
            int32_t backRel = static_cast<int32_t>((target + stealLen) - (tramp + stealLen + 5));
            memcpy(tramp + stealLen + 1, &backRel, 4);
            FlushInstructionCache(GetCurrentProcess(), tramp, stealLen + 5);

            uint8_t patch[8] = { 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90 };
            patch[0] = 0xE9;
            int32_t jmpRel = static_cast<int32_t>(static_cast<uint8_t*>(detour) - (target + 5));
            memcpy(patch + 1, &jmpRel, 4);
            if (!WriteProtectedBytes(target, patch, stealLen)) {
                VirtualFree(tramp, 0, MEM_RELEASE);
                return nullptr;
            }
            return tramp;
        };

        // 12a. Hook InventoryItem::GetState via "GetItemState" Lua binding XREF
        bool hookedInvGetState = false;
        uint8_t* gisStr = FindNullTerminatedString(rdataSec, "GetItemState");
        if (gisStr) {
            uint32_t strAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(gisStr));
            for (size_t i = 7; i + 5 <= textSec.size; ++i) {
                if (textSec.start[i] != 0x68) continue;
                uint32_t imm = 0;
                memcpy(&imm, textSec.start + i + 1, 4);
                if (imm != strAddr) continue;

                uint8_t* site = textSec.start + i;
                if (site[-7] == 0xB8 && site[-2] == 0x50 && site[-1] == 0x56) {
                    uint32_t luaFnAddr = 0;
                    memcpy(&luaFnAddr, site - 6, 4);
                    uint8_t* luaFn = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(luaFnAddr));
                    // Inside luaGetItemState: find `8B C8 E8 <rel32>` (mov ecx, eax; call InventoryItem::GetState)
                    for (size_t j = 0x10; j + 7 <= 0x45; ++j) {
                        if (luaFn[j] == 0x8B && luaFn[j + 1] == 0xC8 && luaFn[j + 2] == 0xE8) {
                            int32_t rel = 0;
                            memcpy(&rel, luaFn + j + 3, 4);
                            uint8_t* fnGetState = luaFn + j + 2 + 5 + rel;
                            // Verify clean 5-byte prologue: 83 EC 10 56 57 (sub esp,10h; push esi; push edi)
                            if (fnGetState[0] == 0x83 && fnGetState[1] == 0xEC && fnGetState[2] == 0x10 &&
                                fnGetState[3] == 0x56 && fnGetState[4] == 0x57) {
                                void* tramp = InstallTrampolineHook(
                                    fnGetState, 5, reinterpret_cast<void*>(&Hook_InvItemGetState));
                                if (tramp) {
                                    g_origInvItemGetState = reinterpret_cast<PFN_InvItemGetState>(tramp);
                                    hookedInvGetState = true;
                                    Logf("[PATCH] OK Hook_InvItemGetState (read-only) @ %p (tramp=%p)",
                                         fnGetState, tramp);
                                }
                            }
                            break;
                        }
                    }
                    break;
                }
            }
        }
        if (!hookedInvGetState) {
            Logf("[PATCH] WARN Hook_InvItemGetState nao encontrado via XREF");
        }

        // 12b. Hook Lock::GetState + resolve LockManager** via "Lock_IsLocked" Lua binding XREF
        bool hookedLockGetState = false;
        uint8_t* lilStr = FindNullTerminatedString(rdataSec, "Lock_IsLocked");
        if (lilStr) {
            uint32_t strAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(lilStr));
            for (size_t i = 7; i + 5 <= textSec.size; ++i) {
                if (textSec.start[i] != 0x68) continue;
                uint32_t imm = 0;
                memcpy(&imm, textSec.start + i + 1, 4);
                if (imm != strAddr) continue;

                uint8_t* site = textSec.start + i;
                if (site[-7] == 0xB8 && site[-2] == 0x50 && site[-1] == 0x56) {
                    uint32_t luaFnAddr = 0;
                    memcpy(&luaFnAddr, site - 6, 4);
                    uint8_t* luaFn = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(luaFnAddr));
                    // Extract LockManager** from `8B 0D <ptr>` and Lock::IsLocked from `57 8B C8 E8 <rel32>`
                    uint8_t* fnLockIsLocked = nullptr;
                    for (size_t j = 0x35; j + 8 <= 0x70; ++j) {
                        if (!g_ppLockManager && luaFn[j] == 0x8B && luaFn[j + 1] == 0x0D) {
                            uint32_t mgrPtr = 0;
                            memcpy(&mgrPtr, luaFn + j + 2, 4);
                            g_ppLockManager = reinterpret_cast<void**>(static_cast<uintptr_t>(mgrPtr));
                        }
                        if (!fnLockIsLocked && luaFn[j] == 0x57 && luaFn[j + 1] == 0x8B &&
                            luaFn[j + 2] == 0xC8 && luaFn[j + 3] == 0xE8) {
                            int32_t rel = 0;
                            memcpy(&rel, luaFn + j + 4, 4);
                            fnLockIsLocked = luaFn + j + 3 + 5 + rel;
                        }
                    }
                    if (fnLockIsLocked) {
                        // Inside Lock::IsLocked: find `6A 00 6A 00 50 E8 <rel32>` -> Lock::GetState
                        for (size_t k = 0; k + 10 <= 0x24; ++k) {
                            if (fnLockIsLocked[k] == 0x6A && fnLockIsLocked[k + 1] == 0x00 &&
                                fnLockIsLocked[k + 2] == 0x6A && fnLockIsLocked[k + 3] == 0x00 &&
                                fnLockIsLocked[k + 4] == 0x50 && fnLockIsLocked[k + 5] == 0xE8) {
                                int32_t rel = 0;
                                memcpy(&rel, fnLockIsLocked + k + 6, 4);
                                uint8_t* fnLockGetState = fnLockIsLocked + k + 5 + 5 + rel;
                                // Verify clean 6-byte SEH prologue: 64 A1 00 00 00 00 (mov eax, fs:[0])
                                if (fnLockGetState[0] == 0x64 && fnLockGetState[1] == 0xA1 &&
                                    fnLockGetState[2] == 0x00 && fnLockGetState[3] == 0x00 &&
                                    fnLockGetState[4] == 0x00 && fnLockGetState[5] == 0x00) {
                                    void* tramp = InstallTrampolineHook(
                                        fnLockGetState, 6, reinterpret_cast<void*>(&Hook_LockGetState));
                                    if (tramp) {
                                        g_origLockGetState = reinterpret_cast<PFN_LockGetState>(tramp);
                                        hookedLockGetState = true;
                                        Logf("[PATCH] OK Hook_LockGetState (read-only) @ %p (tramp=%p, LockMgr**=%p)",
                                             fnLockGetState, tramp, g_ppLockManager);
                                    }
                                }
                                break;
                            }
                        }
                    }
                    break;
                }
            }
        }
        if (!hookedLockGetState) {
            Logf("[PATCH] WARN Hook_LockGetState nao encontrado via XREF");
        }
    }
}

// ---------------------------------------------------------------------------
// Background Signaling Poller (GET /api/v1/client/poll every 500ms)
// Uses raw orig_WinHttp* calls so it never loops into our game HTTP hooks.
// ---------------------------------------------------------------------------
DWORD WINAPI SignalingPollThreadProc(LPVOID) {
    HINTERNET hSession = WinHttpOpen(
        L"IOR-Signaling/1.0",
        WINHTTP_ACCESS_TYPE_NO_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0);
    if (!hSession) return 0;
    WinHttpSetTimeouts(hSession, 1500, 1500, 1500, 1500);

    HINTERNET hConn = nullptr;
    auto closeHandleRaw = [](HINTERNET h) {
        if (!h) return;
        if (orig_WinHttpCloseHandle) orig_WinHttpCloseHandle(h);
        else WinHttpCloseHandle(h);
    };

    Logf("[SIGNALING] Poller ativo -> %s:%u (user=%s, inst=%u)",
         WideToUtf8(g_cfg.serverHost.c_str()).c_str(), g_cfg.serverPort,
         g_cfg.accountUser.c_str(), g_cfg.instanceId);

    auto sendOutboundPosts = [&]() {
        while (!g_stopThreads.load()) {
            OutboundHttpPost post;
            {
                std::lock_guard<std::mutex> lk(g_outPostMutex);
                if (g_outPostQueue.empty()) break;
                post = std::move(g_outPostQueue.front());
                g_outPostQueue.pop_front();
            }
            if (!hConn) {
                hConn = orig_WinHttpConnect
                    ? orig_WinHttpConnect(hSession, g_cfg.serverHost.c_str(), g_cfg.serverPort, 0)
                    : WinHttpConnect(hSession, g_cfg.serverHost.c_str(), g_cfg.serverPort, 0);
                if (!hConn) break;
            }
            std::wstring pathW = Utf8ToWide(post.path);
            HINTERNET hReq = orig_WinHttpOpenRequest
                ? orig_WinHttpOpenRequest(hConn, L"POST", pathW.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0)
                : WinHttpOpenRequest(hConn, L"POST", pathW.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
            if (!hReq) {
                closeHandleRaw(hConn);
                hConn = nullptr;
                break;
            }
            const wchar_t* hdr = L"Content-Type: application/json\r\n";
            DWORD bodyLen = static_cast<DWORD>(post.jsonBody.size());
            BOOL sent = orig_WinHttpSendRequest
                ? orig_WinHttpSendRequest(hReq, hdr, static_cast<DWORD>(-1L),
                                          bodyLen ? const_cast<char*>(post.jsonBody.data()) : WINHTTP_NO_REQUEST_DATA,
                                          bodyLen, bodyLen, 0)
                : WinHttpSendRequest(hReq, hdr, static_cast<DWORD>(-1L),
                                     bodyLen ? const_cast<char*>(post.jsonBody.data()) : WINHTTP_NO_REQUEST_DATA,
                                     bodyLen, bodyLen, 0);
            if (sent && WinHttpReceiveResponse(hReq, nullptr)) {
                DWORD avail = 0;
                char drain[512];
                while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0) {
                    DWORD toRead = avail > sizeof(drain) ? sizeof(drain) : avail;
                    DWORD rd = 0;
                    if (!WinHttpReadData(hReq, drain, toRead, &rd) || rd == 0) break;
                }
            } else {
                closeHandleRaw(hConn);
                hConn = nullptr;
            }
            closeHandleRaw(hReq);
        }
    };

    uint64_t lastPollTick = 0;
    while (!g_stopThreads.load()) {
        Sleep(120);
        if (g_stopThreads.load()) break;

        sendOutboundPosts();

        uint64_t nowTick = GetTickCount64();
        if (nowTick - lastPollTick < 450) continue;
        lastPollTick = nowTick;

        if (!hConn) {
            hConn = orig_WinHttpConnect
                ? orig_WinHttpConnect(hSession, g_cfg.serverHost.c_str(), g_cfg.serverPort, 0)
                : WinHttpConnect(hSession, g_cfg.serverHost.c_str(), g_cfg.serverPort, 0);
            if (!hConn) continue;
        }

        uint16_t udpPort = g_netzUdpPort.load();
        std::string pathA = "/api/v1/client/poll?user=" + UrlEncode(g_cfg.accountUser) +
                            "&instance=" + std::to_string(g_cfg.instanceId) +
                            "&udp_port=" + std::to_string(udpPort);
        std::wstring pathW = Utf8ToWide(pathA);

        HINTERNET hReq = orig_WinHttpOpenRequest
            ? orig_WinHttpOpenRequest(hConn, L"GET", pathW.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0)
            : WinHttpOpenRequest(hConn, L"GET", pathW.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
        if (!hReq) {
            closeHandleRaw(hConn);
            hConn = nullptr;
            continue;
        }

        BOOL sent = orig_WinHttpSendRequest
            ? orig_WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0)
            : WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
        if (!sent || !WinHttpReceiveResponse(hReq, nullptr)) {
            closeHandleRaw(hReq);
            closeHandleRaw(hConn);
            hConn = nullptr;
            continue;
        }

        std::string body;
        DWORD avail = 0;
        while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0) {
            size_t oldSz = body.size();
            body.resize(oldSz + avail);
            DWORD read = 0;
            if (!WinHttpReadData(hReq, &body[oldSz], avail, &read) || read == 0) {
                body.resize(oldSz);
                break;
            }
            body.resize(oldSz + read);
        }
        closeHandleRaw(hReq);

        if (body.empty()) continue;
        std::string cmd = JsonExtractString(body, "cmd");
        if (cmd == "host_accept") {
            PendingMpCmd mp;
            mp.kind = PendingMpCmd::Kind::HostAccept;
            mp.cookie = JsonExtractUInt(body, "cookie");
            mp.peerName = JsonExtractString(body, "peer_name");
            mp.sessionCode = JsonExtractString(body, "session_code");
            if (mp.cookie > 0) {
                Logf("[SIGNALING] Recebido HOST_ACCEPT (cookie=%u, peer=%s, sala=%s)",
                     mp.cookie, mp.peerName.c_str(), mp.sessionCode.c_str());
                std::lock_guard<std::mutex> lk(g_mpCmdMutex);
                g_mpCmdQueue.push_back(std::move(mp));
            }
        } else if (cmd == "join_session") {
            PendingMpCmd mp;
            mp.kind = PendingMpCmd::Kind::JoinSession;
            mp.cookie = JsonExtractUInt(body, "cookie");
            mp.hostIp = JsonExtractString(body, "host_ip");
            mp.hostPort = static_cast<uint16_t>(JsonExtractUInt(body, "host_port"));
            mp.sessionCode = JsonExtractString(body, "session_code");
            mp.mode = JsonExtractString(body, "mode");
            if (!mp.hostIp.empty() && mp.hostPort > 0 && mp.cookie > 0) {
                Logf("[SIGNALING] Recebido JOIN_SESSION (host=%s:%u, cookie=%u, sala=%s, modo=%s)",
                     mp.hostIp.c_str(), mp.hostPort, mp.cookie, mp.sessionCode.c_str(), mp.mode.c_str());
                std::lock_guard<std::mutex> lk(g_mpCmdMutex);
                g_mpCmdQueue.push_back(std::move(mp));
            }
        } else if (cmd == "show_invite_popup") {
            PendingMpCmd mp;
            mp.kind = PendingMpCmd::Kind::ShowInvitePopup;
            mp.inviteId = JsonExtractUInt(body, "invite_id");
            mp.peerName = JsonExtractString(body, "from_name");
            mp.sessionCode = JsonExtractString(body, "session_code");
            mp.sessionName = JsonExtractString(body, "session_name");
            if (mp.inviteId > 0 && !mp.peerName.empty()) {
                Logf("[SIGNALING] Recebido SHOW_INVITE_POPUP (id=#%u, de=%s, sala=%s)",
                     mp.inviteId, mp.peerName.c_str(), mp.sessionCode.c_str());
                std::lock_guard<std::mutex> lk(g_mpCmdMutex);
                g_mpCmdQueue.push_back(std::move(mp));
            }
        }
    }

    closeHandleRaw(hConn);
    closeHandleRaw(hSession);
    return 0;
}

DWORD WINAPI HotkeyThreadProc(LPVOID) {
    DWORD myPid = GetCurrentProcessId();
    bool f8WasDown = false;
    bool f9WasDown = false;
    bool f10WasDown = false;
    while (!g_stopThreads.load()) {
        Sleep(50);
        HWND fg = GetForegroundWindow();
        DWORD fgPid = 0;
        if (fg) GetWindowThreadProcessId(fg, &fgPid);
        bool focused = (fgPid == myPid);

        bool f8Down = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
        if (focused && f8Down && !f8WasDown && g_fnInitiateDisneyID) {
            Logf("[HOTKEY] F8 -> chamando UI_InitiateDisneyID() @ %p", g_fnInitiateDisneyID);
            g_fnInitiateDisneyID(nullptr);
        }
        f8WasDown = f8Down;

        bool f9Down = (GetAsyncKeyState(VK_F9) & 0x8000) != 0;
        if (focused && f9Down && !f9WasDown && g_fnSendAuth) {
            Logf("[HOTKEY] F9 -> enfileirando login nativo na thread principal...");
            g_reqStartLogin.store(true);
        }
        f9WasDown = f9Down;

        bool f10Down = (GetAsyncKeyState(VK_F10) & 0x8000) != 0;
        if (focused && f10Down && !f10WasDown) {
            uint32_t invId = g_lastShownInviteId.exchange(0);
            if (invId > 0) {
                Logf("[HOTKEY] F10 -> aceitando convite pendente #%u!", invId);
                std::string body = "{\"client_username\":\"" + EscapeJson(g_cfg.accountUser) +
                                   "\",\"client_instance\":" + std::to_string(g_cfg.instanceId) +
                                   ",\"relay_mode\":\"auto\",\"force_modpack\":true}";
                EnqueueOutboundPost("/api/v1/invites/" + std::to_string(invId) + "/accept", std::move(body));
            } else {
                TriggerNativeOpenInvitePicker("Hotkey_F10");
            }
        }
        f10WasDown = f10Down;
    }
    return 0;
}

void InitializeMod() {
    // STRICT LAUNCHER GATE:
    // Online mode ONLY activates when DisneyInfinity3.exe is launched by "Infinity: Online Revival".
    // Launching normally via Steam or desktop shortcut leaves the game 100% vanilla offline.
    std::wstring exeDir = GetExeDirectory();
    std::wstring activeVal;
    bool viaEnv = GetEnvW(L"IOR_ACTIVE", activeVal) && activeVal == L"1";
    if (viaEnv) {
        LoadConfigFromEnv();
    } else if (!TryConsumeLaunchTicket(exeDir)) {
        return;
    }

    g_modActive = true;

    if (g_cfg.enableConsole) {
        AllocConsole();
        FILE* fOut = nullptr;
        freopen_s(&fOut, "CONOUT$", "w", stdout);
        SetConsoleTitleW(L"Infinity: Online Revival — Debug Console");
    }

    if (g_cfg.enableLog) {
        std::wstring logPath = g_cfg.logPathOverride.empty()
            ? (exeDir + L"\\di3_online.log")
            : g_cfg.logPathOverride;
        g_logFile = _wfsopen(logPath.c_str(), L"w", _SH_DENYNO);
    }

    HMODULE exeMod = GetModuleHandleW(nullptr);
    g_exeModule = exeMod;
    AddVectoredExceptionHandler(0, VectoredCrashLogger);
    SetUnhandledExceptionFilter(UnhandledCrashLogger);
    Logf("=== Infinity: Online Revival Proxy DLL (Dynamic AOB + Multiplayer NATNeg/Relay) ===");
    Logf("ExeBase=%p | Bridge=%s:%u | NATNeg=%s:%u | User=%s | Inst=%u | Windowed=%d (%d,%d %dx%d)",
         exeMod,
         WideToUtf8(g_cfg.serverHost.c_str()).c_str(), g_cfg.serverPort,
         WideToUtf8(g_cfg.natnegHost.c_str()).c_str(), g_cfg.natnegPort,
         g_cfg.accountUser.c_str(), g_cfg.instanceId,
         g_cfg.windowed ? 1 : 0, g_cfg.winX, g_cfg.winY, g_cfg.winW, g_cfg.winH);

    // WinHTTP hooks
    bool h1 = HookIAT(exeMod, "WINHTTP.dll", "WinHttpConnect", reinterpret_cast<void*>(&Hook_WinHttpConnect), reinterpret_cast<void**>(&orig_WinHttpConnect));
    bool h2 = HookIAT(exeMod, "WINHTTP.dll", "WinHttpOpenRequest", reinterpret_cast<void*>(&Hook_WinHttpOpenRequest), reinterpret_cast<void**>(&orig_WinHttpOpenRequest));
    bool h3 = HookIAT(exeMod, "WINHTTP.dll", "WinHttpSendRequest", reinterpret_cast<void*>(&Hook_WinHttpSendRequest), reinterpret_cast<void**>(&orig_WinHttpSendRequest));
    bool h6 = HookIAT(exeMod, "WINHTTP.dll", "WinHttpCloseHandle", reinterpret_cast<void*>(&Hook_WinHttpCloseHandle), reinterpret_cast<void**>(&orig_WinHttpCloseHandle));
    Logf("[IAT] WINHTTP: Connect=%d OpenReq=%d SendReq=%d Close=%d", h1, h2, h3, h6);

    // WinSock hooks (DNS + NATNeg + Quazal Net-Z)
    bool s1 = HookIAT(exeMod, "WS2_32.dll", "getaddrinfo", reinterpret_cast<void*>(&Hook_getaddrinfo), reinterpret_cast<void**>(&orig_getaddrinfo));
    bool s2 = HookIAT(exeMod, "WS2_32.dll", "gethostbyname", reinterpret_cast<void*>(&Hook_gethostbyname), reinterpret_cast<void**>(&orig_gethostbyname));
    bool s3 = HookIAT(exeMod, "WS2_32.dll", "bind", reinterpret_cast<void*>(&Hook_bind), reinterpret_cast<void**>(&orig_bind));
    bool s4 = HookIAT(exeMod, "WS2_32.dll", "closesocket", reinterpret_cast<void*>(&Hook_closesocket), reinterpret_cast<void**>(&orig_closesocket));
    bool s5 = HookIAT(exeMod, "WS2_32.dll", "sendto", reinterpret_cast<void*>(&Hook_sendto), reinterpret_cast<void**>(&orig_sendto));
    bool s6 = HookIAT(exeMod, "WS2_32.dll", "recvfrom", reinterpret_cast<void*>(&Hook_recvfrom), reinterpret_cast<void**>(&orig_recvfrom));
    bool s7 = HookIAT(exeMod, "WS2_32.dll", "WSASendTo", reinterpret_cast<void*>(&Hook_WSASendTo), reinterpret_cast<void**>(&orig_WSASendTo));
    bool u1 = HookIAT(exeMod, "USER32.dll", "PeekMessageW", reinterpret_cast<void*>(&Hook_PeekMessageW), reinterpret_cast<void**>(&orig_PeekMessageW));
    Logf("[IAT] WS2_32: getaddr=%d gethost=%d bind=%d close=%d sendto=%d recvfrom=%d WSASendTo=%d | PeekMsg=%d",
         s1, s2, s3, s4, s5, s6, s7, u1);

    // Solo 2-Instance isolation & side-by-side windowed hooks (only hooked when needed)
    if (g_cfg.instanceId > 1 || g_cfg.windowed) {
        bool k1 = HookIAT(exeMod, "KERNEL32.dll", "CreateMutexA", reinterpret_cast<void*>(&Hook_CreateMutexA), reinterpret_cast<void**>(&orig_CreateMutexA));
        bool k2 = HookIAT(exeMod, "KERNEL32.dll", "GetProcAddress", reinterpret_cast<void*>(&Hook_GetProcAddress), reinterpret_cast<void**>(&orig_GetProcAddress));
        bool r1 = HookIAT(exeMod, "ADVAPI32.dll", "RegQueryValueExA", reinterpret_cast<void*>(&Hook_RegQueryValueExA), reinterpret_cast<void**>(&orig_RegQueryValueExA));
        bool w1 = HookIAT(exeMod, "USER32.dll", "CreateWindowExW", reinterpret_cast<void*>(&Hook_CreateWindowExW), reinterpret_cast<void**>(&orig_CreateWindowExW));
        bool w2 = HookIAT(exeMod, "USER32.dll", "SetWindowPos", reinterpret_cast<void*>(&Hook_SetWindowPos), reinterpret_cast<void**>(&orig_SetWindowPos));
        bool w3 = HookIAT(exeMod, "USER32.dll", "ShowWindow", reinterpret_cast<void*>(&Hook_ShowWindow), reinterpret_cast<void**>(&orig_ShowWindow));
        Logf("[IAT] DISPLAY/SOLO: CreateMutexA=%d GetProcAddress=%d RegQuery=%d CreateWin=%d SetWinPos=%d ShowWin=%d",
             k1, k2, r1, w1, w2, w3);
    }

    ApplyDynamicPatches(exeMod);

    if (g_fnInitiateDisneyID || g_fnSendAuth) {
        g_hotkeyThread = CreateThread(nullptr, 0, HotkeyThreadProc, nullptr, 0, nullptr);
        Logf("[HOTKEY] F8 = abrir UI Disney Account | F9 = login direto (%s)", g_cfg.accountUser.c_str());
    }
    g_signalingThread = CreateThread(nullptr, 0, SignalingPollThreadProc, nullptr, 0, nullptr);
}

} // namespace

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID) {
    if (fdwReason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hinstDLL);
        InitializeMod();
    } else if (fdwReason == DLL_PROCESS_DETACH) {
        if (!g_modActive) return TRUE;
        g_stopThreads.store(true);
        if (g_hotkeyThread) {
            CloseHandle(g_hotkeyThread);
            g_hotkeyThread = nullptr;
        }
        if (g_signalingThread) {
            CloseHandle(g_signalingThread);
            g_signalingThread = nullptr;
        }
        Logf("=== Infinity: Online Revival finalizado ===");
        std::lock_guard<std::mutex> lock(g_logMutex);
        if (g_logFile) {
            fclose(g_logFile);
            g_logFile = nullptr;
        }
    }
    return TRUE;
}
