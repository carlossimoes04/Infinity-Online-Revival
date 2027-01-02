#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>
#include <d3d11.h>
#include <intrin.h>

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

#include "base_revival_bridge.h"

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
    bool playsetMultiplayer = false;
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
using PFN_ZoneMgrGetBoolProp = uint8_t (__thiscall*)(void* zoneMgr, const char* propName, uint32_t zone, uint32_t arg3, uint8_t defaultVal);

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
PFN_ZoneMgrGetBoolProp g_origZoneMgrGetBoolProp = nullptr;
std::atomic<int> g_playsetMpLogCount{0};

// Phase 1 Play Set diagnostic & engine sync pointers (100% dynamically resolved when playsetMultiplayer is enabled)
struct Di3UintVec {
    uint32_t meta;
    uint32_t* data;
    uint32_t count;
    uint32_t capacity;
};

struct Di3DOZoneNode {
    Di3DOZoneNode* next;
    uint32_t hash;
    uint32_t zoneId;
    uint32_t doHandle;
};

using PFN_ZoneMgrSetZoneState = void(__thiscall*)(void* self, uint32_t zoneId, uint32_t newState);
using PFN_ZoneMgrGetZoneName = const char*(__thiscall*)(void* self, uint32_t zoneId, uint8_t arg2);
using PFN_ZoneMgrAreAllZonesLoaded = uint8_t(__thiscall*)(void* self);
using PFN_ZoneMgrGetZoneState = uint32_t(__thiscall*)(void* self, uint32_t zoneId);
using PFN_PlayerMgrGetFirstPlayer = int(__thiscall*)(void* self);
using PFN_NetMgrBool = uint8_t(__thiscall*)(void* self);
using PFN_NetMgrIsHost = uint8_t(__thiscall*)(void* self);
using PFN_NetMgrGetZoneSyncState = uint32_t(__thiscall*)(void* self, uint32_t zoneId);
using PFN_HostHandleReqStartPos = uint8_t(__thiscall*)(void* self, uint32_t playerSlot, uint32_t stationId, uint8_t retry);
using PFN_ClientRecvStartPos = void(__thiscall*)(void* self, void* msgBuf);
using PFN_ZoneMgrNeedsClientSync = uint8_t(__thiscall*)(void* self);
using PFN_ZoneMgrClientSyncZones = void(__thiscall*)(void* self, Di3UintVec* unloadList, Di3UintVec* loadList);
using PFN_ZoneMgrExecuteZoneRule = void(__thiscall*)(void* self, void* ruleList);
using PFN_ZoneMgrGetZoneEntry = void*(__thiscall*)(void* self, uint32_t zoneId);
using PFN_UintVecReserve = void(__thiscall*)(Di3UintVec* self, uint32_t newCap);
using PFN_ZoneMgrAddZoneDeps = void(__thiscall*)(void* self, uint32_t zoneId, Di3UintVec* list);
using PFN_MeridianActivate = void(__cdecl*)();
using PFN_MeridianBool = uint8_t(__thiscall*)(void* self);
using PFN_MeridianVecRemove = void(__thiscall*)(void* vec, uint32_t idx, uint32_t count);
using PFN_InfSetPlayerAvatar = uint8_t(__thiscall*)(void* self, int slot, uint32_t actorHandle, uint8_t arg3);
using PFN_AvatarSpawnFigure = void(__thiscall*)(void* self, uint32_t figureId, uint32_t padSlot, uint32_t a3, uint32_t a4, uint32_t a5);
using PFN_VRPlaceAvatar = uint8_t(__thiscall*)(void* self, uint32_t padSlot);
using PFN_VRLockUnlockReader = void(__thiscall*)(void* self, void* pCStr);
using PFN_MsgDispSend = void(__thiscall*)(void* self, const char* msgName, void* data, void* sender);
using PFN_BeginCutscene = void(__cdecl*)(uint32_t cstrVal);
using PFN_CamPush = uint8_t(__thiscall*)(void* self, void* cam, uint32_t prio);
using PFN_GetCamFlags = uint32_t(__thiscall*)(void* cam);
using PFN_GetComponent = void*(__cdecl*)(uint32_t actorHandle, uint32_t compId);
using PFN_GetTransformPos = void(__thiscall*)(void* transformComp, float* outPos3, float* outRot4, uint32_t flag);
using PFN_SpaceTravelActorFn = void(__thiscall*)(void* self, uint32_t actorHandle);
using PFN_SpaceTravelPlaceAvatar = void(__thiscall*)(void* self, uint32_t actorHandle, void* posMat);
using PFN_SpaceTravelPtrFn = void(__thiscall*)(void* self, void* arg1);
using PFN_SpaceTravelVoidFn = void(__thiscall*)(void* self);
using PFN_VRPCPlaceCharacter = void(__thiscall*)(void* self, int slot, uint32_t skuId, uint8_t force);
using PFN_VRPCOnWorldEnter = void(__thiscall*)(void* self);
using PFN_LockUnlockPlayerControls = void(__thiscall*)(void* self, int slot, void* pCStr);
struct Di3TransformMat64 {
    float qx, qy, qz, qw;
    float px, py, pz;
    float m[9];
};
using PFN_CarboniteTeleport = void*(__stdcall*)(uint32_t actorHandle, Di3TransformMat64 mat);
using PFN_CreateManifest = uint32_t(__cdecl*)(const char* name);
using PFN_SetManifestTransform = void(__cdecl*)(uint32_t hManifest, const Di3TransformMat64* pMat);
using PFN_SetManifestPriority = void(__cdecl*)(uint32_t hManifest, int priority, uint8_t oneShotFlag);
using PFN_DispatchActorTeleport = void(__cdecl*)(uint32_t actorHandle, uint32_t flags);
using PFN_ActorTableFind = void*(__thiscall*)(void* actorTable, uint32_t* outErr, const uint32_t* pHandle);
using PFN_ActorSetPosRot = void(__thiscall*)(void* actor, const float* pos3, const float* quat4, uint32_t flag);
using PFN_DynActorFlush = void(__thiscall*)(void* actor);
using PFN_PropBagGetInt = int(__thiscall*)(void* self, const char* key, int defaultVal, uint32_t arg3);
using PFN_PropBagGetBool = uint8_t(__thiscall*)(void* self, const char* key, uint8_t defaultVal, uint32_t arg3);
using PFN_FindDOCell = void*(__cdecl*)(uint32_t zoneId);
using PFN_UncompressPos = void(__thiscall*)(void* quantizer, uint32_t cx, uint32_t cy, uint32_t cz, float* outVec3);
using PFN_DeadReckIsInSync = uint8_t(__thiscall*)(void* self, void* curMovData, void* a2, void* targetTime, void* doPtr, void* a5);
using PFN_DO6B0OnExtract = void(__thiscall*)(void* self, void* msg);
using PFN_MasterMovSend = void(__cdecl*)(void* ctrl, void* actorWrap, void* movData, float dt, uint32_t flag);
using PFN_DODispatchUpd = uint8_t(__thiscall*)(void* do1A0, float dt);
using PFN_GetMovUpdCfg = void*(__thiscall*)(void* doPtr);
using PFN_SetSelectedMission = void(__thiscall*)(void* self, void* missionPtr, int playerSlot, int arg3);

PFN_ZoneMgrSetZoneState g_origZoneMgrSetZoneState = nullptr;
PFN_HostHandleReqStartPos g_origHostHandleReqStartPos = nullptr;
PFN_ClientRecvStartPos g_origClientRecvStartPos = nullptr;
PFN_NetMgrBool g_origNetMgrIsRepEnabled = nullptr;
PFN_ZoneMgrNeedsClientSync g_origNeedsClientZoneSync = nullptr;
PFN_ZoneMgrClientSyncZones g_origClientSyncZones = nullptr;
PFN_ZoneMgrExecuteZoneRule g_origExecuteZoneRule = nullptr;
PFN_MeridianActivate g_origMeridianActivate = nullptr;
PFN_MeridianBool g_fnMeridianCanActivate = nullptr;
PFN_MeridianBool g_fnMeridianIsPaused = nullptr;
PFN_MeridianVecRemove g_fnPendingMeridiansRemove = nullptr;
void* g_pPendingMeridiansVec = nullptr;
PFN_InfSetPlayerAvatar g_origInfSetPlayerAvatar = nullptr;
PFN_AvatarSpawnFigure g_origAvatarSpawnFigure = nullptr;
PFN_VRPlaceAvatar g_origVRPlaceAvatar = nullptr;
PFN_VRLockUnlockReader g_origVRLockReader = nullptr;
PFN_VRLockUnlockReader g_origVRUnlockReader = nullptr;
PFN_MsgDispSend g_origMsgDispSend = nullptr;
PFN_BeginCutscene g_origBeginCutscene = nullptr;
PFN_CamPush g_origCamPush = nullptr;
PFN_GetCamFlags g_fnGetCamFlags = nullptr;
PFN_GetComponent g_fnGetComponent = nullptr;
PFN_GetTransformPos g_fnGetTransformPos = nullptr;
PFN_SpaceTravelActorFn g_origOnSpaceMidGameJoin = nullptr;
PFN_SpaceTravelActorFn g_origEnterSpace = nullptr;
PFN_SpaceTravelPlaceAvatar g_origPlaceAvatar = nullptr;
PFN_SpaceTravelPtrFn g_origPlanetToCloud = nullptr;
PFN_SpaceTravelPtrFn g_origSpaceToCloud = nullptr;
PFN_SpaceTravelVoidFn g_origSpaceTravelPlaceAtNode4 = nullptr;
PFN_SpaceTravelVoidFn g_origSpaceTravelPlaceAtNode8 = nullptr;
PFN_SpaceTravelVoidFn g_origSpaceTravelNode4Action = nullptr;
PFN_VRPCPlaceCharacter g_origVRPCPlaceCharacter = nullptr;
PFN_VRPCOnWorldEnter g_fnVRPCOnWorldEnter = nullptr;
PFN_LockUnlockPlayerControls g_origLockPlayerControls = nullptr;
PFN_LockUnlockPlayerControls g_origUnlockPlayerControls = nullptr;
PFN_CarboniteTeleport g_origCarboniteTeleport = nullptr;
PFN_CreateManifest g_fnCreateManifest = nullptr;
PFN_SetManifestTransform g_fnSetManifestTransform = nullptr;
PFN_SetManifestPriority g_fnSetManifestPriority = nullptr;
PFN_DispatchActorTeleport g_fnDispatchActorTeleport = nullptr;
void** g_ppActorTable = nullptr;
uint16_t* g_pDynActorTypeId = nullptr;
PFN_ActorTableFind g_fnActorTableFind = nullptr;
PFN_ActorSetPosRot g_fnDynActorSetPosRot = nullptr;
PFN_ActorSetPosRot g_fnBaseActorSetPosRot = nullptr;
PFN_DynActorFlush g_fnDynActorFlush = nullptr;
PFN_PropBagGetInt g_origPropBagGetInt = nullptr;
PFN_PropBagGetBool g_origPropBagGetBool = nullptr;
PFN_FindDOCell g_fnFindDOCell = nullptr;
uint16_t* g_pNetCompId = nullptr;
uint16_t* g_pSlaveMovCompId = nullptr;
uint16_t* g_pMovUpdCfgCompId = nullptr;
void** g_ppPosQuantizer = nullptr;
PFN_UncompressPos g_fnUncompressPos = nullptr;
PFN_DeadReckIsInSync g_origDeadReckIsInSync = nullptr;
PFN_DO6B0OnExtract g_origDO6B0OnExtract = nullptr;
PFN_MasterMovSend g_origMasterMovSend = nullptr;
PFN_DODispatchUpd g_origDODispatchUpd = nullptr;
PFN_GetMovUpdCfg g_fnGetMovUpdCfg = nullptr;
PFN_SetSelectedMission g_origSetSelectedMission = nullptr;
// Patch 15d: Client non-networked Meridian_Spawner props + Blockhead walk animation sync
typedef uint8_t(__thiscall* PFN_MeridianIsHost)(void* graph);
typedef void(__cdecl* PFN_StageSpawnActorAsync)(void* params, void* posPtr, float yaw, uint32_t mode,
    uint32_t a5, uint32_t a6, uint32_t a7, uint32_t flags, uint32_t actorH, void* cb, void* userData);
typedef void*(__cdecl* PFN_StageSpawnActorSync)(void* params, void* posPtr, float yaw, uint32_t mode,
    uint32_t a5, uint32_t a6, uint32_t a7, uint32_t flags, uint32_t a9, uint32_t a10, uint32_t a11, uint32_t a12);
typedef uint8_t(__cdecl* PFN_StageInitActor)(uint32_t actorHandle, void* propBag, uint32_t spawnMode, uint32_t flags);
typedef const char*(__thiscall* PFN_ParamSetGetStr)(void* self, const char* key, uint32_t defVal);
typedef void(__cdecl* PFN_NpcMovCompUpdate)(void* movComp);
typedef void(__cdecl* PFN_SendAnimTreeEventStr)(const char* eventName, uint32_t actorHandle, int arg3);
PFN_MeridianIsHost g_fnOrigMeridianIsHost = nullptr;
PFN_StageSpawnActorAsync g_fnOrigStageSpawnAsync = nullptr;
PFN_StageSpawnActorSync g_fnOrigStageSpawnSync = nullptr;
PFN_StageInitActor g_origStageInitActor = nullptr;
PFN_ParamSetGetStr g_fnParamSetGetStr = nullptr;
PFN_NpcMovCompUpdate g_origNpcMovCompUpdate = nullptr;
PFN_SendAnimTreeEventStr g_fnSendAnimTreeEventStr = nullptr;
uint16_t* g_pBlockheadCompId = nullptr;
uint16_t* g_pMovementCompId = nullptr;
// Patch 15g: LoadChoreography preload bypass + SX/Choreo/BigButton diagnostics
typedef void(__cdecl* PFN_SxLoadChoreo)(void* sxVM);
typedef uint32_t*(__thiscall* PFN_ChoreoMgrLoad)(void* self, uint32_t* outH, const char* name, void* a3, uint8_t a4, uint32_t a5);
typedef uint8_t(__thiscall* PFN_StartSxScript)(void* scriptComp, const char* scriptPath, uint8_t mode);
typedef void(__thiscall* PFN_BigButtonNetCb)(void* bbObj, void* bitStream);
PFN_SxLoadChoreo g_origSxLoadChoreo = nullptr;
PFN_ChoreoMgrLoad g_origChoreoMgrLoad = nullptr;
PFN_StartSxScript g_origStartSxScript = nullptr;
PFN_BigButtonNetCb g_origBigButtonNetCb = nullptr;
uint32_t* g_pChoreoPreloadStrict = nullptr;
uint16_t* g_pScriptCompId = nullptr;
uint16_t* g_pMovSyncCompId = nullptr;
uint16_t* g_pMovUpdCfg2CompId = nullptr;
typedef void(__cdecl* PFN_SxSetMovSync)(void* sxVM);
PFN_SxSetMovSync g_origSxSetMovSync = nullptr;
void* g_fnSpawnNodeOrigAsync = nullptr;
void* g_fnSpawnNodeOrigSync = nullptr;
void* g_fnMeridianNodeSerThunk = nullptr;
void* g_fnSpawnActorNodeSer = nullptr;
// Patch 19c + 20a: TagManager late-join & live MissionGiver tag sync (ZERO hardcoded RVAs)
typedef uint8_t(__thiscall* PFN_TagMgrSendNetTag)(void* self, uint32_t ah, void* tagNode, uint8_t isRemove, uint32_t netScope);
typedef uint8_t(__thiscall* PFN_TagMgrRecordLateJoin)(void* self, uint32_t ah, void* tagNode);
typedef void(__thiscall* PFN_TagMgrRemoveLateJoin)(void* self, uint32_t ah, void* tagNode);
typedef void(__thiscall* PFN_TagMgrDeserializeLateJoin)(void* self, void* buf);
typedef uint32_t(__thiscall* PFN_GetTagPoolId)(void* pool, const char* poolName, uint32_t createFlag);
typedef void*(__thiscall* PFN_TagMgrGetOrCreateNode)(void* self, uint32_t poolId, const char* tagStr, uint8_t createFlag);
typedef void(__thiscall* PFN_TagMgrApplyActorTag)(void* self, uint32_t ah, void* tagNode, uint32_t flag1, uint32_t flag0);
typedef void(__thiscall* PFN_TagMgrRemoveActorTag)(void* self, uint32_t ah, void* tagNode, uint32_t flag1, uint32_t flag0);
typedef void(__thiscall* PFN_TagMgrNotifyTagAdded)(void* self, void* pCStr);
typedef void(__thiscall* PFN_TagSyncRecv)(void* self, void* msgData, void* a2, void* a3);
typedef uint8_t*(__thiscall* PFN_GetMsgBuf)(void* msgData);
void** g_ppTagManager = nullptr;
void** g_ppInternPool = nullptr;
const char* g_pTagPoolName = nullptr;
PFN_TagMgrSendNetTag g_origTagMgrSendNetTag = nullptr;
PFN_TagMgrRecordLateJoin g_fnTagMgrRecordLateJoin = nullptr;
PFN_TagMgrRemoveLateJoin g_fnTagMgrRemoveLateJoin = nullptr;
PFN_TagMgrDeserializeLateJoin g_origTagMgrDeserializeLateJoin = nullptr;
PFN_GetTagPoolId g_fnGetTagPoolId = nullptr;
PFN_TagMgrGetOrCreateNode g_fnTagMgrGetOrCreateNode = nullptr;
PFN_TagMgrApplyActorTag g_fnTagMgrApplyActorTag = nullptr;
PFN_TagMgrRemoveActorTag g_fnTagMgrRemoveActorTag = nullptr;
PFN_TagMgrNotifyTagAdded g_fnTagMgrNotifyTagAdded = nullptr;
PFN_TagSyncRecv g_origTagSyncRecv = nullptr;
PFN_GetMsgBuf g_fnGetMsgBuf = nullptr;
typedef void*(__cdecl* PFN_GetCActorFromHandle)(uint32_t ah);
PFN_GetCActorFromHandle g_fnGetCActorFromHandle = nullptr;
// Patch 20b + 21b: Preserve unspawned SpawnGroupNode serializer groups across PreDeserialize Despawn/Respawn
typedef void(__thiscall* PFN_SpawnGroupPreDeser)(void* self, uint32_t gid, uint32_t portionId, void* bs, uint8_t flag);
typedef void(__thiscall* PFN_SerUnregisterGroup)(void* self, uint32_t gid);
PFN_SpawnGroupPreDeser g_origSpawnGroupPreDeser = nullptr;
PFN_SerUnregisterGroup g_origSerUnregisterGroup = nullptr;
static thread_local uint32_t g_suppressUnregGroupId = 0;
static uint32_t g_skippedAlreadySpawnedSgGids[64]{};
static size_t g_skippedAlreadySpawnedSgCount = 0;
static void RecordSkippedAlreadySpawnedSgGid(uint32_t gid) {
    if (gid == 0) return;
    for (size_t i = 0; i < g_skippedAlreadySpawnedSgCount; ++i) {
        if (g_skippedAlreadySpawnedSgGids[i] == gid) return;
    }
    if (g_skippedAlreadySpawnedSgCount < 64) {
        g_skippedAlreadySpawnedSgGids[g_skippedAlreadySpawnedSgCount++] = gid;
    }
}
static bool IsSkippedAlreadySpawnedSgGid(uint32_t gid) {
    if (gid == 0) return false;
    for (size_t i = 0; i < g_skippedAlreadySpawnedSgCount; ++i) {
        if (g_skippedAlreadySpawnedSgGids[i] == gid) return true;
    }
    return false;
}
// Patch 20d + 21a/d: CCast DO scan + SpawnActorNode flush + DistanceAlphaFade & ShutdownActor protection
typedef void(__thiscall* PFN_BaseActorFlush)(void* actPtr, uint8_t force);
typedef void(__thiscall* PFN_CCastShutdownActor)(void* castMgr, void* cactor);
typedef uint8_t(__thiscall* PFN_ChoreoMgrStop)(void* choreoMgr, uint32_t choreoHandle);
typedef void(__thiscall* PFN_SpawnActorNodeSer)(void* self, void* bitStream);
typedef void(__thiscall* PFN_SetDistFade)(void* renderComp, int32_t dist);
void** g_ppCCast = nullptr;
uint16_t* g_pRenderCompId = nullptr;
PFN_BaseActorFlush g_fnBaseActorFlush = nullptr;
PFN_CCastShutdownActor g_origCCastShutdownActor = nullptr;
PFN_ChoreoMgrStop g_origChoreoMgrStop = nullptr;
PFN_SpawnActorNodeSer g_origSpawnActorNodeSer = nullptr;
PFN_SetDistFade g_origSetDistFadeStart = nullptr;
PFN_SetDistFade g_fnSetDistFadeEnd = nullptr;
// Patch 22a: Guest Read-Only Save Isolation (PLAYSET_MAP_SYNC_ARCHITECTURE.md)
using PFN_AutoSaveWorld = uint32_t(__thiscall*)(void*, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
using PFN_AutoSaveProfile = uint32_t(__thiscall*)(void*, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
PFN_AutoSaveWorld g_origAutoSaveWorld = nullptr;
PFN_AutoSaveProfile g_origAutoSaveProfile = nullptr;

// Patch 22b: Hybrid HTTP/TCP Campaign Snapshot Pipeline (PLAYSET_MAP_SYNC_ARCHITECTURE.md)
using PFN_NetMsgGetBuf = void*(__thiscall*)(void*);
using PFN_NetMsgGetSize = uint32_t(__thiscall*)(void*, uint32_t);
using PFN_LockMgrDeser = void(__thiscall*)(void*, const void*, uint32_t, uint32_t);
using PFN_StatsMgrDeser = void(__thiscall*)(void*, const void*);
using PFN_MissionMgrDeser = void(__thiscall*)(void*, const void*);
using PFN_GetBitMaskByIndex = void*(__cdecl*)(uint32_t);
using PFN_CustomBitMaskOp = uint8_t(__thiscall*)(void*, void*);
PFN_NetMsgGetBuf g_fnNetMsgGetBuf = nullptr;
PFN_NetMsgGetSize g_fnNetMsgGetSize = nullptr;
PFN_LockMgrDeser g_fnLockMgrDeser = nullptr;
void** g_ppStatsManager = nullptr;
PFN_StatsMgrDeser g_fnStatsMgrDeser1 = nullptr;
PFN_StatsMgrDeser g_fnStatsMgrDeser2 = nullptr;
void** g_ppMissionManager = nullptr;
PFN_MissionMgrDeser g_fnMissionMgrDeser = nullptr;
uint16_t* g_pStateBitmaskCompId = nullptr;
PFN_GetBitMaskByIndex g_fnGetBitMaskByIndex = nullptr;
PFN_CustomBitMaskOp g_fnCustomBitMaskTest = nullptr;
PFN_CustomBitMaskOp g_fnCustomBitMaskSet = nullptr;
PFN_CustomBitMaskOp g_fnCustomBitMaskClear = nullptr;

struct MissionBitEntry {
    uint32_t doHandle;
    uint16_t mask11; // bits 0..10 correspond to CustomBitMask indices 0x1B9C..0x1BA6
    uint16_t reserved;
};

static std::mutex g_snapMutex;
static std::string g_activeSessionCode;
static std::vector<std::vector<uint8_t>> g_hostSnapLocks;
static std::vector<std::vector<uint8_t>> g_hostSnapStats;
static std::vector<std::vector<uint8_t>> g_hostSnapMiss;
static std::vector<MissionBitEntry> g_hostMissionBits;
static std::atomic<bool> g_hostSnapDirty{false};
static std::vector<uint8_t> g_clientSnapPending;
static uint64_t g_clientSnapPendingGen = 0;
static std::atomic<uint64_t> g_clientSnapAppliedGen{0};
static std::vector<MissionBitEntry> g_clientPendingMissionBits;
static uint64_t g_lastHostMbitScanTick = 0;

using PFN_MissionBroadcastMsg = void(__thiscall*)(void* self, uint32_t msgId, const void* buf, uint32_t size, uint32_t prio, uint32_t dest, uint32_t flags);
using PFN_SyncMissionGiverRemote = void(__thiscall*)(void* missionMgr, uint32_t missionId, const char* tagStr, uint8_t isRemove);
using PFN_SendHostMissionSyncLateJoin = void(__thiscall*)(void* missionMgr, uint32_t zoneId, uint32_t mode, uint32_t stationId, uint32_t a4, uint32_t a5, uint32_t a6);
static PFN_MissionBroadcastMsg g_origMissionBroadcastMsg = nullptr;
static PFN_SyncMissionGiverRemote g_fnSyncMissionGiverRemote = nullptr;
static PFN_SendHostMissionSyncLateJoin g_fnSendHostMissionSyncLateJoin = nullptr;
static std::vector<uint32_t> g_hostMissionZoneIds;
static uint64_t g_lastHostMissTriggerTick = 0;
static std::vector<std::vector<uint8_t>> g_hostSnapMgvr;
static std::vector<std::vector<uint8_t>> g_clientPendingMgvr;
static uint64_t g_clientMgvrNextApplyTick = 0;
static int g_clientMgvrApplyPasses = 0;

static constexpr uint32_t kSnapMagic = 0x31524F49u; // "IOR1"
static constexpr uint32_t kSnapTagLock = 0x4B434F4Cu; // "LOCK"
static constexpr uint32_t kSnapTagStat = 0x54415453u; // "STAT"
static constexpr uint32_t kSnapTagMiss = 0x5353494Du; // "MISS"
static constexpr uint32_t kSnapTagMbit = 0x5449424Du; // "MBIT"
static constexpr uint32_t kSnapTagMgvr = 0x5256474Du; // "MGVR"
static constexpr uint32_t kSnapTagXfrm = 0x4D524658u; // "XFRM"
struct HostActorXfrmEntry {
    uint32_t ah;
    float pos[3];
    float quat[4];
};
static std::vector<HostActorXfrmEntry> g_hostActorXfrms;
static std::vector<HostActorXfrmEntry> g_clientPendingXfrms;
static uint64_t g_clientXfrmLastApplyTick = 0;
static int g_clientXfrmApplyPasses = 0;
static std::atomic<bool> g_clientAvatarReady{false};
static uint64_t g_lastCastDoScanTick = 0;
static uint32_t g_protectedNoShutdownAhs[256]{};
static size_t g_protectedNoShutdownCount = 0;
static uint32_t g_kioskChoreoHandles[32]{};
static size_t g_kioskChoreoCount = 0;
static void RegisterProtectedNoShutdownAh(uint32_t ah) {
    if (ah == 0) return;
    for (size_t i = 0; i < g_protectedNoShutdownCount; ++i) {
        if (g_protectedNoShutdownAhs[i] == ah) return;
    }
    if (g_protectedNoShutdownCount < 256) {
        g_protectedNoShutdownAhs[g_protectedNoShutdownCount++] = ah;
    }
}
static bool IsProtectedNoShutdownAh(uint32_t ah) {
    if (ah == 0) return false;
    for (size_t i = 0; i < g_protectedNoShutdownCount; ++i) {
        if (g_protectedNoShutdownAhs[i] == ah) return true;
    }
    return false;
}
static void RegisterKioskChoreoHandle(uint32_t h) {
    if (h == 0) return;
    for (size_t i = 0; i < g_kioskChoreoCount; ++i) {
        if (g_kioskChoreoHandles[i] == h) return;
    }
    if (g_kioskChoreoCount < 32) {
        g_kioskChoreoHandles[g_kioskChoreoCount++] = h;
    }
}
static bool IsKioskChoreoHandle(uint32_t h) {
    if (h == 0) return false;
    for (size_t i = 0; i < g_kioskChoreoCount; ++i) {
        if (g_kioskChoreoHandles[i] == h) return true;
    }
    return false;
}
struct PendingClientActorTag {
    uint32_t ah;
    uint32_t doHandle;
    std::string tag;
    uint64_t queuedTick;
};
std::vector<PendingClientActorTag> g_pendingClientActorTags;
std::vector<std::string> g_clientAppliedTagKeys;
struct DoAhMapEntry {
    uint32_t doHandle;
    uint32_t ah;
};
static DoAhMapEntry g_clientDoAhMap[1024]{};
static size_t g_clientDoAhCount = 0;
static void RecordClientDoHandleMapping(uint32_t doHandle, uint32_t ah) {
    if (doHandle == 0 || ah == 0) return;
    for (size_t i = 0; i < g_clientDoAhCount; ++i) {
        if (g_clientDoAhMap[i].doHandle == doHandle) {
            g_clientDoAhMap[i].ah = ah;
            return;
        }
    }
    if (g_clientDoAhCount < 1024) {
        g_clientDoAhMap[g_clientDoAhCount++] = DoAhMapEntry{ doHandle, ah };
    }
}
static uint32_t LookupClientAhByDoHandle(uint32_t doHandle) {
    if (doHandle == 0) return 0;
    for (size_t i = 0; i < g_clientDoAhCount; ++i) {
        if (g_clientDoAhMap[i].doHandle == doHandle) {
            return g_clientDoAhMap[i].ah;
        }
    }
    return 0;
}
static void DrainPendingClientActorTags();
// Patch 16: SerializerMgr deferred deserialization + BigButton::Serialize + ChoreoMgr::FireImpulse
typedef void*(__thiscall* PFN_SerSerializeGroup)(void* self, uint32_t groupIdx, uint8_t flag1, uint8_t flag2, uint8_t flag3);
typedef void(__thiscall* PFN_SerDeserializeGroup)(void* self, uint32_t groupId, void* stream, uint8_t a3, uint8_t a4);
typedef int(__thiscall* PFN_SerFindGroupIdx)(void* self, uint32_t groupId, uint32_t startIdx);
typedef uint8_t(__thiscall* PFN_BitStreamTag)(void* bs, uint32_t unk, uint32_t fourcc);
typedef uint8_t(__thiscall* PFN_BitStreamReadBits)(void* bs, uint32_t* outVal, uint32_t numBits);
typedef void(__thiscall* PFN_FreeBitStream)(void* bs, uint8_t flag);
typedef void(__thiscall* PFN_BigButtonSer)(void* bbSerObj, void* userArg, void* stream);
typedef void(__thiscall* PFN_BigButtonActivate)(void* bbComp);
typedef uint8_t(__thiscall* PFN_ChoreoFireImpulse)(void* self, uint32_t choreoHandle, const char* nodeName, const char* impulseName);
typedef void*(__thiscall* PFN_ChoreoFindByHandle)(void* self, uint32_t choreoHandle, uint8_t arg2);
typedef uint8_t(__thiscall* PFN_ChoreoPlaceAnchor)(void* self, const char* anchorName, void* posPtr, void* oriPtr, void* scalePtr, uint8_t randYaw);
typedef void*(__thiscall* PFN_ChoreoFindAnchor)(void* self, const char* anchorName);
typedef void(__thiscall* PFN_SerOnPacketRecv)(void* self, void* bitStream);
typedef uint32_t(__thiscall* PFN_SerOnPacketHeader)(void* self, uint8_t* outHasMore, void* bitStream, uint32_t a3, uint32_t a4);
typedef uint8_t(__thiscall* PFN_SerAddCallback)(void* self, void* cbPair, uint32_t userArg, void* ownerObj, uint32_t groupId);
typedef void*(__thiscall* PFN_SerCompFind)(void* compMap, void* outTmp, uint32_t* keyPtr);
typedef void*(__thiscall* PFN_SerLookupCb)(void* self, uint32_t cbHandle);
typedef uint32_t(__thiscall* PFN_GetLocalStationId)(void* netMgr);
PFN_SerSerializeGroup g_origSerSerializeGroup = nullptr;
PFN_SerDeserializeGroup g_origSerDeserializeGroup = nullptr;
PFN_SerOnPacketRecv g_origSerOnPacketRecv = nullptr;
PFN_SerOnPacketHeader g_origSerOnPacketHeader = nullptr;
PFN_SerAddCallback g_origSerAddCallback = nullptr;
using PFN_SerGetCurrentGroupId = uint32_t(__thiscall*)(void* self);
using PFN_ActorPublishNet = void(__thiscall*)(void* cactor);
using PFN_BehaviorCompDtor = void(__thiscall*)(void* self);
static PFN_SerGetCurrentGroupId g_fnSerGetCurrentGroupId = nullptr;
static PFN_ActorPublishNet g_fnActorPublishNet = nullptr;
static PFN_BehaviorCompDtor g_origBehaviorCompDtor = nullptr;
static uintptr_t g_rdataStartAddr = 0;
static uintptr_t g_rdataEndAddr = 0;
static uintptr_t g_textStartAddr = 0;
static uintptr_t g_textEndAddr = 0;
PFN_SerFindGroupIdx g_fnSerFindGroupIdx = nullptr;
PFN_SerLookupCb g_fnSerLookupCb = nullptr;
PFN_SerCompFind g_fnSerCompFind = nullptr;
void** g_ppSerCompMap = nullptr;
PFN_BitStreamTag g_fnBitStreamTagBegin = nullptr;
PFN_BitStreamReadBits g_fnBitStreamReadBits = nullptr;
PFN_BitStreamTag g_fnBitStreamTagEnd = nullptr;
PFN_FreeBitStream g_fnFreeBitStream = nullptr;
PFN_BigButtonSer g_origBigButtonSer = nullptr;
PFN_BigButtonActivate g_fnBigButtonActivate = nullptr;
uint16_t* g_pBigButtonCompId = nullptr;
PFN_ChoreoFireImpulse g_origChoreoFireImpulse = nullptr;
PFN_ChoreoFindByHandle g_fnChoreoFindByHandle = nullptr;
PFN_ChoreoPlaceAnchor g_origChoreoPlaceAnchor = nullptr;
PFN_ChoreoFindAnchor g_fnChoreoFindAnchor = nullptr;
PFN_GetLocalStationId g_fnGetLocalStationId = nullptr;
void* g_pMsgDisp = nullptr;
struct DeferredSerItem {
    void* mgr;
    uint32_t groupId;
    uint32_t groupKey;
    void* stream;
    uint16_t hostCbs;
    uint64_t queuedTick;
};
struct DeferredSerPkt {
    void* mgr;
    uint32_t pktKey;
    void* stream;
    uint64_t queuedTick;
};
struct DeferredSxScript {
    void* scriptComp;
    uint32_t ah;
    std::string scriptPath;
    uint8_t mode;
    uint64_t queuedTick;
};
std::vector<DeferredSerItem> g_deferredSerQueue;
std::vector<DeferredSerPkt> g_deferredPktQueue;
std::vector<DeferredSxScript> g_deferredSxScripts;
std::atomic<bool> g_inDeferredSerReplay{false};
std::atomic<bool> g_inDeferredPktReplay{false};
std::atomic<bool> g_inDeferredSxReplay{false};
static void ProcessDeferredSerializers();
static void DrainDeferredSxScripts();
static void SendClientLateJoinTagOnce(const char* reason);
static void MaybeSendClientLateJoinTag();
static void* SafeFindActorPtr(uint32_t actorHandle);
static bool SafeGetActorWorldPos(uint32_t actorHandle, float outPos[3]);
static bool IsPrintableAsciiStr(const char* s, size_t maxLen = 96) {
    if (!s) return false;
    __try {
        size_t len = 0;
        while (len < maxLen) {
            unsigned char c = static_cast<unsigned char>(s[len]);
            if (c == 0) return len > 0;
            if (c < 0x20 || c > 0x7E) return false;
            ++len;
        }
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
static constexpr uint32_t kClientLocalOnlySpawnFlag = 0x40000000u;
std::atomic<int> g_pbSfCnt{0}, g_pbSfLocalCnt{0}, g_pbNsCnt{0}, g_pbAmCnt{0}, g_pbShCnt{0}, g_pbShFalseCnt{0};
std::atomic<int> g_p2DispCnt{0}, g_p2DispS0{0}, g_p2DispS1{0}, g_p2MmsCnt{0};
std::atomic<int> g_p2IsCnt{0}, g_p2IsSend{0}, g_p2IsSkip{0}, g_p2IsEn0{0};
std::atomic<int> g_p2ExtCnt{0}, g_p2Ext6{0}, g_p2Ext8{0};
std::atomic<bool> g_hasHostStartPos{false};
float g_lastHostStartPos[3] = { 0.0f, 0.0f, 0.0f };
void** g_ppVRPC2 = nullptr;
void** g_ppVRPC3 = nullptr;
void** g_ppInputMgr = nullptr;
std::atomic<bool> g_allowOurTeleport{false};
uint16_t* g_pTransformCompId = nullptr;
float* g_pGameTime = nullptr;
uint32_t g_vtEyeCamera = 0;
void** g_ppGameUIState = nullptr;
void** g_ppHudMgr = nullptr;
uint8_t* g_pHudHidden = nullptr;
std::atomic<bool> g_reqOpenVRLoadout{false};
void** g_ppMsgDispatcher = nullptr;
uint32_t* g_pActiveCutsceneCount = nullptr;
PFN_CStringCtor g_fnCStringCtor = nullptr;
PFN_CStringDtor g_fnCStringDtor = nullptr;
uint32_t* g_pPendingMeridiansCount = nullptr;
void*** g_pPendingMeridiansArr = nullptr;
void** g_ppAvatarMgr = nullptr;
void** g_ppVirtualReader = nullptr;
PFN_ZoneMgrGetZoneEntry g_fnZoneMgrGetZoneEntry = nullptr;
PFN_UintVecReserve g_fnUintVecReserve = nullptr;
PFN_ZoneMgrAddZoneDeps g_fnZoneMgrAddZoneDeps = nullptr;
PFN_ZoneMgrGetZoneName g_fnZoneMgrGetZoneName = nullptr;
PFN_ZoneMgrAreAllZonesLoaded g_fnZoneMgrAreAllZonesLoaded = nullptr;
PFN_ZoneMgrGetZoneState g_fnZoneMgrGetZoneState = nullptr;
PFN_PlayerMgrGetFirstPlayer g_fnPlayerMgrGetFirstPlayer = nullptr;
void** g_ppZoneMgr = nullptr;
void** g_ppNetMgr = nullptr;
void* g_pDOZoneMap = nullptr;
void** g_ppPlayerMgr = nullptr;
void** g_ppPlayerMgr2 = nullptr;
uint32_t* g_pLoadState = nullptr;
std::atomic<int> g_playsetDiagStateLogs{0};

void Logf(const char* fmt, ...);
void FormatAddress(uintptr_t addr, char* out, size_t outSize);

static const char* SafeGetZoneName(void* zoneMgr, uint32_t zoneId) {
    if (!zoneMgr || !g_fnZoneMgrGetZoneName || zoneId == 0) return "?";
    const char* s = g_fnZoneMgrGetZoneName(zoneMgr, zoneId, 1);
    return (s && s[0]) ? s : "?";
}

static uint32_t SafeGetNetSyncState(uint32_t zoneId, uint8_t* outIsHost) {
    if (outIsHost) *outIsHost = 2;
    if (!g_ppNetMgr || !*g_ppNetMgr) return 0xFFFFFFFFu;
    void* nm = *g_ppNetMgr;
    void** vt = *reinterpret_cast<void***>(nm);
    if (!vt) return 0xFFFFFFFFu;
    if (outIsHost) {
        auto fnHost = reinterpret_cast<PFN_NetMgrIsHost>(vt[0x24 / 4]);
        *outIsHost = fnHost ? fnHost(nm) : 2;
    }
    auto fnSync = reinterpret_cast<PFN_NetMgrGetZoneSyncState>(vt[0xA8 / 4]);
    return fnSync ? fnSync(nm, zoneId) : 0xFFFFFFFFu;
}

static void* ResolveDOZoneMap() {
    if (g_pDOZoneMap) return g_pDOZoneMap;
    if (!g_ppNetMgr || !*g_ppNetMgr) return nullptr;
    void* nm = *g_ppNetMgr;
    void** vt = *reinterpret_cast<void***>(nm);
    if (!vt || !vt[0x9C / 4]) return nullptr;
    auto* fnHasDOZone = reinterpret_cast<uint8_t*>(vt[0x9C / 4]);
    // HasDOZone: 8B 44 24 04 53 50 32 DB E8 <rel32 FindDOZone>
    if (fnHasDOZone[8] != 0xE8) return nullptr;
    int32_t rel = 0;
    memcpy(&rel, fnHasDOZone + 9, 4);
    uint8_t* fnFindDOZone = fnHasDOZone + 8 + 5 + rel;
    // Inside FindDOZone: 50 B9 <DOZoneMap> E8 <rel32>
    g_fnFindDOCell = reinterpret_cast<PFN_FindDOCell>(fnFindDOZone);
    for (size_t k = 0x10; k + 7 <= 0x60; ++k) {
        if (fnFindDOZone[k] == 0x50 && fnFindDOZone[k + 1] == 0xB9 && fnFindDOZone[k + 6] == 0xE8) {
            uint32_t mapAddr = 0;
            memcpy(&mapAddr, fnFindDOZone + k + 2, 4);
            g_pDOZoneMap = reinterpret_cast<void*>(static_cast<uintptr_t>(mapAddr));
            Logf("[PLAYSET-MP] OK DOZoneMap resolvido dinamicamente @ %p (via FindDOZone=%p)",
                 g_pDOZoneMap, fnFindDOZone);
            return g_pDOZoneMap;
        }
    }
    return nullptr;
}

static bool IsOnlinePlaysetClient() {
    if (!g_cfg.playsetMultiplayer || !g_ppNetMgr || !*g_ppNetMgr) return false;
    void* nm = *g_ppNetMgr;
    void** vt = *reinterpret_cast<void***>(nm);
    if (!vt || !vt[0x20 / 4] || !vt[0x24 / 4]) return false;
    auto fnIsOnline = reinterpret_cast<PFN_NetMgrBool>(vt[0x20 / 4]);
    auto fnIsHost = reinterpret_cast<PFN_NetMgrBool>(vt[0x24 / 4]);
    return fnIsOnline(nm) != 0 && fnIsHost(nm) == 0;
}

static bool IsClientInPlayset() {
    if (!IsOnlinePlaysetClient() || !g_ppZoneMgr || !*g_ppZoneMgr || !g_origZoneMgrGetBoolProp) return false;
    void* zm = *g_ppZoneMgr;
    uint32_t activeZone = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(zm) + 0x19C);
    return activeZone != 0 && g_origZoneMgrGetBoolProp(zm, "WorldIsPlayset", activeZone, 0, 0) != 0;
}

static void CollectActiveHostDOZones(std::vector<uint32_t>& outZones) {
    outZones.clear();
    void* mapPtr = ResolveDOZoneMap();
    if (!mapPtr || !g_ppNetMgr || !*g_ppNetMgr) return;
    void* nm = *g_ppNetMgr;
    void** vt = *reinterpret_cast<void***>(nm);
    if (!vt || !vt[0xA8 / 4]) return;
    auto fnSync = reinterpret_cast<PFN_NetMgrGetZoneSyncState>(vt[0xA8 / 4]);

    auto* rawMap = reinterpret_cast<uint8_t*>(mapPtr);
    auto** buckets = *reinterpret_cast<Di3DOZoneNode***>(rawMap + 0x14);
    uint32_t bucketCount = *reinterpret_cast<uint32_t*>(rawMap + 0x1C);
    if (!buckets || bucketCount == 0 || bucketCount > 4096) return;

    for (uint32_t b = 0; b < bucketCount; ++b) {
        Di3DOZoneNode* node = buckets[b];
        for (int guard = 0; node && guard < 64; ++guard, node = node->next) {
            uint32_t zid = node->zoneId;
            if (zid == 0) continue;
            uint32_t st = fnSync(nm, zid);
            if (st >= 2 && st <= 15) {
                bool dup = false;
                for (uint32_t existing : outZones) {
                    if (existing == zid) { dup = true; break; }
                }
                if (!dup) outZones.push_back(zid);
            }
        }
    }
}

// Enables full Quazal Net-Z zone/entity/avatar replication in Play Sets (vtable[0x44])
// whenever an online session is active, so Clients act as true Clients (IsHostForZone==false)
// and Host replicates AI/avatars/objects/StartPos normally.
uint8_t __fastcall Hook_NetMgrIsReplicationEnabled(void* self, void* /*edx*/) {
    uint8_t orig = g_origNetMgrIsRepEnabled ? g_origNetMgrIsRepEnabled(self) : 0;
    if (orig) return 1;
    if (g_cfg.playsetMultiplayer && self) {
        void** vt = *reinterpret_cast<void***>(self);
        if (vt && vt[0x20 / 4]) {
            auto fnIsOnline = reinterpret_cast<PFN_NetMgrBool>(vt[0x20 / 4]);
            if (fnIsOnline(self) != 0) {
                return 1;
            }
        }
    }
    return 0;
}

uint8_t __fastcall Hook_NeedsClientZoneSync(void* self, void* /*edx*/) {
    uint8_t orig = g_origNeedsClientZoneSync ? g_origNeedsClientZoneSync(self) : 0;
    if (orig) return 1;
    if (self && IsOnlinePlaysetClient()) {
        std::vector<uint32_t> hostZones;
        CollectActiveHostDOZones(hostZones);
        if (!hostZones.empty()) {
            uint32_t activeCnt = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(self) + 0x1BC);
            uint32_t* activeArr = *reinterpret_cast<uint32_t**>(reinterpret_cast<uint8_t*>(self) + 0x1B8);
            for (uint32_t hz : hostZones) {
                bool found = false;
                if (activeArr && activeCnt <= 64) {
                    for (uint32_t i = 0; i < activeCnt; ++i) {
                        if (activeArr[i] == hz) { found = true; break; }
                    }
                }
                if (!found) return 1;
            }
        }
    }
    return 0;
}

void __fastcall Hook_ClientSyncZones(void* self, void* /*edx*/, Di3UintVec* unloadList, Di3UintVec* loadList) {
    if (g_origClientSyncZones) {
        g_origClientSyncZones(self, unloadList, loadList);
    }
    if (!self || !loadList || !g_fnUintVecReserve || !IsOnlinePlaysetClient()) return;

    std::vector<uint32_t> hostZones;
    CollectActiveHostDOZones(hostZones);
    if (hostZones.empty()) return;

    for (uint32_t hz : hostZones) {
        bool already = false;
        if (loadList->data && loadList->count <= 256) {
            for (uint32_t i = 0; i < loadList->count; ++i) {
                if (loadList->data[i] == hz) { already = true; break; }
            }
        }
        if (already) continue;

        if (loadList->count >= loadList->capacity) {
            g_fnUintVecReserve(loadList, loadList->count + 1);
        }
        if (loadList->data) {
            loadList->data[loadList->count] = hz;
            loadList->count += 1;
        }
        if (g_fnZoneMgrAddZoneDeps) {
            g_fnZoneMgrAddZoneDeps(self, hz, loadList);
        }

        static std::atomic<int> s_syncLogs{0};
        if (s_syncLogs.fetch_add(1) < 12) {
            Logf("[PLAYSET-MP] ClientSyncZones += Host DOZone 0x%04X \"%s\" (netSync=%u)",
                 hz, SafeGetZoneName(self, hz), SafeGetNetSyncState(hz, nullptr));
        }
    }
}

void __fastcall Hook_ExecuteZoneRule(void* self, void* /*edx*/, void* ruleList) {
    if (IsOnlinePlaysetClient()) {
        static std::atomic<int> s_skipRuleLogs{0};
        if (s_skipRuleLogs.fetch_add(1) < 12) {
            Logf("[PLAYSET-MP] Skipped local ExecuteZoneRule on Client (Host DOZoneMap is authoritative)");
        }
        return;
    }
    if (g_origExecuteZoneRule) {
        g_origExecuteZoneRule(self, ruleList);
    }
}

static void RefreshHostMissionBitsSnapshot(bool force);

void __cdecl Hook_MeridianActivate() {
    // Patch 22g: Periodically scan Host MissionGiver '!' CustomBitMask bits (0x1B9C..0x1BA6)
    // outside the Client-only block so Host runs it after m_curMissionGiverEmoticonUpdateDelay!
    RefreshHostMissionBitsSnapshot(false);

    // Patch 15a (Phase 3): Let Host-synced Play Set Meridian graphs (flgCC & 0x40) — including all
    // mission graphs (*__missiongraph) and synced mission instances from TargetZoneMasterToClient —
    // activate NATIVELY via vanilla Meridian_Activate! Every MissionManager node already checks
    // Meridian::IsHost() internally so Client skips Host-only spawns while activating mission UI,
    // objectives, triggers, doors/barriers, and plaza props.
    // Only suppress *_SPACE graphs during initial load (loadSt < 3), and for non-SPACE graphs still
    // missing bit 0x40 after 1.5s (e.g. TCW_Coruscant_MASTER / tcw_cor_plaza.oct / zonetransitions),
    // promote bit 0x40 so vanilla Meridian_Activate starts them cleanly without stalling zone state 11.
    if (g_pPendingMeridiansCount && g_pPendingMeridiansArr && g_pPendingMeridiansVec &&
        g_fnMeridianCanActivate && g_fnMeridianIsPaused && g_fnPendingMeridiansRemove &&
        IsClientInPlayset()) {
        // Patch 16b + 17d + 18a + 19c: Retry deferred SerializerMgr packets/groups, (0,0,0) SX scripts & late-join NPC tags
        ProcessDeferredSerializers();
        DrainDeferredSxScripts();
        DrainPendingClientActorTags();
        // Patch 18c + 19c: Fallback + post-loadSt==3 refresh of ClientLateJoinTag
        MaybeSendClientLateJoinTag();
        static std::unordered_map<void*, uint64_t> s_merFirstSeen;
        static std::atomic<int> s_nativeLogCnt{0};
        static std::atomic<int> s_timeoutLogCnt{0};
        static std::atomic<int> s_postLoadLogCnt{0};
        static std::atomic<int> s_spaceSupLogCnt{0};
        static std::atomic<int> s_localChoLogCnt{0};

        uint32_t cnt = *g_pPendingMeridiansCount;
        void** arr = *g_pPendingMeridiansArr;
        uint32_t loadSt = g_pLoadState ? *g_pLoadState : 0u;
        if (cnt == 0 && !s_merFirstSeen.empty()) {
            s_merFirstSeen.clear();
        }
        if (arr && cnt > 0 && cnt <= 4096) {
            void* zm = (g_ppZoneMgr && *g_ppZoneMgr) ? *g_ppZoneMgr : nullptr;
            uint64_t nowTick = GetTickCount64();
            for (int i = static_cast<int>(cnt) - 1; i >= 0; --i) {
                arr = *g_pPendingMeridiansArr;
                if (!arr) break;
                auto* node = reinterpret_cast<uint8_t*>(arr[i]);
                if (!node) continue;
                if (!g_fnMeridianCanActivate(node)) continue;
                void** vt = *reinterpret_cast<void***>(node);
                auto fnIsNet = vt ? reinterpret_cast<PFN_MeridianBool>(vt[0x10 / 4]) : nullptr;
                if (!fnIsNet || !fnIsNet(node)) continue; // isNet==0 local/ambient graphs run natively
                if (node[0x14] & 0x04) continue;
                if (g_fnMeridianIsPaused(node)) continue;

                const char* gname = *reinterpret_cast<const char**>(node + 0x10);
                uint32_t zid = *reinterpret_cast<uint32_t*>(node + 0x38);
                const char* zname = SafeGetZoneName(zm, zid);
                uint8_t oldCC = node[0xCC];

                bool isSpaceGraph = false;
                if (gname && (strstr(gname, "SPACE") != nullptr || strstr(gname, "space") != nullptr)) {
                    isSpaceGraph = true;
                } else if (zname && (strstr(zname, "SPACE") != nullptr || strstr(zname, "space") != nullptr)) {
                    isSpaceGraph = true;
                }

                // Keep Space intro zone graph suppressed during initial load so Client never starts in Space
                if (isSpaceGraph && loadSt < 3) {
                    if (s_spaceSupLogCnt.fetch_add(1) < 12) {
                        Logf("[PLAYSET-MER] Patch 15a: Suppressed SPACE Meridian \"%s\" during load (zone=0x%04X \"%s\", flgCC=0x%02X)",
                             (gname && gname[0]) ? gname : "?", zid, zname, oldCC);
                    }
                    s_merFirstSeen.erase(node);
                    node[0xCC] |= 0x03;
                    g_fnPendingMeridiansRemove(g_pPendingMeridiansVec, static_cast<uint32_t>(i), 1);
                    continue;
                }

                // Already replicated from Host (bit 0x40 set): let vanilla Meridian_Activate start it natively!
                if (oldCC & 0x40) {
                    s_merFirstSeen.erase(node);
                    bool shouldLog = (loadSt >= 3)
                        ? (s_postLoadLogCnt.fetch_add(1) < 40)
                        : (s_nativeLogCnt.fetch_add(1) < 35);
                    if (shouldLog) {
                        Logf("[PLAYSET-MER] Patch 15a: Native start synced Meridian \"%s\" (zone=0x%04X \"%s\", flgCC=0x%02X, loadSt=%u)",
                             (gname && gname[0]) ? gname : "?", zid, zname, oldCC, loadSt);
                    }
                    continue;
                }

                // Patch 16a: Local script-loaded Choreographies (zone == 0x0000, e.g. SWG_Kiosk_Skill,
                // SWG_Kiosk_Mission, SWG_Lightsaber_Door, benches) NEVER receive Host 0x40 replication.
                // Delaying them by 1.5s caused Frame-0 ChoreographyFireImpulse calls to fire into paused
                // Meridian graphs and be dropped forever! Promote bit 0x40 IMMEDIATELY on Frame 0.
                if (zid == 0) {
                    node[0xCC] |= 0x40;
                    s_merFirstSeen.erase(node);
                    bool isKioskOrDoor = (gname && (strstr(gname, "Kiosk") != nullptr || strstr(gname, "kiosk") != nullptr ||
                                                    strstr(gname, "Door") != nullptr || strstr(gname, "door") != nullptr));
                    if (isKioskOrDoor || s_localChoLogCnt.fetch_add(1) < 15) {
                        Logf("[PLAYSET-MER] Patch 16a: Instant start local choreo Meridian \"%s\" (zone=0x0000, flgCC=0x%02X->0x%02X, loadSt=%u)",
                             (gname && gname[0]) ? gname : "?", oldCC, node[0xCC], loadSt);
                    }
                    continue;
                }

                // Not yet replicated (bit 0x40 == 0): wait up to 1.5s for Host sync, then promote bit 0x40
                auto it = s_merFirstSeen.find(node);
                if (it == s_merFirstSeen.end()) {
                    s_merFirstSeen[node] = nowTick;
                } else if ((nowTick - it->second) >= 1500) {
                    node[0xCC] |= 0x40;
                    s_merFirstSeen.erase(it);
                    bool shouldLog = (loadSt >= 3)
                        ? (s_postLoadLogCnt.fetch_add(1) < 40)
                        : (s_timeoutLogCnt.fetch_add(1) < 35);
                    if (shouldLog) {
                        Logf("[PLAYSET-MER] Patch 15a: 1.5s wait done -> starting Meridian \"%s\" (zone=0x%04X \"%s\", flgCC=0x%02X->0x%02X, loadSt=%u)",
                             (gname && gname[0]) ? gname : "?", zid, zname, oldCC, node[0xCC], loadSt);
                    }
                }
            }
        }
    }

    // Let vanilla Meridian_Activate start all ready graphs (both local and Host-synced Play Set graphs).
    if (g_origMeridianActivate) {
        g_origMeridianActivate();
    }
}

void __fastcall Hook_ZoneMgrSetZoneState(void* self, void* /*edx*/, uint32_t zoneId, uint32_t newState) {
    if (g_origZoneMgrSetZoneState) {
        g_origZoneMgrSetZoneState(self, zoneId, newState);
    }
    if (g_cfg.playsetMultiplayer) {
        int c = g_playsetDiagStateLogs.fetch_add(1);
        if (c < 160) {
            uint8_t isHost = 2;
            uint32_t netSync = SafeGetNetSyncState(zoneId, &isHost);
            const char* zname = SafeGetZoneName(self, zoneId);
            uint32_t loadSt = g_pLoadState ? *g_pLoadState : 999u;
            Logf("[PLAYSET-DIAG] SetZoneState(zone=0x%04X \"%s\", state=%u, netSync=%u, isHost=%u, loadState=%u)",
                 zoneId, zname, newState, netSync, isHost, loadSt);
        }
    }
}

uint8_t __fastcall Hook_HostHandleReqStartPos(void* self, void* /*edx*/, uint32_t playerSlot, uint32_t stationId, uint8_t retry) {
    uint8_t pm2Ready = self ? *(reinterpret_cast<uint8_t*>(self) + 0x60) : 99;
    uint32_t maxSlots = self ? *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(self) + 0x48) : 999;
    uint8_t ret = g_origHostHandleReqStartPos ? g_origHostHandleReqStartPos(self, playerSlot, stationId, retry) : 0;
    if (g_cfg.playsetMultiplayer) {
        static std::atomic<int> s_cnt{0};
        if (s_cnt.fetch_add(1) < 20) {
            Logf("[PLAYSET-DIAG] Host HandleReqStartPos(slot=%u, station=0x%X, retry=%u, pm2Ready=%u, maxSlots=%u) -> ret=%u",
                 playerSlot, stationId, retry, pm2Ready, maxSlots, ret);
        }
    }
    return ret;
}

void __fastcall Hook_ClientRecvStartPos(void* self, void* /*edx*/, void* msgBuf) {
    int slot = msgBuf ? *reinterpret_cast<int*>(msgBuf) : -99;
    int maxSlots = self ? *reinterpret_cast<int*>(reinterpret_cast<uint8_t*>(self) + 0x48) : -99;
    uint32_t flags = msgBuf ? *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(msgBuf) + 0x24) : 0;
    uint32_t zone = msgBuf ? *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(msgBuf) + 0x20) : 0;
    float px = msgBuf ? *reinterpret_cast<float*>(reinterpret_cast<uint8_t*>(msgBuf) + 0x04) : 0.0f;
    float py = msgBuf ? *reinterpret_cast<float*>(reinterpret_cast<uint8_t*>(msgBuf) + 0x08) : 0.0f;
    float pz = msgBuf ? *reinterpret_cast<float*>(reinterpret_cast<uint8_t*>(msgBuf) + 0x0C) : 0.0f;
    uint32_t stBefore = 999;
    if (self && slot >= 0 && slot < maxSlots) {
        void** entries = *reinterpret_cast<void***>(reinterpret_cast<uint8_t*>(self) + 0x08);
        if (entries && entries[slot]) {
            stBefore = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(entries[slot]) + 0x28);
        }
    }
    if (g_origClientRecvStartPos) {
        g_origClientRecvStartPos(self, msgBuf);
    }
    uint32_t stAfter = 999;
    if (self && slot >= 0 && slot < maxSlots) {
        void** entries = *reinterpret_cast<void***>(reinterpret_cast<uint8_t*>(self) + 0x08);
        if (entries && entries[slot]) {
            stAfter = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(entries[slot]) + 0x28);
        }
    }
    if (g_cfg.playsetMultiplayer) {
        if (flags == 0 && (px * px + pz * pz) > 16.0f) {
            g_lastHostStartPos[0] = px;
            g_lastHostStartPos[1] = py;
            g_lastHostStartPos[2] = pz;
            g_hasHostStartPos.store(true);
        }
        static std::atomic<int> s_cnt{0};
        if (s_cnt.fetch_add(1) < 20) {
            Logf("[PLAYSET-DIAG] Client RecvStartPos(slot=%d/%d, zone=0x%04X, flags=0x%X, pos=(%.1f,%.1f,%.1f), entrySt=%u->%u)",
                 slot, maxSlots, zone, flags, px, py, pz, stBefore, stAfter);
        }
    }
}

int __fastcall Hook_PropBagGetInt(void* self, void* /*edx*/, const char* key, int defaultVal, uint32_t arg3) {
    int val = g_origPropBagGetInt ? g_origPropBagGetInt(self, key, defaultVal, arg3) : defaultVal;
    if (g_cfg.playsetMultiplayer && key && key[0] && g_netzUdpPort.load() != 0) {
        char c0 = key[0];
        if (c0 == 'S' && strcmp(key, "SFNetSyncType") == 0) {
            int idx = g_pbSfCnt.fetch_add(1);
            if (val != 0) g_pbSfLocalCnt.fetch_add(1);
            if (idx < 15) {
                char retBuf[160]{};
                FormatAddress(reinterpret_cast<uintptr_t>(_ReturnAddress()), retBuf, sizeof(retBuf));
                Logf("[PLAYSET-P2-SYNC] GetInt(\"SFNetSyncType\", def=%d) -> %d (#%d) from %s",
                     defaultVal, val, idx + 1, retBuf);
            }
        } else if (c0 == 'N' && strcmp(key, "NetSyncType") == 0) {
            int idx = g_pbNsCnt.fetch_add(1);
            if (idx < 5) {
                char retBuf[160]{};
                FormatAddress(reinterpret_cast<uintptr_t>(_ReturnAddress()), retBuf, sizeof(retBuf));
                Logf("[PLAYSET-P2-SYNC] GetInt(\"NetSyncType\", def=%d) -> %d (#%d) from %s",
                     defaultVal, val, idx + 1, retBuf);
            }
        } else if (c0 == 'A' && strcmp(key, "ActorMoverNetSyncType") == 0) {
            int idx = g_pbAmCnt.fetch_add(1);
            if (idx < 5) {
                char retBuf[160]{};
                FormatAddress(reinterpret_cast<uintptr_t>(_ReturnAddress()), retBuf, sizeof(retBuf));
                Logf("[PLAYSET-P2-SYNC] GetInt(\"ActorMoverNetSyncType\", def=%d) -> %d (#%d) from %s",
                     defaultVal, val, idx + 1, retBuf);
            }
        } else if (c0 == 'F' && strcmp(key, "FCNetSyncType") == 0) {
            static std::atomic<int> s_fcCnt{0};
            int idx = s_fcCnt.fetch_add(1);
            if (idx < 10) {
                char retBuf[160]{};
                FormatAddress(reinterpret_cast<uintptr_t>(_ReturnAddress()), retBuf, sizeof(retBuf));
                Logf("[PLAYSET-P2-SYNC] GetInt(\"FCNetSyncType\", def=%d) -> %d (#%d) from %s",
                     defaultVal, val, idx + 1, retBuf);
            }
        }
    }
    return val;
}

uint8_t __fastcall Hook_PropBagGetBool(void* self, void* /*edx*/, const char* key, uint8_t defaultVal, uint32_t arg3) {
    uint8_t val = g_origPropBagGetBool ? g_origPropBagGetBool(self, key, defaultVal, arg3) : defaultVal;
    if (g_cfg.playsetMultiplayer && key && key[0] == 'S' && g_netzUdpPort.load() != 0 &&
        strcmp(key, "SyncHealth") == 0) {
        int idx = g_pbShCnt.fetch_add(1);
        if (val == 0) g_pbShFalseCnt.fetch_add(1);
        if (idx < 15) {
            char retBuf[160]{};
            FormatAddress(reinterpret_cast<uintptr_t>(_ReturnAddress()), retBuf, sizeof(retBuf));
            Logf("[PLAYSET-P2-SYNC] GetBool(\"SyncHealth\", def=%u) -> %u (#%d) from %s",
                 static_cast<unsigned>(defaultVal), static_cast<unsigned>(val), idx + 1, retBuf);
        }
    }
    return val;
}

static bool IsCurrentPlayerDo1A0(void* do1A0, int& outSlot) {
    outSlot = -1;
    if (!do1A0 || !g_ppPlayerMgr || !*g_ppPlayerMgr || !g_fnGetComponent || !g_pNetCompId) return false;
    __try {
        uint8_t* pArr = *reinterpret_cast<uint8_t**>(reinterpret_cast<uint8_t*>(*g_ppPlayerMgr) + 0x108);
        if (!pArr) return false;
        for (int s = 0; s < 2; ++s) {
            uint32_t ah = *reinterpret_cast<uint32_t*>(pArr + s * 0x50 + 0x48);
            if (!ah) continue;
            void* nc = g_fnGetComponent(ah, *g_pNetCompId);
            if (!nc) continue;
            void* ncDo = *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(nc) + 0x14);
            if (ncDo == do1A0) { outSlot = s; return true; }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return false;
}

uint8_t __fastcall Hook_DeadReckIsInSync(void* self, void* /*edx*/, void* curMovData, void* a2, void* targetTime, void* doPtr, void* a5) {
    uint8_t cfgEn = 99;
    float minI = 0.0f, maxI = 0.0f, posSq = 0.0f, lastSend = 0.0f;
    bool forcedEn = false;
    if (g_cfg.playsetMultiplayer && g_netzUdpPort.load() != 0 && doPtr && g_fnGetMovUpdCfg) {
        __try {
            auto* cfg = reinterpret_cast<uint8_t*>(g_fnGetMovUpdCfg(doPtr));
            if (cfg) {
                cfgEn = cfg[0x30];
                maxI = *reinterpret_cast<float*>(cfg + 0x28);
                minI = *reinterpret_cast<float*>(cfg + 0x2C);
                posSq = *reinterpret_cast<float*>(cfg + 0x34);
                if (cfgEn == 0) {
                    g_p2IsEn0.fetch_add(1);
                    cfg[0x30] = 1;
                    forcedEn = true;
                }
                // Patch 16d + 17b: Tighten loose Play Set NPC DeadReckoning thresholds on Host so moving
                // Blockheads/NPCs stream smoothly (~5-20Hz, 20cm tolerance) instead of multi-meter teleports.
                if (!IsClientInPlayset()) {
                    if (maxI <= 0.0f || maxI > 0.20f) {
                        *reinterpret_cast<float*>(cfg + 0x28) = 0.20f;
                        maxI = 0.20f;
                    }
                    if (minI > 0.05f) {
                        *reinterpret_cast<float*>(cfg + 0x2C) = 0.05f;
                        minI = 0.05f;
                    }
                    if (posSq > 0.04f) {
                        *reinterpret_cast<float*>(cfg + 0x34) = 0.04f;
                        posSq = 0.04f;
                    }
                }
            }
            if (self) lastSend = *reinterpret_cast<float*>(reinterpret_cast<uint8_t*>(self) + 0x54);
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    uint8_t ret = g_origDeadReckIsInSync ? g_origDeadReckIsInSync(self, curMovData, a2, targetTime, doPtr, a5) : 1;
    if (g_cfg.playsetMultiplayer && g_netzUdpPort.load() != 0) {
        int idx = g_p2IsCnt.fetch_add(1);
        if (ret == 0) g_p2IsSend.fetch_add(1); else g_p2IsSkip.fetch_add(1);
        if (idx < 12 || forcedEn) {
            static std::atomic<int> s_forceLogs{0};
            if (idx < 12 || s_forceLogs.fetch_add(1) < 10) {
                uint8_t fl19 = 0;
                uint16_t cx = 0, cy = 0, cz = 0;
                __try {
                    if (self) fl19 = *(reinterpret_cast<uint8_t*>(self) + 0x19);
                    if (curMovData) {
                        auto* m = reinterpret_cast<uint8_t*>(curMovData);
                        cx = *reinterpret_cast<uint16_t*>(m + 0x12);
                        cy = *reinterpret_cast<uint16_t*>(m + 0x14);
                        cz = *reinterpret_cast<uint16_t*>(m + 0x16);
                    }
                } __except (EXCEPTION_EXECUTE_HANDLER) {}
                Logf("[PLAYSET-P2-INSYNC #%d] self=%p do=%p ret=%u fl19=0x%02X cfg(en=%u%s min=%.3f max=%.3f sq=%.4f) lastS=%.2f q=(%u,%u,%u)",
                     idx + 1, self, doPtr, ret, fl19, cfgEn, forcedEn ? "->1!" : "", minI, maxI, posSq, lastSend, cx, cy, cz);
            }
        }
    }
    return ret;
}

void __fastcall Hook_DO6B0OnExtract(void* self, void* /*edx*/, void* msg) {
    uint32_t op = 999;
    if (g_cfg.playsetMultiplayer && g_netzUdpPort.load() != 0 && msg) {
        __try {
            using PFN_MsgOp = uint32_t(__thiscall*)(void*);
            void** vt = *reinterpret_cast<void***>(msg);
            if (vt && vt[2]) op = reinterpret_cast<PFN_MsgOp>(vt[2])(msg);
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    if (g_origDO6B0OnExtract) g_origDO6B0OnExtract(self, msg);
    if (g_cfg.playsetMultiplayer && g_netzUdpPort.load() != 0) {
        int idx = g_p2ExtCnt.fetch_add(1);
        if (op == 6) g_p2Ext6.fetch_add(1);
        else if (op == 8) g_p2Ext8.fetch_add(1);
        if (idx < 12 || (op == 6 && g_p2Ext6.load() <= 8)) {
            uint16_t x12 = 0, y12 = 0, z12 = 0, x2C = 0, y2C = 0, z2C = 0;
            float t28 = 0.0f;
            float u12[3]{};
            __try {
                if (self) {
                    auto* m = reinterpret_cast<uint8_t*>(self);
                    x12 = *reinterpret_cast<uint16_t*>(m + 0x12);
                    y12 = *reinterpret_cast<uint16_t*>(m + 0x14);
                    z12 = *reinterpret_cast<uint16_t*>(m + 0x16);
                    t28 = *reinterpret_cast<float*>(m + 0x28);
                    x2C = *reinterpret_cast<uint16_t*>(m + 0x2C);
                    y2C = *reinterpret_cast<uint16_t*>(m + 0x2E);
                    z2C = *reinterpret_cast<uint16_t*>(m + 0x30);
                    if (g_ppPosQuantizer && *g_ppPosQuantizer && g_fnUncompressPos)
                        g_fnUncompressPos(*g_ppPosQuantizer, x12, y12, z12, u12);
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
            Logf("[PLAYSET-P2-EXT #%d] mov=%p op=%u t28=%.2f q12=(%u,%u,%u)->(%.1f,%.1f,%.1f) q2C=(%u,%u,%u)",
                 idx + 1, self, op, t28, x12, y12, z12, u12[0], u12[1], u12[2], x2C, y2C, z2C);
        }
    }
}

void __cdecl Hook_MasterMovSend(void* ctrl, void* actorWrap, void* movData, float dt, uint32_t flag) {
    if (g_origMasterMovSend) g_origMasterMovSend(ctrl, actorWrap, movData, dt, flag);
    if (g_cfg.playsetMultiplayer && g_netzUdpPort.load() != 0) {
        int idx = g_p2MmsCnt.fetch_add(1);
        if (idx < 8) {
            uint32_t ah = 0;
            uint16_t cx = 0, cy = 0, cz = 0;
            float upos[3]{};
            __try {
                if (actorWrap) ah = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(actorWrap) + 4);
                if (movData) {
                    auto* m = reinterpret_cast<uint8_t*>(movData);
                    cx = *reinterpret_cast<uint16_t*>(m + 0x12);
                    cy = *reinterpret_cast<uint16_t*>(m + 0x14);
                    cz = *reinterpret_cast<uint16_t*>(m + 0x16);
                    if (g_ppPosQuantizer && *g_ppPosQuantizer && g_fnUncompressPos)
                        g_fnUncompressPos(*g_ppPosQuantizer, cx, cy, cz, upos);
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
            Logf("[PLAYSET-P2-MMS #%d] ah=0x%08X mov=%p dt=%.3f flg=%u q12=(%u,%u,%u)->(%.1f,%.1f,%.1f)",
                 idx + 1, ah, movData, dt, flag, cx, cy, cz, upos[0], upos[1], upos[2]);
        }
    }
}

static void UpdateClientBlockheadAnim(void* do1A0);

uint8_t __fastcall Hook_DODispatchUpd(void* do1A0, void* /*edx*/, float dt) {
    uint8_t ret = g_origDODispatchUpd ? g_origDODispatchUpd(do1A0, dt) : 0;
    if (g_cfg.playsetMultiplayer && g_netzUdpPort.load() != 0) {
        g_p2DispCnt.fetch_add(1);
        int slot = -1;
        bool isPlayer = IsCurrentPlayerDo1A0(do1A0, slot);
        if (isPlayer) {
            int c = (slot == 0) ? g_p2DispS0.fetch_add(1) : g_p2DispS1.fetch_add(1);
            if (c < 4) {
                uint8_t fl24E = 0;
                __try {
                    fl24E = *(reinterpret_cast<uint8_t*>(do1A0) + 0xAE);
                } __except (EXCEPTION_EXECUTE_HANDLER) {}
                Logf("[PLAYSET-P2-DISP s%d #%d] do1A0=%p dt=%.3f fl24E=0x%02X ret=%u",
                     slot, c + 1, do1A0, dt, fl24E, ret);
            }
        } else if (do1A0 && g_fnGetComponent) {
            // Patch 19d-1: Prevent .sx scripts (0x00A86080) from disabling MovementSync (+0x24 bit 0)
            // or MovUpdCfg (+0x38) on networked non-player NPCs on both Host and Client!
            __try {
                uint32_t ah = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(do1A0) + 4);
                if (ah != 0) {
                    // Patch 19i-1: Record Client DOHandle -> Client ActorHandle mapping for replicated NPCs
                    // so HostLateJoinTag (MG_OrnFreeTaa, MG_Stonk, MG_Youngling_*, etc.) applies to Client's 0xDC00F0xx handles!
                    if (IsClientInPlayset() && g_pNetCompId) {
                        auto* nc = reinterpret_cast<uint8_t*>(g_fnGetComponent(ah, *g_pNetCompId));
                        if (nc) {
                            uint32_t doH = *reinterpret_cast<uint32_t*>(nc + 8);
                            if (doH != 0) RecordClientDoHandleMapping(doH, ah);
                        }
                    }
                    if (g_pMovSyncCompId) {
                        auto* ms = reinterpret_cast<uint8_t*>(g_fnGetComponent(ah, *g_pMovSyncCompId));
                        if (ms && (ms[0x24] & 1u) == 0) {
                            ms[0x24] |= 1u;
                        }
                    }
                    if (!IsClientInPlayset() && g_pMovUpdCfg2CompId) {
                        auto* mu = reinterpret_cast<uint8_t*>(g_fnGetComponent(ah, *g_pMovUpdCfg2CompId));
                        if (mu && mu[0x38] == 0) {
                            mu[0x38] = 1u;
                        }
                    }
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
        // Patch 15f + 19d: Smooth interpolation, teleport suppression & walk/idle anims on ALL non-player Client NPC duplicas
        if (!isPlayer && do1A0 && IsClientInPlayset() && g_pLoadState && *g_pLoadState == 3u &&
            g_fnGetComponent && g_pSlaveMovCompId) {
            UpdateClientBlockheadAnim(do1A0);
        }
    }
    return ret;
}

uint8_t __fastcall Hook_InfSetPlayerAvatar(void* self, void* /*edx*/, int slot, uint32_t actorHandle, uint8_t arg3) {
    uint8_t ret = g_origInfSetPlayerAvatar ? g_origInfSetPlayerAvatar(self, slot, actorHandle, arg3) : 0;
    if (g_cfg.playsetMultiplayer) {
        if (IsClientInPlayset() && actorHandle != 0 && g_pLoadState && *g_pLoadState >= 3u) {
            int localSlot = (g_ppPlayerMgr && *g_ppPlayerMgr && g_fnPlayerMgrGetFirstPlayer)
                ? g_fnPlayerMgrGetFirstPlayer(*g_ppPlayerMgr) : -1;
            if (slot == localSlot || localSlot < 0) {
                g_clientAvatarReady.store(true);
            }
        }
        static std::atomic<int> s_cnt{0};
        if (s_cnt.fetch_add(1) < 30) {
            uint8_t useIgp = self ? *(reinterpret_cast<uint8_t*>(self) + 0x9A) : 99;
            Logf("[PLAYSET-AV-DIAG] InfSetPlayerAvatar(slot=%d, av=0x%08X, arg3=%u, useIGP=%u) -> %u",
                 slot, actorHandle, arg3, useIgp, ret);
        }
    }
    return ret;
}

void __fastcall Hook_AvatarSpawnFigure(void* self, void* /*edx*/, uint32_t figureId, uint32_t padSlot, uint32_t a3, uint32_t a4, uint32_t a5) {
    if (g_cfg.playsetMultiplayer) {
        static std::atomic<int> s_cnt{0};
        if (s_cnt.fetch_add(1) < 20) {
            Logf("[PLAYSET-AV-DIAG] AvatarMgr::SpawnFigure(fig=0x%X (%u), pad=%u, a3=%u, a4=%u, a5=%u)",
                 figureId, figureId, padSlot, a3, a4, a5);
        }
    }
    if (g_origAvatarSpawnFigure) {
        g_origAvatarSpawnFigure(self, figureId, padSlot, a3, a4, a5);
    }
}

uint8_t __fastcall Hook_VRPlaceAvatar(void* self, void* /*edx*/, uint32_t padSlot) {
    uint8_t ret = g_origVRPlaceAvatar ? g_origVRPlaceAvatar(self, padSlot) : 0;
    if (g_cfg.playsetMultiplayer) {
        static std::atomic<int> s_cnt{0};
        if (s_cnt.fetch_add(1) < 20) {
            Logf("[PLAYSET-AV-DIAG] VR::PlaceAvatar(pad=%u) -> %u", padSlot, ret);
        }
    }
    return ret;
}

void __fastcall Hook_VRLockReader(void* self, void* /*edx*/, void* pCStr) {
    const char* reason = (pCStr && *reinterpret_cast<const char**>(pCStr))
        ? *reinterpret_cast<const char**>(pCStr) : "(null)";
    if (g_cfg.playsetMultiplayer) {
        static std::atomic<int> s_cnt{0};
        if (s_cnt.fetch_add(1) < 30) {
            uint32_t cnt = self ? *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(self) + 0xB60) : 999;
            Logf("[PLAYSET-VR-LOCK] LockReader(\"%s\") (b60=%u)", reason, cnt);
        }
    }
    if (g_origVRLockReader) g_origVRLockReader(self, pCStr);
}

void __fastcall Hook_VRUnlockReader(void* self, void* /*edx*/, void* pCStr) {
    const char* reason = (pCStr && *reinterpret_cast<const char**>(pCStr))
        ? *reinterpret_cast<const char**>(pCStr) : "(null)";
    if (g_cfg.playsetMultiplayer) {
        static std::atomic<int> s_cnt{0};
        if (s_cnt.fetch_add(1) < 30) {
            uint32_t cnt = self ? *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(self) + 0xB60) : 999;
            Logf("[PLAYSET-VR-LOCK] UnlockReader(\"%s\") (b60=%u)", reason, cnt);
        }
    }
    if (g_origVRUnlockReader) g_origVRUnlockReader(self, pCStr);
}

static const char* SafeGetMissionName(void* missionPtr, uint32_t* outType) {
    if (outType) *outType = 0;
    if (!missionPtr) return nullptr;
    __try {
        auto* m = reinterpret_cast<uint8_t*>(missionPtr);
        if (outType) *outType = *reinterpret_cast<uint32_t*>(m + 0x29C);
        const char* s180 = *reinterpret_cast<const char**>(m + 0x180);
        if (IsPrintableAsciiStr(s180, 80)) return s180;
        uint8_t* sub140 = *reinterpret_cast<uint8_t**>(m + 0x140);
        if (sub140) {
            const char* s48 = *reinterpret_cast<const char**>(sub140 + 0x48);
            if (IsPrintableAsciiStr(s48, 80)) return s48;
            uint8_t* sub58 = *reinterpret_cast<uint8_t**>(sub140 + 0x58);
            if (sub58) {
                const char* s8 = *reinterpret_cast<const char**>(sub58 + 0x08);
                if (IsPrintableAsciiStr(s8, 80)) return s8;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return nullptr;
}

static void* g_lastClientTrackedMission = nullptr;

void __fastcall Hook_SetSelectedMission(void* self, void* /*edx*/, void* missionPtr, int playerSlot, int arg3) {
    int origSlot = playerSlot;
    uint32_t mType = 0;
    const char* mName = SafeGetMissionName(missionPtr, &mType);
    if (g_cfg.playsetMultiplayer && IsClientInPlayset() && g_ppPlayerMgr && *g_ppPlayerMgr && g_fnPlayerMgrGetFirstPlayer) {
        if (!g_pLoadState || *g_pLoadState == 0) g_lastClientTrackedMission = nullptr;
        int localSlot = g_fnPlayerMgrGetFirstPlayer(*g_ppPlayerMgr);
        if (localSlot >= 0 && localSlot < 4) {
            bool remap = false;
            if (playerSlot == -1 && missionPtr != nullptr) {
                remap = true;
            } else if (playerSlot >= 0 && playerSlot < 4 && playerSlot != localSlot) {
                __try {
                    uint8_t* pArr = *reinterpret_cast<uint8_t**>(reinterpret_cast<uint8_t*>(*g_ppPlayerMgr) + 0x108);
                    if (pArr) {
                        uint32_t st = *reinterpret_cast<uint32_t*>(pArr + playerSlot * 0x50 + 0x10);
                        if (st != 1) remap = true; // Remote player slot (e.g. Host slot 0) -> remap to Client's local slot!
                    }
                } __except (EXCEPTION_EXECUTE_HANDLER) {}
            }
            // Patch 19c: Prevent background collectible/feat missions (e.g. TCW_COR_Collect*, non-1..4 type)
            // from hijacking Client's active tracked HUD mission during bulk sync.
            if (missionPtr != nullptr && g_lastClientTrackedMission != nullptr && origSlot != localSlot) {
                bool isBgCollect = (mName && strstr(mName, "_Collect") != nullptr) ||
                                   (mType != 0 && (mType < 1 || mType > 4));
                if (isBgCollect) {
                    static std::atomic<int> s_skipColLog{0};
                    if (s_skipColLog.fetch_add(1) < 15) {
                        Logf("[PLAYSET-P3] Blocked background mission \"%s\" (type=%u) from overriding Client active mission",
                             mName ? mName : "?", mType);
                    }
                    return;
                }
            }
            if (remap) {
                playerSlot = localSlot;
            }
            if (missionPtr != nullptr && (mType >= 1 && mType <= 4) && !(mName && strstr(mName, "_Collect") != nullptr)) {
                g_lastClientTrackedMission = missionPtr;
            }
        }
    }
    if (g_cfg.playsetMultiplayer) {
        static std::atomic<int> s_selLogCnt{0};
        if (s_selLogCnt.fetch_add(1) < 40) {
            Logf("[PLAYSET-P3] SetSelectedMission(mission=%p \"%s\" type=%u, slot=%d->%d, arg3=%d, clientPS=%d)",
                 missionPtr, mName ? mName : "?", mType, origSlot, playerSlot, arg3, IsClientInPlayset() ? 1 : 0);
        }
    }
    if (g_origSetSelectedMission) {
        g_origSetSelectedMission(self, missionPtr, playerSlot, arg3);
    }
}

// Patch 15d-1: Allow Meridian_Spawner to run on Play Set Client ONLY for non-networked local props
// (e.g., SWG_SkillKiosk, SpacePortKiosk, TCW_JediStarship_Shell, Loth-Cat Glass Cage, mission props).
// Networked actors (NPCs, Enemies, Vehicles, Loth-Cats) are rejected in Hook_StageInitActor so Host's
// Net-Z replication remains the single source of truth with zero duplicates.
static const char* SafeReadParamStr(void* paramSet, const char* key) {
    if (!paramSet || !key || !g_fnParamSetGetStr) return "";
    __try {
        const char* s = g_fnParamSetGetStr(paramSet, key, 0);
        return (s && s[0]) ? s : "";
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return "";
    }
}

uint8_t __fastcall Hook_MeridianSpawner_IsHost(void* graph, void* /*edx*/) {
    uint8_t realHost = g_fnOrigMeridianIsHost ? g_fnOrigMeridianIsHost(graph) : 0;
    if (realHost) return realHost;
    if (g_cfg.playsetMultiplayer && IsClientInPlayset()) {
        static std::atomic<int> s_merHostLog{0};
        if (s_merHostLog.fetch_add(1) < 20) {
            Logf("[PLAYSET-P3-MERSPAWN] Client Meridian_Spawner IsHost -> 1 (graph=%p)", graph);
        }
        return 1;
    }
    return 0;
}

void __cdecl Hook_MerSpawner_SpawnAsync(void* params, void* posPtr, float yaw, uint32_t mode,
    uint32_t a5, uint32_t a6, uint32_t a7, uint32_t flags, uint32_t actorH, void* cb, void* userData) {
    if (g_cfg.playsetMultiplayer && IsClientInPlayset()) {
        flags = (flags & ~1u) | kClientLocalOnlySpawnFlag;
        static std::atomic<int> s_merAsyncLog{0};
        if (s_merAsyncLog.fetch_add(1) < 20) {
            const char* ck = SafeReadParamStr(params, "CreationKey");
            Logf("[PLAYSET-P3-MERSPAWN] Client SpawnAsync key=\"%s\" flags=0x%X", ck, flags);
        }
    }
    if (g_fnOrigStageSpawnAsync) {
        g_fnOrigStageSpawnAsync(params, posPtr, yaw, mode, a5, a6, a7, flags, actorH, cb, userData);
    }
}

void* __cdecl Hook_MerSpawner_SpawnSync(void* params, void* posPtr, float yaw, uint32_t mode,
    uint32_t a5, uint32_t a6, uint32_t a7, uint32_t flags, uint32_t a9, uint32_t a10, uint32_t a11, uint32_t a12) {
    if (g_cfg.playsetMultiplayer && IsClientInPlayset()) {
        flags = (flags & ~1u) | kClientLocalOnlySpawnFlag;
        static std::atomic<int> s_merSyncLog{0};
        if (s_merSyncLog.fetch_add(1) < 20) {
            const char* ck = SafeReadParamStr(params, "CreationKey");
            Logf("[PLAYSET-P3-MERSPAWN] Client SpawnSync key=\"%s\" flags=0x%X", ck, flags);
        }
    }
    void* res = g_fnOrigStageSpawnSync
        ? g_fnOrigStageSpawnSync(params, posPtr, yaw, mode, a5, a6, a7, flags, a9, a10, a11, a12)
        : nullptr;
    if (!res && g_cfg.playsetMultiplayer && IsClientInPlayset()) {
        // Caller (Meridian_Spawner sync path) reads [eax+4] without null-checking eax!
        static uint32_t s_nullActorStub[2] = { 0, 0 };
        return s_nullActorStub;
    }
    return res;
}

// Patch 19b-1: Allow SpawnActorNode::OnSpawn (KeepActorAlive gate) on Play Set Client so all non-networked
// mission objects (Loth-Cat Glass Cage, 0x003C0001..28 mission props, 0x00200013..1A BigButtons, 0x00880001..05)
// spawn locally and register their SerializerComponent callbacks, while Hook_StageInitActor cleanly rejects
// networked DO actors (NPCs/Enemies/Vehicles) so zero duplicate NPCs ever spawn!
uint8_t __fastcall Hook_SpawnActorNode_IsHost(void* graph, void* /*edx*/) {
    uint8_t isHost = 0;
    if (graph) {
        __try {
            void** vt = *reinterpret_cast<void***>(graph);
            if (vt && vt[0x14 / 4]) {
                isHost = reinterpret_cast<PFN_MeridianIsHost>(vt[0x14 / 4])(graph);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    if (isHost) return 1;
    if (g_cfg.playsetMultiplayer && IsClientInPlayset()) {
        return 1;
    }
    return 0;
}

uint32_t __stdcall AdjustSpawnActorNodeFlags(uint32_t flags, void* paramSet) {
    if (g_cfg.playsetMultiplayer && IsClientInPlayset()) {
        uint32_t newFlags = (flags & ~1u) | kClientLocalOnlySpawnFlag;
        static std::atomic<int> s_sanLog{0};
        if (s_sanLog.fetch_add(1) < 45) {
            const char* ck = SafeReadParamStr(paramSet, "CreationKey");
            const char* dna = SafeReadParamStr(paramSet, "DNAFile");
            Logf("[PLAYSET-P3-SAN] Client SpawnActorNode key=\"%s\" dna=\"%s\" flags=0x%X->0x%X",
                 ck, dna, flags, newFlags);
        }
        return newFlags;
    }
    return flags;
}

__declspec(naked) void Hook_SpawnActorNode_SpawnAsync_Naked() {
    __asm {
        push eax
        push ecx
        push edx
        mov  eax, [esp + 0x0C + 0x04]
        mov  ecx, [esp + 0x0C + 0x1C]
        push eax
        push ecx
        call AdjustSpawnActorNodeFlags
        mov  [esp + 0x0C + 0x1C], eax
        pop  edx
        pop  ecx
        pop  eax
        jmp  dword ptr [g_fnSpawnNodeOrigAsync]
    }
}

__declspec(naked) void Hook_SpawnActorNode_SpawnSync_Naked() {
    __asm {
        push eax
        push ecx
        push edx
        mov  eax, [esp + 0x0C + 0x04]
        mov  ecx, [esp + 0x0C + 0x1C]
        push eax
        push ecx
        call AdjustSpawnActorNodeFlags
        mov  [esp + 0x0C + 0x1C], eax
        pop  edx
        pop  ecx
        pop  eax
        jmp  dword ptr [g_fnSpawnNodeOrigSync]
    }
}

static uint32_t g_lastRedirectedBigBtnGid = 0; // Patch 24b: pairs fn=0x00680FC0 with its preceding BigButton (0x00BB8700) inside StageInitActor

uint8_t __cdecl Hook_StageInitActor(uint32_t actorHandle, void* propBag, uint32_t spawnMode, uint32_t flags) {
    bool isClientLocalCheck = (flags & kClientLocalOnlySpawnFlag) != 0;
    if (isClientLocalCheck) {
        flags &= ~(kClientLocalOnlySpawnFlag | 1u);
        uint8_t netType = 0;
        bool hasNetComp = false;
        if (g_fnGetComponent && g_pNetCompId) {
            __try {
                void* nc = g_fnGetComponent(actorHandle, *g_pNetCompId);
                if (nc) {
                    hasNetComp = true;
                    netType = *reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(nc) + 0x19);
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
        const char* ck = SafeReadParamStr(propBag, "CreationKey");
        const char* st = SafeReadParamStr(propBag, "SpawnType");
        if (hasNetComp && netType != 0 && netType != 0xFF) {
            uint32_t loadSt = g_pLoadState ? *g_pLoadState : 0u;
            static std::atomic<int> s_skipCnt{0};
            static std::atomic<int> s_skipLateCnt{0};
            if (s_skipCnt.fetch_add(1) < 25 || (loadSt >= 3 && s_skipLateCnt.fetch_add(1) < 40)) {
                Logf("[PLAYSET-P3-SPAWN] Client skipped networked MerSpawn (ah=0x%08X netType=%u key=\"%s\" type=\"%s\" loadSt=%u)",
                     actorHandle, netType, ck, st, loadSt);
            }
            return 0; // Destroy cleanly; Host replicates via Net-Z
        }
        {
            const char* dna = SafeReadParamStr(propBag, "DNAFile");
            auto hasSub = [](const char* s, const char* sub) -> bool {
                return s && strstr(s, sub) != nullptr;
            };
            if (hasSub(ck, "kiosk") || hasSub(ck, "Kiosk") ||
                hasSub(dna, "kiosk") || hasSub(dna, "Kiosk") ||
                hasSub(ck, "bigbutton") || hasSub(ck, "BigButton") ||
                hasSub(dna, "bigbutton") || hasSub(dna, "BigButton")) {
                RegisterProtectedNoShutdownAh(actorHandle);
            }
            uint32_t loadSt = g_pLoadState ? *g_pLoadState : 0u;
            static std::atomic<int> s_allowCnt{0};
            static std::atomic<int> s_allowLateCnt{0};
            if (s_allowCnt.fetch_add(1) < 60 || (loadSt >= 3 && s_allowLateCnt.fetch_add(1) < 40)) {
                Logf("[PLAYSET-P3-SPAWN] Client ALLOWED local-only MerSpawn (ah=0x%08X hasNet=%d netType=%u key=\"%s\" type=\"%s\" loadSt=%u)",
                     actorHandle, hasNetComp ? 1 : 0, netType, ck, st, loadSt);
            }
        }
    } else if (g_cfg.playsetMultiplayer && g_fnParamSetGetStr) {
        uint32_t loadSt = g_pLoadState ? *g_pLoadState : 0u;
        uint32_t layer = (actorHandle >> 12) & 0xFFu;
        bool isClient = IsClientInPlayset();
        if (layer >= 0x1Eu) {
            bool hasNet = false;
            uint8_t netType = 0;
            if (g_fnGetComponent && g_pNetCompId) {
                __try {
                    void* nc = g_fnGetComponent(actorHandle, *g_pNetCompId);
                    if (nc) {
                        hasNet = true;
                        netType = *reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(nc) + 0x19);
                    }
                } __except (EXCEPTION_EXECUTE_HANDLER) {}
            }
            if (!hasNet || netType == 0) {
                static std::atomic<int> s_lyr20Cnt{0};
                if (s_lyr20Cnt.fetch_add(1) < 60) {
                    const char* ck = SafeReadParamStr(propBag, "CreationKey");
                    const char* dna = SafeReadParamStr(propBag, "DNAFile");
                    const char* nm = SafeReadParamStr(propBag, "name");
                    const char* st = SafeReadParamStr(propBag, "SpawnType");
                    void* retAddr = _ReturnAddress();
                    uintptr_t exeBase = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
                    uintptr_t rva = (reinterpret_cast<uintptr_t>(retAddr) > exeBase)
                        ? (reinterpret_cast<uintptr_t>(retAddr) - exeBase) : 0;
                    Logf("[PLAYSET-P3-LYR20] cli=%d ah=0x%08X lyr=0x%02X loadSt=%u flags=0x%X ret=0x%08X key=\"%s\" dna=\"%s\" type=\"%s\" name=\"%s\"",
                         isClient ? 1 : 0, actorHandle, layer, loadSt, flags, static_cast<uint32_t>(0x00400000u + rva), ck, dna, st, nm);
                }
            }
        }
    }
    uint8_t ret = g_origStageInitActor ? g_origStageInitActor(actorHandle, propBag, spawnMode, flags) : 1;
    g_lastRedirectedBigBtnGid = 0;
    return ret;
}

// Patch 15g: Allow LoadChoreography on Play Set Client even if StreamingManager hasn't marked
// the choreography preloaded yet (fixes invisible SWG_Kiosk_Skill / SWG_Kiosk_Mission), plus
// concise diagnostics for SX scripts, ChoreoMgr::Load, and BigButton_NetCb.
void __cdecl Hook_SxLoadChoreo(void* sxVM) {
    uint32_t prevStrict = 1;
    bool relaxed = false;
    if (g_cfg.playsetMultiplayer && IsClientInPlayset() && g_pChoreoPreloadStrict) {
        prevStrict = *g_pChoreoPreloadStrict;
        if (prevStrict != 0) {
            *g_pChoreoPreloadStrict = 0;
            relaxed = true;
        }
    }
    if (g_origSxLoadChoreo) {
        g_origSxLoadChoreo(sxVM);
    }
    if (relaxed && g_pChoreoPreloadStrict) {
        *g_pChoreoPreloadStrict = prevStrict;
    }
}

uint32_t* __fastcall Hook_ChoreoMgrLoad(void* self, void* /*edx*/, uint32_t* outH, const char* name, void* a3, uint8_t a4, uint32_t a5) {
    uint32_t* res = g_origChoreoMgrLoad ? g_origChoreoMgrLoad(self, outH, name, a3, a4, a5) : outH;
    if (g_cfg.playsetMultiplayer && name) {
        uint32_t h = (res ? *res : 0u);
        bool isKiosk = (strstr(name, "Kiosk") != nullptr || strstr(name, "kiosk") != nullptr);
        if (isKiosk && h != 0 && IsClientInPlayset()) {
            RegisterKioskChoreoHandle(h);
        }
        bool interesting = (isKiosk ||
                            strstr(name, "Button") != nullptr || strstr(name, "button") != nullptr ||
                            strstr(name, "Cage") != nullptr || strstr(name, "Tooka") != nullptr ||
                            strstr(name, "Ship") != nullptr || strstr(name, "ship") != nullptr ||
                            strstr(name, "StarFighter") != nullptr || strstr(name, "Gunship") != nullptr);
        static std::atomic<int> s_choLogCnt{0};
        if (interesting || s_choLogCnt.fetch_add(1) < 30) {
            uint32_t loadSt = g_pLoadState ? *g_pLoadState : 0u;
            Logf("[PLAYSET-P3-CHO] cli=%d name=\"%s\" h=0x%X loadSt=%u",
                 IsClientInPlayset() ? 1 : 0, name, h, loadSt);
        }
    }
    return res;
}

uint8_t __fastcall Hook_ChoreoMgrStop(void* self, void* /*edx*/, uint32_t choreoHandle) {
    if (g_cfg.playsetMultiplayer && IsClientInPlayset() && choreoHandle != 0 &&
        g_pLoadState && *g_pLoadState >= 3u && IsKioskChoreoHandle(choreoHandle)) {
        static std::atomic<int> s_blockStopCnt{0};
        if (s_blockStopCnt.fetch_add(1) < 20) {
            Logf("[PLAYSET-P3-CHO] Patch 20d BLOCKED StopChoreo on kiosk h=0x%X (loadSt=%u)",
                 choreoHandle, *g_pLoadState);
        }
        return 0;
    }
    return g_origChoreoMgrStop ? g_origChoreoMgrStop(self, choreoHandle) : 0;
}

static uint32_t SafeReadUint32(const void* ptr) {
    if (!ptr) return 0;
    __try {
        return *reinterpret_cast<const uint32_t*>(ptr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

static uint8_t SafeCallStartSxScript(void* scriptComp, const char* scriptPath, uint8_t mode) {
    if (!g_origStartSxScript || !scriptComp || !scriptPath) return 0;
    __try {
        return g_origStartSxScript(scriptComp, scriptPath, mode);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

uint8_t __fastcall Hook_StartSxScript(void* scriptComp, void* /*edx*/, const char* scriptPath, uint8_t mode) {
    // Patch 18a: On Play Set Client, SerializerMgr spawns actors at (0,0,0) and starts their .sx scripts
    // BEFORE Loop 3 (DeserializeGroup -> SpawnActorNode::Serialize) sets their real world position!
    // That caused SWG_Kiosk_Skill, SWG_Kiosk_Mission, and similar choreography props to place their
    // visible meshes at (0,0,0) underground. Defer .sx scripts while the actor is still at (0,0,0),
    // and replay them as soon as DeserializeGroup moves the actor to its real world coordinates!
    if (g_cfg.playsetMultiplayer && IsClientInPlayset() && !g_inDeferredSxReplay.load() &&
        scriptComp && scriptPath && scriptPath[0]) {
        uint32_t ah = SafeReadUint32(scriptComp);
        if (ah != 0) {
            float pos[3]{};
            bool gotPos = SafeGetActorWorldPos(ah, pos);
            float distSq = pos[0] * pos[0] + pos[1] * pos[1] + pos[2] * pos[2];
            if (!gotPos || distSq < 0.04f) {
                g_deferredSxScripts.push_back(DeferredSxScript{
                    scriptComp, ah, std::string(scriptPath), mode, GetTickCount64()
                });
                static std::atomic<int> s_sxDefLog{0};
                bool interesting = (strstr(scriptPath, "kiosk") != nullptr || strstr(scriptPath, "swg_") != nullptr ||
                                    strstr(scriptPath, "door") != nullptr || strstr(scriptPath, "cage") != nullptr);
                if (interesting || s_sxDefLog.fetch_add(1) < 25) {
                    Logf("[PLAYSET-P3-SX] Patch 18a DEFERRED ah=0x%08X script=\"%s\" mode=%u (gotPos=%d pos=(%.1f,%.1f,%.1f) q=%u)",
                         ah, scriptPath, mode, gotPos ? 1 : 0, pos[0], pos[1], pos[2],
                         static_cast<unsigned>(g_deferredSxScripts.size()));
                }
                return 1;
            }
        }
    }

    uint8_t ok = g_origStartSxScript ? g_origStartSxScript(scriptComp, scriptPath, mode) : 0;
    if (g_cfg.playsetMultiplayer && scriptPath) {
        bool interesting = (strstr(scriptPath, "kiosk") != nullptr || strstr(scriptPath, "button") != nullptr ||
                            strstr(scriptPath, "swg_") != nullptr);
        static std::atomic<int> s_sxLogCnt{0};
        if (interesting || s_sxLogCnt.fetch_add(1) < 30) {
            uint32_t ah = SafeReadUint32(scriptComp);
            Logf("[PLAYSET-P3-SX] cli=%d ah=0x%08X script=\"%s\" mode=%u ret=%u",
                 IsClientInPlayset() ? 1 : 0, ah, scriptPath, mode, ok);
        }
    }
    return ok;
}

static void SafeFlushActorTransform(void* actPtr) {
    if (!actPtr) return;
    __try {
        uint16_t tid = *reinterpret_cast<uint16_t*>(reinterpret_cast<uint8_t*>(actPtr) + 6) & 0x3FFu;
        if (g_pDynActorTypeId && tid == *g_pDynActorTypeId) {
            if (g_fnDynActorFlush) g_fnDynActorFlush(actPtr);
        } else if (g_fnBaseActorFlush) {
            // Patch 20d: Flush BaseActor world transform & spatial/render tree (0x0189CA90(force=1))
            // so swg_skillkiosk / swg_missionkiosk update their spatial bounds after moving from (0,0,0)!
            g_fnBaseActorFlush(actPtr, 1u);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

static void SafeDisableActorShutdown(uint32_t ah) {
    if (!ah) return;
    RegisterProtectedNoShutdownAh(ah);
    if (!g_fnGetCActorFromHandle) return;
    __try {
        auto* cactor = reinterpret_cast<uint8_t*>(g_fnGetCActorFromHandle(ah));
        if (cactor) {
            // Patch 19i-2 + 20d: Disable ActorShutdown (0x0074F650 checks bit 8 of [+0x100]; 0x00753750 checks [+0x10E])
            // so swg_skillkiosk / swg_missionkiosk never shut down when Player 2 walks away!
            *reinterpret_cast<uint32_t*>(cactor + 0x100) |= 0x100u;
            cactor[0x10E] = 0;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

static void SafeDisableDistanceFade(uint32_t ah) {
    if (!ah || !g_fnGetComponent || !g_pRenderCompId || !g_origSetDistFadeStart) return;
    __try {
        void* rc = g_fnGetComponent(ah, *g_pRenderCompId);
        if (rc) {
            // Verified at 0x01869F8A..01869FC9: SetDistFadeStart(0) clears bit 7 (0x80) of mesh+0x0C,
            // disabling distance screen-door alpha dithering completely on kiosks & bigbuttons.
            g_origSetDistFadeStart(rc, 0);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

void __fastcall Hook_SetDistFadeStart(void* renderComp, void* /*edx*/, int32_t startDist) {
    int32_t origDist = startDist;
    bool cli = g_cfg.playsetMultiplayer && IsClientInPlayset();
    if (cli && startDist > 0 && startDist <= 120) {
        startDist = 0;
    }
    if (g_cfg.playsetMultiplayer && origDist > 0) {
        static std::atomic<int> s_fadeLogCli{0}, s_fadeLogHost{0};
        if (cli) {
            if (s_fadeLogCli.fetch_add(1) < 30) {
                Logf("[PLAYSET-P3-FADE] Patch 21d cli=1 rc=%p startDist=%d -> %d", renderComp, origDist, startDist);
            }
        } else {
            if (s_fadeLogHost.fetch_add(1) < 15) {
                Logf("[PLAYSET-P3-FADE] cli=0 rc=%p startDist=%d", renderComp, origDist);
            }
        }
    }
    if (g_origSetDistFadeStart) g_origSetDistFadeStart(renderComp, startDist);
}

void __fastcall Hook_SetDistFadeEnd(void* renderComp, void* /*edx*/, int32_t endDist) {
    if (g_cfg.playsetMultiplayer && IsClientInPlayset() && endDist > 0 && endDist <= 120) {
        endDist = 0;
    }
    if (g_fnSetDistFadeEnd) g_fnSetDistFadeEnd(renderComp, endDist);
}

// Patch 22a: Guest Read-Only Save Isolation — prevent joining Play Set Client from
// overwriting its local Play Set / Profile save on disk with the Host's ephemeral campaign state.
uint32_t __fastcall Hook_AutoSaveWorld(
    void* saveMgr, void* /*edx*/,
    uint32_t a1, uint32_t a2, uint32_t a3, uint32_t a4, uint32_t a5, uint32_t a6, uint32_t a7) {
    if (g_cfg.playsetMultiplayer && IsClientInPlayset()) {
        static std::atomic<int> s_roWorldLog{0};
        if (s_roWorldLog.fetch_add(1) < 20) {
            Logf("[PLAYSET-GUEST-RO] Suppressed AutoSaveWorld on joining Client (saveMgr=%p)", saveMgr);
        }
        return 0;
    }
    return g_origAutoSaveWorld ? g_origAutoSaveWorld(saveMgr, a1, a2, a3, a4, a5, a6, a7) : 0;
}

uint32_t __fastcall Hook_AutoSaveProfile(
    void* saveMgr, void* /*edx*/,
    uint32_t a1, uint32_t a2, uint32_t a3, uint32_t a4, uint32_t a5, uint32_t a6) {
    if (g_cfg.playsetMultiplayer && IsClientInPlayset()) {
        static std::atomic<int> s_roProfLog{0};
        if (s_roProfLog.fetch_add(1) < 20) {
            Logf("[PLAYSET-GUEST-RO] Suppressed AutoSaveProfile on joining Client (saveMgr=%p)", saveMgr);
        }
        return 0;
    }
    return g_origAutoSaveProfile ? g_origAutoSaveProfile(saveMgr, a1, a2, a3, a4, a5, a6) : 0;
}

void __fastcall Hook_SpawnActorNodeSer(void* self, void* /*edx*/, void* bitStream) {
    uint32_t mode = 0;
    if (bitStream) {
        __try {
            mode = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(bitStream) + 8);
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    if (g_origSpawnActorNodeSer) g_origSpawnActorNodeSer(self, bitStream);
    // Patch 21d: SpawnActorNode::Serialize (0x014665E5..0146660A) moves spawned BaseActors & DynActors
    // from (0,0,0) to world coordinates with flush=0! Flush every Client actor moved here (including
    // swg_combatkiosk 0x7C020003, all tb_bigbutton pads, and world props) so spatial cull bounds update!
    if (g_cfg.playsetMultiplayer && IsClientInPlayset() && self && mode == 1u) {
        uint32_t ah = 0;
        __try {
            ah = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(self) + 0x34);
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
        if (ah != 0 && ah != 0xFFFFFFFFu) {
            float pos[3]{};
            if (SafeGetActorWorldPos(ah, pos) && (pos[0] * pos[0] + pos[1] * pos[1] + pos[2] * pos[2]) >= 0.04f) {
                SafeFlushActorTransform(SafeFindActorPtr(ah));
                if (IsProtectedNoShutdownAh(ah)) {
                    SafeDisableActorShutdown(ah);
                    SafeDisableDistanceFade(ah);
                }
                static std::atomic<int> s_sanFlushLog{0};
                if (IsProtectedNoShutdownAh(ah) || s_sanFlushLog.fetch_add(1) < 20) {
                    Logf("[PLAYSET-P3-FLUSH] Patch 21d flushed SpawnActorNode ah=0x%08X pos=(%.1f,%.1f,%.1f) prot=%d",
                         ah, pos[0], pos[1], pos[2], IsProtectedNoShutdownAh(ah) ? 1 : 0);
                }
            }
        }
    }
}

void __fastcall Hook_CCastShutdownActor(void* castMgr, void* /*edx*/, void* cactor) {
    if (g_cfg.playsetMultiplayer && IsClientInPlayset() && cactor) {
        uint32_t ah = 0;
        uint8_t shutMode = 0;
        uint32_t fl100 = 0;
        __try {
            auto* ca = reinterpret_cast<uint8_t*>(cactor);
            ah = *reinterpret_cast<uint32_t*>(ca + 4);
            shutMode = ca[0x10E];
            fl100 = *reinterpret_cast<uint32_t*>(ca + 0x100);
        } __except (EXCEPTION_EXECUTE_HANDLER) {}

        uint32_t loadSt = g_pLoadState ? *g_pLoadState : 0u;
        bool isProtected = (ah != 0 && IsProtectedNoShutdownAh(ah));
        bool isNetActor = false;
        if (!isProtected && ah != 0 && g_fnGetComponent && g_pNetCompId) {
            __try {
                auto* nc = reinterpret_cast<uint8_t*>(g_fnGetComponent(ah, *g_pNetCompId));
                if (nc && *reinterpret_cast<uint32_t*>(nc + 8) != 0) {
                    isNetActor = true; // Host-replicated Net-Z NPC / Mission Giver / synced object!
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }

        // Patch 21d / 24e: Block CCast::ShutdownActor on Play Set Client:
        // 1) Before Client's real avatar is spawned/active (loadSt < 3 or !g_clientAvatarReady),
        //    preventing the load burst that shut down 30+ plaza props/collectibles/kiosks.
        // 2) On protected kiosks & bigbuttons (always).
        // 3) On Host-replicated Net-Z actors (NPCs / Mission Givers) so Client never fights Host streaming.
        // 4) On distance-based shutdowns (shutMode == 1, ActorShutdownEnabled): on Play Set Client,
        //    CCast::ShutdownActor(mode=1) permanently hides interactive choreo props (TCW_RepulsorPult
        //    jump pads, ForcePort cores, Tooka capsules, etc.) with flC=0xC0000000 and never wakes them
        //    back up when Player 2 walks near them!
        bool beforeReady = (loadSt < 3u || !g_clientAvatarReady.load());
        bool isDistShutdown = (shutMode == 1u);
        if (beforeReady || isProtected || isNetActor || isDistShutdown) {
            if (isProtected || isDistShutdown) {
                __try {
                    auto* ca = reinterpret_cast<uint8_t*>(cactor);
                    *reinterpret_cast<uint32_t*>(ca + 0x100) |= 0x100u;
                    ca[0x10E] = 0;
                } __except (EXCEPTION_EXECUTE_HANDLER) {}
            }
            static std::atomic<int> s_protShutLog{0}, s_preShutLog{0}, s_netShutLog{0}, s_distShutLog{0};
            if (isProtected && s_protShutLog.fetch_add(1) < 20) {
                Logf("[PLAYSET-P3-SHUT] Patch 21d BLOCKED protected ah=0x%08X (mode=%u fl100=0x%X)", ah, shutMode, fl100);
            } else if (isNetActor && s_netShutLog.fetch_add(1) < 20) {
                float pos[3]{};
                SafeGetActorWorldPos(ah, pos);
                Logf("[PLAYSET-P3-SHUT] Patch 21d BLOCKED Net-Z NPC/actor ah=0x%08X pos=(%.1f,%.1f,%.1f)", ah, pos[0], pos[1], pos[2]);
            } else if (beforeReady && s_preShutLog.fetch_add(1) < 15) {
                float pos[3]{};
                SafeGetActorWorldPos(ah, pos);
                Logf("[PLAYSET-P3-SHUT] Patch 21d BLOCKED pre-ready ah=0x%08X pos=(%.1f,%.1f,%.1f) loadSt=%u avRdy=%d",
                     ah, pos[0], pos[1], pos[2], loadSt, g_clientAvatarReady.load() ? 1 : 0);
            } else if (isDistShutdown && s_distShutLog.fetch_add(1) < 20) {
                float pos[3]{};
                SafeGetActorWorldPos(ah, pos);
                Logf("[PLAYSET-P3-SHUT] Patch 24e BLOCKED dist-shutdown ah=0x%08X pos=(%.1f,%.1f,%.1f) fl100=0x%X",
                     ah, pos[0], pos[1], pos[2], fl100);
            }
            return;
        }
        if (ah != 0) {
            float pos[3]{};
            SafeGetActorWorldPos(ah, pos);
            // Patch 21d / 24d: Also never shut down an actor stuck near horizontal origin (radius < 2m, e.g. (0,1.0,0.4))
            // before Patch 24d's XFRM snapshot moves it to its real Host world position!
            if ((pos[0] * pos[0] + pos[2] * pos[2]) < 4.0f) {
                return;
            }
            static std::atomic<int> s_shutDiagLog{0};
            if (s_shutDiagLog.fetch_add(1) < 20) {
                Logf("[PLAYSET-P3-SHUT] cli=1 ShutdownActor ah=0x%08X pos=(%.1f,%.1f,%.1f) mode=%u fl100=0x%X",
                     ah, pos[0], pos[1], pos[2], shutMode, fl100);
            }
        }
    }
    if (g_origCCastShutdownActor) g_origCCastShutdownActor(castMgr, cactor);
}

static void DrainDeferredSxScripts() {
    if (g_deferredSxScripts.empty() || !g_origStartSxScript) return;
    uint32_t loadSt = g_pLoadState ? *g_pLoadState : 0u;
    if (!IsClientInPlayset() || loadSt == 0) {
        g_deferredSxScripts.clear();
        return;
    }
    uint64_t now = GetTickCount64();
    for (size_t i = 0; i < g_deferredSxScripts.size(); ) {
        DeferredSxScript& item = g_deferredSxScripts[i];
        void* actPtr = SafeFindActorPtr(item.ah);
        if (!actPtr) {
            g_deferredSxScripts.erase(g_deferredSxScripts.begin() + static_cast<ptrdiff_t>(i));
            continue;
        }
        float pos[3]{};
        bool gotPos = SafeGetActorWorldPos(item.ah, pos);
        float distSq = pos[0] * pos[0] + pos[1] * pos[1] + pos[2] * pos[2];
        uint64_t age = now - item.queuedTick;
        if ((gotPos && distSq >= 0.04f) || age >= 1200) {
            // Patch 19g-3 + 20d: Flush both DynActor AND BaseActor spatial/visibility bounds after
            // SpawnActorNode::Serialize moves it from (0,0,0) to its real world coordinates!
            if (gotPos && distSq >= 0.04f) {
                SafeFlushActorTransform(actPtr);
            }
            SafeDisableActorShutdown(item.ah);
            SafeDisableDistanceFade(item.ah);
            // Patch 19a: Always re-fetch live ScriptComponent pointer from item.ah! Spawning other kiosks/props
            // reallocates the contiguous ScriptComponent vector and invalidates cached scriptComp pointers
            // (which caused SWG_Kiosk_Mission 0x7C020002 to return ret=0 in Patch 18!).
            void* liveComp = (g_fnGetComponent && g_pScriptCompId)
                ? g_fnGetComponent(item.ah, *g_pScriptCompId)
                : item.scriptComp;
            if (!liveComp) {
                if (age >= 4000) {
                    g_deferredSxScripts.erase(g_deferredSxScripts.begin() + static_cast<ptrdiff_t>(i));
                } else {
                    ++i;
                }
                continue;
            }
            uint32_t prevStrict = 1;
            bool relaxed = false;
            if (g_pChoreoPreloadStrict) {
                prevStrict = *g_pChoreoPreloadStrict;
                if (prevStrict != 0) {
                    *g_pChoreoPreloadStrict = 0;
                    relaxed = true;
                }
            }
            g_inDeferredSxReplay.store(true);
            uint8_t ok = SafeCallStartSxScript(liveComp, item.scriptPath.c_str(), item.mode);
            g_inDeferredSxReplay.store(false);
            if (relaxed && g_pChoreoPreloadStrict) {
                *g_pChoreoPreloadStrict = prevStrict;
            }
            if (ok == 0 && age < 4000) {
                ++i; // Retry next tick once streaming/component init finishes
                continue;
            }
            DeferredSxScript cur = std::move(item);
            g_deferredSxScripts.erase(g_deferredSxScripts.begin() + static_cast<ptrdiff_t>(i));
            static std::atomic<int> s_sxRepLog{0};
            bool interesting = (strstr(cur.scriptPath.c_str(), "kiosk") != nullptr ||
                                strstr(cur.scriptPath.c_str(), "swg_") != nullptr ||
                                strstr(cur.scriptPath.c_str(), "door") != nullptr ||
                                strstr(cur.scriptPath.c_str(), "cage") != nullptr);
            if (interesting || s_sxRepLog.fetch_add(1) < 25) {
                Logf("[PLAYSET-P3-SX] Patch 19a REPLAYED ah=0x%08X script=\"%s\" comp=%p->%p pos=(%.1f,%.1f,%.1f) ret=%u (waited %llums)",
                     cur.ah, cur.scriptPath.c_str(), cur.scriptComp, liveComp, pos[0], pos[1], pos[2], ok,
                     static_cast<unsigned long long>(age));
            }
            continue;
        }
        ++i;
    }
}

void __fastcall Hook_BigButtonNetCb(void* bbObj, void* /*edx*/, void* bitStream) {
    uint32_t ah = 0, before40 = 0;
    if (bbObj) {
        __try {
            ah = *reinterpret_cast<uint32_t*>(bbObj);
            before40 = *reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(bbObj) + 0x40);
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    if (g_origBigButtonNetCb) {
        g_origBigButtonNetCb(bbObj, bitStream);
    }
    if (g_cfg.playsetMultiplayer) {
        static std::atomic<int> s_bbLogCnt{0};
        if (s_bbLogCnt.fetch_add(1) < 25) {
            uint32_t after40 = 0;
            if (bbObj) {
                __try {
                    after40 = *reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(bbObj) + 0x40);
                } __except (EXCEPTION_EXECUTE_HANDLER) {}
            }
            Logf("[PLAYSET-P3-BB] cli=%d bb=%p ah=0x%08X val40=0x%X->0x%X",
                 IsClientInPlayset() ? 1 : 0, bbObj, ah, before40, after40);
        }
    }
}

// Patch 18e: Clean ChoreoMgr::FireImpulse trace (removed bogus cho+0x4C Meridian deref that caused
// SEH VEH exceptions at EIP=0x65737341 and non-ASCII log corruption!).
uint8_t __fastcall Hook_ChoreoFireImpulse(void* self, void* /*edx*/, uint32_t choreoHandle, const char* nodeName, const char* impulseName) {
    uint8_t ret = g_origChoreoFireImpulse ? g_origChoreoFireImpulse(self, choreoHandle, nodeName, impulseName) : 0;
    if (g_cfg.playsetMultiplayer) {
        const char* safeNode = IsPrintableAsciiStr(nodeName, 96) ? nodeName : "?";
        const char* safeImp  = IsPrintableAsciiStr(impulseName, 64) ? impulseName : "?";
        bool interesting = (strstr(safeNode, "Kiosk") != nullptr || strstr(safeNode, "kiosk") != nullptr ||
                            strstr(safeNode, "Door") != nullptr || strstr(safeNode, "door") != nullptr);
        static std::atomic<int> s_choFireCnt{0};
        if (interesting || s_choFireCnt.fetch_add(1) < 25) {
            Logf("[PLAYSET-P3-CHOFIR] cli=%d h=0x%X node=\"%s\" imp=\"%s\" ret=%u",
                 IsClientInPlayset() ? 1 : 0, choreoHandle, safeNode, safeImp, ret);
        }
    }
    return ret;
}

static std::atomic<uint32_t> g_placeAnchorTotal{0};

// Patch 17e: Trace Choreo::PlaceAnchor (0x0144E9C0) to verify Kiosk/Door anchor placement on Client vs Host
uint8_t __fastcall Hook_ChoreoPlaceAnchor(void* self, void* /*edx*/, const char* anchorName, void* posPtr, void* oriPtr, void* scalePtr, uint8_t randYaw) {
    g_placeAnchorTotal.fetch_add(1);
    void* anchorObj = nullptr;
    uint32_t fl18 = 0xFFFFFFFFu;
    bool interesting = (anchorName && (strstr(anchorName, "Kiosk") != nullptr || strstr(anchorName, "kiosk") != nullptr ||
                                       strstr(anchorName, "Skill") != nullptr || strstr(anchorName, "Mission") != nullptr ||
                                       strstr(anchorName, "Door") != nullptr));
    if (g_cfg.playsetMultiplayer && interesting && self && g_fnChoreoFindAnchor) {
        __try {
            anchorObj = g_fnChoreoFindAnchor(self, anchorName);
            if (anchorObj) {
                fl18 = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(anchorObj) + 0x18);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    uint8_t ret = g_origChoreoPlaceAnchor
        ? g_origChoreoPlaceAnchor(self, anchorName, posPtr, oriPtr, scalePtr, randYaw) : 0;
    if (g_cfg.playsetMultiplayer) {
        static std::atomic<int> s_paLog{0};
        if (interesting || s_paLog.fetch_add(1) < 20) {
            float px = 0.0f, py = 0.0f, pz = 0.0f;
            __try {
                if (posPtr) {
                    const float* f = reinterpret_cast<const float*>(posPtr);
                    px = f[0]; py = f[1]; pz = f[2];
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
            Logf("[PLAYSET-P3-ANCHOR] cli=%d name=\"%s\" pos=(%.1f,%.1f,%.1f) ret=%u obj=%p fl18=0x%X",
                 IsClientInPlayset() ? 1 : 0, anchorName ? anchorName : "?",
                 px, py, pz, ret, anchorObj, fl18);
        }
    }
    return ret;
}

// Patch 16b + 17d + 19b-2: SerializerMgr Host/Client hooks + async SpawnActorNode wait + Meridian callback compaction
static uint16_t ReadSerGroupCbCount(void* serMgr, int idx, uint32_t* outGroupId, uint32_t* outGroupKey, uint8_t* outDone) {
    if (outDone) *outDone = 0;
    if (!serMgr || idx < 0) return 0;
    __try {
        uint8_t* arr = *reinterpret_cast<uint8_t**>(reinterpret_cast<uint8_t*>(serMgr) + 0x38);
        if (!arr) return 0;
        uint8_t* ent = arr + static_cast<size_t>(idx) * 0x20u;
        if (outGroupId) *outGroupId = *reinterpret_cast<uint32_t*>(ent + 0x04);
        if (outGroupKey) *outGroupKey = *reinterpret_cast<uint32_t*>(ent + 0x08);
        if (outDone) *outDone = ent[0x22];
        uint8_t* cbVec = *reinterpret_cast<uint8_t**>(ent + 0x0C);
        return cbVec ? *reinterpret_cast<uint16_t*>(cbVec + 2) : 0u;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

static bool ClassifySerCallback(void* serMgr, uint32_t handle, bool& outIsMeridian, bool& outIsSpawnActor, void** outThisPtr) {
    outIsMeridian = false;
    outIsSpawnActor = false;
    if (outThisPtr) *outThisPtr = nullptr;
    if (!serMgr || !g_fnSerLookupCb || !g_fnMeridianNodeSerThunk) return false;
    __try {
        void* cb = g_fnSerLookupCb(serMgr, handle);
        if (!cb) return false;
        auto* c = reinterpret_cast<uint8_t*>(cb);
        void* thisPtr = *reinterpret_cast<void**>(c + 0x0C);
        void* fnPtr = *reinterpret_cast<void**>(c + 0x10);
        if (outThisPtr) *outThisPtr = thisPtr;
        if (fnPtr == g_fnMeridianNodeSerThunk) {
            outIsMeridian = true;
            if (thisPtr && g_fnSpawnActorNodeSer) {
                void** vt = *reinterpret_cast<void***>(thisPtr);
                if (vt && vt[0x60 / 4] == g_fnSpawnActorNodeSer) {
                    outIsSpawnActor = true;
                }
            }
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Patch 19b-2: Check if a SerializerGroup with hostCbs > 1 has a SpawnActorNode whose async spawn is still
// in-flight ([thisPtr+0x31] & 0x08, or [thisPtr+0x34] == 0xFFFFFFFF / 0 before OnSpawn ran).
// Prevents premature replay when an extra SwitchNode makes cliCbs == hostCbs BEFORE BigButton/prop spawns!
static bool IsSerGroupSpawnInFlight(void* serMgr, int idx, uint16_t hostCbs, uint64_t ageMs) {
    if (!serMgr || idx < 0 || hostCbs <= 1 || hostCbs == 0xFFFFu || !g_fnSerLookupCb || !g_fnSpawnActorNodeSer) {
        return false;
    }
    __try {
        uint8_t* arr = *reinterpret_cast<uint8_t**>(reinterpret_cast<uint8_t*>(serMgr) + 0x38);
        if (!arr) return false;
        uint8_t* cbVec = *reinterpret_cast<uint8_t**>(arr + static_cast<size_t>(idx) * 0x20u + 0x0C);
        if (!cbVec) return false;
        uint16_t cnt = *reinterpret_cast<uint16_t*>(cbVec + 2);
        uint32_t* handles = reinterpret_cast<uint32_t*>(cbVec + 4);
        uint16_t scanMax = (cnt < 32) ? cnt : 32;
        for (uint16_t k = 0; k < scanMax; ++k) {
            bool isMer = false, isSan = false;
            void* thisPtr = nullptr;
            if (!ClassifySerCallback(serMgr, handles[k], isMer, isSan, &thisPtr) || !isSan || !thisPtr) continue;
            uint8_t fl45 = *(reinterpret_cast<uint8_t*>(thisPtr) + 0x31); // SpawnActorNode + 0x45
            uint32_t ah48 = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(thisPtr) + 0x34); // SpawnActorNode + 0x48
            if ((fl45 & 0x08u) != 0 || ah48 == 0xFFFFFFFFu) {
                return true; // Async spawn currently in flight!
            }
            // Patch 19f: Only wait on dormant (ah48==0) SpawnActorNode for small spawned-actor groups
            // (e.g. BigButton hostCbs=2..4). Large Meridian graph groups (hostCbs>4, e.g. mission graphs
            // 0x00850001/0x007B0001/0x007D0001/0x00600001) CANNOT activate their SpawnActorNodes until
            // AFTER DeserializeGroup sets flgCC|=0x40 — waiting 2.5s deadlocked against Patch 15a's 1.5s
            // timeout and forced mission Meridians (e.g. tcw_cor_side_returntookas) to start unsynced!
            if (ah48 == 0 && hostCbs <= 4 && ageMs < 1200) {
                return true; // Small spawned-actor group whose OnSpawn hasn't run yet!
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return false;
}

static bool RunDeserializeGroupWithCompaction(void* serMgr, int idx, uint32_t groupId, void* stream,
                                              uint8_t a3, uint8_t a4, uint16_t hostCbs, uint16_t cliCbs) {
    bool compacted = false;
    uint8_t* modCbVec = nullptr;
    uint32_t savedHandles[128]{};
    bool hasSavedHandles = false;
    if (idx >= 0 && hostCbs > 0 && hostCbs != 0xFFFFu && cliCbs > hostCbs && cliCbs <= 128) {
        __try {
            uint8_t* arr = *reinterpret_cast<uint8_t**>(reinterpret_cast<uint8_t*>(serMgr) + 0x38);
            uint8_t* cbVec = arr ? *reinterpret_cast<uint8_t**>(arr + static_cast<size_t>(idx) * 0x20u + 0x0C) : nullptr;
            if (cbVec && *reinterpret_cast<uint16_t*>(cbVec + 2) == cliCbs) {
                uint32_t* handles = reinterpret_cast<uint32_t*>(cbVec + 4);
                memcpy(savedHandles, handles, static_cast<size_t>(cliCbs) * sizeof(uint32_t));
                hasSavedHandles = true;
                uint16_t toDrop = cliCbs - hostCbs;
                uint32_t filtered[128]{};
                uint16_t filteredCnt = 0;
                // Drop extra non-SpawnActorNode Meridian callbacks (e.g. extra local SwitchNode at cb[1])
                // so [SpawnActorNode, BigButton::Serialize] align with Host's [cb[0], cb[1]]!
                uint16_t extraMerCount = 0;
                for (uint16_t k = 0; k < cliCbs; ++k) {
                    bool isMer = false, isSan = false;
                    ClassifySerCallback(serMgr, savedHandles[k], isMer, isSan, nullptr);
                    if (isMer && !isSan) ++extraMerCount;
                }
                uint16_t skipFromIdx = (extraMerCount > toDrop) ? (extraMerCount - toDrop) : 0;
                uint16_t seenExtraMer = 0;
                for (uint16_t k = 0; k < cliCbs; ++k) {
                    bool isMer = false, isSan = false;
                    ClassifySerCallback(serMgr, savedHandles[k], isMer, isSan, nullptr);
                    if (toDrop > 0 && isMer && !isSan) {
                        if (seenExtraMer >= skipFromIdx) {
                            --toDrop;
                            ++seenExtraMer;
                            continue;
                        }
                        ++seenExtraMer;
                    }
                    filtered[filteredCnt++] = savedHandles[k];
                }
                if (filteredCnt >= hostCbs) {
                    memcpy(handles, filtered, static_cast<size_t>(hostCbs) * sizeof(uint32_t));
                    *reinterpret_cast<uint16_t*>(cbVec + 2) = hostCbs;
                    modCbVec = cbVec;
                    compacted = true;
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            modCbVec = nullptr;
            compacted = false;
        }
    }

    if (g_origSerDeserializeGroup) {
        g_origSerDeserializeGroup(serMgr, groupId, stream, a3, a4);
    }

    if (modCbVec && hasSavedHandles) {
        __try {
            uint32_t* handles = reinterpret_cast<uint32_t*>(modCbVec + 4);
            memcpy(handles, savedHandles, static_cast<size_t>(cliCbs) * sizeof(uint32_t));
            *reinterpret_cast<uint16_t*>(modCbVec + 2) = cliCbs;
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    return compacted;
}

static void DumpSerGroupCallbacks(const char* tag, void* serMgr, int idx, uint32_t gid, uint32_t gkey) {
    if (!serMgr || idx < 0 || !g_fnSerLookupCb) return;
    __try {
        uint8_t* arr = *reinterpret_cast<uint8_t**>(reinterpret_cast<uint8_t*>(serMgr) + 0x38);
        if (!arr) return;
        uint8_t* ent = arr + static_cast<size_t>(idx) * 0x20u;
        uint8_t* cbVec = *reinterpret_cast<uint8_t**>(ent + 0x0C);
        if (!cbVec) return;
        uint16_t cnt = *reinterpret_cast<uint16_t*>(cbVec + 2);
        uint32_t* handles = reinterpret_cast<uint32_t*>(cbVec + 4);
        uintptr_t exeBase = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
        uint16_t maxLog = (cnt < 12) ? cnt : 12;
        for (uint16_t k = 0; k < maxLog; ++k) {
            void* cb = g_fnSerLookupCb(serMgr, handles[k]);
            if (!cb) continue;
            auto* c = reinterpret_cast<uint8_t*>(cb);
            void* thisPtr = *reinterpret_cast<void**>(c + 0x0C);
            uintptr_t fnPtr = *reinterpret_cast<uintptr_t*>(c + 0x10);
            uint32_t userArg = *reinterpret_cast<uint32_t*>(c + 0x18);
            uint32_t fnStaticVA = (fnPtr > exeBase) ? static_cast<uint32_t>(0x00400000u + (fnPtr - exeBase)) : static_cast<uint32_t>(fnPtr);
            uint32_t ah0 = 0;
            if (thisPtr) ah0 = *reinterpret_cast<uint32_t*>(thisPtr);
            Logf("[PLAYSET-SER-CB] %s gid=0x%08X key=0x%08X cb[%u/%u] h=0x%X fn=0x%08X this=%p([0]=0x%08X) arg=0x%X",
                 tag, gid, gkey, k, cnt, handles[k], fnStaticVA, thisPtr, ah0, userArg);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

void* __fastcall Hook_SerSerializeGroup(void* self, void* /*edx*/, uint32_t groupIdx, uint8_t f1, uint8_t f2, uint8_t f3) {
    uint32_t gid = 0, gkey = 0;
    uint16_t cbs = ReadSerGroupCbCount(self, static_cast<int>(groupIdx), &gid, &gkey, nullptr);
    void* res = g_origSerSerializeGroup ? g_origSerSerializeGroup(self, groupIdx, f1, f2, f3) : nullptr;
    if (g_cfg.playsetMultiplayer) {
        uint32_t loadSt = g_pLoadState ? *g_pLoadState : 0u;
        static std::atomic<int> s_serHostCnt{0};
        static std::atomic<int> s_serHostLateCnt{0};
        if (s_serHostCnt.fetch_add(1) < 120 || (loadSt >= 3 && s_serHostLateCnt.fetch_add(1) < 60)) {
            Logf("[PLAYSET-SER-HOST] idx=%u gid=0x%08X key=0x%08X cbs=%u f=(%u,%u,%u) loadSt=%u -> bs=%p",
                 groupIdx, gid, gkey, cbs, f1, f2, f3, loadSt, res);
        }
        if (gid == 0x00410001u || gid == 0x0041001Eu || gid == 0x00200002u ||
            gid == 0x00550001u || gid == 0x00550002u || gid == 0x001B0001u) {
            static std::atomic<int> s_hostDumpCnt{0};
            if (s_hostDumpCnt.fetch_add(1) < 20) {
                DumpSerGroupCallbacks("HOST", self, static_cast<int>(groupIdx), gid, gkey);
            }
            if (gid == 0x001B0001u && res) {
                __try {
                    const uint32_t* w = reinterpret_cast<const uint32_t*>(res);
                    Logf("[PLAYSET-SER-1B-HOST] SerGrp gid=0x001B0001 cbs=%u raw=%u/%u bits=%u bytes=%u tot=%u bs31=0x%X",
                         cbs, w[5] - w[4], w[6], w[18], w[21], w[20], w[31]);
                } __except (EXCEPTION_EXECUTE_HANDLER) {}
            }
        }
    }
    return res;
}

// Patch 18c/19f: Trace SerializerMgr::OnPacketHeader drops (key mismatch at 0x00695D37 or missing comp)
uint32_t __fastcall Hook_SerOnPacketHeader(void* self, void* /*edx*/, uint8_t* outHasMore, void* bitStream, uint32_t a3, uint32_t a4) {
    uint32_t pktKey = 0;
    uint32_t pktGid = 0;
    uint32_t preRawDiff = 0, preBits = 0, preBytes = 0, preTot = 0;
    if (bitStream) {
        __try {
            const uint32_t* bw = reinterpret_cast<const uint32_t*>(bitStream);
            pktKey = bw[0];
            preRawDiff = bw[5] - bw[4];
            preBits = bw[18];
            preBytes = bw[21];
            preTot = bw[20];
            if (g_fnBitStreamTagBegin && g_fnBitStreamReadBits && g_fnBitStreamTagEnd) {
                uint8_t tmp[0x80];
                memcpy(tmp, bitStream, 0x80);
                g_fnBitStreamTagBegin(tmp, 0xFFFFFFFFu, 0x53536572u);
                g_fnBitStreamReadBits(tmp, &pktGid, 32);
                g_fnBitStreamTagEnd(tmp, 0xFFFFFFFFu, 0x53536572u);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    uint32_t gid = g_origSerOnPacketHeader ? g_origSerOnPacketHeader(self, outHasMore, bitStream, a3, a4) : 0;
    if (g_cfg.playsetMultiplayer && IsClientInPlayset() && bitStream &&
        (pktGid == 0x001B0001u || pktGid == 0x001A0001u)) {
        static std::atomic<int> s_hdrDiag1B{0};
        if (s_hdrDiag1B.fetch_add(1) < 6) {
            uint32_t postRawDiff = 0, postBits = 0, postBytes = 0, postRawLen = 0;
            __try {
                const uint32_t* bw = reinterpret_cast<const uint32_t*>(bitStream);
                postRawDiff = bw[5] - bw[4];
                postRawLen = bw[6];
                postBits = bw[18];
                postBytes = bw[21];
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
            Logf("[PLAYSET-SER-1B] OnPktHdr gid=0x%08X ret=0x%08X pre(raw=%u bits=%u bytes=%u tot=%u) post(raw=%u/%u bits=%u bytes=%u) more=%u",
                 pktGid, gid, preRawDiff, preBits, preBytes, preTot, postRawDiff, postRawLen, postBits, postBytes,
                 outHasMore ? *outHasMore : 9u);
        }
    }
    if (g_cfg.playsetMultiplayer && IsClientInPlayset()) {
        if (gid == 0) {
            void* found = nullptr;
            if (g_ppSerCompMap && *g_ppSerCompMap && g_fnSerCompFind) {
                __try {
                    uint32_t tmp[4]{};
                    uint32_t k = pktKey;
                    found = g_fnSerCompFind(*g_ppSerCompMap, tmp, &k);
                } __except (EXCEPTION_EXECUTE_HANDLER) {}
            }
            int existIdx = (g_fnSerFindGroupIdx && pktGid) ? g_fnSerFindGroupIdx(self, pktGid, 0) : -2;
            uint32_t existKey = 0;
            if (existIdx >= 0) ReadSerGroupCbCount(self, existIdx, nullptr, &existKey, nullptr);
            static std::atomic<int> s_dropLog{0};
            if (s_dropLog.fetch_add(1) < 40) {
                Logf("[PLAYSET-SER-DROP] OnPacketHeader=0! pktKey=0x%08X pktGid=0x%08X existIdx=%d existKey=0x%08X foundComp=%p bs=%p",
                     pktKey, pktGid, existIdx, existKey, found, bitStream);
            }
        } else {
            uint32_t loadSt = g_pLoadState ? *g_pLoadState : 0u;
            static std::atomic<int> s_hdrLateLog{0};
            if (loadSt >= 3 && s_hdrLateLog.fetch_add(1) < 40) {
                Logf("[PLAYSET-SER-HDR] loadSt=%u gid=0x%08X pktKey=0x%08X more=%u",
                     loadSt, gid, pktKey, outHasMore ? *outHasMore : 9u);
            }
        }
    }
    return gid;
}

// Patch 17d: Intercept SerializerMgr::OnPacketRecv before OnPacketHeader silently drops packets whose
// groupKey (AsyncSpawn actor) isn't registered in *g_ppSerCompMap yet!
void __fastcall Hook_SerOnPacketRecv(void* self, void* /*edx*/, void* bitStream) {
    if (g_cfg.playsetMultiplayer && IsClientInPlayset() && !g_inDeferredPktReplay.load() &&
        self && bitStream && g_ppSerCompMap && *g_ppSerCompMap && g_fnSerCompFind) {
        uint32_t pktKey = 0;
        void* found = nullptr;
        __try {
            pktKey = *reinterpret_cast<uint32_t*>(bitStream);
            uint32_t tmp[4]{};
            found = g_fnSerCompFind(*g_ppSerCompMap, tmp, &pktKey);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            found = reinterpret_cast<void*>(1);
        }
        if (!found) {
            g_deferredPktQueue.push_back(DeferredSerPkt{ self, pktKey, bitStream, GetTickCount64() });
            static std::atomic<int> s_pktDefLog{0};
            if (s_pktDefLog.fetch_add(1) < 40) {
                Logf("[PLAYSET-SER-PKT] DEFERRED missing key=0x%08X bs=%p (queued=%u)",
                     pktKey, bitStream, static_cast<unsigned>(g_deferredPktQueue.size()));
            }
            return;
        }
    }
    if (g_origSerOnPacketRecv) g_origSerOnPacketRecv(self, bitStream);
}

static uint16_t PeekHostCbCountFromSnapshot(const uint8_t bsSnap[0x80]) {
    if (!g_fnBitStreamTagBegin || !g_fnBitStreamReadBits || !g_fnBitStreamTagEnd) return 0xFFFFu;
    __try {
        uint8_t tmp[0x80];
        memcpy(tmp, bsSnap, 0x80);
        uint32_t val = 0;
        g_fnBitStreamTagBegin(tmp, 0xFFFFFFFFu, 0x53536572u);
        g_fnBitStreamReadBits(tmp, &val, 16);
        g_fnBitStreamTagEnd(tmp, 0xFFFFFFFFu, 0x53536572u);
        return static_cast<uint16_t>(val & 0xFFFFu);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0xFFFFu;
    }
}

// Patch 19g-2: SerializerMgr::AddCallback rejects late async-spawned actor callbacks whenever the
// parent SerComp was already marked done ([comp+8] != 0) after the zone Meridian deserialized!
// Temporarily clear [comp+8] = 0 ONLY for groupKeys currently waiting in g_deferredSerQueue so
// BigButtons (0x00880001..05, 0x00200013..1A) and world/mission props (0x003F0001..28) can register
// their component callbacks and deserialize cleanly!
uint8_t __fastcall Hook_SerAddCallback(void* self, void* /*edx*/, void* cbPair, uint32_t userArg, void* ownerObj, uint32_t groupId) {
    struct SavedComp { uint8_t* comp; uint8_t prev; uint32_t key; };
    SavedComp saved[64]{};
    int savedCnt = 0;
    if (g_cfg.playsetMultiplayer && IsClientInPlayset() && !g_deferredSerQueue.empty() &&
        g_ppSerCompMap && *g_ppSerCompMap && g_fnSerCompFind) {
        __try {
            for (const auto& it : g_deferredSerQueue) {
                if (it.groupKey == 0 || savedCnt >= 64) continue;
                bool dup = false;
                for (int k = 0; k < savedCnt; ++k) {
                    if (saved[k].key == it.groupKey) { dup = true; break; }
                }
                if (dup) continue;
                uint32_t tmp[4]{};
                uint32_t key = it.groupKey;
                uint8_t* comp = reinterpret_cast<uint8_t*>(g_fnSerCompFind(*g_ppSerCompMap, tmp, &key));
                if (comp && comp[8] != 0) {
                    saved[savedCnt++] = SavedComp{ comp, comp[8], key };
                    comp[8] = 0;
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }

    // Patch 23e (Camada 2): On Play Set Client, async-spawned StaticFeature (0x01504330) and
    // BigButton/Toy (0x00BB8700) actors call AddCallback(..., groupId=0) when GetCurrentGroupId()==0,
    // dumping their callbacks into dummy group 0 while their real deferred groups (0x003C0001..28,
    // 0x00880001..05, 0x00200013..1A) starve at cliCbs=1! Resolve the real deferred gid from ah!
    uint32_t effectiveGid = groupId;
    if (g_cfg.playsetMultiplayer && IsClientInPlayset() && !g_deferredSerQueue.empty() &&
        groupId == 0 && cbPair) {
        uint32_t curGid = g_fnSerGetCurrentGroupId ? g_fnSerGetCurrentGroupId(self) : 0u;
        uint32_t fnStaticVA = 0;
        uint32_t ah = 0;
        __try {
            void* cbThis = *reinterpret_cast<void**>(cbPair);
            uintptr_t fnPtr = *reinterpret_cast<uintptr_t*>(reinterpret_cast<uint8_t*>(cbPair) + 4);
            uintptr_t exeBase = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
            fnStaticVA = (fnPtr > exeBase) ? static_cast<uint32_t>(0x00400000u + (fnPtr - exeBase)) : static_cast<uint32_t>(fnPtr);
            if (fnStaticVA == 0x01504330u) {
                ah = userArg;
            } else if (fnStaticVA == 0x00BB8700u && cbThis) {
                ah = *reinterpret_cast<uint32_t*>(cbThis);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
        if (ah != 0) {
            uint32_t slotHi = (ah & 0x000FF000u) << 4;
            uint32_t exactGid = slotHi | ((ah & 0xFFFu) + 1u);
            uint32_t matchedGid = 0;
            bool matchedViaSan = false;
            for (const auto& it : g_deferredSerQueue) {
                if (it.groupId == exactGid) {
                    int gidx = g_fnSerFindGroupIdx ? g_fnSerFindGroupIdx(self, it.groupId, 0) : -1;
                    uint16_t curCbs = (gidx >= 0) ? ReadSerGroupCbCount(self, gidx, nullptr, nullptr, nullptr) : 0;
                    if (curCbs < it.hostCbs) { matchedGid = it.groupId; break; }
                }
            }
            // Patch 24a: Deterministic SpawnActorNode -> gid match when actorHandle index != gid index
            // (fixes 0x00200013..0x0020001A BigButtons whose ah is 0x7C020004..0A).
            if (matchedGid == 0 && g_fnSerFindGroupIdx && g_fnSerLookupCb && g_fnSpawnActorNodeSer) {
                __try {
                    uint8_t* arr = *reinterpret_cast<uint8_t**>(reinterpret_cast<uint8_t*>(self) + 0x38);
                    if (arr) {
                        for (const auto& it : g_deferredSerQueue) {
                            if ((it.groupId & 0xFFFF0000u) != slotHi) continue;
                            int gidx = g_fnSerFindGroupIdx(self, it.groupId, 0);
                            if (gidx < 0) continue;
                            uint16_t curCbs = ReadSerGroupCbCount(self, gidx, nullptr, nullptr, nullptr);
                            if (curCbs >= it.hostCbs) continue;
                            uint8_t* cbVec = *reinterpret_cast<uint8_t**>(arr + static_cast<size_t>(gidx) * 0x20u + 0x0C);
                            if (!cbVec) continue;
                            uint16_t cnt = *reinterpret_cast<uint16_t*>(cbVec + 2);
                            uint32_t* handles = reinterpret_cast<uint32_t*>(cbVec + 4);
                            for (uint16_t k = 0; k < cnt && k < 4; ++k) {
                                bool isMer = false, isSan = false;
                                void* sanPtr = nullptr;
                                if (ClassifySerCallback(self, handles[k], isMer, isSan, &sanPtr) && isSan && sanPtr) {
                                    uint32_t sanAh = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(sanPtr) + 0x34);
                                    if (sanAh == ah) {
                                        matchedGid = it.groupId;
                                        matchedViaSan = true;
                                        break;
                                    }
                                }
                            }
                            if (matchedGid != 0) break;
                        }
                    }
                } __except (EXCEPTION_EXECUTE_HANDLER) {}
            }
            // Patch 24b: Safe 1:1 FIFO fallback for BigButton (fn=0x00BB8700) in same slotHi,
            // ONLY matching a deferred group with curCbs == 1 (cb[0] = SpawnActorNode only, no BigButton yet!).
            // Fixes 0x00200013..0x0020001A (ah=0x7C020004..0A) without ever placing two BigButtons in one group.
            bool matchedViaFifo = false;
            if (matchedGid == 0 && fnStaticVA == 0x00BB8700u && g_fnSerFindGroupIdx) {
                for (const auto& it : g_deferredSerQueue) {
                    if ((it.groupId & 0xFFFF0000u) != slotHi) continue;
                    int gidx = g_fnSerFindGroupIdx(self, it.groupId, 0);
                    if (gidx < 0) continue;
                    uint16_t curCbs = ReadSerGroupCbCount(self, gidx, nullptr, nullptr, nullptr);
                    if (curCbs == 1 && curCbs < it.hostCbs) {
                        matchedGid = it.groupId;
                        matchedViaFifo = true;
                        break;
                    }
                }
            }
            if (matchedGid != 0 && matchedGid != curGid) {
                effectiveGid = matchedGid;
                if (fnStaticVA == 0x00BB8700u) {
                    g_lastRedirectedBigBtnGid = effectiveGid;
                }
                static std::atomic<int> s_p23eLog{0};
                if (s_p23eLog.fetch_add(1) < 40) {
                    Logf("[PLAYSET-SER-CB] Patch %s redirected gid=0(cur=0x%08X) -> 0x%08X (fn=0x%08X ah=0x%08X)",
                         matchedViaFifo ? "24b-FIFO" : (matchedViaSan ? "24a-SAN" : "23g"),
                         curGid, effectiveGid, fnStaticVA, ah);
                }
            }
        } else if (fnStaticVA == 0x00680FC0u && g_lastRedirectedBigBtnGid != 0 && g_fnSerFindGroupIdx) {
            // Patch 24b: Redirect 3rd callback (fn=0x00680FC0, e.g. 0x00880002 / 0x00200014 / 0x00200017)
            // fired immediately after BigButton (0x00BB8700) inside the same StageInitActor!
            for (const auto& it : g_deferredSerQueue) {
                if (it.groupId == g_lastRedirectedBigBtnGid) {
                    int gidx = g_fnSerFindGroupIdx(self, it.groupId, 0);
                    uint16_t curCbs = (gidx >= 0) ? ReadSerGroupCbCount(self, gidx, nullptr, nullptr, nullptr) : 0;
                    if (curCbs < it.hostCbs) {
                        effectiveGid = it.groupId;
                        Logf("[PLAYSET-SER-CB] Patch 24b-3RD redirected gid=0(cur=0x%08X) -> 0x%08X (fn=0x00680FC0)",
                             curGid, effectiveGid);
                    }
                    break;
                }
            }
            g_lastRedirectedBigBtnGid = 0;
        } else if (curGid == 0x00110017u && fnStaticVA != 0x00BB8700u && fnStaticVA != 0x01504330u) {
            static std::atomic<int> s_otherCbLog{0};
            if (s_otherCbLog.fetch_add(1) < 15) {
                void* cbThis = nullptr;
                uint32_t this0 = 0;
                __try {
                    cbThis = *reinterpret_cast<void**>(cbPair);
                    if (cbThis) this0 = *reinterpret_cast<uint32_t*>(cbThis);
                } __except (EXCEPTION_EXECUTE_HANDLER) {}
                Logf("[PLAYSET-SER-CB-OTHER] gid=0 cur=0x%08X fn=0x%08X this=%p([0]=0x%08X) arg=0x%X",
                     curGid, fnStaticVA, cbThis, this0, userArg);
            }
        }
    }

    uint8_t ok = g_origSerAddCallback ? g_origSerAddCallback(self, cbPair, userArg, ownerObj, effectiveGid) : 0;

    if (g_cfg.playsetMultiplayer && IsClientInPlayset() && cbPair) {
        static std::atomic<int> s_cbCliDiag{0};
        if (s_cbCliDiag.load() < 20) {
            uint32_t fnStaticVA = 0;
            __try {
                uintptr_t fnPtr = *reinterpret_cast<uintptr_t*>(reinterpret_cast<uint8_t*>(cbPair) + 4);
                uintptr_t exeBase = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
                fnStaticVA = (fnPtr > exeBase) ? static_cast<uint32_t>(0x00400000u + (fnPtr - exeBase)) : static_cast<uint32_t>(fnPtr);
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
            if (fnStaticVA == 0x00BB8700u || fnStaticVA == 0x01504330u) {
                if (s_cbCliDiag.fetch_add(1) < 20) {
                    uint32_t curGid = (groupId == 0 && g_fnSerGetCurrentGroupId) ? g_fnSerGetCurrentGroupId(self) : groupId;
                    Logf("[PLAYSET-SER-CB-CLI] fn=0x%08X gid=0x%08X curGid=0x%08X arg=0x%X -> ok=%u",
                         fnStaticVA, groupId, curGid, userArg, ok);
                }
            }
        }
    }

    if (savedCnt > 0) {
        __try {
            for (int k = 0; k < savedCnt; ++k) {
                saved[k].comp[8] = saved[k].prev;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
        if (ok != 0) {
            static std::atomic<int> s_rescuedCnt{0};
            if (s_rescuedCnt.fetch_add(1) < 20) {
                Logf("[PLAYSET-SER-CB] Patch 19g-2 rescued AddCallback (gid=0x%08X unlocked=%d -> ok=1)",
                     groupId, savedCnt);
            }
        }
    }

    // Patch 23b: If AddCallback STILL returned 0 on Play Set Client (even BEFORE groupId entered
    // g_deferredSerQueue!), look up groupId's own SerComp via g_fnSerFindGroupIdx and retry once
    // with comp[8] temporarily cleared!
    if (ok == 0 && g_cfg.playsetMultiplayer && IsClientInPlayset() && self && groupId != 0 &&
        g_fnSerFindGroupIdx && g_ppSerCompMap && *g_ppSerCompMap && g_fnSerCompFind) {
        uint32_t ownKey = 0;
        uint8_t* ownComp = nullptr;
        uint8_t ownPrev = 0;
        int gidx = g_fnSerFindGroupIdx(self, groupId, 0);
        if (gidx >= 0) {
            ReadSerGroupCbCount(self, gidx, nullptr, &ownKey, nullptr);
            if (ownKey != 0) {
                __try {
                    uint32_t tmp[4]{};
                    uint32_t k = ownKey;
                    ownComp = reinterpret_cast<uint8_t*>(g_fnSerCompFind(*g_ppSerCompMap, tmp, &k));
                    if (ownComp && ownComp[8] != 0) {
                        ownPrev = ownComp[8];
                        ownComp[8] = 0;
                    } else {
                        ownComp = nullptr;
                    }
                } __except (EXCEPTION_EXECUTE_HANDLER) { ownComp = nullptr; }
            }
        }
        if (ownComp) {
            ok = g_origSerAddCallback ? g_origSerAddCallback(self, cbPair, userArg, ownerObj, groupId) : 0;
            __try { ownComp[8] = ownPrev; } __except (EXCEPTION_EXECUTE_HANDLER) {}
            static std::atomic<int> s_p23bCnt{0};
            if (s_p23bCnt.fetch_add(1) < 40) {
                Logf("[PLAYSET-SER-CB] Patch 23b rescued pre-defer AddCallback gid=0x%08X key=0x%08X -> ok=%u",
                     groupId, ownKey, ok);
            }
        }
    }
    return ok;
}

// Patch 20b: SpawnGroupNode::PreDeserialize (0x006EEFF0) calls Spawn(gid, bs) -> Despawn(gid, 0) ->
// SerializerMgr::UnregisterGroup(gid) whenever a SpawnGroup is already spawned on Client, erasing gid
// from serMgr+0x38 right before recreating its child nodes (6x ColVisToggleNode in 0x00110002..03,
// 0x00110004, 0x001B0002..0D, 0x001C0005..07, 0x00660002..0C)! Suppress UnregisterGroup for activeGid
// during PreDeserialize so child callbacks re-register into the preserved group and Loop 3 deserializes OK!
void __fastcall Hook_SpawnGroupPreDeser(void* self, void* /*edx*/, uint32_t gid, uint32_t portionId, void* bs, uint8_t flag) {
    bool guard = false;
    uint32_t prevGid = 0;
    if (g_cfg.playsetMultiplayer && IsClientInPlayset() && gid != 0 && bs) {
        uint32_t mode = 0;
        __try {
            mode = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(bs) + 8);
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
        if (mode == 1u) {
            prevGid = g_suppressUnregGroupId;
            g_suppressUnregGroupId = gid;
            guard = true;
        }
    }
    if (g_origSpawnGroupPreDeser) {
        g_origSpawnGroupPreDeser(self, gid, portionId, bs, flag);
    }
    if (guard) {
        g_suppressUnregGroupId = prevGid;
    }
}

void __fastcall Hook_SerUnregisterGroup(void* self, void* /*edx*/, uint32_t gid) {
    if (g_cfg.playsetMultiplayer && IsClientInPlayset() &&
        g_suppressUnregGroupId != 0 && gid == g_suppressUnregGroupId &&
        self && g_fnSerFindGroupIdx) {
        int idx = g_fnSerFindGroupIdx(self, gid, 0);
        if (idx >= 0) {
            uint16_t existingCbs = 0;
            __try {
                uint8_t* arr = *reinterpret_cast<uint8_t**>(reinterpret_cast<uint8_t*>(self) + 0x38);
                if (arr) {
                    uint8_t* ent = arr + static_cast<size_t>(idx) * 0x20u;
                    uint8_t* cbVec = *reinterpret_cast<uint8_t**>(ent + 0x0Cu);
                    if (cbVec) existingCbs = *reinterpret_cast<uint16_t*>(cbVec + 2);
                    if (existingCbs == 0) {
                        ent[0x22u] = 0;
                    }
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
            if (existingCbs == 0) {
                // Patch 21b: ONLY preserve empty/unspawned SpawnGroups (e.g. 0x0065000C BigButtons,
                // 0x001B0002..0D, 0x001C0005..07, 0x00110008..17).
                static std::atomic<int> s_sgPresCnt{0};
                if (s_sgPresCnt.fetch_add(1) < 50) {
                    Logf("[PLAYSET-SER-SG] Patch 21b preserved empty SpawnGroup gid=0x%08X (idx=%d) during PreDeserialize",
                         gid, idx);
                }
                return;
            }
            // Patch 21b: Already-spawned terrain SpawnGroups (existingCbs > 0, e.g. 0x00110002 & 0x00110003
            // Coruscant landing pads + starfighters + crates, 0x00110004) were freshly respawned by
            // SpawnGroupNode::PreDeserialize. Running DeserializeGroup on them in Patch 20b applied
            // ColVisToggleNode/AMMove/SlaveTo with stale handles and hid both landing pads & ships!
            // Let vanilla UnregisterGroup run (restoring Patch 19i visibility) and skip deferring them.
            RecordSkippedAlreadySpawnedSgGid(gid);
            Logf("[PLAYSET-SER-SG] Patch 21b letting already-spawned SpawnGroup gid=0x%08X (idx=%d cbs=%u) unregister cleanly",
                 gid, idx, existingCbs);
        }
    }
    if (g_origSerUnregisterGroup) {
        g_origSerUnregisterGroup(self, gid);
    }
}

void __fastcall Hook_SerDeserializeGroup(void* self, void* /*edx*/, uint32_t groupId, void* stream, uint8_t a3, uint8_t a4) {
    if (!g_cfg.playsetMultiplayer || !IsClientInPlayset() || !self || !stream || !g_fnSerFindGroupIdx) {
        if (g_origSerDeserializeGroup) g_origSerDeserializeGroup(self, groupId, stream, a3, a4);
        return;
    }

    int idx = g_fnSerFindGroupIdx(self, groupId, 0);
    if (idx < 0 && IsSkippedAlreadySpawnedSgGid(groupId)) {
        Logf("[PLAYSET-SER-SG] Patch 21b skipped DeserializeGroup on freshly respawned gid=0x%08X (preserving landing pads/ships)",
             groupId);
        return;
    }
    uint32_t gkey = 0;
    uint8_t beforeDone = 1;
    uint16_t cliCbs = ReadSerGroupCbCount(self, idx, nullptr, &gkey, &beforeDone);

    uint8_t bsSnap[0x80]{};
    bool snapOk = false;
    __try {
        memcpy(bsSnap, stream, 0x80);
        snapOk = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {}

    uint16_t hostCbs = snapOk ? PeekHostCbCountFromSnapshot(bsSnap) : 0xFFFFu;
    if (snapOk && (groupId == 0x001B0001u || groupId == 0x001A0001u)) {
        static std::atomic<int> s_deDiag1B{0};
        if (s_deDiag1B.fetch_add(1) < 6) {
            const uint32_t* w = reinterpret_cast<const uint32_t*>(bsSnap);
            Logf("[PLAYSET-SER-1B] DeserGrp gid=0x%08X raw=%u/%u bits=%u bytes=%u tot=%u hostCbs=%u cliCbs=%u",
                 groupId, w[5] - w[4], w[6], w[18], w[21], w[20], hostCbs, cliCbs);
            if (groupId == 0x001B0001u && w[8] != 0) {
                __try {
                    const uint8_t* buf = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(w[8]));
                    Logf("[PLAYSET-SER-1B] buf[16..47]: %02X %02X %02X %02X %02X %02X %02X %02X | %02X %02X %02X %02X %02X %02X %02X %02X | %02X %02X %02X %02X %02X %02X %02X %02X | %02X %02X %02X %02X %02X %02X %02X %02X",
                         buf[16], buf[17], buf[18], buf[19], buf[20], buf[21], buf[22], buf[23],
                         buf[24], buf[25], buf[26], buf[27], buf[28], buf[29], buf[30], buf[31],
                         buf[32], buf[33], buf[34], buf[35], buf[36], buf[37], buf[38], buf[39],
                         buf[40], buf[41], buf[42], buf[43], buf[44], buf[45], buf[46], buf[47]);
                } __except (EXCEPTION_EXECUTE_HANDLER) {}
            }
        }
    }

    // Patch 19b-2: Defer immediately if group isn't registered yet, has fewer callbacks than Host,
    // OR has an async SpawnActorNode still in-flight (e.g. gid=0x00200001 Central Big Red Button 0x7C020000)!
    bool mustDefer = (idx < 0) ||
                     (beforeDone == 0 && hostCbs > 0 && hostCbs != 0xFFFFu &&
                      (cliCbs < hostCbs || IsSerGroupSpawnInFlight(self, idx, hostCbs, 0)));

    bool compacted = false;
    if (!mustDefer) {
        compacted = RunDeserializeGroupWithCompaction(self, idx, groupId, stream, a3, a4, hostCbs, cliCbs);
    }

    uint8_t afterDone = 0;
    uint16_t cliCbsAfter = ReadSerGroupCbCount(self, idx, nullptr, nullptr, &afterDone);

    if (!mustDefer && beforeDone == 0 && afterDone == 1) {
        uint32_t loadSt = g_pLoadState ? *g_pLoadState : 0u;
        static std::atomic<int> s_okCnt{0};
        static std::atomic<int> s_okLateCnt{0};
        if (compacted || s_okCnt.fetch_add(1) < 200 || (loadSt >= 3 && s_okLateCnt.fetch_add(1) < 60)) {
            Logf("[PLAYSET-SER-CLI] %s gid=0x%08X key=0x%08X cbs=%u%s (replay=%d loadSt=%u)",
                 compacted ? "COMPACTED-OK" : "OK", groupId, gkey,
                 compacted ? hostCbs : cliCbsAfter,
                 compacted ? " [Patch19b]" : "",
                 g_inDeferredSerReplay.load() ? 1 : 0, loadSt);
        }
        // Patch 18a + 19a: Immediately replay any deferred (0,0,0) .sx scripts whose actor now has its real world pos!
        DrainDeferredSxScripts();
        return;
    }

    if ((mustDefer || (beforeDone == 0 && afterDone == 0)) && snapOk && !g_inDeferredSerReplay.load() && g_fnFreeBitStream) {
        if (!mustDefer && hostCbs == 0 && cliCbs > 0) {
            const uint32_t* w = reinterpret_cast<const uint32_t*>(bsSnap);
            uint32_t compVtStatic = 0;
            if (g_ppSerCompMap && *g_ppSerCompMap && g_fnSerCompFind) {
                __try {
                    uint32_t tmp[4]{};
                    uint32_t k = w[0];
                    void* comp = g_fnSerCompFind(*g_ppSerCompMap, tmp, &k);
                    if (comp) {
                        uintptr_t vt = *reinterpret_cast<uintptr_t*>(comp);
                        uintptr_t exeBase = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
                        compVtStatic = (vt > exeBase) ? static_cast<uint32_t>(0x00400000u + (vt - exeBase)) : static_cast<uint32_t>(vt);
                    }
                } __except (EXCEPTION_EXECUTE_HANDLER) {}
            }
            Logf("[PLAYSET-SER-BS] gid=0x%08X compVt=0x%08X bs[0..11]=%08X %08X %08X %08X | %08X %08X %08X %08X | %08X %08X %08X %08X",
                 groupId, compVtStatic, w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9], w[10], w[11]);
            Logf("[PLAYSET-SER-BS] gid=0x%08X bs[12..23]=%08X %08X %08X %08X | %08X %08X %08X %08X | %08X %08X %08X %08X bs[31]=%08X",
                 groupId, w[12], w[13], w[14], w[15], w[16], w[17], w[18], w[19], w[20], w[21], w[22], w[23], w[31]);
        }
        bool detached = false;
        __try {
            if (!mustDefer) {
                memcpy(reinterpret_cast<uint8_t*>(stream) + 0x1C, bsSnap + 0x1C, 0x40);
            }
            uint32_t pendCnt = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(self) + 0x8060);
            uint32_t* pendArr = *reinterpret_cast<uint32_t**>(reinterpret_cast<uint8_t*>(self) + 0x805C);
            if (pendArr && pendCnt <= 256) {
                for (uint32_t k = 0; k < pendCnt; ++k) {
                    if (pendArr[k * 2] == groupId &&
                        reinterpret_cast<void*>(static_cast<uintptr_t>(pendArr[k * 2 + 1])) == stream) {
                        pendArr[k * 2 + 1] = 0; // FlushPending null-checks before calling FreeStream!
                        detached = true;
                        break;
                    }
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}

        if (detached) {
            g_deferredSerQueue.push_back(DeferredSerItem{
                self, groupId, gkey, stream, hostCbs, GetTickCount64()
            });
            static std::atomic<int> s_defLogCnt{0};
            if (s_defLogCnt.fetch_add(1) < 80) {
                Logf("[PLAYSET-SER-CLI] DEFERRED gid=0x%08X key=0x%08X hostCbs=%u cliCbs=%u idx=%d (queued=%u)",
                     groupId, gkey, hostCbs, cliCbs, idx, static_cast<unsigned>(g_deferredSerQueue.size()));
            }
        } else {
            Logf("[PLAYSET-SER-CLI] ABORT (not in pendVec)! gid=0x%08X key=0x%08X hostCbs=%u cliCbs=%u",
                 groupId, gkey, hostCbs, cliCbs);
        }
    }
}

static void ProcessDeferredSerializers() {
    uint64_t now = GetTickCount64();

    // Patch 17d: Replay packets whose groupKey (AsyncSpawn actor) wasn't registered in *g_ppSerCompMap yet
    if (!g_deferredPktQueue.empty() && g_origSerOnPacketRecv && g_ppSerCompMap && *g_ppSerCompMap && g_fnSerCompFind) {
        for (size_t i = 0; i < g_deferredPktQueue.size(); ) {
            DeferredSerPkt it = g_deferredPktQueue[i];
            void* found = nullptr;
            __try {
                uint32_t tmp[4]{};
                uint32_t key = it.pktKey;
                found = g_fnSerCompFind(*g_ppSerCompMap, tmp, &key);
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
            uint64_t age = now - it.queuedTick;
            if (found) {
                g_deferredPktQueue.erase(g_deferredPktQueue.begin() + static_cast<ptrdiff_t>(i));
                static std::atomic<int> s_pktRepLog{0};
                if (s_pktRepLog.fetch_add(1) < 40) {
                    Logf("[PLAYSET-SER-PKT] REPLAYING key=0x%08X bs=%p (waited %llums)",
                         it.pktKey, it.stream, static_cast<unsigned long long>(age));
                }
                g_inDeferredPktReplay.store(true);
                g_origSerOnPacketRecv(it.mgr, it.stream);
                g_inDeferredPktReplay.store(false);
                continue;
            }
            if (age >= 20000) {
                static std::atomic<int> s_pktDropLog{0};
                if (s_pktDropLog.fetch_add(1) < 40) {
                    Logf("[PLAYSET-SER-PKT] TIMEOUT missing key=0x%08X bs=%p (waited %llums)",
                         it.pktKey, it.stream, static_cast<unsigned long long>(age));
                }
                if (g_fnFreeBitStream) g_fnFreeBitStream(it.stream, 0);
                g_deferredPktQueue.erase(g_deferredPktQueue.begin() + static_cast<ptrdiff_t>(i));
                continue;
            }
            ++i;
        }
    }

    if (g_deferredSerQueue.empty() || !g_origSerDeserializeGroup || !g_fnSerFindGroupIdx || !g_fnFreeBitStream) {
        return;
    }
    for (size_t i = 0; i < g_deferredSerQueue.size(); ) {
        DeferredSerItem& it = g_deferredSerQueue[i];
        int idx = g_fnSerFindGroupIdx(it.mgr, it.groupId, 0);
        uint64_t age = now - it.queuedTick;
        if (idx < 0) {
            if (age >= 20000) {
                Logf("[PLAYSET-SER-CLI] TIMEOUT UNREGISTERED gid=0x%08X key=0x%08X hostCbs=%u (waited %llums)",
                     it.groupId, it.groupKey, it.hostCbs, static_cast<unsigned long long>(age));
                g_fnFreeBitStream(it.stream, 0);
                g_deferredSerQueue.erase(g_deferredSerQueue.begin() + static_cast<ptrdiff_t>(i));
                continue;
            }
            ++i;
            continue;
        }
        uint8_t done = 0;
        uint32_t gkey = it.groupKey;
        uint16_t cliCbs = ReadSerGroupCbCount(it.mgr, idx, nullptr, &gkey, &done);
        it.groupKey = gkey;
        if (done != 0) {
            g_fnFreeBitStream(it.stream, 0);
            g_deferredSerQueue.erase(g_deferredSerQueue.begin() + static_cast<ptrdiff_t>(i));
            continue;
        }
        bool spawnInFlight = IsSerGroupSpawnInFlight(it.mgr, idx, it.hostCbs, age);
        if (!spawnInFlight && it.hostCbs > 0 && it.hostCbs != 0xFFFFu && cliCbs >= it.hostCbs) {
            g_inDeferredSerReplay.store(true);
            bool compacted = RunDeserializeGroupWithCompaction(it.mgr, idx, it.groupId, it.stream, 0, 0, it.hostCbs, cliCbs);
            g_inDeferredSerReplay.store(false);
            uint8_t afterDone = 0;
            ReadSerGroupCbCount(it.mgr, idx, nullptr, nullptr, &afterDone);
            Logf("[PLAYSET-SER-CLI] REPLAYED%s gid=0x%08X key=0x%08X hostCbs=%u cliCbs=%u done=%u (waited %llums)",
                 compacted ? "-COMPACTED" : "", it.groupId, it.groupKey, it.hostCbs, cliCbs, afterDone,
                 static_cast<unsigned long long>(age));
            g_fnFreeBitStream(it.stream, 0);
            g_deferredSerQueue.erase(g_deferredSerQueue.begin() + static_cast<ptrdiff_t>(i));
            DrainDeferredSxScripts();
            continue;
        }
        if (age >= 20000) {
            Logf("[PLAYSET-SER-CLI] TIMEOUT MISMATCH gid=0x%08X key=0x%08X hostCbs=%u cliCbs=%u inFlight=%d (waited %llums)",
                 it.groupId, it.groupKey, it.hostCbs, cliCbs, spawnInFlight ? 1 : 0, static_cast<unsigned long long>(age));
            DumpSerGroupCallbacks("CLI-MISMATCH", it.mgr, idx, it.groupId, it.groupKey);
            g_fnFreeBitStream(it.stream, 0);
            g_deferredSerQueue.erase(g_deferredSerQueue.begin() + static_cast<ptrdiff_t>(i));
            continue;
        }
        ++i;
    }
}

// Patch 18c + 19c: Send ClientLateJoinTag at RequestSerializedData AND one refresh 2.5s after loadSt==3,
// PLUS fix BOTH vanilla TagManager bugs (Host 0x014A9070 skipping +0xC4/+0xD4 when StationCount<=1, and
// Client 0x014A0790 unpacking HostLateJoinTag into +0xC4/+0xD4 without applying tags to replicated actors!).
static std::atomic<bool> g_sentClientLateJoinTag{false};
static std::atomic<bool> g_sentClientLateJoinRefresh{false};
static uint64_t g_clientLoadSt3FirstTick = 0;

static void SendClientLateJoinTagPacket(const char* reason) {
    if (!IsClientInPlayset()) return;
    if (!g_pMsgDisp || !g_origMsgDispSend || !g_ppNetMgr || !*g_ppNetMgr || !g_fnGetLocalStationId) return;

    __try {
        void* nm = *g_ppNetMgr;
        void** vt = *reinterpret_cast<void***>(nm);
        using PFN_AllocBuf = void*(__thiscall*)(void*, uint32_t);
        using PFN_GetMsgData = void*(__thiscall*)(void*);
        auto fnAlloc = reinterpret_cast<PFN_AllocBuf>(vt[0x1DC / 4]);
        auto fnWrap = reinterpret_cast<PFN_GetMsgData>(vt[0x1E0 / 4]);
        if (fnAlloc && fnWrap) {
            void* buf = fnAlloc(nm, 4);
            uint32_t sid = g_fnGetLocalStationId(nm);
            if (buf) {
                *reinterpret_cast<uint32_t*>(buf) = sid;
                void* msgData = fnWrap(nm);
                uint32_t loadSt = g_pLoadState ? *g_pLoadState : 999u;
                Logf("[PLAYSET-P3-TAG] Patch 19c: Sending ClientLateJoinTag (%s, stationId=0x%08X, loadSt=%u)",
                     reason ? reason : "?", sid, loadSt);
                g_origMsgDispSend(g_pMsgDisp, "ClientLateJoinTag", msgData, nullptr);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Logf("[PLAYSET-P3-TAG] Patch 19c: Exception sending ClientLateJoinTag");
    }
}

static void SendClientLateJoinTagOnce(const char* reason) {
    if (g_sentClientLateJoinTag.exchange(true)) return;
    SendClientLateJoinTagPacket(reason);
}

static void MaybeSendClientLateJoinTag() {
    uint32_t loadSt = g_pLoadState ? *g_pLoadState : 0u;
    if (!IsClientInPlayset() || loadSt == 0) {
        g_sentClientLateJoinTag.store(false);
        g_sentClientLateJoinRefresh.store(false);
        g_clientLoadSt3FirstTick = 0;
        g_pendingClientActorTags.clear();
        g_clientAppliedTagKeys.clear();
        g_clientDoAhCount = 0;
        g_protectedNoShutdownCount = 0;
        g_kioskChoreoCount = 0;
        g_skippedAlreadySpawnedSgCount = 0;
        g_clientAvatarReady.store(false);
        g_lastCastDoScanTick = 0;
        return;
    }
    if (loadSt >= 3) {
        if (!g_sentClientLateJoinTag.load()) {
            SendClientLateJoinTagOnce("loadSt3-fallback");
        }
        uint64_t now = GetTickCount64();
        if (g_clientLoadSt3FirstTick == 0) {
            g_clientLoadSt3FirstTick = now;
        } else if (!g_sentClientLateJoinRefresh.load() && (now - g_clientLoadSt3FirstTick) >= 2500) {
            g_sentClientLateJoinRefresh.store(true);
            SendClientLateJoinTagPacket("loadSt3-2.5s-refresh");
        }
    }
}

static bool MarkClientTagAppliedOnce(uint32_t ah, const char* tagStr) {
    char keyBuf[192]{};
    _snprintf_s(keyBuf, sizeof(keyBuf), _TRUNCATE, "%08X|%s", ah, tagStr ? tagStr : "");
    for (const auto& ex : g_clientAppliedTagKeys) {
        if (ex == keyBuf) return false;
    }
    if (g_clientAppliedTagKeys.size() < 4096) {
        g_clientAppliedTagKeys.emplace_back(keyBuf);
    }
    return true;
}

static bool TryApplyClientActorTagNow(void* tagMgr, uint32_t ah, const char* tagStr) {
    if (!tagMgr || ah == 0 || !tagStr || !tagStr[0]) return false;
    if (!g_ppInternPool || !*g_ppInternPool || !g_pTagPoolName ||
        !g_fnGetTagPoolId || !g_fnTagMgrGetOrCreateNode || !g_fnTagMgrApplyActorTag ||
        !g_fnTagMgrNotifyTagAdded || !g_fnCStringCtor || !g_fnCStringDtor) {
        return false;
    }
    if (!SafeFindActorPtr(ah)) return false;
    if (!MarkClientTagAppliedOnce(ah, tagStr)) return true; // Already applied
    bool applied = false;
    __try {
        uint32_t cstrVal = 0;
        g_fnCStringCtor(&cstrVal, tagStr);
        if (cstrVal != 0) {
            // Patch 20a: Exact verified signatures from 0x00A67D03..0x00A67D1B:
            //   GetTagPoolId(pool, "ActorTag", 1) -> ret 8 (0 is valid, 0xFFFFFFFF is fail!)
            //   GetOrCreateNode(tagMgr, poolId, tagStr, 1) -> ret 0Ch
            uint32_t poolId = g_fnGetTagPoolId(*g_ppInternPool, g_pTagPoolName, 1u);
            void* tagNode = (poolId != 0xFFFFFFFFu)
                ? g_fnTagMgrGetOrCreateNode(tagMgr, poolId, reinterpret_cast<const char*>(static_cast<uintptr_t>(cstrVal)), 1u)
                : nullptr;
            if (tagNode) {
                g_fnTagMgrApplyActorTag(tagMgr, ah, tagNode, 1u, 0u);
                g_fnTagMgrNotifyTagAdded(tagMgr, &cstrVal);
                applied = true;
            }
            g_fnCStringDtor(&cstrVal);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        applied = false;
    }
    if (applied) {
        static std::atomic<int> s_tagAppLog{0};
        if (s_tagAppLog.fetch_add(1) < 60) {
            Logf("[PLAYSET-P3-TAG] Patch 20a APPLIED Client actor tag ah=0x%08X tag=\"%s\"", ah, tagStr);
        }
    }
    return applied;
}

static bool TryRemoveClientActorTagNow(void* tagMgr, uint32_t ah, const char* tagStr) {
    if (!tagMgr || ah == 0 || !tagStr || !tagStr[0]) return false;
    if (!g_ppInternPool || !*g_ppInternPool || !g_pTagPoolName ||
        !g_fnGetTagPoolId || !g_fnTagMgrGetOrCreateNode || !g_fnTagMgrRemoveActorTag ||
        !g_fnCStringCtor || !g_fnCStringDtor) {
        return false;
    }
    if (!SafeFindActorPtr(ah)) return false;
    bool removed = false;
    __try {
        uint32_t cstrVal = 0;
        g_fnCStringCtor(&cstrVal, tagStr);
        if (cstrVal != 0) {
            uint32_t poolId = g_fnGetTagPoolId(*g_ppInternPool, g_pTagPoolName, 1u);
            void* tagNode = (poolId != 0xFFFFFFFFu)
                ? g_fnTagMgrGetOrCreateNode(tagMgr, poolId, reinterpret_cast<const char*>(static_cast<uintptr_t>(cstrVal)), 1u)
                : nullptr;
            if (tagNode) {
                g_fnTagMgrRemoveActorTag(tagMgr, ah, tagNode, 1u, 0u);
                removed = true;
            }
            g_fnCStringDtor(&cstrVal);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        removed = false;
    }
    return removed;
}

// Patch 21a: Walk *g_ppCCast actor linked lists (+0xD8, +0x108, +0x128, +0x138, +0x148) on Client
// to discover Net-Z DOHandle -> Client ActorHandle mappings for ALL live replicated actors — including
// stationary Mission Givers (MG_OrnFreeTaa, MG_Stonk, MG_Youngling_*, MG_Townsperson1/2, EMP_MG_21B,
// PloKoon, AaylaSecura, MaceWindu, Mynocks) that never move and therefore never hit Hook_DODispatchUpd!
static void ScanClientCastForDoHandles(bool forceNow) {
    if (!IsClientInPlayset() || !g_ppCCast || !*g_ppCCast || !g_fnGetComponent || !g_pNetCompId) return;
    uint64_t now = GetTickCount64();
    if (!forceNow && (now - g_lastCastDoScanTick) < 200) return;
    g_lastCastDoScanTick = now;

    size_t beforeCnt = g_clientDoAhCount;
    static constexpr size_t kListHeadOffs[5] = { 0xD8, 0x108, 0x128, 0x138, 0x148 };
    __try {
        auto* cast = reinterpret_cast<uint8_t*>(*g_ppCCast);
        for (size_t li = 0; li < 5; ++li) {
            uint8_t* node = *reinterpret_cast<uint8_t**>(cast + kListHeadOffs[li]);
            for (int guard = 0; node && guard < 4096; ++guard) {
                uint8_t* cactor = *reinterpret_cast<uint8_t**>(node + 4);
                if (cactor) {
                    uint32_t ah = *reinterpret_cast<uint32_t*>(cactor + 4);
                    if (ah != 0) {
                        auto* nc = reinterpret_cast<uint8_t*>(g_fnGetComponent(ah, *g_pNetCompId));
                        if (nc) {
                            uint32_t doH = *reinterpret_cast<uint32_t*>(nc + 8);
                            if (doH != 0) RecordClientDoHandleMapping(doH, ah);
                        }
                    }
                }
                node = *reinterpret_cast<uint8_t**>(node + 0x18);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}

    if (g_clientDoAhCount > beforeCnt) {
        static std::atomic<int> s_scanLog{0};
        if (s_scanLog.fetch_add(1) < 20) {
            Logf("[PLAYSET-P3-TAG] Patch 21a CCast DO scan: doMap %u -> %u (+%u stationary/replicated DOs)",
                 static_cast<unsigned>(beforeCnt), static_cast<unsigned>(g_clientDoAhCount),
                 static_cast<unsigned>(g_clientDoAhCount - beforeCnt));
        }
    }
}

static bool SafeReadNetMsgBuf(void* netData, const void** outBuf, uint32_t* outSz) {
    *outBuf = nullptr;
    *outSz = 0;
    if (!netData || !g_fnNetMsgGetBuf || !g_fnNetMsgGetSize) return false;
    __try {
        uint32_t sz = g_fnNetMsgGetSize(netData, 0);
        if (sz > 0 && sz <= 4u * 1024u * 1024u) {
            const void* buf = g_fnNetMsgGetBuf(netData);
            if (buf) {
                *outBuf = buf;
                *outSz = sz;
                return true;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return false;
}

static bool SafeCopyRawBytes(uint8_t* dst, const void* src, uint32_t sz) {
    __try {
        memcpy(dst, src, sz);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool SafeApplySnapChunk(uint32_t tag, const uint8_t* payload, uint32_t len,
                               uint32_t* lockBytes, uint32_t* statBytes, uint32_t* missBytes) {
    __try {
        if (tag == kSnapTagLock && g_ppLockManager && *g_ppLockManager && g_fnLockMgrDeser) {
            // Patch 22e: Verified 0x1212980 is ret 0x0C (3 args: buf, size, 0)!
            g_fnLockMgrDeser(*g_ppLockManager, payload, len, 0);
            *lockBytes += len;
            return true;
        } else if (tag == kSnapTagStat && g_ppStatsManager && *g_ppStatsManager) {
            if (g_fnStatsMgrDeser1) g_fnStatsMgrDeser1(*g_ppStatsManager, payload);
            if (g_fnStatsMgrDeser2) g_fnStatsMgrDeser2(*g_ppStatsManager, payload);
            *statBytes += len;
            return true;
        } else if (tag == kSnapTagMiss && g_ppMissionManager && *g_ppMissionManager && g_fnMissionMgrDeser) {
            g_fnMissionMgrDeser(*g_ppMissionManager, payload);
            *missBytes += len;
            return true;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

static size_t SafeScanHostMissionBits(MissionBitEntry* outArr, size_t maxOut,
                                      uint32_t* outScanned, uint32_t* outWithDo, uint32_t* outWithCbm,
                                      uint32_t* outMatchedNoDo) {
    *outScanned = 0; *outWithDo = 0; *outWithCbm = 0; *outMatchedNoDo = 0;
    if (!outArr || maxOut == 0 || !g_ppCCast || !g_fnGetComponent || !g_pNetCompId ||
        !g_pStateBitmaskCompId || !g_fnGetBitMaskByIndex || !g_fnCustomBitMaskTest) {
        return 0;
    }
    size_t count = 0;
    __try {
        auto* cast = reinterpret_cast<uint8_t*>(*g_ppCCast);
        if (!cast) return 0;
        static constexpr size_t kListOffs[5] = { 0xD8, 0x108, 0x128, 0x138, 0x148 };
        for (size_t lo : kListOffs) {
            uint8_t* node = *reinterpret_cast<uint8_t**>(cast + lo);
            int guard = 0;
            while (node && guard++ < 4096 && count < maxOut) {
                uint8_t* cactor = *reinterpret_cast<uint8_t**>(node + 4);
                if (cactor) {
                    uint32_t ah = *reinterpret_cast<uint32_t*>(cactor + 4);
                    if (ah != 0 && ah != 0xFFFFFFFFu) {
                        ++(*outScanned);
                        auto* nc = reinterpret_cast<uint8_t*>(g_fnGetComponent(ah, *g_pNetCompId));
                        uint32_t doH = nc ? *reinterpret_cast<uint32_t*>(nc + 8) : 0u;
                        if (doH != 0) ++(*outWithDo);
                        void* comp = g_fnGetComponent(ah, *g_pStateBitmaskCompId);
                        void* cbm = comp ? *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(comp) + 8) : nullptr;
                        if (cbm) {
                            if (doH != 0) ++(*outWithCbm);
                            uint16_t mask11 = 0;
                            for (uint32_t b = 0; b < 11; ++b) {
                                void* bm = g_fnGetBitMaskByIndex(0x1B9Cu + b);
                                if (bm && g_fnCustomBitMaskTest(cbm, bm)) {
                                    mask11 |= static_cast<uint16_t>(1u << b);
                                }
                            }
                            if (mask11 != 0) {
                                if (doH != 0) {
                                    outArr[count++] = { doH, mask11, 0 };
                                } else {
                                    ++(*outMatchedNoDo);
                                }
                            }
                        }
                    }
                }
                node = *reinterpret_cast<uint8_t**>(node + 0x18);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return count;
}

static bool SafeApplyMissionBitsToActor(uint32_t ah, uint16_t mask11) {
    if (!ah || !g_fnGetComponent || !g_pStateBitmaskCompId ||
        !g_fnGetBitMaskByIndex || !g_fnCustomBitMaskSet || !g_fnCustomBitMaskClear) {
        return false;
    }
    __try {
        void* comp = g_fnGetComponent(ah, *g_pStateBitmaskCompId);
        void* cbm = comp ? *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(comp) + 8) : nullptr;
        if (!cbm) return false;
        for (uint32_t b = 0; b < 11; ++b) {
            void* bm = g_fnGetBitMaskByIndex(0x1B9Cu + b);
            if (!bm) continue;
            if (mask11 & static_cast<uint16_t>(1u << b)) {
                g_fnCustomBitMaskSet(cbm, bm);
            } else {
                g_fnCustomBitMaskClear(cbm, bm);
            }
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static void SafeDumpCastDOs(const char* tag) {
    if (!g_ppCCast || !*g_ppCCast || !g_fnGetComponent || !g_pNetCompId) return;
    __try {
        auto* cast = reinterpret_cast<uint8_t*>(*g_ppCCast);
        static constexpr size_t kLO[5] = { 0xD8, 0x108, 0x128, 0x138, 0x148 };
        uintptr_t exeBase = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
        int dCnt = 0;
        int choreoDiagCnt = 0;
        Logf("[%s-CHOREO] placeAnchorTotal=%u", tag, g_placeAnchorTotal.load());
        for (size_t lo : kLO) {
            uint8_t* node = *reinterpret_cast<uint8_t**>(cast + lo);
            for (int g = 0; node && g < 4096; ++g) {
                uint8_t* cact = *reinterpret_cast<uint8_t**>(node + 4);
                if (cact) {
                    uint32_t ah = *reinterpret_cast<uint32_t*>(cact + 4);
                    if (ah != 0 && ah != 0xFFFFFFFFu) {
                        uint32_t lyr = (ah >> 12) & 0xFFu;
                        if (choreoDiagCnt < 16 &&
                            ((lyr >= 0x55u && lyr <= 0x5Fu) || (lyr >= 0x46u && lyr <= 0x49u)) &&
                            (ah & 0xFFFu) <= 3u) {
                            float pos[3]{};
                            SafeGetActorWorldPos(ah, pos);
                            uint32_t flC = *reinterpret_cast<uint32_t*>(cact + 0x0C);
                            uint32_t fl100 = *reinterpret_cast<uint32_t*>(cact + 0x100);
                            Logf("[%s-CHOREO] #%d ah=0x%08X lyr=0x%02X pos=(%.1f,%.1f,%.1f) flC=0x%X fl100=0x%X",
                                 tag, ++choreoDiagCnt, ah, lyr, pos[0], pos[1], pos[2], flC, fl100);
                        }
                        if (dCnt < 50) {
                            auto* nc = reinterpret_cast<uint8_t*>(g_fnGetComponent(ah, *g_pNetCompId));
                            uint32_t doH = nc ? *reinterpret_cast<uint32_t*>(nc + 8) : 0u;
                            if (doH != 0) {
                                uint32_t aZone = *reinterpret_cast<uint32_t*>(cact + 0x08);
                                void* ncDo = *reinterpret_cast<void**>(nc + 0x14);
                                uint32_t dZone = 0, doVt = 0;
                                if (ncDo) {
                                    auto* doBase = reinterpret_cast<uint8_t*>(ncDo) - 0x1A0;
                                    uintptr_t vt = *reinterpret_cast<uintptr_t*>(doBase);
                                    doVt = (vt > exeBase) ? static_cast<uint32_t>(0x00400000u + (vt - exeBase)) : static_cast<uint32_t>(vt);
                                    dZone = *reinterpret_cast<uint32_t*>(doBase + 0x8C);
                                }
                                Logf("[%s] #%d doH=0x%08X ah=0x%08X aZ=0x%X dZ=0x%X doVt=0x%08X ncFl=0x%02X",
                                     tag, ++dCnt, doH, ah, aZone, dZone, doVt, nc[0x18]);
                            }
                        }
                    }
                }
                node = *reinterpret_cast<uint8_t**>(node + 0x18);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

uint32_t __fastcall SafeBehSubRelease(void* sub, void* /*edx*/, void* esiPtr) {
    if (!sub || !esiPtr) return 0;
    __try {
        uintptr_t vt = *reinterpret_cast<uintptr_t*>(sub);
        if (vt >= g_rdataStartAddr && vt < g_rdataEndAddr) {
            uintptr_t fn = *reinterpret_cast<uintptr_t*>(vt + 8);
            if (fn >= g_textStartAddr && fn < g_textEndAddr) {
                void* arg = *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(esiPtr) + 0x10);
                using PFN_SubRel = void(__thiscall*)(void* self, void* a1, int a2);
                reinterpret_cast<PFN_SubRel>(fn)(sub, arg, -7);
                return 1;
            }
        }
        *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(esiPtr) + 0x08) = nullptr;
        *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(esiPtr) + 0x144) = nullptr;
        static std::atomic<int> s_uaf23kLog{0};
        if (s_uaf23kLog.fetch_add(1) < 20) {
            Logf("[PLAYSET-UAF] Patch 23l skipped freed BehSub %p (vt=0x%08X esi=%p)",
                 sub, static_cast<uint32_t>(vt), esiPtr);
        }
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(esiPtr) + 0x08) = nullptr;
        *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(esiPtr) + 0x144) = nullptr;
        return 0;
    }
}

void __fastcall Hook_BehaviorCompDtor(void* self, void* /*edx*/) {
    if (g_cfg.playsetMultiplayer && IsClientInPlayset() && self && g_rdataStartAddr != 0) {
        __try {
            void* sub = *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(self) + 8);
            if (sub) {
                uintptr_t vt = *reinterpret_cast<uintptr_t*>(sub);
                if (vt < g_rdataStartAddr || vt >= g_rdataEndAddr) {
                    *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(self) + 8) = nullptr;
                    static std::atomic<int> s_uafLog{0};
                    if (s_uafLog.fetch_add(1) < 20) {
                        Logf("[PLAYSET-UAF] Patch 23j prevented BehaviorComp UAF crash (self=%p staleSub=%p badVt=0x%08X)",
                             self, sub, static_cast<uint32_t>(vt));
                    }
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(self) + 8) = nullptr;
        }
    }
    if (g_origBehaviorCompDtor) g_origBehaviorCompDtor(self);
}

static void SafePublishHostUnpublishedDOs() {
    if (!g_cfg.playsetMultiplayer || IsClientInPlayset()) return;
    if (!g_ppCCast || !*g_ppCCast || !g_fnGetComponent || !g_pNetCompId || !g_fnActorPublishNet) return;
    uint32_t pubCnt = 0;
    uint32_t firstDo = 0, firstAh = 0;
    __try {
        auto* cast = reinterpret_cast<uint8_t*>(*g_ppCCast);
        static constexpr size_t kLO[5] = { 0xD8, 0x108, 0x128, 0x138, 0x148 };
        for (size_t lo : kLO) {
            uint8_t* node = *reinterpret_cast<uint8_t**>(cast + lo);
            for (int g = 0; node && g < 4096; ++g) {
                uint8_t* cact = *reinterpret_cast<uint8_t**>(node + 4);
                if (cact) {
                    uint32_t ah = *reinterpret_cast<uint32_t*>(cact + 4);
                    if (ah != 0 && ah != 0xFFFFFFFFu) {
                        auto* nc = reinterpret_cast<uint8_t*>(g_fnGetComponent(ah, *g_pNetCompId));
                        if (nc) {
                            uint32_t doH = *reinterpret_cast<uint32_t*>(nc + 8);
                            // Patch 23h: ONLY publish Host-owned unpublished DOs ((doH & 0xFFFF) < 0x0100 and ncFl == 0x01).
                            // NEVER touch remote Client Duplicas (e.g. Player 2's avatar doH=0x0E000101), or Host steals
                            // authority over Player 2's avatar, freezing Player 2 in place and crashing!
                            if (doH != 0 && (doH & 0xFFFFu) < 0x0100u && nc[0x18] == 0x01u) {
                                nc[0x18] |= 0x04u;
                                g_fnActorPublishNet(cact);
                                if (pubCnt == 0) { firstDo = doH; firstAh = ah; }
                                ++pubCnt;
                            }
                        }
                    }
                }
                node = *reinterpret_cast<uint8_t**>(node + 0x18);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    if (pubCnt > 0) {
        Logf("[PLAYSET-DO-PUB] Patch 23g Host published %u unpublished MissionGiver DOActors (first doH=0x%08X ah=0x%08X)",
             pubCnt, firstDo, firstAh);
    }
}

static void RefreshHostMissionBitsSnapshot(bool force) {
    if (!g_cfg.playsetMultiplayer || IsClientInPlayset()) return;
    if (!g_pLoadState || *g_pLoadState < 3) return;
    uint64_t now = GetTickCount64();
    if (!force && (now - g_lastHostMbitScanTick) < 2000) return;
    g_lastHostMbitScanTick = now;

    // Patch 23g (Camada 3): Publish any Host MissionGiver DOActors stuck at ncFl=0x01 (missing bit 0x04)
    SafePublishHostUnpublishedDOs();

    MissionBitEntry tmp[128]{};
    uint32_t scanned = 0, withDo = 0, withCbm = 0, matchedNoDo = 0;
    size_t n = SafeScanHostMissionBits(tmp, 128, &scanned, &withDo, &withCbm, &matchedNoDo);
    static std::atomic<int> s_mbitDiag{0};
    if (s_mbitDiag.fetch_add(1) < 8) {
        Logf("[PLAYSET-MBIT] Host scan: actors=%u withDo=%u withCbm=%u matchedDo=%u matchedNoDo=%u",
             scanned, withDo, withCbm, static_cast<unsigned>(n), matchedNoDo);
    }
    static bool s_hostDoDumped = false;
    if (!s_hostDoDumped && withDo >= 40) {
        s_hostDoDumped = true;
        SafeDumpCastDOs("PLAYSET-DO-HOST");
    }
    if (n == 0) return;

    bool changed = false;
    {
        std::lock_guard<std::mutex> lk(g_snapMutex);
        if (g_hostMissionBits.size() != n ||
            memcmp(g_hostMissionBits.data(), tmp, n * sizeof(MissionBitEntry)) != 0) {
            g_hostMissionBits.assign(tmp, tmp + n);
            changed = true;
        }
    }
    if (changed) {
        g_hostSnapDirty.store(true);
        Logf("[PLAYSET-MBIT] Host scanned %u MissionGivers with '!' CustomBitMask bits (queued TCP upload)",
             static_cast<unsigned>(n));
    }
}

static void DrainPendingClientMissionBits() {
    if (!g_cfg.playsetMultiplayer || !IsClientInPlayset()) return;
    if (g_clientPendingMissionBits.empty()) return;
    ScanClientCastForDoHandles(false);
    for (size_t i = 0; i < g_clientPendingMissionBits.size(); ) {
        const MissionBitEntry& e = g_clientPendingMissionBits[i];
        uint32_t cliAh = LookupClientAhByDoHandle(e.doHandle);
        if (cliAh != 0 && SafeApplyMissionBitsToActor(cliAh, e.mask11)) {
            static std::atomic<int> s_mbitLog{0};
            if (s_mbitLog.fetch_add(1) < 30) {
                Logf("[PLAYSET-MBIT] Patch 22e APPLIED MissionGiver '!' bits DO=0x%08X -> cliAh=0x%08X mask=0x%03X",
                     e.doHandle, cliAh, e.mask11);
            }
            g_clientPendingMissionBits.erase(g_clientPendingMissionBits.begin() + static_cast<ptrdiff_t>(i));
            continue;
        }
        ++i;
    }
    static uint64_t s_mbitUnresLogTick = 0;
    if (!g_clientPendingMissionBits.empty()) {
        uint64_t now = GetTickCount64();
        if (now - s_mbitUnresLogTick > 4000) {
            s_mbitUnresLogTick = now;
            Logf("[PLAYSET-MBIT] Client still waiting for %u MBIT DOs (first=0x%08X mask=0x%03X, doMap=%u)",
                 static_cast<unsigned>(g_clientPendingMissionBits.size()),
                 g_clientPendingMissionBits[0].doHandle,
                 g_clientPendingMissionBits[0].mask11,
                 static_cast<unsigned>(g_clientDoAhCount));
        }
    }
}

static bool SafeGetActorWorldPosRot(uint32_t actorHandle, float outPos[3], float outQuat[4]);

static size_t SafeScanHostLocalXfrms(HostActorXfrmEntry* outArr, size_t maxEntries) {
    if (!outArr || maxEntries == 0 || !g_ppCCast || !*g_ppCCast || !g_fnGetComponent || !g_pNetCompId) return 0;
    size_t count = 0;
    __try {
        auto* cast = reinterpret_cast<uint8_t*>(*g_ppCCast);
        static constexpr size_t kLO[5] = { 0xD8, 0x108, 0x128, 0x138, 0x148 };
        for (size_t lo : kLO) {
            uint8_t* node = *reinterpret_cast<uint8_t**>(cast + lo);
            for (int g = 0; node && g < 4096 && count < maxEntries; ++g) {
                uint8_t* cact = *reinterpret_cast<uint8_t**>(node + 4);
                if (cact) {
                    uint32_t ah = *reinterpret_cast<uint32_t*>(cact + 4);
                    uint32_t lyr = (ah >> 12) & 0xFFu;
                    if (ah != 0 && ah != 0xFFFFFFFFu && lyr >= 0x01u) {
                        auto* nc = reinterpret_cast<uint8_t*>(g_fnGetComponent(ah, *g_pNetCompId));
                        uint32_t doH = nc ? *reinterpret_cast<uint32_t*>(nc + 8) : 0u;
                        if (doH == 0) {
                            float pos[3]{};
                            float quat[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
                            if (SafeGetActorWorldPosRot(ah, pos, quat) && (pos[0] * pos[0] + pos[2] * pos[2]) > 4.0f) {
                                outArr[count].ah = ah;
                                memcpy(outArr[count].pos, pos, sizeof(pos));
                                memcpy(outArr[count].quat, quat, sizeof(quat));
                                ++count;
                            }
                        }
                    }
                }
                node = *reinterpret_cast<uint8_t**>(node + 0x18);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return count;
}

static void SafeReadActorFlagsAndTid(uint32_t ah, uint32_t* outFlC, uint16_t* outTid) {
    *outFlC = 0; *outTid = 0;
    void* act = SafeFindActorPtr(ah);
    if (!act) return;
    __try {
        *outFlC = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(act) + 0x0C);
        *outTid = (*reinterpret_cast<uint16_t*>(reinterpret_cast<uint8_t*>(act) + 6)) & 0x3FFu;
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

static void RefreshHostActorXfrmsSnapshot() {
    if (!g_cfg.playsetMultiplayer || IsClientInPlayset()) return;
    std::vector<HostActorXfrmEntry> xfrms(2048);
    size_t n = SafeScanHostLocalXfrms(xfrms.data(), xfrms.size());
    if (n > 0) {
        xfrms.resize(n);
        static std::atomic<int> s_xfrmHostLog{0};
        int logIdx = s_xfrmHostLog.fetch_add(1);
        if (logIdx < 6) {
            Logf("[PLAYSET-XFRM] Patch 24e Host captured %u local actor transforms (layers>=0x01)", static_cast<unsigned>(n));
            if (logIdx == 0) {
                for (size_t i = 0; i < n && i < 5; ++i) {
                    const auto& e = xfrms[i];
                    Logf("[PLAYSET-XFRM]   sample[%u] ah=0x%08X pos=(%.1f,%.1f,%.1f) q=(%.3f,%.3f,%.3f,%.3f)",
                         static_cast<unsigned>(i), e.ah, e.pos[0], e.pos[1], e.pos[2],
                         e.quat[0], e.quat[1], e.quat[2], e.quat[3]);
                }
                // Patch 24g: Log Host state of ForcePort (lyr=0x46) & JumpPad-area (lyr=0x23) actors
                int fpLogged = 0;
                for (size_t i = 0; i < n && fpLogged < 8; ++i) {
                    uint32_t lyr = (xfrms[i].ah >> 12) & 0xFFu;
                    if (lyr == 0x23u || lyr == 0x46u) {
                        uint32_t aFlC = 0; uint16_t tid = 0;
                        SafeReadActorFlagsAndTid(xfrms[i].ah, &aFlC, &tid);
                        Logf("[PLAYSET-XFRM-HOST] ah=0x%08X lyr=0x%02X tid=%u aFlC=0x%08X pos=(%.1f,%.1f,%.1f)",
                             xfrms[i].ah, lyr, tid, aFlC, xfrms[i].pos[0], xfrms[i].pos[1], xfrms[i].pos[2]);
                        ++fpLogged;
                    }
                }
            }
        }
        std::lock_guard<std::mutex> lk(g_snapMutex);
        g_hostActorXfrms = std::move(xfrms);
    }
}

static void DrainPendingClientXfrms() {
    if (!g_cfg.playsetMultiplayer || !IsClientInPlayset() || g_clientPendingXfrms.empty()) return;
    if (!g_pLoadState || *g_pLoadState < 3 || g_clientXfrmApplyPasses >= 12) return;
    if (!g_pDynActorTypeId || !g_fnDynActorSetPosRot || !g_fnBaseActorSetPosRot) return;
    uint64_t now = GetTickCount64();
    if (g_clientXfrmLastApplyTick != 0 && (now - g_clientXfrmLastApplyTick) < 1000) return;
    g_clientXfrmLastApplyTick = now;
    ++g_clientXfrmApplyPasses;

    uint32_t moved = 0, alreadyOk = 0, missing = 0;
    for (auto& e : g_clientPendingXfrms) {
        if (e.ah == 0) continue;
        void* actor = SafeFindActorPtr(e.ah);
        if (!actor) {
            ++missing;
            continue;
        }
        if (g_fnGetComponent && g_pNetCompId) {
            uint32_t doH = 0;
            __try {
                auto* nc = reinterpret_cast<uint8_t*>(g_fnGetComponent(e.ah, *g_pNetCompId));
                if (nc) doH = *reinterpret_cast<uint32_t*>(nc + 8);
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
            if (doH != 0) {
                e.ah = 0;
                continue;
            }
        }
        float curPos[3]{};
        if (!SafeGetActorWorldPos(e.ah, curPos)) {
            ++missing;
            continue;
        }
        if ((curPos[0] * curPos[0] + curPos[2] * curPos[2]) < 4.0f) {
            __try {
                auto* a = reinterpret_cast<uint8_t*>(actor);
                uint16_t tid = (*reinterpret_cast<uint16_t*>(a + 6)) & 0x3FFu;
                bool isDyn = (tid == *g_pDynActorTypeId);
                if (isDyn) {
                    g_fnDynActorSetPosRot(actor, e.pos, e.quat, 0);
                    if (g_fnDynActorFlush) g_fnDynActorFlush(actor);
                } else {
                    g_fnBaseActorSetPosRot(actor, e.pos, e.quat, 0);
                    if (g_fnBaseActorFlush) g_fnBaseActorFlush(actor, 1);
                }
                if (g_fnGetCActorFromHandle) {
                    void* cact = g_fnGetCActorFromHandle(e.ah);
                    if (cact) {
                        auto* ca = reinterpret_cast<uint8_t*>(cact);
                        *reinterpret_cast<uint32_t*>(ca + 0x100) |= 0x100u;
                        ca[0x10E] = 0;
                    }
                }
                ++moved;
                if (moved <= 12) {
                    Logf("[PLAYSET-XFRM] Patch 24e moved ah=0x%08X dyn=%d (%.1f,%.1f,%.1f)->(%.1f,%.1f,%.1f) q=(%.2f,%.2f,%.2f,%.2f)",
                         e.ah, isDyn ? 1 : 0, curPos[0], curPos[1], curPos[2],
                         e.pos[0], e.pos[1], e.pos[2], e.quat[0], e.quat[1], e.quat[2], e.quat[3]);
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
        } else {
            ++alreadyOk;
        }
        e.ah = 0;
    }
    if (moved > 0 || g_clientXfrmApplyPasses == 1 || g_clientXfrmApplyPasses == 5) {
        Logf("[PLAYSET-XFRM] Patch 24g pass #%d: moved=%u alreadyOk=%u pendingMissing=%u",
             g_clientXfrmApplyPasses, moved, alreadyOk, missing);
        if (g_clientXfrmApplyPasses == 5) {
            int mLogged = 0;
            for (const auto& e : g_clientPendingXfrms) {
                if (e.ah == 0) continue;
                if (++mLogged <= 32) {
                    Logf("[PLAYSET-XFRM-MISS] #%d ah=0x%08X lyr=0x%02X hostPos=(%.1f,%.1f,%.1f)",
                         mLogged, e.ah, (e.ah >> 12) & 0xFFu, e.pos[0], e.pos[1], e.pos[2]);
                }
            }
            // Patch 24g: Log Client state of ForcePort (lyr=0x46) & JumpPad-area (lyr=0x23) actors
            if (g_ppCCast && *g_ppCCast) {
                struct PropSt { uint32_t ah; uint16_t tid; uint32_t aFlC; float pos[3]; };
                PropSt props[12]{};
                int pCnt = 0;
                __try {
                    auto* cast = reinterpret_cast<uint8_t*>(*g_ppCCast);
                    static constexpr size_t kLO[5] = { 0xD8, 0x108, 0x128, 0x138, 0x148 };
                    for (size_t lo : kLO) {
                        uint8_t* node = *reinterpret_cast<uint8_t**>(cast + lo);
                        for (int g = 0; node && g < 4096 && pCnt < 12; ++g) {
                            uint8_t* cact = *reinterpret_cast<uint8_t**>(node + 4);
                            if (cact) {
                                uint32_t ah = *reinterpret_cast<uint32_t*>(cact + 4);
                                uint32_t lyr = (ah >> 12) & 0xFFu;
                                if (lyr == 0x23u || lyr == 0x46u) {
                                    void* act = SafeFindActorPtr(ah);
                                    float pos[3]{};
                                    SafeGetActorWorldPos(ah, pos);
                                    uint32_t aFlC = act ? *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(act) + 0x0C) : 0u;
                                    uint16_t tid  = act ? ((*reinterpret_cast<uint16_t*>(reinterpret_cast<uint8_t*>(act) + 6)) & 0x3FFu) : 0u;
                                    props[pCnt++] = PropSt{ ah, tid, aFlC, { pos[0], pos[1], pos[2] } };
                                }
                            }
                            node = *reinterpret_cast<uint8_t**>(node + 0x18);
                        }
                    }
                } __except (EXCEPTION_EXECUTE_HANDLER) {}
                for (int i = 0; i < pCnt; ++i) {
                    Logf("[PLAYSET-XFRM-CLI] ah=0x%08X lyr=0x%02X tid=%u aFlC=0x%08X pos=(%.1f,%.1f,%.1f)",
                         props[i].ah, (props[i].ah >> 12) & 0xFFu, props[i].tid, props[i].aFlC,
                         props[i].pos[0], props[i].pos[1], props[i].pos[2]);
                }
            }
        }
    }
    if (missing == 0) {
        g_clientPendingXfrms.clear();
    }
}

static void TriggerHostMissionSyncForZones();

static void CaptureHostSyncChunk(uint32_t tag, void* netData) {
    const void* buf = nullptr;
    uint32_t sz = 0;
    if (!SafeReadNetMsgBuf(netData, &buf, &sz)) return;
    std::vector<uint8_t> copy(sz);
    if (!SafeCopyRawBytes(copy.data(), buf, sz)) return;
    size_t totalChunks = 0;
    {
        std::lock_guard<std::mutex> lk(g_snapMutex);
        auto appendDedup = [&](std::vector<std::vector<uint8_t>>& vec) {
            if (vec.size() >= 32) vec.erase(vec.begin());
            for (const auto& existing : vec) {
                if (existing == copy) return;
            }
            vec.push_back(std::move(copy));
        };
        if (tag == kSnapTagLock) { appendDedup(g_hostSnapLocks); totalChunks = g_hostSnapLocks.size(); }
        else if (tag == kSnapTagStat) { appendDedup(g_hostSnapStats); totalChunks = g_hostSnapStats.size(); }
        else if (tag == kSnapTagMiss) { appendDedup(g_hostSnapMiss); totalChunks = g_hostSnapMiss.size(); }
    }
    RefreshHostActorXfrmsSnapshot();
    g_hostSnapDirty.store(true);
    Logf("[PLAYSET-SNAPSHOT] Host captured chunk tag=0x%08X (%u bytes, chunks=%u)",
         tag, sz, static_cast<unsigned>(totalChunks));
    RefreshHostMissionBitsSnapshot(true);
    if (tag == kSnapTagLock || tag == kSnapTagStat) {
        TriggerHostMissionSyncForZones();
    }
}

static bool SafeCallSendHostMissionSync(void* missionMgr, uint32_t zoneId) {
    if (!missionMgr || !g_fnSendHostMissionSyncLateJoin || zoneId == 0) return false;
    __try {
        // Patch 23a: Mode 1 = serialize live in-memory MissionManager state for zoneId and send HostMissionSync
        g_fnSendHostMissionSyncLateJoin(missionMgr, zoneId, 1u, 0u, 0u, 0u, 0u);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static void TriggerHostMissionSyncForZones() {
    if (!g_cfg.playsetMultiplayer || IsClientInPlayset()) return;
    if (!g_ppMissionManager || !*g_ppMissionManager || !g_fnSendHostMissionSyncLateJoin) return;
    uint64_t now = GetTickCount64();
    if (now - g_lastHostMissTriggerTick < 3000) return;
    g_lastHostMissTriggerTick = now;

    std::vector<uint32_t> zones;
    {
        std::lock_guard<std::mutex> lk(g_snapMutex);
        zones = g_hostMissionZoneIds;
    }
    if (zones.empty()) return;
    uint32_t okCnt = 0;
    for (uint32_t zid : zones) {
        if (SafeCallSendHostMissionSync(*g_ppMissionManager, zid)) ++okCnt;
    }
    Logf("[PLAYSET-MISS] Patch 23a Host triggered SendHostMissionSyncToLateJoiner for %u/%u zones (first=0x%04X)",
         okCnt, static_cast<unsigned>(zones.size()), zones[0]);
}

static bool SafeApplyMgvrEntry(void* missionMgr, uint32_t missionId, const char* tagStr, uint8_t isRemove) {
    if (!missionMgr || !g_fnSyncMissionGiverRemote || !tagStr || !tagStr[0]) return false;
    __try {
        g_fnSyncMissionGiverRemote(missionMgr, missionId, tagStr, isRemove);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void __fastcall Hook_MissionBroadcastMsg(void* self, void* /*edx*/, uint32_t msgId, const void* buf, uint32_t size, uint32_t prio, uint32_t dest, uint32_t flags) {
    if (g_cfg.playsetMultiplayer && !IsClientInPlayset() && buf && size > 0 && size <= 1024) {
        if (dest != 0 && dest < 0x10000u) {
            std::lock_guard<std::mutex> lk(g_snapMutex);
            bool foundZ = false;
            for (uint32_t z : g_hostMissionZoneIds) {
                if (z == dest) { foundZ = true; break; }
            }
            if (!foundZ && g_hostMissionZoneIds.size() < 32) {
                g_hostMissionZoneIds.push_back(dest);
            }
        }
        static std::atomic<int> s_mmBcastLog{0};
        if (s_mmBcastLog.fetch_add(1) < 30) {
            Logf("[PLAYSET-MM-BCAST] Host BroadcastMsg msgId=0x%02X size=%u prio=%u dest=0x%X",
                 msgId, size, prio, dest);
        }
        if (msgId == 0x0Cu && size >= 10) {
            std::vector<uint8_t> copy(size);
            if (SafeCopyRawBytes(copy.data(), buf, size)) {
                copy.back() = 0; // ensure null-terminated tagStr
                uint32_t zoneId = 0, missionId = 0;
                memcpy(&zoneId, copy.data(), 4);
                memcpy(&missionId, copy.data() + 4, 4);
                uint8_t act = copy[8];
                const char* tagStr = reinterpret_cast<const char*>(copy.data() + 9);
                bool added = false;
                size_t total = 0;
                {
                    std::lock_guard<std::mutex> lk(g_snapMutex);
                    bool dup = false;
                    for (const auto& ex : g_hostSnapMgvr) {
                        if (ex == copy) { dup = true; break; }
                    }
                    if (!dup && g_hostSnapMgvr.size() < 64) {
                        g_hostSnapMgvr.push_back(copy);
                        added = true;
                    }
                    total = g_hostSnapMgvr.size();
                }
                if (added) {
                    g_hostSnapDirty.store(true);
                    Logf("[PLAYSET-MGVR] Host captured SyncMissionGiverRemote: zone=0x%04X mission=0x%08X act=%u tag=\"%s\" (total=%u)",
                         zoneId, missionId, act, tagStr, static_cast<unsigned>(total));
                }
            }
        }
    }
    if (g_origMissionBroadcastMsg) {
        g_origMissionBroadcastMsg(self, msgId, buf, size, prio, dest, flags);
    }
}

static void DrainPendingClientMgvr() {
    if (!g_cfg.playsetMultiplayer || !IsClientInPlayset()) return;
    if (g_clientPendingMgvr.empty() || g_clientMgvrApplyPasses >= 3) return;
    if (!g_pLoadState || *g_pLoadState < 3) return;
    if (!g_ppMissionManager || !*g_ppMissionManager || !g_fnSyncMissionGiverRemote) return;
    uint64_t now = GetTickCount64();
    if (now < g_clientMgvrNextApplyTick) return;
    g_clientMgvrNextApplyTick = now + 2500;
    ++g_clientMgvrApplyPasses;

    uint32_t okCnt = 0;
    const char* firstTag = "?";
    for (const auto& entry : g_clientPendingMgvr) {
        if (entry.size() < 10) continue;
        uint32_t missionId = 0;
        memcpy(&missionId, entry.data() + 4, 4);
        uint8_t act = entry[8];
        const char* tagStr = reinterpret_cast<const char*>(entry.data() + 9);
        if (okCnt == 0 && tagStr[0]) firstTag = tagStr;
        if (SafeApplyMgvrEntry(*g_ppMissionManager, missionId, tagStr, act)) {
            ++okCnt;
        }
    }
    Logf("[PLAYSET-MGVR] Patch 22i Client replayed %u/%u SyncMissionGiverRemote entries (pass %d/3, first=\"%s\")",
         okCnt, static_cast<unsigned>(g_clientPendingMgvr.size()), g_clientMgvrApplyPasses, firstTag);
}

static std::vector<uint8_t> BuildHostSnapshotBlobLocked() {
    uint32_t cnt = static_cast<uint32_t>(
        g_hostSnapLocks.size() + g_hostSnapStats.size() + g_hostSnapMiss.size() +
        g_hostSnapMgvr.size() + (g_hostMissionBits.empty() ? 0u : 1u) +
        (g_hostActorXfrms.empty() ? 0u : 1u));
    if (cnt == 0) return {};

    std::vector<uint8_t> out;
    out.reserve(12 + cnt * 128 + g_hostActorXfrms.size() * sizeof(HostActorXfrmEntry));
    auto pushU32 = [&](uint32_t v) {
        const uint8_t* p = reinterpret_cast<const uint8_t*>(&v);
        out.insert(out.end(), p, p + 4);
    };
    auto pushChunks = [&](uint32_t tag, const std::vector<std::vector<uint8_t>>& chunks) {
        for (const auto& v : chunks) {
            if (v.empty()) continue;
            pushU32(tag);
            pushU32(static_cast<uint32_t>(v.size()));
            out.insert(out.end(), v.begin(), v.end());
        }
    };
    pushU32(kSnapMagic);
    pushU32(1u);
    pushU32(cnt);
    pushChunks(kSnapTagLock, g_hostSnapLocks);
    pushChunks(kSnapTagStat, g_hostSnapStats);
    pushChunks(kSnapTagMiss, g_hostSnapMiss);
    pushChunks(kSnapTagMgvr, g_hostSnapMgvr);
    if (!g_hostMissionBits.empty()) {
        uint32_t msz = static_cast<uint32_t>(g_hostMissionBits.size() * sizeof(MissionBitEntry));
        pushU32(kSnapTagMbit);
        pushU32(msz);
        const uint8_t* mp = reinterpret_cast<const uint8_t*>(g_hostMissionBits.data());
        out.insert(out.end(), mp, mp + msz);
    }
    if (!g_hostActorXfrms.empty()) {
        uint32_t xsz = static_cast<uint32_t>(g_hostActorXfrms.size() * sizeof(HostActorXfrmEntry));
        pushU32(kSnapTagXfrm);
        pushU32(xsz);
        const uint8_t* xp = reinterpret_cast<const uint8_t*>(g_hostActorXfrms.data());
        out.insert(out.end(), xp, xp + xsz);
    }
    return out;
}

static void ApplyPendingClientSnapshotIfReady() {
    if (!g_cfg.playsetMultiplayer || !IsClientInPlayset()) return;
    std::vector<uint8_t> blob;
    uint64_t gen = 0;
    {
        std::lock_guard<std::mutex> lk(g_snapMutex);
        if (g_clientSnapPending.empty() || g_clientSnapPendingGen <= g_clientSnapAppliedGen.load()) return;
        if (!g_ppLockManager || !*g_ppLockManager || !g_ppStatsManager || !*g_ppStatsManager) return;
        blob = std::move(g_clientSnapPending);
        gen = g_clientSnapPendingGen;
    }
    if (blob.size() < 12) return;
    uint32_t magic = 0, ver = 0, cnt = 0;
    memcpy(&magic, blob.data(), 4);
    memcpy(&ver, blob.data() + 4, 4);
    memcpy(&cnt, blob.data() + 8, 4);
    if (magic != kSnapMagic || ver != 1u || cnt > 128u) return;

    size_t pos = 12;
    uint32_t lockBytes = 0, statBytes = 0, missBytes = 0, mbitCount = 0, mgvrCount = 0, xfrmCount = 0;
    std::vector<std::vector<uint8_t>> newMgvr;
    for (uint32_t i = 0; i < cnt && pos + 8 <= blob.size(); ++i) {
        uint32_t tag = 0, len = 0;
        memcpy(&tag, blob.data() + pos, 4);
        memcpy(&len, blob.data() + pos + 4, 4);
        pos += 8;
        if (pos + len > blob.size()) break;
        const uint8_t* payload = blob.data() + pos;
        pos += len;
        if (tag == kSnapTagMbit) {
            size_t nEnt = len / sizeof(MissionBitEntry);
            if (nEnt > 0 && nEnt <= 128) {
                const auto* ents = reinterpret_cast<const MissionBitEntry*>(payload);
                g_clientPendingMissionBits.assign(ents, ents + nEnt);
                mbitCount = static_cast<uint32_t>(nEnt);
            }
        } else if (tag == kSnapTagXfrm) {
            size_t nEnt = len / sizeof(HostActorXfrmEntry);
            if (nEnt > 0 && nEnt <= 1024) {
                const auto* ents = reinterpret_cast<const HostActorXfrmEntry*>(payload);
                g_clientPendingXfrms.assign(ents, ents + nEnt);
                g_clientXfrmApplyPasses = 0;
                g_clientXfrmLastApplyTick = 0;
                xfrmCount = static_cast<uint32_t>(nEnt);
            }
        } else if (tag == kSnapTagMgvr) {
            if (len >= 10 && len <= 1024) {
                std::vector<uint8_t> v(payload, payload + len);
                v.back() = 0;
                newMgvr.push_back(std::move(v));
                ++mgvrCount;
            }
        } else if (!SafeApplySnapChunk(tag, payload, len, &lockBytes, &statBytes, &missBytes)) {
            Logf("[PLAYSET-SNAPSHOT] Exception while applying chunk tag=0x%08X len=%u", tag, len);
        }
    }
    if (!newMgvr.empty()) {
        g_clientPendingMgvr = std::move(newMgvr);
        g_clientMgvrApplyPasses = 0;
        g_clientMgvrNextApplyTick = 0;
    }
    g_clientSnapAppliedGen.store(gen);
    Logf("[PLAYSET-SNAPSHOT] Patch 24d APPLIED TCP snapshot gen=%llu (chunks=%u LOCK=%u STAT=%u MISS=%u MBIT=%u MGVR=%u XFRM=%u)",
         static_cast<unsigned long long>(gen), cnt, lockBytes, statBytes, missBytes, mbitCount, mgvrCount, xfrmCount);
}

static void DrainPendingClientActorTags() {
    RefreshHostMissionBitsSnapshot(false);
    ApplyPendingClientSnapshotIfReady();
    DrainPendingClientMissionBits();
    DrainPendingClientMgvr();
    DrainPendingClientXfrms();
    static uint64_t s_cliCastDiagTick = 0;
    static int s_cliCastDiagCnt = 0;
    if (IsClientInPlayset() && g_pLoadState && *g_pLoadState >= 3 && s_cliCastDiagCnt < 4 &&
        g_ppCCast && *g_ppCCast && g_fnGetComponent && g_pNetCompId) {
        uint64_t nowC = GetTickCount64();
        if (nowC - s_cliCastDiagTick > 5000) {
            s_cliCastDiagTick = nowC;
            ++s_cliCastDiagCnt;
            uint32_t totAct = 0, totDo = 0;
            __try {
                auto* cast = reinterpret_cast<uint8_t*>(*g_ppCCast);
                static constexpr size_t kLO[5] = { 0xD8, 0x108, 0x128, 0x138, 0x148 };
                for (size_t lo : kLO) {
                    uint8_t* node = *reinterpret_cast<uint8_t**>(cast + lo);
                    for (int g = 0; node && g < 4096; ++g) {
                        uint8_t* cact = *reinterpret_cast<uint8_t**>(node + 4);
                        if (cact) {
                            uint32_t ah = *reinterpret_cast<uint32_t*>(cact + 4);
                            if (ah != 0 && ah != 0xFFFFFFFFu) {
                                ++totAct;
                                auto* nc = reinterpret_cast<uint8_t*>(g_fnGetComponent(ah, *g_pNetCompId));
                                if (nc && *reinterpret_cast<uint32_t*>(nc + 8) != 0) ++totDo;
                            }
                        }
                        node = *reinterpret_cast<uint8_t**>(node + 0x18);
                    }
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
            Logf("[PLAYSET-CAST-CLI] #%d Client CCast: actors=%u withDo=%u doMap=%u",
                 s_cliCastDiagCnt, totAct, totDo, static_cast<unsigned>(g_clientDoAhCount));
            if (s_cliCastDiagCnt == 3) {
                SafeDumpCastDOs("PLAYSET-DO-CLI");
            }
        }
    }
    if (g_pendingClientActorTags.empty()) return;
    if (!IsClientInPlayset() || !g_ppTagManager || !*g_ppTagManager) {
        if (!g_pLoadState || *g_pLoadState == 0) g_pendingClientActorTags.clear();
        return;
    }
    ScanClientCastForDoHandles(false);
    void* tagMgr = *g_ppTagManager;
    uint64_t now = GetTickCount64();
    for (size_t i = 0; i < g_pendingClientActorTags.size(); ) {
        PendingClientActorTag& it = g_pendingClientActorTags[i];
        uint32_t targetAh = it.doHandle ? LookupClientAhByDoHandle(it.doHandle) : it.ah;
        if (targetAh != 0 && TryApplyClientActorTagNow(tagMgr, targetAh, it.tag.c_str())) {
            if (it.doHandle != 0) {
                static std::atomic<int> s_netTagLog{0};
                if (s_netTagLog.fetch_add(1) < 50) {
                    Logf("[PLAYSET-P3-TAG] Patch 20a APPLIED networked DO=0x%08X -> cliAh=0x%08X tag=\"%s\"",
                         it.doHandle, targetAh, it.tag.c_str());
                }
            }
            g_pendingClientActorTags.erase(g_pendingClientActorTags.begin() + static_cast<ptrdiff_t>(i));
            continue;
        }
        if ((now - it.queuedTick) >= 45000) {
            g_pendingClientActorTags.erase(g_pendingClientActorTags.begin() + static_cast<ptrdiff_t>(i));
            continue;
        }
        ++i;
    }
}

static void* SafeCreateMappedTagNode(void* tagMgr, const char* mappedStr) {
    if (!tagMgr || !mappedStr || !mappedStr[0]) return nullptr;
    if (!g_ppInternPool || !*g_ppInternPool || !g_pTagPoolName ||
        !g_fnGetTagPoolId || !g_fnTagMgrGetOrCreateNode || !g_fnCStringCtor || !g_fnCStringDtor) {
        return nullptr;
    }
    void* outNode = nullptr;
    __try {
        uint32_t cstrVal = 0;
        g_fnCStringCtor(&cstrVal, mappedStr);
        if (cstrVal != 0) {
            // Patch 20a: Pool ID 0 is valid ("ActorTag" is pool 0 on Host!) — check != 0xFFFFFFFFu
            // and pass exact 2-arg GetTagPoolId + 3-arg GetOrCreateNode!
            uint32_t poolId = g_fnGetTagPoolId(*g_ppInternPool, g_pTagPoolName, 1u);
            if (poolId != 0xFFFFFFFFu) {
                outNode = g_fnTagMgrGetOrCreateNode(
                    tagMgr, poolId, reinterpret_cast<const char*>(static_cast<uintptr_t>(cstrVal)), 1u);
            }
            g_fnCStringDtor(&cstrVal);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        outNode = nullptr;
    }
    return outNode;
}

uint8_t __fastcall Hook_TagMgrSendNetTag(void* self, void* /*edx*/, uint32_t ah, void* tagNode, uint8_t isRemove, uint32_t netScope) {
    // Patch 19c + 19i-1 + 20a: Encode Net-Z DOHandle ("@DO:<doHandle>|<tag>") for networked actors
    // (Mission Givers 0x70064000..06, 0xF0038000..02, EMP_MG_21B 0x44041000..02, etc.) on BOTH
    // live MissionTagSync (StationCount>1) AND pre-join HostLateJoinTag recording (StationCount<=1)!
    void* nodeToUse = tagNode;
    uint32_t doHandle = 0;
    const char* origName = nullptr;
    bool skipRecord = false;
    if (g_cfg.playsetMultiplayer && self && ah != 0 && tagNode && !IsOnlinePlaysetClient()) {
        __try {
            const char* tname = *reinterpret_cast<const char**>(reinterpret_cast<uint8_t*>(tagNode) + 8);
            if (!IsPrintableAsciiStr(tname, 120) || tname[0] == '<') {
                skipRecord = true;
            } else {
                origName = tname;
                if (g_fnGetComponent && g_pNetCompId) {
                    auto* nc = reinterpret_cast<uint8_t*>(g_fnGetComponent(ah, *g_pNetCompId));
                    if (nc) doHandle = *reinterpret_cast<uint32_t*>(nc + 8);
                }
                if (doHandle != 0 && strncmp(tname, "@DO:", 4) != 0) {
                    char mappedBuf[160]{};
                    _snprintf_s(mappedBuf, sizeof(mappedBuf), _TRUNCATE, "@DO:%08X|%s", doHandle, tname);
                    void* mappedNode = SafeCreateMappedTagNode(self, mappedBuf);
                    if (mappedNode) nodeToUse = mappedNode;
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }

    uint8_t ret = g_origTagMgrSendNetTag ? g_origTagMgrSendNetTag(self, ah, nodeToUse, isRemove, netScope) : 0;

    if (ret == 0 && !skipRecord && origName && g_cfg.playsetMultiplayer && self && ah != 0 && !IsOnlinePlaysetClient()) {
        __try {
            if (isRemove == 0 && g_fnTagMgrRecordLateJoin) {
                if (g_fnTagMgrRecordLateJoin(self, ah, nodeToUse)) {
                    static std::atomic<int> s_recLog{0};
                    if (s_recLog.fetch_add(1) < 60) {
                        Logf("[PLAYSET-P3-TAG] Host recorded LateJoinTag ah=0x%08X do=0x%08X mapped=%d tag=\"%s\"",
                             ah, doHandle, (nodeToUse != tagNode) ? 1 : 0, origName);
                    }
                }
            } else if (isRemove == 1 && g_fnTagMgrRemoveLateJoin) {
                g_fnTagMgrRemoveLateJoin(self, ah, nodeToUse);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    } else if (ret != 0 && nodeToUse != tagNode && origName) {
        static std::atomic<int> s_liveLog{0};
        if (s_liveLog.fetch_add(1) < 30) {
            Logf("[PLAYSET-P3-TAG] Host sent live mapped MissionTagSync ah=0x%08X do=0x%08X rm=%u tag=\"%s\"",
                 ah, doHandle, isRemove, origName);
        }
    }
    return ret;
}

static bool EnqueuePendingClientActorTag(uint32_t ah, uint32_t doHandle, const char* s, uint64_t now) {
    for (const auto& ex : g_pendingClientActorTags) {
        if (ex.ah == ah && ex.doHandle == doHandle && ex.tag == s) return false;
    }
    g_pendingClientActorTags.push_back(PendingClientActorTag{ ah, doHandle, std::string(s), now });
    return true;
}

static bool ParseDoPrefixedTag(const char* s, uint32_t& outDoHandle, const char*& outRealTag) {
    if (!s || strncmp(s, "@DO:", 4) != 0) return false;
    const char* bar = strchr(s + 4, '|');
    if (!bar || bar == s + 4 || !bar[1]) return false;
    uint32_t h = 0;
    for (const char* p = s + 4; p < bar; ++p) {
        char c = *p;
        uint32_t v = 0;
        if (c >= '0' && c <= '9') v = static_cast<uint32_t>(c - '0');
        else if (c >= 'A' && c <= 'F') v = static_cast<uint32_t>(c - 'A' + 10);
        else if (c >= 'a' && c <= 'f') v = static_cast<uint32_t>(c - 'a' + 10);
        else return false;
        h = (h << 4) | v;
    }
    if (h == 0) return false;
    outDoHandle = h;
    outRealTag = bar + 1;
    return true;
}

void __fastcall Hook_TagSyncRecv(void* self, void* /*edx*/, void* msgData, void* a2, void* a3) {
    if (g_cfg.playsetMultiplayer && IsClientInPlayset() && msgData && g_fnGetMsgBuf && g_ppTagManager && *g_ppTagManager) {
        bool handled = false;
        __try {
            uint8_t* pkt = g_fnGetMsgBuf(msgData);
            if (pkt) {
                uint8_t isRemove = pkt[0];
                const char* tagStr = reinterpret_cast<const char*>(pkt + 9);
                uint32_t doH = 0;
                const char* realTag = nullptr;
                if (IsPrintableAsciiStr(tagStr, 160) && ParseDoPrefixedTag(tagStr, doH, realTag)) {
                    uint32_t cliAh = LookupClientAhByDoHandle(doH);
                    if (cliAh == 0) {
                        ScanClientCastForDoHandles(true);
                        cliAh = LookupClientAhByDoHandle(doH);
                    }
                    if (isRemove == 0) {
                        if (cliAh != 0 && TryApplyClientActorTagNow(*g_ppTagManager, cliAh, realTag)) {
                            static std::atomic<int> s_liveNetLog{0};
                            if (s_liveNetLog.fetch_add(1) < 30) {
                                Logf("[PLAYSET-P3-TAG] Patch 20a LIVE MissionTagSync DO=0x%08X -> cliAh=0x%08X tag=\"%s\"",
                                     doH, cliAh, realTag);
                            }
                        } else {
                            EnqueuePendingClientActorTag(0, doH, realTag, GetTickCount64());
                        }
                    } else if (isRemove == 1 && cliAh != 0) {
                        TryRemoveClientActorTagNow(*g_ppTagManager, cliAh, realTag);
                    }
                    handled = true;
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
        if (handled) return;
    }
    if (g_origTagSyncRecv) {
        g_origTagSyncRecv(self, msgData, a2, a3);
    }
}

void __fastcall Hook_TagMgrDeserializeLateJoin(void* self, void* /*edx*/, void* buf) {
    if (g_origTagMgrDeserializeLateJoin) {
        g_origTagMgrDeserializeLateJoin(self, buf);
    }
    if (!g_cfg.playsetMultiplayer || !self || !IsClientInPlayset()) return;
    ScanClientCastForDoHandles(true);
    __try {
        auto* tm = reinterpret_cast<uint8_t*>(self);
        uint32_t cntH = *reinterpret_cast<uint32_t*>(tm + 0xCC);
        uint32_t cntS = *reinterpret_cast<uint32_t*>(tm + 0xDC);
        uint32_t* handles = *reinterpret_cast<uint32_t**>(tm + 0xC8);
        const char** strs = *reinterpret_cast<const char***>(tm + 0xD8);
        uint32_t n = (cntH < cntS) ? cntH : cntS;
        if (!handles || !strs || n > 2048) return;
        uint32_t appliedNow = 0, appliedNet = 0, queuedLater = 0;
        uint64_t now = GetTickCount64();
        for (uint32_t k = 0; k < n; ++k) {
            uint32_t ah = handles[k];
            const char* s = strs[k];
            if (ah == 0 || !IsPrintableAsciiStr(s, 160) || s[0] == '<') continue;
            uint32_t doH = 0;
            const char* realTag = s;
            if (ParseDoPrefixedTag(s, doH, realTag)) {
                uint32_t cliAh = LookupClientAhByDoHandle(doH);
                if (cliAh != 0 && TryApplyClientActorTagNow(self, cliAh, realTag)) {
                    ++appliedNow;
                    ++appliedNet;
                    static std::atomic<int> s_netImmLog{0};
                    if (s_netImmLog.fetch_add(1) < 50) {
                        Logf("[PLAYSET-P3-TAG] Patch 20a APPLIED networked DO=0x%08X -> cliAh=0x%08X tag=\"%s\"",
                             doH, cliAh, realTag);
                    }
                } else if (EnqueuePendingClientActorTag(0, doH, realTag, now)) {
                    ++queuedLater;
                }
            } else {
                if (TryApplyClientActorTagNow(self, ah, s)) {
                    ++appliedNow;
                } else if (EnqueuePendingClientActorTag(ah, 0, s, now)) {
                    ++queuedLater;
                }
            }
        }
        Logf("[PLAYSET-P3-TAG] Patch 20a HostLateJoinTag unpacked %u tags (appliedNow=%u, netMapped=%u, queuedForReplication=%u, doMap=%u)",
             n, appliedNow, appliedNet, queuedLater, static_cast<unsigned>(g_clientDoAhCount));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Logf("[PLAYSET-P3-TAG] Patch 20a Exception in Hook_TagMgrDeserializeLateJoin");
    }
}

void __cdecl Hook_SxSetMovSync(void* sxVM) {
    if (g_origSxSetMovSync) {
        g_origSxSetMovSync(sxVM);
    }
    // Hook_DODispatchUpd immediately restores MovSyncComp[+0x24] |= 1 and MovUpdCfg2[+0x38] = 1
    // on all networked non-player NPCs while leaving the .sx VM stack 100% balanced!
}

void __fastcall Hook_BigButtonSer(void* bbSerObj, void* /*edx*/, void* userArg, void* stream) {
    uint32_t ah = 0, mode = 0, stBefore = 999, stAfter = 999;
    void* bbComp = nullptr;
    __try {
        if (bbSerObj) ah = *reinterpret_cast<uint32_t*>(bbSerObj);
        if (stream) mode = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(stream) + 8);
        if (ah && g_fnGetComponent && g_pBigButtonCompId) {
            bbComp = g_fnGetComponent(ah, *g_pBigButtonCompId);
            if (bbComp) stBefore = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(bbComp) + 0x1C);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    // Patch 18b: Reverted Patch 17a's backwards 2->3 forced Activate() (state1C=0 is DOWN, 2/3 is UP!).
    // Vanilla BigButton::Serialize already transitions 2->0 (DOWN) once gid=0x00200001 deserializes cleanly.
    if (g_origBigButtonSer) g_origBigButtonSer(bbSerObj, userArg, stream);
    __try {
        if (bbComp) stAfter = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(bbComp) + 0x1C);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}

    if (g_cfg.playsetMultiplayer) {
        static std::atomic<int> s_bbSerLog{0};
        if (s_bbSerLog.fetch_add(1) < 50) {
            Logf("[PLAYSET-P3-BBSER] cli=%d ah=0x%08X mode=%u(1=read,2=write) state1C=%u->%u",
                 IsClientInPlayset() ? 1 : 0, ah, mode, stBefore, stAfter);
        }
    }
}

// Patch 15f + 18d: Drive smooth walk/idle AnimTree transitions on Client Blockhead townspeople
// using interpolated live world position (never smc+0x28 world-pos or jerky 4Hz target),
// zero DynamicActor actual velocity on stop, AND clear the SMC hard-teleport flag ([*(smc+0x10)+0xA4]&1).
struct BlockheadAnimTrack {
    uint32_t ah = 0;
    float lastX = 0.0f;
    float lastZ = 0.0f;
    float smoothSpd = 0.0f;
    DWORD lastTick = 0;
    uint8_t stopTicks = 0;
    bool walking = false;
};

static void UpdateClientBlockheadAnim(void* do1A0) {
    __try {
        uint32_t ah = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(do1A0) + 4);
        if (ah == 0) return;
        void* smc = g_fnGetComponent(ah, *g_pSlaveMovCompId);
        if (!smc) return;

        float curPos[3]{};
        if (!SafeGetActorWorldPos(ah, curPos)) return;

        // Patch 18d + 19d-2: Prevent sub-6m hard teleports in SlaveMovementComponent::Update2 (0x018A2F30)
        // across ALL non-player NPC duplicas (Blockheads, MissionGivers, Clone Troopers, Senators, Droids)!
        float tx = *reinterpret_cast<float*>(reinterpret_cast<uintptr_t>(smc) + 0xCC);
        float tz = *reinterpret_cast<float*>(reinterpret_cast<uintptr_t>(smc) + 0xD4);
        float ex = tx - curPos[0];
        float ez = tz - curPos[2];
        if ((ex * ex + ez * ez) < 36.0f) {
            *reinterpret_cast<float*>(reinterpret_cast<uintptr_t>(smc) + 0x120) = 0.0f;
            uint8_t* sub10 = *reinterpret_cast<uint8_t**>(reinterpret_cast<uintptr_t>(smc) + 0x10);
            if (sub10) {
                sub10[0xA4] &= static_cast<uint8_t>(~1u);
            }
        }

        void* bhComp = g_pBlockheadCompId ? g_fnGetComponent(ah, *g_pBlockheadCompId) : nullptr;
        void* movComp = g_pMovementCompId ? g_fnGetComponent(ah, *g_pMovementCompId) : nullptr;
        if (!bhComp && !movComp) return;

        DWORD now = GetTickCount();

        static BlockheadAnimTrack s_tracks[192]{};
        int slot = -1;
        int freeSlot = -1;
        int oldestSlot = 0;
        DWORD oldestAge = 0;
        for (int i = 0; i < 192; ++i) {
            if (s_tracks[i].ah == ah) { slot = i; break; }
            if (s_tracks[i].ah == 0 && freeSlot == -1) freeSlot = i;
            DWORD age = now - s_tracks[i].lastTick;
            if (age > oldestAge) { oldestAge = age; oldestSlot = i; }
        }
        if (slot == -1) {
            slot = (freeSlot != -1) ? freeSlot : oldestSlot;
            s_tracks[slot] = BlockheadAnimTrack{ ah, curPos[0], curPos[2], 0.0f, now, 0, false };
            return;
        }

        BlockheadAnimTrack& tr = s_tracks[slot];
        DWORD elapsed = now - tr.lastTick;
        if (elapsed < 60) return;

        float dt = static_cast<float>(elapsed) * 0.001f;
        float dx = curPos[0] - tr.lastX;
        float dz = curPos[2] - tr.lastZ;
        float dist = sqrtf(dx * dx + dz * dz);
        tr.lastX = curPos[0];
        tr.lastZ = curPos[2];
        tr.lastTick = now;

        float dispSpd = (dt > 0.001f) ? (dist / dt) : 0.0f;
        float vx = (dt > 0.001f && dispSpd <= 8.0f) ? (dx / dt) : 0.0f;
        float vz = (dt > 0.001f && dispSpd <= 8.0f) ? (dz / dt) : 0.0f;
        if (dispSpd > 8.0f) dispSpd = 0.0f; // Ignore teleport spikes
        tr.smoothSpd = tr.smoothSpd * 0.60f + dispSpd * 0.40f;

        void* actor = SafeFindActorPtr(ah);
        uint8_t* dynAct = nullptr;
        if (actor && g_pDynActorTypeId) {
            auto* a = reinterpret_cast<uint8_t*>(actor);
            uint16_t tid = (*reinterpret_cast<uint16_t*>(a + 6)) & 0x3FFu;
            if (tid == *g_pDynActorTypeId) dynAct = a;
        }

        if (tr.smoothSpd > 0.22f && dispSpd > 0.08f) {
            tr.stopTicks = 0;
            if (movComp) {
                *reinterpret_cast<float*>(reinterpret_cast<uintptr_t>(movComp) + 0x64) = tr.smoothSpd;
            }
            if (dynAct) {
                // Feed actual interpolated horizontal velocity into DynamicActor (+0x298..+0x2A0)
                // so non-Blockhead Biped AnimTrees (KinematicStateGetActualVelocity) walk instead of sliding!
                *reinterpret_cast<float*>(dynAct + 0x298) = vx;
                *reinterpret_cast<float*>(dynAct + 0x29C) = 0.0f;
                *reinterpret_cast<float*>(dynAct + 0x2A0) = vz;
            }
            if (bhComp) {
                *reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(bhComp) + 0x10) = 1u;
                if (!tr.walking && g_fnSendAnimTreeEventStr) {
                    tr.walking = true;
                    const char* walkEv = *reinterpret_cast<const char**>(reinterpret_cast<uintptr_t>(bhComp) + 0x40);
                    if (!IsPrintableAsciiStr(walkEv, 48)) walkEv = "Start_Walk";
                    g_fnSendAnimTreeEventStr(walkEv, ah, 0);
                    static std::atomic<int> s_bhWalkLog{0};
                    if (s_bhWalkLog.fetch_add(1) < 15) {
                        Logf("[PLAYSET-P3-BH] ah=0x%08X -> WALK (\"%s\", spd=%.2f, disp=%.2f)",
                             ah, walkEv, tr.smoothSpd, dispSpd);
                    }
                }
            }
        } else if (tr.smoothSpd < 0.10f && dispSpd < 0.05f) {
            // Patch 19d-3: Require BOTH smoothSpd < 0.10 AND dispSpd < 0.05 (changed || -> &&!) plus
            // 5 consecutive stopTicks (~300ms) so inter-packet 60ms ticks never fire START_IDLE mid-walk!
            if (tr.stopTicks < 250) ++tr.stopTicks;
            if (tr.stopTicks >= 5) {
                if (movComp) {
                    *reinterpret_cast<float*>(reinterpret_cast<uintptr_t>(movComp) + 0x64) = 0.0f;
                }
                if (dynAct) {
                    *reinterpret_cast<float*>(dynAct + 0x298) = 0.0f;
                    *reinterpret_cast<float*>(dynAct + 0x29C) = 0.0f;
                    *reinterpret_cast<float*>(dynAct + 0x2A0) = 0.0f;
                }
                if (bhComp) {
                    *reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(bhComp) + 0x10) = 0u;
                    if (tr.walking && g_fnSendAnimTreeEventStr) {
                        tr.walking = false;
                        g_fnSendAnimTreeEventStr("START_IDLE", ah, 0);
                        static std::atomic<int> s_bhIdleLog{0};
                        if (s_bhIdleLog.fetch_add(1) < 15) {
                            Logf("[PLAYSET-P3-BH] ah=0x%08X -> START_IDLE (spd=%.2f, disp=%.2f)", ah, tr.smoothSpd, dispSpd);
                        }
                    }
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

void __fastcall Hook_MsgDispSend(void* self, void* /*edx*/, const char* msgName, void* data, void* sender) {
    if (!g_pMsgDisp && self) g_pMsgDisp = self;
    bool triggerEarlyLateJoinTag = false;
    if (g_cfg.playsetMultiplayer && msgName && msgName[0]) {
        if (IsClientInPlayset() && strcmp(msgName, "RequestSerializedData") == 0 && !g_sentClientLateJoinTag.load()) {
            triggerEarlyLateJoinTag = true;
        }
        bool interesting =
            (strcmp(msgName, "HideGameplayElements") == 0 ||
             strcmp(msgName, "ShowGameplayElements") == 0 ||
             strcmp(msgName, "FullScreenChoreographyPending") == 0 ||
             strcmp(msgName, "CutsceneEnded") == 0 ||
             strcmp(msgName, "DisableReader") == 0 ||
             strcmp(msgName, "EnableReader") == 0 ||
             strcmp(msgName, "ClientLockSync") == 0 ||
             strcmp(msgName, "HostLockSync") == 0 ||
             strcmp(msgName, "LockUnlocked") == 0 ||
             strcmp(msgName, "ClientStatSync") == 0 ||
             strcmp(msgName, "HostStatSync") == 0 ||
             strcmp(msgName, "ClientInvSync") == 0 ||
             strcmp(msgName, "HostInvSync") == 0 ||
             strcmp(msgName, "ClientMissionSync") == 0 ||
             strcmp(msgName, "LateJoinMissionSync") == 0 ||
             strcmp(msgName, "HostMissionSync") == 0 ||
             strcmp(msgName, "WorldMissionSync") == 0 ||
             strcmp(msgName, "ZoneChangeMission") == 0 ||
             strcmp(msgName, "ZoneMasterToClient") == 0 ||
             strcmp(msgName, "TargetZoneMasterToClient") == 0 ||
             strcmp(msgName, "UpdateUnlockGraph") == 0 ||
             strcmp(msgName, "EvalObjectToClients") == 0 ||
             strcmp(msgName, "EvalObjectToZoneMaster") == 0 ||
             strcmp(msgName, "EvalSpawnSendMissionGiver") == 0 ||
             strcmp(msgName, "MissEventSync") == 0 ||
             strcmp(msgName, "MissEvalSync") == 0 ||
             strcmp(msgName, "MissionTagSync") == 0 ||
             strcmp(msgName, "HostLateJoinTag") == 0 ||
             strcmp(msgName, "ClientLateJoinTag") == 0 ||
             strcmp(msgName, "SyncMissionGiverRemote") == 0 ||
             strcmp(msgName, "MissionContext_SetState") == 0 ||
             strcmp(msgName, "SyncControlledMissionState") == 0 ||
             strcmp(msgName, "SyncUIReward") == 0 ||
             strcmp(msgName, "NetRewardExperience") == 0 ||
             strcmp(msgName, "MissionStateChanged") == 0 ||
             strcmp(msgName, "MISSION_ACTIVATE_MESSAGE") == 0 ||
             strcmp(msgName, "MISSION_PASS_MESSAGE") == 0 ||
             strcmp(msgName, "MISSION_FAIL_MESSAGE") == 0 ||
             strcmp(msgName, "MISSION_AVAILABLE_MESSAGE") == 0 ||
             strcmp(msgName, "ALL_MISSIONS_PASS_MESSAGE") == 0 ||
             strcmp(msgName, "SelectedMissionSet") == 0 ||
             strcmp(msgName, "SyncSelectedMissionSync") == 0 ||
             strcmp(msgName, "AddNetworkActorBeacon") == 0 ||
             strcmp(msgName, "AddNetworkPositionBeacon") == 0 ||
             strcmp(msgName, "RequestSerializedData") == 0 ||
             strcmp(msgName, "RequestSerializePortion") == 0 ||
             strcmp(msgName, "SerializerGroupAddStation") == 0 ||
             strcmp(msgName, "LoadZoneData") == 0 ||
             strcmp(msgName, "PrepZoneBuildout") == 0 ||
             strcmp(msgName, "ZoneIsFullyLoaded") == 0 ||
             strcmp(msgName, "SyncZoneData") == 0 ||
             strcmp(msgName, "ScriptEventToDuplicas") == 0 ||
             strcmp(msgName, "SendMessageToDuplicas") == 0 ||
             strcmp(msgName, "RequestSaveData") == 0 ||
             strcmp(msgName, "LaunchZoneChangeEvent") == 0 ||
             strcmp(msgName, "LaunchZoneChangeOnHost") == 0 ||
             strcmp(msgName, "PresTalkSync") == 0 ||
             strcmp(msgName, "PresTalk_Request") == 0 ||
             strcmp(msgName, "BroadCastDialogResponse") == 0 ||
             strcmp(msgName, "TardisResetDuplica") == 0 ||
             strcmp(msgName, "NetworkSimpleCameraReset") == 0);
        if (interesting) {
            bool clientPlayset = IsClientInPlayset();
            uint32_t loadSt = g_pLoadState ? *g_pLoadState : 999u;
            char retBuf[160]{};
            FormatAddress(reinterpret_cast<uintptr_t>(_ReturnAddress()), retBuf, sizeof(retBuf));
            bool suppressLog = false;
            static std::atomic<int> s_tagCnt{0}, s_availCnt{0}, s_lockUnlCnt{0}, s_posBeaconCnt{0};
            if (strcmp(msgName, "MissionTagSync") == 0 && s_tagCnt.fetch_add(1) >= 12) suppressLog = true;
            else if (strcmp(msgName, "MISSION_AVAILABLE_MESSAGE") == 0 && s_availCnt.fetch_add(1) >= 10) suppressLog = true;
            else if (strcmp(msgName, "LockUnlocked") == 0 && s_lockUnlCnt.fetch_add(1) >= 15) suppressLog = true;
            else if (strcmp(msgName, "AddNetworkPositionBeacon") == 0 && s_posBeaconCnt.fetch_add(1) >= 10) suppressLog = true;
            static std::atomic<int> s_msgLogCnt{0};
            if (!suppressLog && s_msgLogCnt.fetch_add(1) < 350) {
                const char* extraName = nullptr;
                if (data && (strcmp(msgName, "MISSION_AVAILABLE_MESSAGE") == 0 ||
                             strcmp(msgName, "MISSION_ACTIVATE_MESSAGE") == 0)) {
                    // Patch 19c: data is already const char* directly (never deref *data, which triggered 0x7373694D VEH!)
                    if (IsPrintableAsciiStr(reinterpret_cast<const char*>(data), 64)) {
                        extraName = reinterpret_cast<const char*>(data);
                    }
                }
                if (extraName) {
                    Logf("[PLAYSET-MSG] Send(\"%s\", \"%s\" data=%p) from %s (clientPS=%d, loadSt=%u)",
                         msgName, extraName, data, retBuf, clientPlayset ? 1 : 0, loadSt);
                } else {
                    Logf("[PLAYSET-MSG] Send(\"%s\", data=%p) from %s (clientPS=%d, loadSt=%u)",
                         msgName, data, retBuf, clientPlayset ? 1 : 0, loadSt);
                }
            }
            // Patch 13l: Prevent Play Set Client from hiding HUD / Pause / Character Select UI
            // and locking VirtualReader during/after joining Host's live Play Set.
            if (clientPlayset && strcmp(msgName, "HideGameplayElements") == 0) {
                Logf("[PLAYSET-MP] Patch 13l: Blocked HideGameplayElements on Play Set Client (from %s)", retBuf);
                return;
            }
            // Patch 22d: Host-Authoritative Mission/Eval Guard (PLAYSET_MAP_SYNC_ARCHITECTURE.md Rule #2)
            // Joining Play Set Client must NEVER broadcast Host->Client mission/tag/eval sync messages
            // back over Net-Z (which was wiping Player 1's Mission Giver '!' markers upon Player 2 join!).
            if (clientPlayset &&
                (strcmp(msgName, "EvalObjectToClients") == 0 ||
                 strcmp(msgName, "ZoneMasterToClient") == 0 ||
                 strcmp(msgName, "TargetZoneMasterToClient") == 0 ||
                 strcmp(msgName, "MissionTagSync") == 0 ||
                 strcmp(msgName, "EvalSpawnSendMissionGiver") == 0 ||
                 strcmp(msgName, "SyncMissionGiverRemote") == 0 ||
                 strcmp(msgName, "UpdateUnlockGraph") == 0 ||
                 strcmp(msgName, "HostMissionSync") == 0 ||
                 strcmp(msgName, "WorldMissionSync") == 0 ||
                 strcmp(msgName, "MissEventSync") == 0 ||
                 strcmp(msgName, "MissEvalSync") == 0 ||
                 strcmp(msgName, "MissionContext_SetState") == 0 ||
                 strcmp(msgName, "SyncControlledMissionState") == 0)) {
                static std::atomic<int> s_blkCliHostMsg{0};
                if (s_blkCliHostMsg.fetch_add(1) < 30) {
                    Logf("[PLAYSET-AUTH] Patch 22d blocked Client->Host broadcast \"%s\" (from %s, loadSt=%u)",
                         msgName, retBuf, loadSt);
                }
                return;
            }
        }
    }
    if (g_origMsgDispSend) g_origMsgDispSend(self, msgName, data, sender);
    if (g_cfg.playsetMultiplayer && !IsClientInPlayset() && msgName && data) {
        if (strcmp(msgName, "HostLockSync") == 0) {
            CaptureHostSyncChunk(kSnapTagLock, data);
        } else if (strcmp(msgName, "HostStatSync") == 0) {
            CaptureHostSyncChunk(kSnapTagStat, data);
        } else if (strcmp(msgName, "HostMissionSync") == 0) {
            CaptureHostSyncChunk(kSnapTagMiss, data);
        }
    }
    if (triggerEarlyLateJoinTag) {
        SendClientLateJoinTagOnce("RequestSerializedData");
    }
}

void __cdecl Hook_BeginCutscene(uint32_t cstrVal) {
    if (g_cfg.playsetMultiplayer) {
        const char* tag = reinterpret_cast<const char*>(static_cast<uintptr_t>(cstrVal));
        bool clientPlayset = IsClientInPlayset();
        uint32_t loadSt = g_pLoadState ? *g_pLoadState : 999u;
        uint32_t actFig0 = 0;
        if (g_ppVirtualReader && *g_ppVirtualReader) {
            uint8_t* vr = reinterpret_cast<uint8_t*>(*g_ppVirtualReader);
            uint8_t* actPad = *reinterpret_cast<uint8_t**>(vr + 0x0C);
            if (actPad) actFig0 = *reinterpret_cast<uint32_t*>(actPad + 0x0C);
        }
        char retBuf[160]{};
        FormatAddress(reinterpret_cast<uintptr_t>(_ReturnAddress()), retBuf, sizeof(retBuf));
        Logf("[PLAYSET-CUTSCENE] BeginCutscene(tag=\"%s\") from %s (clientPS=%d, loadSt=%u, actF0=0x%X)",
             (tag && tag[0]) ? tag : "?", retBuf, clientPlayset ? 1 : 0, loadSt, actFig0);
        // Patch 13m: Prevent Play Set Client from entering a stuck cutscene state (IsInCutscene()==true)
        // before spawning its local character, which otherwise disables Esc/Pause and Character Select UI.
        if (clientPlayset && (loadSt < 3 || actFig0 == 0)) {
            Logf("[PLAYSET-MP] Patch 13m: Blocked BeginCutscene(\"%s\") on Play Set Client!", (tag && tag[0]) ? tag : "?");
            if (g_fnCStringDtor) {
                g_fnCStringDtor(&cstrVal);
            }
            return;
        }
    }
    if (g_origBeginCutscene) g_origBeginCutscene(cstrVal);
}

uint8_t __fastcall Hook_CamPush(void* self, void* /*edx*/, void* cam, uint32_t prio) {
    if (g_cfg.playsetMultiplayer && cam) {
        bool clientPS = IsClientInPlayset();
        bool hostPS = false;
        if (!clientPS && g_ppZoneMgr && *g_ppZoneMgr) {
            uint8_t* zm = reinterpret_cast<uint8_t*>(*g_ppZoneMgr);
            uint32_t activeZ = *reinterpret_cast<uint32_t*>(zm + 0x19C);
            const char* zname = SafeGetZoneName(*g_ppZoneMgr, activeZ);
            if (zname && zname[0] && _stricmp(zname, "frontend") != 0 && _stricmp(zname, "?") != 0 &&
                _strnicmp(zname, "tb_", 3) != 0 && _strnicmp(zname, "toybox", 6) != 0) {
                hostPS = true;
            }
        }
        if (clientPS || hostPS) {
            uint32_t camId = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(cam) + 0x1D0);
            uint32_t camVt = *reinterpret_cast<uint32_t*>(cam);
            uint32_t loadSt = g_pLoadState ? *g_pLoadState : 999u;
            char retBuf[160]{};
            FormatAddress(reinterpret_cast<uintptr_t>(_ReturnAddress()), retBuf, sizeof(retBuf));
            char vtBuf[160]{};
            FormatAddress(static_cast<uintptr_t>(camVt), vtBuf, sizeof(vtBuf));
            static std::atomic<int> s_camLogCnt{0};
            if (s_camLogCnt.fetch_add(1) < 50) {
                Logf("[PLAYSET-CAM] PushCamera(client=%d, stack=%p, cam=%p, id=%u, vt=%s, prio=0x%X) from %s (loadSt=%u)",
                     clientPS ? 1 : 0, self, cam, camId, vtBuf, prio, retBuf, loadSt);
            }
            // Patch 13o: On Play Set Client, block hijacking EyeCameraPropertySet (prio=0xB, e.g. space/intro ship camera)
            // so the normal third-person BasicCameraPropertySet (id=76, prio=0x0) stays active on Player 2's CameraStack!
            if (clientPS && ((g_vtEyeCamera != 0 && camVt == g_vtEyeCamera) || prio >= 0xB)) {
                Logf("[PLAYSET-MP] Patch 13o: Blocked hijacking EyeCamera (id=%u, vt=%s, prio=0x%X) on Play Set Client!",
                     camId, vtBuf, prio);
                return 0;
            }
        }
    }
    return g_origCamPush ? g_origCamPush(self, cam, prio) : 0;
}

static bool IsRemoteClientAvatarOnHost(uint32_t actorHandle) {
    if (!actorHandle || !g_ppPlayerMgr || !*g_ppPlayerMgr || !g_ppZoneMgr || !*g_ppZoneMgr || !g_origZoneMgrGetBoolProp) {
        return false;
    }
    void* zm = *g_ppZoneMgr;
    uint32_t actZ = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(zm) + 0x19C);
    if (actZ == 0 || g_origZoneMgrGetBoolProp(zm, "WorldIsPlayset", actZ, 0, 0) == 0) return false;
    uint8_t isHost = 2;
    SafeGetNetSyncState(actZ, &isHost);
    if (isHost != 1) return false;
    uint8_t* pArr = *reinterpret_cast<uint8_t**>(reinterpret_cast<uint8_t*>(*g_ppPlayerMgr) + 0x108);
    if (!pArr) return false;
    uint32_t hostAv = *reinterpret_cast<uint32_t*>(pArr + 0x48);
    for (int s = 1; s < 4; ++s) {
        uint32_t av = *reinterpret_cast<uint32_t*>(pArr + s * 0x50 + 0x48);
        if (av != 0 && av == actorHandle && av != hostAv) return true;
    }
    return false;
}

void __fastcall Hook_OnSpaceMidGameJoin(void* self, void* /*edx*/, uint32_t actorHandle) {
    if (g_cfg.playsetMultiplayer && (IsClientInPlayset() || IsRemoteClientAvatarOnHost(actorHandle))) {
        Logf("[PLAYSET-MP] Patch 14b: Blocked SpaceTravel::Manager::OnSpaceMidGameJoin(actor=0x%08X)!", actorHandle);
        return;
    }
    if (g_origOnSpaceMidGameJoin) g_origOnSpaceMidGameJoin(self, actorHandle);
}

void __fastcall Hook_EnterSpace(void* self, void* /*edx*/, uint32_t actorHandle) {
    if (g_cfg.playsetMultiplayer && (IsClientInPlayset() || IsRemoteClientAvatarOnHost(actorHandle))) {
        Logf("[PLAYSET-MP] Patch 14b: Blocked SpaceTravel::Manager::EnterSpace(actor=0x%08X)!", actorHandle);
        return;
    }
    if (g_origEnterSpace) g_origEnterSpace(self, actorHandle);
}

void __fastcall Hook_PlaceAvatar(void* self, void* /*edx*/, uint32_t actorHandle, void* posMat) {
    if (g_cfg.playsetMultiplayer && (IsClientInPlayset() || IsRemoteClientAvatarOnHost(actorHandle))) {
        static std::atomic<int> s_placeAvLogs{0};
        if (s_placeAvLogs.fetch_add(1) < 12) {
            Logf("[PLAYSET-MP] Patch 14b: Blocked SpaceTravel::Manager::PlaceAvatar(actor=0x%08X)!", actorHandle);
        }
        return;
    }
    if (g_origPlaceAvatar) g_origPlaceAvatar(self, actorHandle, posMat);
}

void __fastcall Hook_PlanetToCloud(void* self, void* /*edx*/, void* arg1) {
    if (g_cfg.playsetMultiplayer && IsClientInPlayset()) {
        Logf("[PLAYSET-MP] Patch 14b: Blocked SpaceTravel::Manager::PlanetToCloud(self=%p, arg=%p)!", self, arg1);
        return;
    }
    if (g_origPlanetToCloud) g_origPlanetToCloud(self, arg1);
}

void __fastcall Hook_SpaceToCloud(void* self, void* /*edx*/, void* arg1) {
    if (g_cfg.playsetMultiplayer && IsClientInPlayset()) {
        Logf("[PLAYSET-MP] Patch 14b: Blocked SpaceTravel::Manager::SpaceToCloud(self=%p, arg=%p)!", self, arg1);
        return;
    }
    if (g_origSpaceToCloud) g_origSpaceToCloud(self, arg1);
}

void __fastcall Hook_SpaceTravelPlaceAtNode4(void* self, void* /*edx*/) {
    void* node4 = self ? *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(self) + 0x04) : nullptr;
    if (!self || !node4 || (g_cfg.playsetMultiplayer && IsClientInPlayset())) {
        static std::atomic<int> s_n4Logs{0};
        if (s_n4Logs.fetch_add(1) < 12) {
            Logf("[PLAYSET-MP] Patch 14b: Blocked SpaceTravel::PlaceAtNode4(self=%p, node4=%p)!", self, node4);
        }
        return;
    }
    if (g_origSpaceTravelPlaceAtNode4) g_origSpaceTravelPlaceAtNode4(self);
}

void __fastcall Hook_SpaceTravelPlaceAtNode8(void* self, void* /*edx*/) {
    void* node8 = self ? *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(self) + 0x08) : nullptr;
    if (!self || !node8 || (g_cfg.playsetMultiplayer && IsClientInPlayset())) {
        static std::atomic<int> s_n8Logs{0};
        if (s_n8Logs.fetch_add(1) < 12) {
            Logf("[PLAYSET-MP] Patch 14b: Blocked SpaceTravel::PlaceAtNode8(self=%p, node8=%p)!", self, node8);
        }
        return;
    }
    if (g_origSpaceTravelPlaceAtNode8) g_origSpaceTravelPlaceAtNode8(self);
}

void __fastcall Hook_SpaceTravelNode4Action(void* self, void* /*edx*/) {
    void* node4 = self ? *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(self) + 0x04) : nullptr;
    if (!self || !node4 || (g_cfg.playsetMultiplayer && IsClientInPlayset())) {
        static std::atomic<int> s_n4ActLogs{0};
        if (s_n4ActLogs.fetch_add(1) < 12) {
            Logf("[PLAYSET-MP] Patch 14b: Blocked SpaceTravel::Node4Action(self=%p, node4=%p)!", self, node4);
        }
        return;
    }
    if (g_origSpaceTravelNode4Action) g_origSpaceTravelNode4Action(self);
}

void __fastcall Hook_VRPCPlaceCharacter(void* self, void* /*edx*/, int slot, uint32_t skuId, uint8_t force) {
    uint32_t prevSku = self ? *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(self) + 0x2C) : 0;
    uint8_t effForce = force;
    if (g_cfg.playsetMultiplayer && IsClientInPlayset()) {
        effForce = 1; // Always push figure to Virtual ToyPad slot 0 on Play Set Client even if cached SKU matches!
    }
    Logf("[PLAYSET-VRPC] PlaceCharacter(slot=%d, sku=0x%X, prevSku=0x%X, force=%u->%u)",
         slot, skuId, prevSku, static_cast<unsigned>(force), static_cast<unsigned>(effForce));
    if (g_origVRPCPlaceCharacter) g_origVRPCPlaceCharacter(self, slot, skuId, effForce);
}

void __fastcall Hook_LockPlayerControls(void* self, void* /*edx*/, int slot, void* pCStr) {
    const char* reason = (pCStr && *reinterpret_cast<const char**>(pCStr)) ? *reinterpret_cast<const char**>(pCStr) : "?";
    bool clientPS = (g_cfg.playsetMultiplayer && IsClientInPlayset());
    Logf("[PLAYSET-CTRL] LockPlayerControls(slot=%d, reason=\"%s\", clientPS=%d)", slot, reason, clientPS ? 1 : 0);
    if (clientPS && reason &&
        (strstr(reason, "Carbonite") != nullptr || strstr(reason, "Space") != nullptr || strstr(reason, "Cutscene") != nullptr)) {
        Logf("[PLAYSET-MP] Patch 13u: Blocked LockPlayerControls(slot=%d, reason=\"%s\") on Play Set Client!", slot, reason);
        return;
    }
    if (g_origLockPlayerControls) g_origLockPlayerControls(self, slot, pCStr);
}

void __fastcall Hook_UnlockPlayerControls(void* self, void* /*edx*/, int slot, void* pCStr) {
    const char* reason = (pCStr && *reinterpret_cast<const char**>(pCStr)) ? *reinterpret_cast<const char**>(pCStr) : "?";
    Logf("[PLAYSET-CTRL] UnlockPlayerControls(slot=%d, reason=\"%s\")", slot, reason);
    if (g_origUnlockPlayerControls) g_origUnlockPlayerControls(self, slot, pCStr);
}

void* __stdcall Hook_CarboniteTeleport(uint32_t actorHandle, Di3TransformMat64 mat) {
    bool ours = g_allowOurTeleport.load();
    bool clientPS = (g_cfg.playsetMultiplayer && IsClientInPlayset());
    Logf("[PLAYSET-TP] CarboniteTeleport(actor=0x%08X, pos=(%.1f,%.1f,%.1f), ours=%d, clientPS=%d)",
         actorHandle, mat.px, mat.py, mat.pz, ours ? 1 : 0, clientPS ? 1 : 0);
    if (!ours && clientPS) {
        Logf("[PLAYSET-MP] Patch 13u: Blocked CarboniteTeleport(actor=0x%08X) on Play Set Client!", actorHandle);
        return nullptr;
    }
    return g_origCarboniteTeleport ? g_origCarboniteTeleport(actorHandle, mat) : nullptr;
}

static bool SafeGetActorWorldPos(uint32_t actorHandle, float outPos[3]);

static void TeleportActorNearPos(uint32_t actorHandle, float x, float y, float z) {
    if (!actorHandle) return;
    if (g_ppActorTable && *g_ppActorTable && g_pDynActorTypeId &&
        g_fnActorTableFind && g_fnDynActorSetPosRot && g_fnBaseActorSetPosRot && g_fnDynActorFlush) {
        uint32_t handle = actorHandle;
        uint32_t errOut = 0;
        void* entry = g_fnActorTableFind(*g_ppActorTable, &errOut, &handle);
        void* actor = entry ? *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(entry) + 8) : nullptr;
        if (actor) {
            float pos3[3] = { x, y, z };
            float quat4[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
            uint16_t typeId = (*reinterpret_cast<uint16_t*>(reinterpret_cast<uint8_t*>(actor) + 6)) & 0x3FFu;
            bool isDyn = (typeId == *g_pDynActorTypeId);
            if (isDyn) {
                g_fnDynActorSetPosRot(actor, pos3, quat4, 0);
                if (reinterpret_cast<uint8_t*>(actor)[0x51] & 1) {
                    g_fnDynActorFlush(actor);
                }
            } else {
                g_fnBaseActorSetPosRot(actor, pos3, quat4, 0);
            }
            float after[3]{};
            bool ok = SafeGetActorWorldPos(actorHandle, after);
            Logf("[PLAYSET-TP] Patch 13x: DirectSetPosRot(actor=0x%08X, ptr=%p, dyn=%d, target=(%.1f,%.1f,%.1f)) -> posAfter=%d:(%.1f,%.1f,%.1f)",
                 actorHandle, actor, isDyn ? 1 : 0, x, y, z, ok ? 1 : 0, after[0], after[1], after[2]);
            return;
        }
        Logf("[PLAYSET-TP] Patch 13x: ActorTableFind(0x%08X) returned null (entry=%p, err=%u)", actorHandle, entry, errOut);
        return;
    }
    Logf("[PLAYSET-TP] Patch 13x: Missing DirectSetPosRot fns (tbl=%p find=%p dyn=%p base=%p flush=%p)",
         g_ppActorTable, reinterpret_cast<void*>(g_fnActorTableFind),
         reinterpret_cast<void*>(g_fnDynActorSetPosRot),
         reinterpret_cast<void*>(g_fnBaseActorSetPosRot),
         reinterpret_cast<void*>(g_fnDynActorFlush));
}

uint8_t __fastcall Hook_ZoneMgrGetBoolProp(void* self, void* /*edx*/, const char* propName,
                                           uint32_t zone, uint32_t arg3, uint8_t defaultVal) {
    if (g_cfg.playsetMultiplayer && propName) {
        if (strcmp(propName, "NetworkMultiplayerAllowed") == 0 ||
            strcmp(propName, "JoiningAllowed") == 0 ||
            strcmp(propName, "SkipProhibitNetworkAbort") == 0) {
            int cnt = g_playsetMpLogCount.fetch_add(1);
            if (cnt < 12) {
                Logf("[PLAYSET-MP] Override ZoneMgr::GetBoolProp(\"%s\", zone=0x%08X) -> true", propName, zone);
            }
            return 1;
        }
        // Patch 15b: Allow UseSpaceTravelManager on Client so planet-travel ships in Coruscant Plaza
        // initialize and appear natively (Patch 14b already blocks SpaceTravel abduction cleanly).
    }
    return g_origZoneMgrGetBoolProp ? g_origZoneMgrGetBoolProp(self, propName, zone, arg3, defaultVal) : defaultVal;
}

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
void FormatAddress(uintptr_t addr, char* out, size_t outSize);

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

static void* SafeFindActorPtr(uint32_t actorHandle) {
    if (!actorHandle || !g_ppActorTable || !*g_ppActorTable || !g_fnActorTableFind) return nullptr;
    uint32_t h = actorHandle;
    uint32_t errOut = 0;
    void* entry = g_fnActorTableFind(*g_ppActorTable, &errOut, &h);
    return entry ? *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(entry) + 8) : nullptr;
}

static bool SafeGetActorWorldPosRot(uint32_t actorHandle, float outPos[3], float outQuat[4]) {
    outPos[0] = outPos[1] = outPos[2] = 0.0f;
    outQuat[0] = 0.0f; outQuat[1] = 0.0f; outQuat[2] = 0.0f; outQuat[3] = 1.0f;
    if (!actorHandle) return false;
    void* actor = SafeFindActorPtr(actorHandle);
    if (actor && g_pDynActorTypeId) {
        auto* a = reinterpret_cast<uint8_t*>(actor);
        uint16_t tid = (*reinterpret_cast<uint16_t*>(a + 6)) & 0x3FFu;
        const float* p = nullptr;
        const float* q = nullptr;
        if (tid == *g_pDynActorTypeId) {
            if ((a[0x51] & 1) && g_fnDynActorFlush) {
                g_fnDynActorFlush(actor);
            }
            p = reinterpret_cast<const float*>(a + 0x268);
            const float* qAct = reinterpret_cast<const float*>(a + 0x258);
            float qlen2 = qAct[0] * qAct[0] + qAct[1] * qAct[1] + qAct[2] * qAct[2] + qAct[3] * qAct[3];
            q = (qlen2 > 0.5f && qlen2 < 1.5f) ? qAct : reinterpret_cast<const float*>(a + 0x17C);
        } else {
            // Verified from BaseActor::SetPosRot (RVA 0x00346420): +0x1C = quat[4], +0x2C = pos[3]
            q = reinterpret_cast<const float*>(a + 0x1C);
            p = reinterpret_cast<const float*>(a + 0x2C);
        }
        outPos[0] = p[0];
        outPos[1] = p[1];
        outPos[2] = p[2];
        float ql2 = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
        if (ql2 > 0.01f && ql2 < 4.0f) {
            float inv = 1.0f / sqrtf(ql2);
            outQuat[0] = q[0] * inv;
            outQuat[1] = q[1] * inv;
            outQuat[2] = q[2] * inv;
            outQuat[3] = q[3] * inv;
        }
        return true;
    }
    return SafeGetActorWorldPos(actorHandle, outPos);
}

static bool SafeGetActorWorldPos(uint32_t actorHandle, float outPos[3]) {
    outPos[0] = outPos[1] = outPos[2] = 0.0f;
    if (!actorHandle) return false;
    // Patch 14b: Read true live world position directly from Actor* (+0x268 for DynActor / +0x2C for BaseActor)
    // instead of RespawnComponent::GetSafePos (0x01511C70) which returned stale (0,4,0) temp-respawn data!
    void* actor = SafeFindActorPtr(actorHandle);
    if (actor && g_pDynActorTypeId) {
        auto* a = reinterpret_cast<uint8_t*>(actor);
        uint16_t tid = (*reinterpret_cast<uint16_t*>(a + 6)) & 0x3FFu;
        const float* p = nullptr;
        if (tid == *g_pDynActorTypeId) {
            if ((a[0x51] & 1) && g_fnDynActorFlush) {
                g_fnDynActorFlush(actor);
            }
            p = reinterpret_cast<const float*>(a + 0x268);
        } else {
            p = reinterpret_cast<const float*>(a + 0x2C);
        }
        outPos[0] = p[0];
        outPos[1] = p[1];
        outPos[2] = p[2];
        return true;
    }
    if (!g_fnGetComponent || !g_pTransformCompId || !g_fnGetTransformPos) return false;
    void* comp = g_fnGetComponent(actorHandle, static_cast<uint32_t>(*g_pTransformCompId));
    if (!comp) return false;
    float rot[4]{};
    g_fnGetTransformPos(comp, outPos, rot, 0);
    return true;
}

static int g_lastVRLoadoutHandle = -1;

static bool OpenVirtualReaderLoadout(int playerSlot, const char* reason, bool allowToggleClose = false) {
    if (!g_ppUIMgr || !*g_ppUIMgr || !g_fnScreenDescCtor || !g_fnCStringAssign ||
        !g_fnUIMgrAddScreen || !g_fnScreenDescDtor) {
        Logf("[PLAYSET-MP] OpenVirtualReaderLoadout(%d, %s): UI helpers indisponiveis!", playerSlot, reason ? reason : "?");
        return false;
    }
    void* uiMgr = *g_ppUIMgr;
    uint8_t desc[256]{};
    g_fnScreenDescCtor(desc);
    g_fnCStringAssign(desc + 0x40, "VirtualReaderPC_Loadout");
    *reinterpret_cast<int*>(desc + 0x6C) = playerSlot;
    int handle = g_fnUIMgrAddScreen(uiMgr, desc);
    g_fnScreenDescDtor(desc);

    if (allowToggleClose && handle != -1 && handle == g_lastVRLoadoutHandle && g_fnUIMgrCallScreenFunc) {
        uint32_t retRef[4]{};
        g_fnUIMgrCallScreenFunc(uiMgr, retRef, handle, "HandleCloseButton", nullptr, 0);
        if (retRef[0] && g_fnLuaUnref) {
            g_fnLuaUnref(reinterpret_cast<void*>(static_cast<uintptr_t>(retRef[0])), static_cast<int>(retRef[1]));
        }
        g_lastVRLoadoutHandle = -1;
        Logf("[PLAYSET-MP] Patch 13t: F7 toggle -> called HandleCloseButton on VirtualReaderPC_Loadout (handle=%d)", handle);
        return true;
    }

    if (handle != -1) {
        g_lastVRLoadoutHandle = handle;
    }
    Logf("[PLAYSET-MP] Patch 13t: Opened VirtualReaderPC_Loadout (slot=%d, reason=%s) -> handle=%d",
         playerSlot, reason ? reason : "?", handle);
    return handle != -1;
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

    if (g_reqOpenVRLoadout.exchange(false)) {
        // Patch 13t: Toggle VirtualReaderPC_Loadout (open if closed; confirm & close via HandleCloseButton if open)
        OpenVirtualReaderLoadout(-1, "Hotkey_F7", true);
    }

    // Periodic Play Set state snapshot (every 2.5s while Net-Z socket is active, max 30 snapshots)
    if (g_cfg.playsetMultiplayer && g_netzUdpPort.load() != 0 && g_ppZoneMgr && *g_ppZoneMgr) {
        static uint64_t s_lastDiagTick = 0;
        static int s_diagSnapshots = 0;
        uint64_t nowTick = GetTickCount64();

        // Patch 14a: Continuous Play Set Client Spawn-Near-Host guard (starts as soon as loadS >= 1 && allL == 1
        // so _ProxyAvatar AND the initial camera are already on Coruscant Plaza BEFORE the loading screen fades!).
        static uint64_t s_lastWarpCheckTick = 0;
        static uint64_t s_lastWarpFireTick = 0;
        if (nowTick - s_lastWarpCheckTick >= 400) {
            s_lastWarpCheckTick = nowTick;
            void* zmW = *g_ppZoneMgr;
            uint32_t actZ = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(zmW) + 0x19C);
            uint8_t allL = g_fnZoneMgrAreAllZonesLoaded ? g_fnZoneMgrAreAllZonesLoaded(zmW) : 0;
            uint32_t loadS = g_pLoadState ? *g_pLoadState : 0;
            uint8_t isH = 2;
            SafeGetNetSyncState(actZ, &isH);
            uint64_t cooldownMs = (loadS < 3) ? 800 : 2500;
            if (isH == 0 && allL == 1 && loadS >= 1 && actZ != 0 &&
                g_ppPlayerMgr && *g_ppPlayerMgr && g_fnPlayerMgrGetFirstPlayer &&
                g_origZoneMgrGetBoolProp && g_origZoneMgrGetBoolProp(zmW, "WorldIsPlayset", actZ, 0, 0) != 0 &&
                (nowTick - s_lastWarpFireTick) >= cooldownMs) {
                int localSlot = g_fnPlayerMgrGetFirstPlayer(*g_ppPlayerMgr);
                if (localSlot > 0 && localSlot < 8) {
                    uint8_t* pArr = *reinterpret_cast<uint8_t**>(reinterpret_cast<uint8_t*>(*g_ppPlayerMgr) + 0x108);
                    if (pArr) {
                        uint32_t hostAv = *reinterpret_cast<uint32_t*>(pArr + 0x48);
                        uint32_t localAv = *reinterpret_cast<uint32_t*>(pArr + localSlot * 0x50 + 0x48);
                        float hp[3]{}, lp[3]{};
                        bool hasTarget = (hostAv && SafeGetActorWorldPos(hostAv, hp) && (hp[0] * hp[0] + hp[2] * hp[2]) > 16.0f);
                        if (!hasTarget && g_hasHostStartPos.load()) {
                            hp[0] = g_lastHostStartPos[0];
                            hp[1] = g_lastHostStartPos[1];
                            hp[2] = g_lastHostStartPos[2];
                            hasTarget = true;
                        }
                        if (hasTarget && localAv && SafeGetActorWorldPos(localAv, lp)) {
                            float dOriginSq = lp[0] * lp[0] + lp[2] * lp[2];
                            float dHostSq = (hp[0] - lp[0]) * (hp[0] - lp[0]) + (hp[2] - lp[2]) * (hp[2] - lp[2]);
                            if (dOriginSq < 64.0f && dHostSq > 100.0f) {
                                s_lastWarpFireTick = nowTick;
                                Logf("[PLAYSET-MP] Patch 14a: Client slot=%d av=0x%08X (loadSt=%u) near origin (%.1f,%.1f,%.1f) -> warping next to Host (%.1f,%.1f,%.1f)!",
                                     localSlot, localAv, loadS, lp[0], lp[1], lp[2], hp[0] + 2.0f, hp[1] + 0.5f, hp[2] + 2.0f);
                                TeleportActorNearPos(localAv, hp[0] + 2.0f, hp[1] + 0.5f, hp[2] + 2.0f);
                            }
                        }
                    }
                }
            }
        }

        if (s_diagSnapshots < 30 && (nowTick - s_lastDiagTick) >= 2500) {
            s_lastDiagTick = nowTick;
            ++s_diagSnapshots;
            void* zm = *g_ppZoneMgr;
            uint32_t activeZone = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(zm) + 0x19C);
            const char* zname = SafeGetZoneName(zm, activeZone);
            uint32_t localSt = g_fnZoneMgrGetZoneState ? g_fnZoneMgrGetZoneState(zm, activeZone) : 999u;
            uint8_t allLoaded = g_fnZoneMgrAreAllZonesLoaded ? g_fnZoneMgrAreAllZonesLoaded(zm) : 9;
            uint8_t isHost = 2;
            uint32_t netSync = SafeGetNetSyncState(activeZone, &isHost);
            uint32_t loadSt = g_pLoadState ? *g_pLoadState : 999u;
            int firstPl = (g_ppPlayerMgr && *g_ppPlayerMgr && g_fnPlayerMgrGetFirstPlayer)
                ? g_fnPlayerMgrGetFirstPlayer(*g_ppPlayerMgr) : -99;
            uint8_t pm2Ready = (g_ppPlayerMgr2 && *g_ppPlayerMgr2)
                ? *(reinterpret_cast<uint8_t*>(*g_ppPlayerMgr2) + 0x60) : 99;
            uint32_t activeZoneCnt = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(zm) + 0x1BC);
            uint32_t* activeZoneArr = *reinterpret_cast<uint32_t**>(reinterpret_cast<uint8_t*>(zm) + 0x1B8);
            std::string zList;
            if (activeZoneArr && activeZoneCnt > 0 && activeZoneCnt <= 16) {
                for (uint32_t zi = 0; zi < activeZoneCnt; ++zi) {
                    if (zi) zList += ", ";
                    uint32_t zid = activeZoneArr[zi];
                    zList += SafeGetZoneName(zm, zid);
                    if (g_fnZoneMgrGetZoneEntry) {
                        uint8_t* ent = reinterpret_cast<uint8_t*>(g_fnZoneMgrGetZoneEntry(zm, zid));
                        if (ent) {
                            uint32_t st = *reinterpret_cast<uint32_t*>(ent + 0x08);
                            uint32_t rm = *reinterpret_cast<uint32_t*>(ent + 0x1C);
                            uint32_t em = *reinterpret_cast<uint32_t*>(ent + 0x20);
                            uint32_t c48 = *reinterpret_cast<uint32_t*>(ent + 0x48);
                            uint32_t c4c = *reinterpret_cast<uint32_t*>(ent + 0x4C);
                            uint32_t c50 = *reinterpret_cast<uint32_t*>(ent + 0x50);
                            uint32_t c5c = *reinterpret_cast<uint32_t*>(ent + 0x5C);
                            char zbuf[96];
                            if (st != 15) {
                                snprintf(zbuf, sizeof(zbuf), ":s%u(m=%X/%X,o=%u/%u/%u/%u)", st, rm, em, c48, c4c, c50, c5c);
                            } else {
                                snprintf(zbuf, sizeof(zbuf), ":15");
                            }
                            zList += zbuf;
                        }
                    }
                }
            }
            uint32_t avatarPtr = 0;
            if (g_ppPlayerMgr && *g_ppPlayerMgr && firstPl >= 0 && firstPl < 8) {
                uint8_t* pArr = *reinterpret_cast<uint8_t**>(reinterpret_cast<uint8_t*>(*g_ppPlayerMgr) + 0x108);
                if (pArr) {
                    avatarPtr = *reinterpret_cast<uint32_t*>(pArr + firstPl * 0x50 + 0x48);
                }
            }
            int pm2Max = -1, e0 = -1, e1 = -1;
            uint8_t pm2Flags = 0;
            if (g_ppPlayerMgr2 && *g_ppPlayerMgr2) {
                uint8_t* pm2 = reinterpret_cast<uint8_t*>(*g_ppPlayerMgr2);
                pm2Max = *reinterpret_cast<int*>(pm2 + 0x48);
                pm2Flags = *(pm2 + 0x24);
                int entCnt = *reinterpret_cast<int*>(pm2 + 0x0C);
                void** ents = *reinterpret_cast<void***>(pm2 + 0x08);
                if (ents && entCnt > 0 && ents[0]) e0 = *reinterpret_cast<int*>(reinterpret_cast<uint8_t*>(ents[0]) + 0x28);
                if (ents && entCnt > 1 && ents[1]) e1 = *reinterpret_cast<int*>(reinterpret_cast<uint8_t*>(ents[1]) + 0x28);
            }
            uint32_t pendM = g_pPendingMeridiansCount ? *g_pPendingMeridiansCount : 9999u;
            Logf("[PLAYSET-SNAP #%d] isHost=%u active=0x%04X \"%s\" localSt=%u netSync=%u allLoaded=%u loadSt=%u firstPl=%d av=0x%08X pm2=(rdy=%u max=%d flg=0x%X e0=%d e1=%d) pendM=%u zones[%u]=[%s]",
                 s_diagSnapshots, isHost, activeZone, zname, localSt, netSync, allLoaded, loadSt, firstPl, avatarPtr, pm2Ready, pm2Max, pm2Flags, e0, e1, pendM, activeZoneCnt, zList.c_str());

            static bool s_loggedZonesDetail = false;
            if (!s_loggedZonesDetail && allLoaded == 1 && activeZoneArr && activeZoneCnt > 0 && activeZoneCnt <= 16 && g_fnZoneMgrGetZoneEntry) {
                s_loggedZonesDetail = true;
                for (uint32_t zi = 0; zi < activeZoneCnt; ++zi) {
                    uint32_t zid = activeZoneArr[zi];
                    uint8_t* ent = reinterpret_cast<uint8_t*>(g_fnZoneMgrGetZoneEntry(zm, zid));
                    if (!ent) continue;
                    uint32_t ztype = *reinterpret_cast<uint32_t*>(ent + 0x18);
                    uint32_t layer = *reinterpret_cast<uint32_t*>(ent + 0x44);
                    uint8_t* zd = *reinterpret_cast<uint8_t**>(ent + 0x74);
                    uint8_t* zdInner = zd ? *reinterpret_cast<uint8_t**>(zd + 0x20) : nullptr;
                    uint8_t* mWrap = zdInner ? *reinterpret_cast<uint8_t**>(zdInner + 0x18) : nullptr;
                    uint8_t* mer = mWrap ? *reinterpret_cast<uint8_t**>(mWrap + 0x28) : nullptr;
                    uint8_t flgCC = mer ? mer[0xCC] : 0;
                    uint8_t flg14 = mer ? mer[0x14] : 0;
                    Logf("[PLAYSET-ZONE-DETAIL] %s(0x%04X) type=%u layer=0x%X zd=%p inner=%p mer=%p flgCC=0x%02X flg14=0x%02X",
                         SafeGetZoneName(zm, zid), zid, ztype, layer, zd, zdInner, mer, flgCC, flg14);
                }
            }

            // Patch 14c: Deep Phase 2 DOCharacter / Movement / DeadReckoning / SlaveMovComp live audit
            static int s_p2AuditCnt = 0;
            if (loadSt == 3 && allLoaded == 1 && s_p2AuditCnt < 16 && g_ppPlayerMgr && *g_ppPlayerMgr) {
                uint8_t* pArr = *reinterpret_cast<uint8_t**>(reinterpret_cast<uint8_t*>(*g_ppPlayerMgr) + 0x108);
                uint32_t a0 = pArr ? *reinterpret_cast<uint32_t*>(pArr + 0x48) : 0;
                uint32_t a1 = pArr ? *reinterpret_cast<uint32_t*>(pArr + 0x50 + 0x48) : 0;
                if (a0 && a1) {
                    ++s_p2AuditCnt;
                    auto logPlayerAudit = [&](const char* tag, uint32_t ah) {
                        float pos[3]{};
                        bool ok = SafeGetActorWorldPos(ah, pos);
                        auto* act = reinterpret_cast<uint8_t*>(SafeFindActorPtr(ah));
                        uint32_t aZone = act ? *reinterpret_cast<uint32_t*>(act + 0x08) : 0;
                        uint32_t aFlC  = act ? *reinterpret_cast<uint32_t*>(act + 0x0C) : 0;
                        void* nc = (g_fnGetComponent && g_pNetCompId) ? g_fnGetComponent(ah, *g_pNetCompId) : nullptr;
                        uint32_t ncH8 = nc ? *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(nc) + 0x08) : 0;
                        void* ncDo = nc ? *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(nc) + 0x14) : nullptr;
                        uint8_t  ncFl = nc ? *(reinterpret_cast<uint8_t*>(nc) + 0x18) : 0;
                        void* smc = (g_fnGetComponent && g_pSlaveMovCompId) ? g_fnGetComponent(ah, *g_pSlaveMovCompId) : nullptr;
                        uint8_t smcFl = smc ? *(reinterpret_cast<uint8_t*>(smc) + 0x8C) : 0;
                        uint8_t smc130 = smc ? *(reinterpret_cast<uint8_t*>(smc) + 0x130) : 0;
                        float smcPos[3]{};
                        if (smc) {
                            smcPos[0] = *reinterpret_cast<float*>(reinterpret_cast<uint8_t*>(smc) + 0x28);
                            smcPos[1] = *reinterpret_cast<float*>(reinterpret_cast<uint8_t*>(smc) + 0x2C);
                            smcPos[2] = *reinterpret_cast<float*>(reinterpret_cast<uint8_t*>(smc) + 0x30);
                        }
                        void* mcfg = (g_fnGetComponent && g_pMovUpdCfgCompId) ? g_fnGetComponent(ah, *g_pMovUpdCfgCompId) : nullptr;
                        uint8_t cfgEn = mcfg ? *(reinterpret_cast<uint8_t*>(mcfg) + 0x38) : 99;
                        float cfgMin = mcfg ? *reinterpret_cast<float*>(reinterpret_cast<uint8_t*>(mcfg) + 0x34) : -1.0f;
                        float cfgSq = mcfg ? *reinterpret_cast<float*>(reinterpret_cast<uint8_t*>(mcfg) + 0x3C) : -1.0f;
                        uint32_t doVtStatic = 0, dZone = 0;
                        uint8_t fl24E = 0, drFl19 = 0;
                        float t28 = 0.0f, drLastS = 0.0f;
                        uint16_t cx = 0, cy = 0, cz = 0, ex = 0, ey = 0, ez = 0;
                        float u12[3]{}, u2C[3]{};
                        if (ncDo) {
                            auto* doBase = reinterpret_cast<uint8_t*>(ncDo) - 0x1A0;
                            uint32_t vt = *reinterpret_cast<uint32_t*>(doBase);
                            doVtStatic = vt - static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_exeModule)) + 0x00400000u;
                            dZone = *reinterpret_cast<uint32_t*>(doBase + 0x8C);
                            fl24E = doBase[0x24E];
                            cx = *reinterpret_cast<uint16_t*>(doBase + 0x6B0 + 0x12);
                            cy = *reinterpret_cast<uint16_t*>(doBase + 0x6B0 + 0x14);
                            cz = *reinterpret_cast<uint16_t*>(doBase + 0x6B0 + 0x16);
                            t28 = *reinterpret_cast<float*>(doBase + 0x6B0 + 0x28);
                            ex = *reinterpret_cast<uint16_t*>(doBase + 0x6B0 + 0x2C);
                            ey = *reinterpret_cast<uint16_t*>(doBase + 0x6B0 + 0x2E);
                            ez = *reinterpret_cast<uint16_t*>(doBase + 0x6B0 + 0x30);
                            drFl19 = doBase[0x744 + 0x19];
                            drLastS = *reinterpret_cast<float*>(doBase + 0x744 + 0x54);
                            if (g_ppPosQuantizer && *g_ppPosQuantizer && g_fnUncompressPos) {
                                g_fnUncompressPos(*g_ppPosQuantizer, cx, cy, cz, u12);
                                g_fnUncompressPos(*g_ppPosQuantizer, ex, ey, ez, u2C);
                            }
                        }
                        Logf("[PLAYSET-P2-AUDIT #%d %s] isHost=%u ah=0x%08X live=%d:(%.1f,%.1f,%.1f) act(z=0x%X flC=0x%X) nc(h8=0x%X do=%p fl=0x%02X) DO(vt=0x%08X dZ=0x%X f24E=0x%02X q12=(%.1f,%.1f,%.1f) q2C=(%.1f,%.1f,%.1f) t28=%.1f dr=(0x%02X,%.1f)) cfg(%p en=%u min=%.2f sq=%.3f) smc(%p f8C=0x%02X f130=%u p=(%.1f,%.1f,%.1f))",
                             s_p2AuditCnt, tag, isHost, ah, ok ? 1 : 0, pos[0], pos[1], pos[2],
                             aZone, aFlC, ncH8, ncDo, ncFl,
                             doVtStatic, dZone, fl24E, u12[0], u12[1], u12[2], u2C[0], u2C[1], u2C[2], t28, drFl19, drLastS,
                             mcfg, cfgEn, cfgMin, cfgSq,
                             smc, smcFl, smc130, smcPos[0], smcPos[1], smcPos[2]);
                    };
                    logPlayerAudit("s0", a0);
                    logPlayerAudit("s1", a1);
                    Logf("[PLAYSET-P2-PIPE #%d] disp=%d(s0=%d,s1=%d) mms=%d insync=%d(send=%d,skip=%d,en0=%d) ext=%d(op6=%d,op8=%d)",
                         s_p2AuditCnt, g_p2DispCnt.load(), g_p2DispS0.load(), g_p2DispS1.load(),
                         g_p2MmsCnt.load(), g_p2IsCnt.load(), g_p2IsSend.load(), g_p2IsSkip.load(), g_p2IsEn0.load(),
                         g_p2ExtCnt.load(), g_p2Ext6.load(), g_p2Ext8.load());
                    if (s_p2AuditCnt == 1) {
                        if (g_ppPosQuantizer && *g_ppPosQuantizer) {
                            auto* q = reinterpret_cast<uint8_t*>(*g_ppPosQuantizer);
                            Logf("[PLAYSET-P2-QUANT] ptr=%p init=%u ctr=(%.1f,%.1f,%.1f) ext=(%.1f,%.1f,%.1f) | PB(sf=%d/%d ns=%d am=%d sh=%d/%d)",
                                 q, q[0x2C],
                                 *reinterpret_cast<float*>(q + 0x14), *reinterpret_cast<float*>(q + 0x18), *reinterpret_cast<float*>(q + 0x1C),
                                 *reinterpret_cast<float*>(q + 0x20), *reinterpret_cast<float*>(q + 0x24), *reinterpret_cast<float*>(q + 0x28),
                                 g_pbSfCnt.load(), g_pbSfLocalCnt.load(), g_pbNsCnt.load(), g_pbAmCnt.load(),
                                 g_pbShCnt.load(), g_pbShFalseCnt.load());
                        }
                        ResolveDOZoneMap();
                        if (g_fnFindDOCell && activeZoneArr && activeZoneCnt <= 16) {
                            for (uint32_t zi = 0; zi < activeZoneCnt; ++zi) {
                                uint32_t zid = activeZoneArr[zi];
                                auto* cell = reinterpret_cast<uint8_t*>(g_fnFindDOCell(zid));
                                if (!cell) {
                                    Logf("[PLAYSET-P2-CELL] %s(0x%04X) cell=NULL", SafeGetZoneName(zm, zid), zid);
                                    continue;
                                }
                                uint32_t relCnt = *reinterpret_cast<uint32_t*>(cell + 0x100);
                                uint32_t* relArr = *reinterpret_cast<uint32_t**>(cell + 0xFC);
                                uint32_t avCnt = *reinterpret_cast<uint32_t*>(cell + 0x110);
                                uint32_t* avArr = *reinterpret_cast<uint32_t**>(cell + 0x10C);
                                uint32_t r0 = (relArr && relCnt > 0) ? relArr[0] : 0;
                                uint32_t r1 = (relArr && relCnt > 1) ? relArr[1] : 0;
                                uint32_t av0 = (avArr && avCnt > 0) ? avArr[0] : 0;
                                uint32_t av1 = (avArr && avCnt > 1) ? avArr[1] : 0;
                                Logf("[PLAYSET-P2-CELL] %s(0x%04X) cell=%p rel=%u(0x%X,0x%X) av=%u(0x%X,0x%X)",
                                     SafeGetZoneName(zm, zid), zid, cell, relCnt, r0, r1, avCnt, av0, av1);
                            }
                        }
                    }
                }
            }

            static int s_vrDiagCount = 0;
            static uint64_t s_clientLoadSt3Tick = 0;
            static bool s_unlockedStaleReader = false;
            if (isHost == 0 && allLoaded == 1 && loadSt == 3 && activeZone != 0 &&
                g_origZoneMgrGetBoolProp && g_origZoneMgrGetBoolProp(zm, "WorldIsPlayset", activeZone, 0, 0) != 0) {
                if (s_clientLoadSt3Tick == 0) s_clientLoadSt3Tick = nowTick;
            } else if (loadSt < 3) {
                s_clientLoadSt3Tick = 0;
                s_unlockedStaleReader = false;
            }

            if (allLoaded == 1 && (s_vrDiagCount < 6 || (loadSt == 3 && s_vrDiagCount < 14))) {
                ++s_vrDiagCount;
                uint8_t useIgp = 99;
                uint32_t localCnt = 999;
                uint32_t s0st = 99, s0av = 0, s1st = 99, s1av = 0;
                if (g_ppPlayerMgr && *g_ppPlayerMgr) {
                    uint8_t* pm = reinterpret_cast<uint8_t*>(*g_ppPlayerMgr);
                    useIgp = pm[0x9A];
                    localCnt = *reinterpret_cast<uint32_t*>(pm + 0x94);
                    uint8_t* pArr = *reinterpret_cast<uint8_t**>(pm + 0x108);
                    if (pArr) {
                        s0st = *reinterpret_cast<uint32_t*>(pArr + 0x10);
                        s0av = *reinterpret_cast<uint32_t*>(pArr + 0x48);
                        s1st = *reinterpret_cast<uint32_t*>(pArr + 0x50 + 0x10);
                        s1av = *reinterpret_cast<uint32_t*>(pArr + 0x50 + 0x48);
                    }
                }
                int p0Slot = -9, p1Slot = -9, p0St = -9, p1St = -9;
                uint32_t hwFig0 = 0, actFig0 = 0, b60 = 0;
                uint8_t d2 = 0, d3 = 0, d4 = 0, f838 = 0, f83c = 0, f854 = 0, f88e = 0, f88f = 0;
                std::string lockStrs;
                std::vector<std::string> activeLocks;
                if (g_ppVirtualReader && *g_ppVirtualReader) {
                    uint8_t* vr = reinterpret_cast<uint8_t*>(*g_ppVirtualReader);
                    p0Slot = *reinterpret_cast<int*>(vr + 0xC8);
                    p1Slot = *reinterpret_cast<int*>(vr + 0xCC);
                    p0St = *reinterpret_cast<int*>(vr + 0x8FC);
                    p1St = *reinterpret_cast<int*>(vr + 0x900);
                    uint8_t* hwPad = *reinterpret_cast<uint8_t**>(vr + 0x08);
                    uint8_t* actPad = *reinterpret_cast<uint8_t**>(vr + 0x0C);
                    if (hwPad) hwFig0 = *reinterpret_cast<uint32_t*>(hwPad + 0x0C);
                    if (actPad) actFig0 = *reinterpret_cast<uint32_t*>(actPad + 0x0C);
                    d2 = vr[0xD2]; d3 = vr[0xD3]; d4 = vr[0xD4];
                    f838 = vr[0x838]; f83c = vr[0x83C]; f854 = vr[0x854];
                    f88e = vr[0x88E]; f88f = vr[0x88F];
                    b60 = *reinterpret_cast<uint32_t*>(vr + 0xB60);
                    void* lockNode = *reinterpret_cast<void**>(vr + 0xB64);
                    for (int li = 0; lockNode && li < 16; ++li) {
                        const char* ls = *reinterpret_cast<const char**>(reinterpret_cast<uint8_t*>(lockNode) + 8);
                        if (ls && ls[0]) {
                            if (!lockStrs.empty()) lockStrs += ",";
                            lockStrs += ls;
                            activeLocks.emplace_back(ls);
                        }
                        lockNode = *reinterpret_cast<void**>(lockNode);
                    }
                }
                void* qHead = nullptr;
                uint8_t pad0Rdy = 99;
                int qSlot = -9, qPad = -9;
                uint32_t qNewAv = 0, qOldAv = 0;
                uint8_t qF30 = 0, qF31 = 0;
                if (g_ppAvatarMgr && *g_ppAvatarMgr) {
                    uint8_t* am = reinterpret_cast<uint8_t*>(*g_ppAvatarMgr);
                    qHead = *reinterpret_cast<void**>(am + 0x8C);
                    pad0Rdy = am[0xD9];
                    if (qHead) {
                        uint8_t* item = *reinterpret_cast<uint8_t**>(reinterpret_cast<uint8_t*>(qHead) + 8);
                        if (item) {
                            qSlot = *reinterpret_cast<int*>(item + 0x00);
                            qPad = *reinterpret_cast<int*>(item + 0x04);
                            qNewAv = *reinterpret_cast<uint32_t*>(item + 0x28);
                            qOldAv = *reinterpret_cast<uint32_t*>(item + 0x2C);
                            qF30 = item[0x30];
                            qF31 = item[0x31];
                        }
                    }
                }
                uint32_t inCut = g_pActiveCutsceneCount ? *g_pActiveCutsceneCount : 999u;
                uint8_t ui4AC = (g_ppUIMgr && *g_ppUIMgr) ? *(reinterpret_cast<uint8_t*>(*g_ppUIMgr) + 0x4AC) : 99;
                uint8_t ui320 = (g_ppUIMgr && *g_ppUIMgr) ? *(reinterpret_cast<uint8_t*>(*g_ppUIMgr) + 0x320) : 99;
                uint8_t g10D = (g_ppGameUIState && *g_ppGameUIState) ? *(reinterpret_cast<uint8_t*>(*g_ppGameUIState) + 0x10D) : 99;
                uint8_t gF1 = (g_ppGameUIState && *g_ppGameUIState) ? *(reinterpret_cast<uint8_t*>(*g_ppGameUIState) + 0xF1) : 99;
                uint32_t hud44 = (g_ppHudMgr && *g_ppHudMgr) ? *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(*g_ppHudMgr) + 0x44) : 999u;
                uint32_t hud5C = (g_ppHudMgr && *g_ppHudMgr) ? *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(*g_ppHudMgr) + 0x5C) : 999u;
                uint8_t hudB0 = g_pHudHidden ? *g_pHudHidden : 99;
                uint32_t vr78 = 999u, vrA38 = 0;
                float vrA34 = -1.0f, vr914 = -1.0f;
                float curTime = g_pGameTime ? *g_pGameTime : -1.0f;
                uint8_t zm89 = zm ? *(reinterpret_cast<uint8_t*>(zm) + 0x89) : 99;
                uint8_t vr844 = 99, vr856 = 99, vr861 = 99, vr87F = 99;
                const char* dlg0 = "";
                const char* dlg1 = "";
                const char* dlg2 = "";
                if (g_ppVirtualReader && *g_ppVirtualReader) {
                    uint8_t* vr = reinterpret_cast<uint8_t*>(*g_ppVirtualReader);
                    vr78 = *reinterpret_cast<uint32_t*>(vr + 0x78);
                    vrA34 = *reinterpret_cast<float*>(vr + 0xA34);
                    vr914 = *reinterpret_cast<float*>(vr + 0x914);
                    vrA38 = *reinterpret_cast<uint32_t*>(vr + 0xA38);
                    vr844 = vr[0x844]; vr856 = vr[0x856]; vr861 = vr[0x861]; vr87F = vr[0x87F];
                    const char* d0p = *reinterpret_cast<const char**>(vr + 0x970);
                    const char* d1p = *reinterpret_cast<const char**>(vr + 0x974);
                    const char* d2p = *reinterpret_cast<const char**>(vr + 0x978);
                    if (d0p) dlg0 = d0p;
                    if (d1p) dlg1 = d1p;
                    if (d2p) dlg2 = d2p;
                }
                float p0[3]{}, p1[3]{};
                bool hasP0 = SafeGetActorWorldPos(s0av, p0);
                bool hasP1 = SafeGetActorWorldPos(s1av, p1);
                int imap0 = -9, imap1 = -9, imap2 = -9, imap3 = -9;
                if (g_ppInputMgr && *g_ppInputMgr) {
                    int* p2c = reinterpret_cast<int*>(reinterpret_cast<uint8_t*>(*g_ppInputMgr) + 0x44C);
                    imap0 = p2c[0]; imap1 = p2c[1]; imap2 = p2c[2]; imap3 = p2c[3];
                    // Patch 13u: If local Client player (firstPl > 0) has no controller mapped while
                    // remote slot 0 still owns PC keyboard/mouse controller 0, remap controller -> firstPl!
                    if (isHost == 0 && firstPl > 0 && firstPl < 11 && p2c[firstPl] == -1) {
                        int cid = (p2c[0] != -1) ? p2c[0] : 0;
                        if (p2c[0] != -1) p2c[0] = -1;
                        p2c[firstPl] = cid;
                        Logf("[PLAYSET-MP] Patch 13u: Remapped InputMgr controller %d -> local player slot %d! (was [%d,%d,%d,%d])",
                             cid, firstPl, imap0, imap1, imap2, imap3);
                        imap0 = p2c[0]; imap1 = p2c[1]; imap2 = p2c[2]; imap3 = p2c[3];
                    }
                }
                // Check PlayerEntry[firstPl] control lock list tail/head (+0x24 + 0x18 / +0x1C)
                uint32_t ctrlLockHead = 0;
                if (g_ppPlayerMgr && *g_ppPlayerMgr && firstPl >= 0 && firstPl < 4) {
                    auto* pmArr = *reinterpret_cast<uint8_t**>(reinterpret_cast<uint8_t*>(*g_ppPlayerMgr) + 0x108);
                    if (pmArr) {
                        ctrlLockHead = *reinterpret_cast<uint32_t*>(pmArr + firstPl * 0x50 + 0x24 + 0x1C);
                    }
                }
                Logf("[PLAYSET-VR-DIAG #%d] pm(useIGP=%u loc=%u s0=%u:0x%08X s1=%u:0x%08X clk=0x%X imap=%d/%d/%d/%d) pos(s0=%d:(%.1f,%.1f,%.1f) s1=%d:(%.1f,%.1f,%.1f)) vr(padSlot=%d/%d padSt=%d/%d hwF0=0x%X actF0=0x%X d234=%u/%u/%u f=%u/%u/%u/%u/%u b60=%u locks=[%s] 78=%u a34=%.1f t=%.1f r914=%.1f zm89=%u a38=0x%X st=%u/%u/%u/%u dlg=\"%s\"/\"%s\"/\"%s\") am(q=%p rdy0=%u it=%d/%d new=0x%X old=0x%X f=%02X/%02X) ui(cut=%u 4AC=%u 320=%u 10D=%u F1=%u hud=%u/%u/%u)",
                     s_vrDiagCount, useIgp, localCnt, s0st, s0av, s1st, s1av, ctrlLockHead, imap0, imap1, imap2, imap3,
                     hasP0 ? 1 : 0, p0[0], p0[1], p0[2], hasP1 ? 1 : 0, p1[0], p1[1], p1[2],
                     p0Slot, p1Slot, p0St, p1St, hwFig0, actFig0, d2, d3, d4, f838, f83c, f854, f88e, f88f, b60, lockStrs.c_str(),
                     vr78, vrA34, curTime, vr914, zm89, vrA38, vr844, vr856, vr861, vr87F, dlg0, dlg1, dlg2,
                     qHead, pad0Rdy, qSlot, qPad, qNewAv, qOldAv, qF30, qF31,
                     inCut, ui4AC, ui320, g10D, gF1, hud44, hud5C, hudB0);

                // (Spawn-Near-Host teleport moved to continuous Patch 13w guard above)

                // Patch 13s: On Play Set Client, once loadSt==3 and VirtualReader is unlocked with no figure placed yet,
                // invoke native VirtualReaderPC::OnWorldEnter() (which auto-selects & places the Play Set starter character
                // on Virtual ToyPad slot 0), with fallback to direct VirtualReaderPC::PlaceCharacter() if hwF0 stays 0!
                static bool s_autoPlacedPlaysetChar = false;
                if (loadSt == 0) {
                    s_autoPlacedPlaysetChar = false;
                }
                if (!s_autoPlacedPlaysetChar && isHost == 0 && s_clientLoadSt3Tick != 0 &&
                    (nowTick - s_clientLoadSt3Tick) >= 1200 &&
                    allLoaded == 1 && loadSt == 3 && actFig0 == 0 && hwFig0 == 0 &&
                    b60 == 0 && ui320 == 1 && firstPl >= 0) {
                    s_autoPlacedPlaysetChar = true;
                    if (g_fnVRPCOnWorldEnter && g_ppVRPC3 && *g_ppVRPC3) {
                        Logf("[PLAYSET-MP] Patch 13s: Calling native VirtualReaderPC::OnWorldEnter() (vrpc3=%p, zone=\"%s\")...",
                             *g_ppVRPC3, zname);
                        g_fnVRPCOnWorldEnter(*g_ppVRPC3);
                    }
                    // Verify if VirtualReaderPC placed a figure; note uninitialized curCharSku is 0xFFFFFFFF (-1) or 0!
                    uint32_t curVrpcSku = (g_ppVRPC2 && *g_ppVRPC2)
                        ? *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(*g_ppVRPC2) + 0x2C)
                        : 0;
                    if ((curVrpcSku == 0 || curVrpcSku == 0xFFFFFFFFu) &&
                        g_origVRPCPlaceCharacter && g_ppVRPC2 && *g_ppVRPC2) {
                        uint32_t fallbackSku = 0x0F4308u; // 1000200 = TCW_Anakin
                        if (zname) {
                            if (_strnicmp(zname, "OUT_", 4) == 0) fallbackSku = 0x0F4318u; // 1000216 = OUT_Joy
                            else if (_strnicmp(zname, "EMP_", 4) == 0) fallbackSku = 0x0F430Eu; // 1000206 = EMP_Luke
                            else if (_strnicmp(zname, "PSX_", 4) == 0) fallbackSku = 0x0F4326u; // 1000230 = PSX_Emmitt (Finn)
                        }
                        if (g_ppVRPC3 && *g_ppVRPC3) {
                            *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(*g_ppVRPC3) + 0xB0) = fallbackSku;
                        }
                        Logf("[PLAYSET-MP] Patch 13t: Placing starter character via VirtualReaderPC::PlaceCharacter(slot=%d, sku=0x%X, force=1) for zone \"%s\"",
                             firstPl, fallbackSku, zname);
                        g_origVRPCPlaceCharacter(*g_ppVRPC2, firstPl, fallbackSku, 1);
                    } else {
                        Logf("[PLAYSET-MP] Patch 13t: VirtualReaderPC::OnWorldEnter set curSku=0x%X!", curVrpcSku);
                    }
                }

                // Patch 13k: On Play Set Client, if VirtualReader is still locked (b60 > 0) after loadSt==3
                // while local player has no spawned character yet, release stale locks via native UnlockReader().
                if (!s_unlockedStaleReader && s_clientLoadSt3Tick != 0 &&
                    b60 > 0 && !activeLocks.empty() &&
                    g_ppVirtualReader && *g_ppVirtualReader &&
                    g_origVRUnlockReader && g_fnCStringCtor && g_fnCStringDtor) {
                    s_unlockedStaleReader = true;
                    void* vr = *g_ppVirtualReader;
                    for (const auto& lk : activeLocks) {
                        uint32_t cs[4]{};
                        g_fnCStringCtor(cs, lk.c_str());
                        Logf("[PLAYSET-MP] Patch 13k: Releasing stale Client VirtualReader lock \"%s\" (b60=%u)", lk.c_str(), b60);
                        g_origVRUnlockReader(vr, cs);
                        g_fnCStringDtor(cs);
                    }
                }
            }
        }
    }

    BaseRevival::OnMainThreadTick(
        g_origVRPCPlaceCharacter,
        g_ppVRPC2,
        g_ppVRPC3,
        g_ppVirtualReader);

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
    if (GetEnvW(L"IOR_PLAYSET_MP", val))      g_cfg.playsetMultiplayer = (val == L"1");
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
    int playsetMp     = GetPrivateProfileIntW(L"Ticket", L"PlaysetMultiplayer", 0, ticketPath.c_str());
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
    g_cfg.playsetMultiplayer = (playsetMp != 0);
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
    if (g_cfg.windowed && hWnd && hWnd == g_gameHwnd.load()) {
        if (nCmdShow == SW_MINIMIZE || nCmdShow == SW_SHOWMINIMIZED ||
            nCmdShow == SW_SHOWMINNOACTIVE || nCmdShow == SW_FORCEMINIMIZE) {
            static std::atomic<int> s_showWinLogCount{0};
            if (s_showWinLogCount.fetch_add(1) < 5) {
                Logf("[DISPLAY] Blocked ShowWindow(nCmdShow=%d) minimize on Windowed/Borderless window!", nCmdShow);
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

    // Shared trampoline hook helper for dynamic in-memory patches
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

    // 12. Optional non-destructive (read-only) Unlock All Toys hooks (ZERO hardcoded RVAs, never modifies save)
    if (g_cfg.unlockAllToys) {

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

    // 13. Experimental Phase 1 PoC: Play Set Online Multiplayer (override NetworkMultiplayerAllowed / JoiningAllowed / SkipProhibitNetworkAbort)
    if (g_cfg.playsetMultiplayer) {
        bool hookedZoneBool = false;
        uint8_t* nmaStr = FindNullTerminatedString(rdataSec, "NetworkMultiplayerAllowed");
        if (nmaStr) {
            uint32_t strAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(nmaStr));
            for (size_t i = 0; i + 10 <= textSec.size; ++i) {
                if (textSec.start[i] != 0x68) continue;
                uint32_t imm = 0;
                memcpy(&imm, textSec.start + i + 1, 4);
                if (imm != strAddr) continue;

                // Expected: 68 <strAddr> E8 <rel32 ZoneMgr::GetBoolProp>
                if (textSec.start[i + 5] == 0xE8) {
                    int32_t rel = 0;
                    memcpy(&rel, textSec.start + i + 6, 4);
                    uint8_t* fnGetBoolProp = textSec.start + i + 5 + 5 + rel;
                    // Verify clean 6-byte prologue: 83 EC 08 56 8B F1 (sub esp,8; push esi; mov esi,ecx)
                    if (fnGetBoolProp[0] == 0x83 && fnGetBoolProp[1] == 0xEC && fnGetBoolProp[2] == 0x08 &&
                        fnGetBoolProp[3] == 0x56 && fnGetBoolProp[4] == 0x8B && fnGetBoolProp[5] == 0xF1) {
                        void* tramp = InstallTrampolineHook(
                            fnGetBoolProp, 6, reinterpret_cast<void*>(&Hook_ZoneMgrGetBoolProp));
                        if (tramp) {
                            g_origZoneMgrGetBoolProp = reinterpret_cast<PFN_ZoneMgrGetBoolProp>(tramp);
                            hookedZoneBool = true;
                            Logf("[PATCH] OK Hook_ZoneMgrGetBoolProp (Play Set MP PoC) @ %p (tramp=%p)",
                                 fnGetBoolProp, tramp);
                        }
                    }
                    break;
                }
            }
        }
        if (!hookedZoneBool) {
            Logf("[PATCH] WARN Hook_ZoneMgrGetBoolProp nao encontrado via XREF");
        }

        // 13b. Enable full Quazal Net-Z replication mode in Play Sets (GameNetworkMgr::vtable[0x44]).
        //      Without this, IsHostForZone() returns true on Clients in Play Sets (breaking ZoneMgr states,
        //      skipping RequestPlayerStartPosition/RequestSerializedData/RequestActionRouterData, and disabling
        //      AiAvatarDriver/entity replication). Dynamically located via unique AOB (ZERO hardcoded RVAs).
        bool hookedRepEnabled = false;
        {
            const uint8_t patRep[] = {
                0x8A, 0x81, 0x63, 0x14, 0x00, 0x00, 0xC3,                   // mov al, [ecx+1463h]; ret
                0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,       // int3 padding
                0x8B, 0x44, 0x24, 0x08, 0x8A, 0x54, 0x24, 0x04,             // mov eax,[esp+8]; mov dl,[esp+4]
                0x88, 0x94, 0x08, 0x5D, 0x14, 0x00, 0x00, 0xC2, 0x08, 0x00  // mov [eax+ecx+145Dh],dl; ret 8
            };
            const char* maskRep = "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx";
            uint8_t* fnRep = FindPattern(textSec, patRep, maskRep);
            if (fnRep) {
                void* tramp = InstallTrampolineHook(
                    fnRep, 6, reinterpret_cast<void*>(&Hook_NetMgrIsReplicationEnabled));
                if (tramp) {
                    g_origNetMgrIsRepEnabled = reinterpret_cast<PFN_NetMgrBool>(tramp);
                    hookedRepEnabled = true;
                    Logf("[PATCH] OK Hook_NetMgrIsReplicationEnabled (vtable[0x44]) @ %p (tramp=%p)", fnRep, tramp);
                }
            }
        }
        if (!hookedRepEnabled) {
            Logf("[PATCH] WARN Hook_NetMgrIsReplicationEnabled nao encontrado via AOB");
        }

        // 13c. Fix Client SyncZoneData timeout in Play Sets:
        //      SyncZoneData waits for zone sync state 0x0F (15) when WorldIsPlayset==true instead of 0x09 (Toy Box),
        //      causing the Client to stall on the level intro camera for ~45s and disconnect with Lost Connection.
        //      Dynamically located via "WorldIsAdventure" XREF with `BF 0F 00 00 00` (mov edi, 15) at +0x10 -> mov edi, 9.
        bool patchedSyncState = false;
        uint8_t* wiaStr = FindNullTerminatedString(rdataSec, "WorldIsAdventure");
        if (wiaStr) {
            uint32_t strAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(wiaStr));
            for (size_t i = 0; i + 0x18 <= textSec.size; ++i) {
                if (textSec.start[i] != 0x68) continue;
                uint32_t imm = 0;
                memcpy(&imm, textSec.start + i + 1, 4);
                if (imm != strAddr) continue;

                uint8_t* site = textSec.start + i;
                if (site[0x10] == 0xBF && site[0x11] == 0x0F && site[0x12] == 0x00 &&
                    site[0x13] == 0x00 && site[0x14] == 0x00) {
                    uint8_t nine = 0x09;
                    if (WriteProtectedBytes(site + 0x11, &nine, 1)) {
                        patchedSyncState = true;
                        Logf("[PATCH] OK SyncZoneData PlaySet requiredState 15->9 @ %p", site + 0x10);
                    }
                    break;
                }
            }
        }
        if (!patchedSyncState) {
            Logf("[PATCH] WARN SyncZoneData requiredState nao encontrado via WorldIsAdventure XREF");
        }

        // 13d. Allow g_netMgr->vtable[0x2C](1) (enable network avatar/entity replication) in Play Sets!
        //      StandAloneLoop skips calling g_netMgr->vtable[0x2C](1) whenever WorldIsPlayset==true,
        //      preventing Client avatar spawn and LevelLoadComplete.
        //      Dynamically located via unique "WorldIsPlayset" XREF (ZERO hardcoded RVAs).
        bool patchedNetRepReady = false;
        uint8_t* wipStr = FindNullTerminatedString(rdataSec, "WorldIsPlayset");
        if (wipStr) {
            uint32_t strAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(wipStr));
            for (size_t i = 0; i + 0x28 <= textSec.size; ++i) {
                if (textSec.start[i] != 0x68) continue;
                uint32_t imm = 0;
                memcpy(&imm, textSec.start + i + 1, 4);
                if (imm != strAddr) continue;

                uint8_t* site = textSec.start + i;
                // Expected: 68 <"WorldIsPlayset"> E8 <rel32> 84 C0 75 13 8B 0D <netMgr> 85 C9 74 09 8B 11 8B 42 2C 6A 01 FF D0
                if (site[5] == 0xE8 && site[10] == 0x84 && site[11] == 0xC0 &&
                    site[12] == 0x75 && site[13] == 0x13 &&
                    site[24] == 0x8B && site[25] == 0x11 && site[26] == 0x8B &&
                    site[27] == 0x42 && site[28] == 0x2C && site[29] == 0x6A && site[30] == 0x01) {
                    uint8_t nops[2] = { 0x90, 0x90 };
                    if (WriteProtectedBytes(site + 12, nops, sizeof(nops))) {
                        patchedNetRepReady = true;
                        Logf("[PATCH] OK PlaysetNetReplicationReady (NOP WorldIsPlayset skip) @ %p", site + 12);
                    }
                    break;
                }
            }
        }
        if (!patchedNetRepReady) {
            Logf("[PATCH] WARN PlaysetNetReplicationReady nao encontrado via WorldIsPlayset XREF");
        }

        // 13e. Dynamic diagnostic hook on ZoneMgr::SetZoneState + snapshot pointers (100% read-only logging, ZERO hardcoded RVAs)
        bool hookedSetZoneState = false;
        uint8_t* szdStr = FindNullTerminatedString(rdataSec, "SyncZoneData");
        if (szdStr) {
            uint32_t strAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(szdStr));
            for (size_t i = 0; i + 0x60 <= textSec.size; ++i) {
                if (textSec.start[i] != 0x68) continue;
                uint32_t imm = 0;
                memcpy(&imm, textSec.start + i + 1, 4);
                if (imm != strAddr) continue;

                // Scan forward for: 6A 09 51 8B 0D <g_zoneMgr**> E8 <rel32 SetZoneState>
                for (size_t k = 0; k + 14 <= 0x60; ++k) {
                    uint8_t* p = textSec.start + i + k;
                    if (p[0] == 0x6A && p[1] == 0x09 && p[2] == 0x51 &&
                        p[3] == 0x8B && p[4] == 0x0D && p[9] == 0xE8) {
                        uint32_t zmPtrAddr = 0;
                        int32_t rel = 0;
                        memcpy(&zmPtrAddr, p + 5, 4);
                        memcpy(&rel, p + 10, 4);
                        g_ppZoneMgr = reinterpret_cast<void**>(static_cast<uintptr_t>(zmPtrAddr));
                        uint8_t* fnSetZoneState = p + 9 + 5 + rel;
                        // Verify prologue: 8B 54 24 04 56 57 (mov edx,[esp+4]; push esi; push edi)
                        if (fnSetZoneState[0] == 0x8B && fnSetZoneState[1] == 0x54 && fnSetZoneState[2] == 0x24 &&
                            fnSetZoneState[3] == 0x04 && fnSetZoneState[4] == 0x56 && fnSetZoneState[5] == 0x57) {
                            // Extract g_netMgr** at fnSetZoneState+0x0C (8B 0D <g_netMgr**>)
                            if (fnSetZoneState[0x0C] == 0x8B && fnSetZoneState[0x0D] == 0x0D) {
                                uint32_t nmPtrAddr = 0;
                                memcpy(&nmPtrAddr, fnSetZoneState + 0x0E, 4);
                                g_ppNetMgr = reinterpret_cast<void**>(static_cast<uintptr_t>(nmPtrAddr));
                            }
                            void* tramp = InstallTrampolineHook(
                                fnSetZoneState, 6, reinterpret_cast<void*>(&Hook_ZoneMgrSetZoneState));
                            if (tramp) {
                                g_origZoneMgrSetZoneState = reinterpret_cast<PFN_ZoneMgrSetZoneState>(tramp);
                                hookedSetZoneState = true;
                                Logf("[DIAG] OK Hook_ZoneMgrSetZoneState @ %p (g_zoneMgr**=%p, g_netMgr**=%p)",
                                     fnSetZoneState, g_ppZoneMgr, g_ppNetMgr);
                            }
                        }
                        break;
                    }
                }
                break;
            }
        }
        if (!hookedSetZoneState) {
            Logf("[DIAG] WARN Hook_ZoneMgrSetZoneState nao encontrado");
        }

        // 13f. Mirror ALL active Host DOZones (>2 zones, e.g. Coruscant's 6 zones) into Client's ZoneMgr sync.
        //      DOSession only holds 2 zone slots (+0x1A0/+0x1A4), causing ClientSyncZones to unload zones #3..#6!
        //      Dynamically located via g_ppNetMgr IsHost dispatch inside ZoneMgr::UpdateZoneLoading (ZERO hardcoded RVAs).
        bool hookedClientZoneSync = false;
        if (g_ppNetMgr) {
            uint32_t nmAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_ppNetMgr));
            uint8_t pat[20] = {
                0x8B, 0x0D,
                static_cast<uint8_t>(nmAddr & 0xFF),
                static_cast<uint8_t>((nmAddr >> 8) & 0xFF),
                static_cast<uint8_t>((nmAddr >> 16) & 0xFF),
                static_cast<uint8_t>((nmAddr >> 24) & 0xFF),
                0x8B, 0x01, 0x8B, 0x50, 0x24, 0xC6, 0x44, 0x24, 0x40, 0x01, 0xFF, 0xD2, 0x84, 0xC0
            };
            for (size_t i = 0x60; i + 0x45 <= textSec.size; ++i) {
                if (memcmp(textSec.start + i, pat, sizeof(pat)) != 0) continue;
                uint8_t* site = textSec.start + i;
                if (site[20] != 0x74 || site[21] != 0x13) continue;

                // -0x57: E8 <NeedsClientZoneSync>
                if (site[-0x57] == 0xE8) {
                    int32_t relNeed = 0;
                    memcpy(&relNeed, site - 0x56, 4);
                    uint8_t* fnNeed = site - 0x57 + 5 + relNeed;
                    if (fnNeed[0] == 0x83 && fnNeed[1] == 0xEC && fnNeed[2] == 0x08 &&
                        fnNeed[3] == 0x53 && fnNeed[4] == 0x56 && fnNeed[5] == 0x8B && fnNeed[6] == 0xF1) {
                        void* trampNeed = InstallTrampolineHook(
                            fnNeed, 7, reinterpret_cast<void*>(&Hook_NeedsClientZoneSync));
                        if (trampNeed) {
                            g_origNeedsClientZoneSync = reinterpret_cast<PFN_ZoneMgrNeedsClientSync>(trampNeed);
                            Logf("[PATCH] OK Hook_NeedsClientZoneSync @ %p", fnNeed);
                        }
                    }
                }

                // +0x35: E8 <ClientSyncZones>
                if (site[0x35] == 0xE8) {
                    int32_t relCsz = 0;
                    memcpy(&relCsz, site + 0x36, 4);
                    uint8_t* fnCsz = site + 0x35 + 5 + relCsz;
                    if (fnCsz[0] == 0x53 && fnCsz[1] == 0x55 && fnCsz[2] == 0x8B && fnCsz[3] == 0xD9 &&
                        fnCsz[4] == 0x8B && fnCsz[5] == 0xAB && fnCsz[6] == 0xBC && fnCsz[7] == 0x01) {
                        if (fnCsz[0x6B] == 0xE8) {
                            int32_t relRes = 0;
                            memcpy(&relRes, fnCsz + 0x6C, 4);
                            g_fnUintVecReserve = reinterpret_cast<PFN_UintVecReserve>(fnCsz + 0x6B + 5 + relRes);
                        }
                        if (fnCsz[0x87] == 0xE8) {
                            int32_t relDep = 0;
                            memcpy(&relDep, fnCsz + 0x88, 4);
                            g_fnZoneMgrAddZoneDeps = reinterpret_cast<PFN_ZoneMgrAddZoneDeps>(fnCsz + 0x87 + 5 + relDep);
                        }
                        void* trampCsz = InstallTrampolineHook(
                            fnCsz, 10, reinterpret_cast<void*>(&Hook_ClientSyncZones));
                        if (trampCsz) {
                            g_origClientSyncZones = reinterpret_cast<PFN_ZoneMgrClientSyncZones>(trampCsz);
                            hookedClientZoneSync = true;
                            Logf("[PATCH] OK Hook_ClientSyncZones @ %p (Reserve=%p, AddDeps=%p)",
                                 fnCsz, g_fnUintVecReserve, g_fnZoneMgrAddZoneDeps);
                        }
                    }
                }
                break;
            }
        }
        if (!hookedClientZoneSync) {
            Logf("[PATCH] WARN Hook_ClientSyncZones nao encontrado via UpdateZoneLoading AOB");
        }

        // 13g. Skip local ZoneMgr::ExecuteZoneRule on Play Set Clients so Client never queues
        //      delayed/unrelated zones (e.g., TCW_SpaceMissions_MASTER, Moon1_Tunnel) that Host does not have.
        //      Dynamically located via unique AOB (ZERO hardcoded RVAs).
        bool hookedExecRule = false;
        {
            const uint8_t patRule[] = {
                0x8B, 0x44, 0x24, 0x04, 0x83, 0xEC, 0x14, 0x56,
                0x33, 0xF6, 0x57, 0x8B, 0xF9, 0x3B, 0xC6, 0x0F, 0x84
            };
            const char* maskRule = "xxxxxxxxxxxxxxxxx";
            uint8_t* fnRule = FindPattern(textSec, patRule, maskRule);
            if (fnRule) {
                void* trampRule = InstallTrampolineHook(
                    fnRule, 7, reinterpret_cast<void*>(&Hook_ExecuteZoneRule));
                if (trampRule) {
                    g_origExecuteZoneRule = reinterpret_cast<PFN_ZoneMgrExecuteZoneRule>(trampRule);
                    hookedExecRule = true;
                    Logf("[PATCH] OK Hook_ExecuteZoneRule @ %p (tramp=%p)", fnRule, trampRule);
                }
            }
        }
        if (!hookedExecRule) {
            Logf("[PATCH] WARN Hook_ExecuteZoneRule nao encontrado via AOB");
        }

        // 13h. Allow Host to reply with ActionRouterData (0x08/SAD) + PropertyData (0x10/SPD)
        //      for ALL Play Set sub-zones, not only g_zoneMgr->activeZoneId (Master).
        //      Without this, sub-zones stall forever at State 13 with mask 0x03/0x1B!
        //      Dynamically located via g_ppZoneMgr AOB (ZERO hardcoded RVAs).
        bool patchedHostSubZoneReply = false;
        if (g_ppZoneMgr) {
            uint32_t zmAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_ppZoneMgr));
            uint8_t patHr[25] = {
                0xA1,
                static_cast<uint8_t>(zmAddr & 0xFF),
                static_cast<uint8_t>((zmAddr >> 8) & 0xFF),
                static_cast<uint8_t>((zmAddr >> 16) & 0xFF),
                static_cast<uint8_t>((zmAddr >> 24) & 0xFF),
                0x53, 0x8B, 0x5C, 0x24, 0x08, 0x56, 0x8B, 0xF1, 0x57,
                0x8B, 0x7E, 0x6C, 0x3B, 0xB8, 0x9C, 0x01, 0x00, 0x00, 0x75, 0x0E
            };
            for (size_t i = 0; i + 0x40 <= textSec.size; ++i) {
                if (memcmp(textSec.start + i, patHr, sizeof(patHr)) != 0) continue;
                uint8_t* site = textSec.start + i;
                if (site[0x33] == 0x75 && site[0x34] == 0x0E) {
                    uint8_t nops[2] = { 0x90, 0x90 };
                    if (WriteProtectedBytes(site + 0x17, nops, 2) &&
                        WriteProtectedBytes(site + 0x33, nops, 2)) {
                        patchedHostSubZoneReply = true;
                        Logf("[PATCH] OK HostSubZoneActionPropReply (NOP 2x activeZoneId JNE) @ %p (+0x17/+0x33)", site);
                    }
                }
                break;
            }
        }
        if (!patchedHostSubZoneReply) {
            Logf("[PATCH] WARN HostSubZoneActionPropReply nao encontrado via AOB");
        }

        // 13i. Allow ZoneMgr State 11 ZoneData->IsReady() safety timeout in Play Sets (not just Toy Box),
        //      preventing container zones (e.g. TCW_Coruscant_MASTER) from deadlocking forever at State 11.
        //      Dynamically located via unique AOB (ZERO hardcoded RVAs).
        bool patchedState11Timeout = false;
        {
            const uint8_t patS11[] = {
                0x3D, 0x10, 0x27, 0x00, 0x00,       // cmp eax, 10000
                0x76, 0x5C,                         // jbe +0x5C
                0x80, 0x7C, 0x24, 0x13, 0x00,       // cmp byte ptr [esp+13h], 0 (IsToyBox)
                0x74, 0x55,                         // je +0x55 (skip timeout if !IsToyBox)
                0x84, 0xDB, 0xEB, 0x19              // test bl, bl; jmp +0x19
            };
            const char* maskS11 = "xxxxxxxxxxxxxxxxxx";
            uint8_t* site = FindPattern(textSec, patS11, maskS11);
            if (site) {
                uint32_t timeoutMs = 3000; // 3s safety timeout instead of 10s
                uint8_t nops[2] = { 0x90, 0x90 };
                if (WriteProtectedBytes(site + 1, &timeoutMs, 4) &&
                    WriteProtectedBytes(site + 12, nops, 2)) {
                    patchedState11Timeout = true;
                    Logf("[PATCH] OK PlaysetState11Timeout (3s + NOP IsToyBox gate) @ %p", site);
                }
            }
        }
        if (!patchedState11Timeout) {
            Logf("[PATCH] WARN PlaysetState11Timeout nao encontrado via AOB");
        }

        // 13j. Unlock pending Play Set Meridian graphs (bit 0x40) on Client in Meridian_Activate
        //      so Play Set zone logic/world/geometry graphs activate instead of stalling forever waiting
        //      for Toy Box-style RequestSerializePortion on sub-zones (e.g. TCW_Coruscant_MASTER).
        //      Dynamically located via unique 20-byte AOB (ZERO hardcoded RVAs).
        bool hookedMeridianAct = false;
        {
            const uint8_t patMer[] = {
                0x8B, 0x16, 0x8B, 0x42, 0x10, 0xFF, 0xD0, 0x84, 0xC0, 0x74, 0x09,
                0xF6, 0x86, 0xCC, 0x00, 0x00, 0x00, 0x40, 0x74, 0x4C
            };
            const char* maskMer = "xxxxxxxxxxxxxxxxxxxx";
            uint8_t* hitMer = FindPattern(textSec, patMer, maskMer);
            if (hitMer && hitMer >= textSec.start + 0x23) {
                uint8_t* fnMer = hitMer - 0x23;
                // Prologue: 51 57 8B 3D <countPtr> ... (+0x10: A1 <arrPtr>)
                if (fnMer[0] == 0x51 && fnMer[1] == 0x57 && fnMer[2] == 0x8B && fnMer[3] == 0x3D &&
                    fnMer[0x10] == 0xA1 && fnMer[0x1A] == 0xE8 && fnMer[0x3F] == 0xE8 &&
                    fnMer[0x79] == 0xB9 && fnMer[0x7E] == 0xE8) {
                    uint32_t cntAddr = 0, arrAddr = 0, vecAddr = 0;
                    int32_t relCan = 0, relPaused = 0, relRem = 0;
                    memcpy(&cntAddr, fnMer + 4, 4);
                    memcpy(&arrAddr, fnMer + 0x11, 4);
                    memcpy(&relCan, fnMer + 0x1B, 4);
                    memcpy(&relPaused, fnMer + 0x40, 4);
                    memcpy(&vecAddr, fnMer + 0x7A, 4);
                    memcpy(&relRem, fnMer + 0x7F, 4);
                    g_pPendingMeridiansCount = reinterpret_cast<uint32_t*>(static_cast<uintptr_t>(cntAddr));
                    g_pPendingMeridiansArr = reinterpret_cast<void***>(static_cast<uintptr_t>(arrAddr));
                    g_pPendingMeridiansVec = reinterpret_cast<void*>(static_cast<uintptr_t>(vecAddr));
                    g_fnMeridianCanActivate = reinterpret_cast<PFN_MeridianBool>(fnMer + 0x1A + 5 + relCan);
                    g_fnMeridianIsPaused = reinterpret_cast<PFN_MeridianBool>(fnMer + 0x3F + 5 + relPaused);
                    g_fnPendingMeridiansRemove = reinterpret_cast<PFN_MeridianVecRemove>(fnMer + 0x7E + 5 + relRem);
                    void* trampMer = InstallTrampolineHook(
                        fnMer, 8, reinterpret_cast<void*>(&Hook_MeridianActivate));
                    if (trampMer) {
                        g_origMeridianActivate = reinterpret_cast<PFN_MeridianActivate>(trampMer);
                        hookedMeridianAct = true;
                        Logf("[PATCH] OK Hook_MeridianActivate @ %p (cnt=%p, arr=%p, vec=%p, rem=%p)",
                             fnMer, g_pPendingMeridiansCount, g_pPendingMeridiansArr,
                             g_pPendingMeridiansVec, reinterpret_cast<void*>(g_fnPendingMeridiansRemove));
                    }
                }
            }
        }
        if (!hookedMeridianAct) {
            Logf("[PATCH] WARN Hook_MeridianActivate nao encontrado via AOB");
        }

        // Resolve ZoneMgr::GetZoneName from IsNetworkMultiplayerAllowedForZone (backward from "NetworkMultiplayerAllowed")
        if (nmaStr && g_ppZoneMgr) {
            uint32_t strAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(nmaStr));
            uint32_t zmPtrAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_ppZoneMgr));
            for (size_t i = 0x90; i + 5 <= textSec.size; ++i) {
                if (textSec.start[i] != 0x68) continue;
                uint32_t imm = 0;
                memcpy(&imm, textSec.start + i + 1, 4);
                if (imm != strAddr) continue;

                for (int back = 0x88; back >= 0x10; --back) {
                    uint8_t* p = textSec.start + i - back;
                    // 6A 01 51 8B C4 89 30 8B 0D <zmPtr> E8 <rel32>
                    if (p[0] == 0x6A && p[1] == 0x01 && p[2] == 0x51 &&
                        p[7] == 0x8B && p[8] == 0x0D && p[13] == 0xE8) {
                        uint32_t zImm = 0;
                        int32_t rel = 0;
                        memcpy(&zImm, p + 9, 4);
                        memcpy(&rel, p + 14, 4);
                        if (zImm == zmPtrAddr) {
                            g_fnZoneMgrGetZoneName = reinterpret_cast<PFN_ZoneMgrGetZoneName>(p + 13 + 5 + rel);
                            Logf("[DIAG] OK ZoneMgr::GetZoneName @ %p", g_fnZoneMgrGetZoneName);
                            break;
                        }
                    }
                }
                if (g_fnZoneMgrGetZoneName) break;
            }
        }

        // Resolve g_loadState*, g_playerMgr**, g_playerMgr2**, GetFirstPlayer from "InitPlayersAtClosestCheckpoint"
        uint8_t* ipccStr = FindNullTerminatedString(rdataSec, "InitPlayersAtClosestCheckpoint");
        if (ipccStr) {
            uint32_t strAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(ipccStr));
            for (size_t i = 0x160; i + 0x260 <= textSec.size; ++i) {
                if (textSec.start[i] != 0x68) continue;
                uint32_t imm = 0;
                memcpy(&imm, textSec.start + i + 1, 4);
                if (imm != strAddr) continue;

                // Forward: C7 05 <g_loadState*> 02 00 00 00
                for (size_t k = 0; k + 10 <= 0x250; ++k) {
                    uint8_t* p = textSec.start + i + k;
                    if (p[0] == 0xC7 && p[1] == 0x05 &&
                        p[6] == 0x02 && p[7] == 0x00 && p[8] == 0x00 && p[9] == 0x00) {
                        uint32_t lsAddr = 0;
                        memcpy(&lsAddr, p + 2, 4);
                        g_pLoadState = reinterpret_cast<uint32_t*>(static_cast<uintptr_t>(lsAddr));
                        break;
                    }
                }
                // Backward: 8B 0D <g_playerMgr**> E8 <rel32 GetFirstPlayer> 8B F0 83 FE FF
                for (int back = 0x150; back >= 0x10; --back) {
                    uint8_t* p = textSec.start + i - back;
                    if (p[0] == 0x8B && p[1] == 0x0D && p[6] == 0xE8 &&
                        p[11] == 0x8B && p[12] == 0xF0 && p[13] == 0x83 && p[14] == 0xFE && p[15] == 0xFF) {
                        uint32_t pmAddr = 0;
                        int32_t rel = 0;
                        memcpy(&pmAddr, p + 2, 4);
                        memcpy(&rel, p + 7, 4);
                        g_ppPlayerMgr = reinterpret_cast<void**>(static_cast<uintptr_t>(pmAddr));
                        g_ppPlayerMgr2 = reinterpret_cast<void**>(static_cast<uintptr_t>(pmAddr + 4));
                        g_fnPlayerMgrGetFirstPlayer = reinterpret_cast<PFN_PlayerMgrGetFirstPlayer>(p + 6 + 5 + rel);
                        break;
                    }
                }
                Logf("[DIAG] OK StandAloneLoop ptrs: loadState*=%p playerMgr**=%p GetFirstPlayer=%p",
                     g_pLoadState, g_ppPlayerMgr, g_fnPlayerMgrGetFirstPlayer);
                break;
            }
        }

        // Resolve ZoneMgr::GetZoneState & AreAllZonesLoaded from "TBX_Onboard" in StandAloneLoop
        uint8_t* tbxStr = FindNullTerminatedString(rdataSec, "TBX_Onboard");
        if (tbxStr && g_ppZoneMgr) {
            uint32_t strAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(tbxStr));
            uint32_t zmPtrAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_ppZoneMgr));
            for (size_t i = 0; i + 0x50 <= textSec.size; ++i) {
                if (textSec.start[i] != 0x68) continue;
                uint32_t imm = 0;
                memcpy(&imm, textSec.start + i + 1, 4);
                if (imm != strAddr) continue;

                // Look for 8B 0D <zmPtr> E8 <rel32 AreAllZonesLoaded> 84 DB 74
                for (size_t k = 0; k + 14 <= 0x4C; ++k) {
                    uint8_t* p = textSec.start + i + k;
                    if (p[0] == 0x8B && p[1] == 0x0D && p[6] == 0xE8 &&
                        p[11] == 0x84 && p[12] == 0xDB && p[13] == 0x74) {
                        uint32_t zImm = 0;
                        int32_t rel = 0;
                        memcpy(&zImm, p + 2, 4);
                        memcpy(&rel, p + 7, 4);
                        if (zImm == zmPtrAddr) {
                            g_fnZoneMgrAreAllZonesLoaded = reinterpret_cast<PFN_ZoneMgrAreAllZonesLoaded>(p + 6 + 5 + rel);
                            // Also extract GetZoneState from the earlier `8B 0D <zmPtr> 83 C4 08 ... E8 <rel32 GetZoneState>`
                            for (size_t j = 0; j + 16 <= k; ++j) {
                                uint8_t* q = textSec.start + i + j;
                                if (q[0] == 0x56 && q[1] == 0x0F && q[2] == 0x94 && q[6] == 0xE8) {
                                    int32_t relGs = 0;
                                    memcpy(&relGs, q + 7, 4);
                                    uint8_t* fnGs = q + 6 + 5 + relGs;
                                    g_fnZoneMgrGetZoneState = reinterpret_cast<PFN_ZoneMgrGetZoneState>(fnGs);
                                    // GetZoneState: 8B 44 24 04 50 E8 <rel32 GetZoneEntry>
                                    if (fnGs[5] == 0xE8) {
                                        int32_t relGe = 0;
                                        memcpy(&relGe, fnGs + 6, 4);
                                        g_fnZoneMgrGetZoneEntry = reinterpret_cast<PFN_ZoneMgrGetZoneEntry>(fnGs + 5 + 5 + relGe);
                                    }
                                    break;
                                }
                            }
                            Logf("[DIAG] OK ZoneMgr: GetZoneState=%p GetZoneEntry=%p AreAllZonesLoaded=%p",
                                 g_fnZoneMgrGetZoneState, g_fnZoneMgrGetZoneEntry, g_fnZoneMgrAreAllZonesLoaded);
                            break;
                        }
                    }
                }
                if (g_fnZoneMgrAreAllZonesLoaded) break;
            }
        }

        // Hook Host_HandleRequestPlayerStartPos (via "ReceivePlayerStartPosition" XREF) and Client_RecvStartPos (via "RequestPlayerStartPosition" XREF)
        uint8_t* recvSpStr = FindNullTerminatedString(rdataSec, "ReceivePlayerStartPosition");
        if (recvSpStr) {
            uint32_t strAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(recvSpStr));
            for (size_t i = 0x320; i + 5 <= textSec.size; ++i) {
                if (textSec.start[i] != 0x68) continue;
                uint32_t imm = 0;
                memcpy(&imm, textSec.start + i + 1, 4);
                if (imm != strAddr) continue;

                // Scan backward for SEH prologue: 6A FF 68 <imm32> 64 A1 00 00 00 00 50
                for (int back = 0x20; back <= 0x310; ++back) {
                    uint8_t* p = textSec.start + i - back;
                    if (p[0] == 0x6A && p[1] == 0xFF && p[2] == 0x68 &&
                        p[7] == 0x64 && p[8] == 0xA1 && p[9] == 0x00 && p[10] == 0x00 &&
                        p[11] == 0x00 && p[12] == 0x00 && p[13] == 0x50) {
                        void* tramp = InstallTrampolineHook(
                            p, 7, reinterpret_cast<void*>(&Hook_HostHandleReqStartPos));
                        if (tramp) {
                            g_origHostHandleReqStartPos = reinterpret_cast<PFN_HostHandleReqStartPos>(tramp);
                            // Also extract GetComponent, TransformCompId, GetTransformPos inside HostHandleReqStartPos
                            for (size_t k = 0xD0; k + 0x30 <= 0x160; ++k) {
                                uint8_t* q = p + k;
                                if (q[0] == 0x0F && q[1] == 0xB7 && q[2] == 0x15 &&
                                    q[7] == 0x52 && q[8] == 0x50 && q[9] == 0xE8 &&
                                    q[14] == 0x83 && q[15] == 0xC4 && q[16] == 0x08) {
                                    uint32_t cidAddr = 0;
                                    int32_t relComp = 0;
                                    memcpy(&cidAddr, q + 3, 4);
                                    memcpy(&relComp, q + 10, 4);
                                    g_pTransformCompId = reinterpret_cast<uint16_t*>(static_cast<uintptr_t>(cidAddr));
                                    g_fnGetComponent = reinterpret_cast<PFN_GetComponent>(q + 9 + 5 + relComp);
                                    for (size_t m = 17; m + 7 <= 44; ++m) {
                                        if (q[m] == 0x8B && q[m + 1] == 0xC8 && q[m + 2] == 0xE8) {
                                            int32_t relPos = 0;
                                            memcpy(&relPos, q + m + 3, 4);
                                            g_fnGetTransformPos = reinterpret_cast<PFN_GetTransformPos>(q + m + 2 + 5 + relPos);
                                            break;
                                        }
                                    }
                                    break;
                                }
                            }
                            Logf("[DIAG] OK Hook_HostHandleReqStartPos @ %p (GetComp=%p cid*=%p GetPos=%p)",
                                 p, g_fnGetComponent, g_pTransformCompId, g_fnGetTransformPos);
                        }
                        break;
                    }
                }
                if (g_origHostHandleReqStartPos) break;
            }
        }

        uint8_t* reqSpStr = FindNullTerminatedString(rdataSec, "RequestPlayerStartPosition");
        if (reqSpStr) {
            uint32_t strAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(reqSpStr));
            for (size_t i = 0; i + 0x320 <= textSec.size; ++i) {
                if (textSec.start[i] != 0x68) continue;
                uint32_t imm = 0;
                memcpy(&imm, textSec.start + i + 1, 4);
                if (imm != strAddr) continue;

                // Scan forward up to 0x300 for Client_RecvStartPos prologue: 8B 44 24 04 8B 10 83 EC 40
                for (size_t k = 0x40; k + 9 <= 0x300; ++k) {
                    uint8_t* p = textSec.start + i + k;
                    if (p[0] == 0x8B && p[1] == 0x44 && p[2] == 0x24 && p[3] == 0x04 &&
                        p[4] == 0x8B && p[5] == 0x10 && p[6] == 0x83 && p[7] == 0xEC && p[8] == 0x40) {
                        void* tramp = InstallTrampolineHook(
                            p, 6, reinterpret_cast<void*>(&Hook_ClientRecvStartPos));
                        if (tramp) {
                            g_origClientRecvStartPos = reinterpret_cast<PFN_ClientRecvStartPos>(tramp);
                            Logf("[DIAG] OK Hook_ClientRecvStartPos @ %p", p);
                        }
                        break;
                    }
                }
                if (g_origClientRecvStartPos) break;
            }
        }

        // Dynamic read-only diagnostics for InfPlayerMgr::SetPlayerAvatar, AvatarMgr::SpawnFigure, VR::PlaceAvatar
        {
            const uint8_t patSetAv[] = {
                0x53, 0x56, 0x57, 0x8B, 0x7C, 0x24, 0x1C, 0x32, 0xDB, 0x83, 0xFF, 0xFF,
                0x74, 0x12, 0x8B, 0x44, 0x24, 0x24, 0x8B, 0x54, 0x24, 0x20
            };
            uint8_t* hitSetAv = FindPattern(textSec, patSetAv, "xxxxxxxxxxxxxxxxxxxxxx");
            if (hitSetAv && hitSetAv >= textSec.start + 0x15) {
                uint8_t* fnSetAv = hitSetAv - 0x15;
                if (fnSetAv[0] == 0x64 && fnSetAv[1] == 0xA1 && fnSetAv[0x35] == 0x8B && fnSetAv[0x36] == 0x0D) {
                    uint32_t amPtr = 0;
                    memcpy(&amPtr, fnSetAv + 0x37, 4);
                    g_ppAvatarMgr = reinterpret_cast<void**>(static_cast<uintptr_t>(amPtr));
                    void* tr = InstallTrampolineHook(fnSetAv, 6, reinterpret_cast<void*>(&Hook_InfSetPlayerAvatar));
                    if (tr) {
                        g_origInfSetPlayerAvatar = reinterpret_cast<PFN_InfSetPlayerAvatar>(tr);
                        Logf("[DIAG] OK Hook_InfSetPlayerAvatar @ %p (AvatarMgr**=%p)", fnSetAv, g_ppAvatarMgr);
                    }
                }
            }

            const uint8_t patSpawnFig[] = {
                0x83, 0xFE, 0x01, 0x75, 0x57, 0x8B, 0x0D, 0x00, 0x00, 0x00, 0x00,
                0x80, 0xB9, 0x84, 0x08, 0x00, 0x00, 0x00
            };
            uint8_t* hitSpawn = FindPattern(textSec, patSpawnFig, "xxxxxxx????xxxxxxx");
            if (hitSpawn && hitSpawn >= textSec.start + 0x93) {
                uint8_t* fnSpawn = hitSpawn - 0x93;
                if (fnSpawn[0] == 0x6A && fnSpawn[1] == 0xFF && fnSpawn[2] == 0x68) {
                    uint32_t vrPtr = 0;
                    memcpy(&vrPtr, hitSpawn + 7, 4);
                    g_ppVirtualReader = reinterpret_cast<void**>(static_cast<uintptr_t>(vrPtr));
                    void* tr = InstallTrampolineHook(fnSpawn, 7, reinterpret_cast<void*>(&Hook_AvatarSpawnFigure));
                    if (tr) {
                        g_origAvatarSpawnFigure = reinterpret_cast<PFN_AvatarSpawnFigure>(tr);
                        Logf("[DIAG] OK Hook_AvatarSpawnFigure @ %p (VirtualReader**=%p)", fnSpawn, g_ppVirtualReader);
                    }
                }
            }

            const uint8_t patPlaceAv[] = {
                0x83, 0xEC, 0x0C, 0x53, 0x55, 0x56, 0x57, 0x33, 0xDB, 0x89, 0x5C, 0x24,
                0x10, 0x8B, 0x7C, 0x24, 0x2C, 0x57, 0x8B, 0xF1, 0xE8
            };
            uint8_t* hitPlace = FindPattern(textSec, patPlaceAv, "xxxxxxxxxxxxxxxxxxxxx");
            if (hitPlace && hitPlace >= textSec.start + 0x15) {
                uint8_t* fnPlace = hitPlace - 0x15;
                if (fnPlace[0] == 0x6A && fnPlace[1] == 0xFF && fnPlace[2] == 0x68) {
                    void* tr = InstallTrampolineHook(fnPlace, 7, reinterpret_cast<void*>(&Hook_VRPlaceAvatar));
                    if (tr) {
                        g_origVRPlaceAvatar = reinterpret_cast<PFN_VRPlaceAvatar>(tr);
                        Logf("[DIAG] OK Hook_VRPlaceAvatar @ %p", fnPlace);
                    }
                }
            }

            // 13k. Hook VirtualReader::LockReader & UnlockReader (ZERO hardcoded RVAs)
            const uint8_t patUnlockRdr[] = {
                0x8B, 0x44, 0x24, 0x04, 0x56, 0x8B, 0xF1, 0x8B, 0x08, 0x83, 0x79, 0xF4,
                0x00, 0x0F, 0x84, 0x8A, 0x00, 0x00, 0x00, 0x57, 0x6A, 0x00
            };
            uint8_t* fnUnlockRdr = FindPattern(textSec, patUnlockRdr, "xxxxxxxxxxxxxxxxxxxxxx");
            if (fnUnlockRdr) {
                void* tr = InstallTrampolineHook(fnUnlockRdr, 7, reinterpret_cast<void*>(&Hook_VRUnlockReader));
                if (tr) {
                    g_origVRUnlockReader = reinterpret_cast<PFN_VRLockUnlockReader>(tr);
                    Logf("[PATCH] OK Hook_VRUnlockReader @ %p", fnUnlockRdr);
                }
            }

            const uint8_t patLockRdr[] = {
                0x51, 0x56, 0x57, 0x8B, 0x7C, 0x24, 0x1C, 0x8B, 0x07, 0x8B, 0x40, 0xF4,
                0x8B, 0xF1, 0x85, 0xC0, 0x0F, 0x84, 0x1C, 0x01, 0x00, 0x00
            };
            uint8_t* hitLockRdr = FindPattern(textSec, patLockRdr, "xxxxxxxxxxxxxxxxxxxxxx");
            if (hitLockRdr && hitLockRdr >= textSec.start + 0x15) {
                uint8_t* fnLockRdr = hitLockRdr - 0x15;
                if (fnLockRdr[0] == 0x6A && fnLockRdr[1] == 0xFF && fnLockRdr[2] == 0x68) {
                    void* tr = InstallTrampolineHook(fnLockRdr, 7, reinterpret_cast<void*>(&Hook_VRLockReader));
                    if (tr) {
                        g_origVRLockReader = reinterpret_cast<PFN_VRLockUnlockReader>(tr);
                        Logf("[PATCH] OK Hook_VRLockReader @ %p", fnLockRdr);
                    }
                }
            }

            // 13l. Dynamic scan & hook for MessageDispatcher::SendMessage & ChoreographyClipControl::StartChoreography
            //      (ZERO hardcoded RVAs — anchored via "HideGameplayElements" & "DisableReader" string XREFs)
            uint8_t* strHide = FindNullTerminatedString(rdataSec, "HideGameplayElements");
            uint8_t* strDis = FindNullTerminatedString(rdataSec, "DisableReader");
            if (strHide && strDis) {
                uint32_t hideAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(strHide));
                uint32_t disAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(strDis));
                uint8_t* fnMsgSend = nullptr;
                for (size_t i = 10; i + 16 <= textSec.size; ++i) {
                    if (textSec.start[i] == 0x68 && textSec.start[i + 5] == 0x68 && textSec.start[i + 10] == 0xE8) {
                        uint32_t a1 = 0, a2 = 0;
                        memcpy(&a1, textSec.start + i + 1, 4);
                        memcpy(&a2, textSec.start + i + 6, 4);
                        if (a1 == hideAddr && a2 == disAddr) {
                            int32_t rel = 0;
                            memcpy(&rel, textSec.start + i + 11, 4);
                            uint8_t* cand = textSec.start + i + 10 + 5 + rel;
                            if (cand >= textSec.start && cand + 6 <= textSec.start + textSec.size &&
                                cand[0] == 0x56 && cand[1] == 0x57 && cand[2] == 0x8B && cand[3] == 0xF9 &&
                                cand[4] == 0x8B && cand[5] == 0x07) {
                                fnMsgSend = cand;
                                if (textSec.start[i - 9] == 0x8B && textSec.start[i - 8] == 0x0D) {
                                    uint32_t dispPtr = 0;
                                    memcpy(&dispPtr, textSec.start + i - 7, 4);
                                    g_ppMsgDispatcher = reinterpret_cast<void**>(static_cast<uintptr_t>(dispPtr));
                                }
                                break;
                            }
                        }
                    }
                }
                if (fnMsgSend) {
                    void* tr = InstallTrampolineHook(fnMsgSend, 6, reinterpret_cast<void*>(&Hook_MsgDispSend));
                    if (tr) {
                        g_origMsgDispSend = reinterpret_cast<PFN_MsgDispSend>(tr);
                        Logf("[PATCH] OK Hook_MsgDispSend @ %p (MsgDisp**=%p)", fnMsgSend, g_ppMsgDispatcher);
                    }
                    // 13m. Scan for CutsceneManager::BeginCutscene (0x018BCA60) via "HideGameplayElements" + "CutsceneEnded" XREFs
                    // Note: "CutsceneEnded" is immediately preceded by a relocated pointer in .rdata, so do NOT require a leading NUL byte!
                    uint8_t* strCutEnd = nullptr;
                    {
                        const char* needle = "CutsceneEnded";
                        size_t nlen = strlen(needle);
                        for (size_t ri = 0; ri + nlen < rdataSec.size; ++ri) {
                            if (rdataSec.start[ri + nlen] == 0 && memcmp(rdataSec.start + ri, needle, nlen) == 0) {
                                strCutEnd = rdataSec.start + ri;
                                break;
                            }
                        }
                    }
                    if (strCutEnd) {
                        uint32_t cutEndAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(strCutEnd));
                        for (size_t i = 0x60; i + 0xA0 <= textSec.size; ++i) {
                            if (textSec.start[i] == 0x68 && textSec.start[i + 5] == 0xE8) {
                                uint32_t a1 = 0;
                                int32_t rel = 0;
                                memcpy(&a1, textSec.start + i + 1, 4);
                                memcpy(&rel, textSec.start + i + 6, 4);
                                if (a1 == hideAddr && (textSec.start + i + 5 + 5 + rel) == fnMsgSend) {
                                    // Verify "CutsceneEnded" is sent ~0x7D bytes later in EndCutscene
                                    uint8_t* cutEndSite = nullptr;
                                    for (size_t k = 0x50; k + 15 <= 0xA0; ++k) {
                                        if (textSec.start[i + k] == 0x68 && textSec.start[i + k + 5] == 0xE8) {
                                            uint32_t a2 = 0;
                                            int32_t rel2 = 0;
                                            memcpy(&a2, textSec.start + i + k + 1, 4);
                                            memcpy(&rel2, textSec.start + i + k + 6, 4);
                                            if (a2 == cutEndAddr && (textSec.start + i + k + 5 + 5 + rel2) == fnMsgSend) {
                                                cutEndSite = textSec.start + i + k;
                                                break;
                                            }
                                        }
                                    }
                                    if (!cutEndSite) continue;
                                    // Extract g_pActiveCutsceneCount from `call IsInCutscene` right after Send("CutsceneEnded")
                                    if (cutEndSite[10] == 0xE8) {
                                        int32_t relIs = 0;
                                        memcpy(&relIs, cutEndSite + 11, 4);
                                        uint8_t* fnIsCut = cutEndSite + 10 + 5 + relIs;
                                        if (fnIsCut >= textSec.start && fnIsCut + 8 <= textSec.start + textSec.size &&
                                            fnIsCut[0] == 0x33 && fnIsCut[1] == 0xC0 && fnIsCut[2] == 0x3B && fnIsCut[3] == 0x05) {
                                            uint32_t cntAddr = 0;
                                            memcpy(&cntAddr, fnIsCut + 4, 4);
                                            g_pActiveCutsceneCount = reinterpret_cast<uint32_t*>(static_cast<uintptr_t>(cntAddr));
                                        }
                                    }
                                    // Walk back for BeginCutscene prologue: 64 A1 00 00 00 00 6A FF 68
                                    for (int back = 0x30; back <= 0x60; ++back) {
                                        uint8_t* p = textSec.start + i - back;
                                        if (p[0] == 0x64 && p[1] == 0xA1 && p[2] == 0x00 && p[3] == 0x00 &&
                                            p[4] == 0x00 && p[5] == 0x00 && p[6] == 0x6A && p[7] == 0xFF && p[8] == 0x68) {
                                            void* trCut = InstallTrampolineHook(p, 6, reinterpret_cast<void*>(&Hook_BeginCutscene));
                                            if (trCut) {
                                                g_origBeginCutscene = reinterpret_cast<PFN_BeginCutscene>(trCut);
                                                Logf("[PATCH] OK Hook_BeginCutscene @ %p (cutCnt*=%p)", p, g_pActiveCutsceneCount);
                                            }
                                            break;
                                        }
                                    }
                                    if (g_origBeginCutscene) break;
                                }
                            }
                        }
                    }
                }
            }

            // 13n. Dynamic scan & hook for CameraStack::PushCamera & Camera::GetFlags (ZERO hardcoded RVAs)
            {
                const uint8_t patGetCamFlags[] = {
                    0x6A, 0x00, 0xE8, 0x00, 0x00, 0x00, 0x00,
                    0x8B, 0x10, 0x8B, 0xC8, 0x8B, 0x42, 0x10, 0x6A, 0x00, 0xFF, 0xD0, 0xC3
                };
                uint8_t* fnCamFlags = FindPattern(textSec, patGetCamFlags, "xxx????xxxxxxxxxxxx");
                if (fnCamFlags) {
                    g_fnGetCamFlags = reinterpret_cast<PFN_GetCamFlags>(fnCamFlags);
                }
                const uint8_t patCamPush[] = {
                    0x8B, 0x44, 0x24, 0x04, 0x56, 0x8B, 0xF1, 0x85, 0xC0, 0x74, 0x42,
                    0xFF, 0x80, 0x1C, 0x02, 0x00, 0x00, 0x57, 0x8B, 0xB8, 0xD0, 0x01, 0x00, 0x00
                };
                uint8_t* fnCamPush = FindPattern(textSec, patCamPush, "xxxxxxxxxxxxxxxxxxxxxxxx");
                if (fnCamPush) {
                    void* trCam = InstallTrampolineHook(fnCamPush, 7, reinterpret_cast<void*>(&Hook_CamPush));
                    if (trCam) {
                        g_origCamPush = reinterpret_cast<PFN_CamPush>(trCam);
                        Logf("[PATCH] OK Hook_CamPush @ %p (GetCamFlags=%p)", fnCamPush, g_fnGetCamFlags);
                    }
                }
            }

            // 13o. Dynamic scan for EyeCameraPropertySet vtable + UI_CanPause/HUD_Gate globals (ZERO hardcoded RVAs)
            {
                const char* sEye = "Eye Transform";
                const size_t sEyeLen = strlen(sEye) + 1;
                uint8_t* sEyePtr = nullptr;
                for (size_t i = 0; i + sEyeLen <= rdataSec.size; ++i) {
                    if (memcmp(rdataSec.start + i, sEye, sEyeLen) == 0) {
                        sEyePtr = rdataSec.start + i;
                        break;
                    }
                }
                if (sEyePtr) {
                    uint32_t eyeAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(sEyePtr));
                    for (size_t i = 0x60; i + 5 <= textSec.size; ++i) {
                        if (textSec.start[i] == 0x68) {
                            uint32_t imm = 0;
                            memcpy(&imm, textSec.start + i + 1, 4);
                            if (imm == eyeAddr) {
                                // Walk back 0x30..0x60 bytes for C7 06 <vtEyeCamera> E8
                                for (int back = 0x30; back <= 0x60; ++back) {
                                    uint8_t* p = textSec.start + i - back;
                                    if (p[0] == 0xC7 && p[1] == 0x06 && p[6] == 0xE8) {
                                        memcpy(&g_vtEyeCamera, p + 2, 4);
                                        break;
                                    }
                                }
                                if (g_vtEyeCamera) break;
                            }
                        }
                    }
                }
                const uint8_t patCanPause[] = {
                    0x80, 0xB9, 0x20, 0x03, 0x00, 0x00, 0x00, 0x74, 0x14,
                    0xA1, 0x00, 0x00, 0x00, 0x00,
                    0x80, 0xB8, 0xF1, 0x00, 0x00, 0x00, 0x00, 0x75, 0x06,
                    0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3, 0x33, 0xC0, 0xC3
                };
                uint8_t* fnCanPause = FindPattern(textSec, patCanPause, "xxxxxxxxxx????xxxxxxxxxxxxxxxxxx");
                if (fnCanPause) {
                    uint32_t addr = 0;
                    memcpy(&addr, fnCanPause + 10, 4);
                    g_ppGameUIState = reinterpret_cast<void**>(static_cast<uintptr_t>(addr));
                }
                const uint8_t patHudGate[] = {
                    0x8B, 0x0D, 0x00, 0x00, 0x00, 0x00,
                    0xE8, 0x00, 0x00, 0x00, 0x00,
                    0x85, 0xC0, 0x75, 0x27,
                    0x39, 0x41, 0x5C, 0x75, 0x22,
                    0x38, 0x05, 0x00, 0x00, 0x00, 0x00, 0x75, 0x1A
                };
                uint8_t* pHudGate = FindPattern(textSec, patHudGate, "xx????x????xxxxxxxxxxx????xx");
                if (pHudGate) {
                    uint32_t a1 = 0, a2 = 0;
                    memcpy(&a1, pHudGate + 2, 4);
                    memcpy(&a2, pHudGate + 22, 4);
                    g_ppHudMgr = reinterpret_cast<void**>(static_cast<uintptr_t>(a1));
                    g_pHudHidden = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(a2));
                }
                const uint8_t patGameTime[] = {
                    0x8B, 0x15, 0x00, 0x00, 0x00, 0x00,
                    0xF3, 0x0F, 0x10, 0x05, 0x00, 0x00, 0x00, 0x00,
                    0x89, 0x4C, 0x24, 0x08
                };
                uint8_t* pGt = FindPattern(textSec, patGameTime, "xx????xxxx????xxxx");
                if (pGt) {
                    uint32_t gtAddr = 0;
                    memcpy(&gtAddr, pGt + 10, 4);
                    g_pGameTime = reinterpret_cast<float*>(static_cast<uintptr_t>(gtAddr));
                }
                Logf("[PATCH] OK Patch 13o/13p: vtEyeCam=0x%08X GameUIState**=%p HudMgr**=%p HudHidden*=%p GameTime*=%p",
                     g_vtEyeCamera, g_ppGameUIState, g_ppHudMgr, g_pHudHidden, g_pGameTime);
            }

            // 13q. Dynamic scan & hook for SpaceTravel::Manager::OnSpaceMidGameJoin & EnterSpace (ZERO hardcoded RVAs)
            {
                auto findRawStr = [&](const char* needle) -> uint8_t* {
                    size_t len = strlen(needle) + 1;
                    for (size_t i = 0; i + len <= rdataSec.size; ++i) {
                        if (memcmp(rdataSec.start + i, needle, len) == 0) return rdataSec.start + i;
                    }
                    return nullptr;
                };
                uint8_t* sMidJoin = findRawStr("SpaceTravel::Manager::OnSpaceMidGameJoin");
                if (sMidJoin) {
                    uint32_t a = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(sMidJoin));
                    for (size_t i = 0xC0; i + 5 <= textSec.size; ++i) {
                        if (textSec.start[i] == 0x68) {
                            uint32_t imm = 0;
                            memcpy(&imm, textSec.start + i + 1, 4);
                            if (imm == a) {
                                for (int back = 0x60; back <= 0xC0; ++back) {
                                    uint8_t* p = textSec.start + i - back;
                                    if (p[0] == 0x83 && p[1] == 0xEC && p[2] == 0x48 &&
                                        p[3] == 0x56 && p[4] == 0x8B && p[5] == 0xF1 &&
                                        p[6] == 0x57 && p[7] == 0x8B && p[8] == 0x7E && p[9] == 0x04) {
                                        void* tr = InstallTrampolineHook(p, 6, reinterpret_cast<void*>(&Hook_OnSpaceMidGameJoin));
                                        if (tr) {
                                            g_origOnSpaceMidGameJoin = reinterpret_cast<PFN_SpaceTravelActorFn>(tr);
                                            Logf("[PATCH] OK Hook_OnSpaceMidGameJoin @ %p", p);
                                        }
                                        break;
                                    }
                                }
                                if (g_origOnSpaceMidGameJoin) break;
                            }
                        }
                    }
                }
                uint8_t* sEnterSp = findRawStr("SpaceTravelManager - Enter Space");
                if (sEnterSp) {
                    uint32_t a = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(sEnterSp));
                    for (size_t i = 0x150; i + 5 <= textSec.size; ++i) {
                        if (textSec.start[i] == 0x68) {
                            uint32_t imm = 0;
                            memcpy(&imm, textSec.start + i + 1, 4);
                            if (imm == a) {
                                for (int back = 0xC0; back <= 0x140; ++back) {
                                    uint8_t* p = textSec.start + i - back;
                                    if (p[0] == 0x6A && p[1] == 0xFF && p[2] == 0x68 &&
                                        p[7] == 0x64 && p[8] == 0xA1 && p[9] == 0x00 &&
                                        p[10] == 0x00 && p[11] == 0x00 && p[12] == 0x00 && p[13] == 0x50) {
                                        void* tr = InstallTrampolineHook(p, 7, reinterpret_cast<void*>(&Hook_EnterSpace));
                                        if (tr) {
                                            g_origEnterSpace = reinterpret_cast<PFN_SpaceTravelActorFn>(tr);
                                            Logf("[PATCH] OK Hook_EnterSpace @ %p", p);
                                        }
                                        break;
                                    }
                                }
                                if (g_origEnterSpace) break;
                            }
                        }
                    }
                }
                // 13r-a. Dynamic scan & hook for SpaceTravel::Manager::PlaceAvatar (blocks loadSt=3 space teleport on Client)
                uint8_t* sPlaceAv = findRawStr("SpaceTravel::Manager::PlaceAvatar");
                if (sPlaceAv) {
                    uint32_t a = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(sPlaceAv));
                    for (size_t i = 0x30; i + 5 <= textSec.size; ++i) {
                        if (textSec.start[i] == 0x68) {
                            uint32_t imm = 0;
                            memcpy(&imm, textSec.start + i + 1, 4);
                            if (imm == a) {
                                for (int back = 0x10; back <= 0x30; ++back) {
                                    uint8_t* p = textSec.start + i - back;
                                    if (p[0] == 0x8B && p[1] == 0x44 && p[2] == 0x24 && p[3] == 0x04 &&
                                        p[4] == 0x50 && p[5] == 0xE8) {
                                        void* tr = InstallTrampolineHook(p, 5, reinterpret_cast<void*>(&Hook_PlaceAvatar));
                                        if (tr) {
                                            g_origPlaceAvatar = reinterpret_cast<PFN_SpaceTravelPlaceAvatar>(tr);
                                            // Extract the 4 Manifest Teleport helpers directly from PlaceAvatar's body (ZERO hardcoded RVAs):
                                            // CreateManifest (`push str; call`), SetManifestTransform (`52 56 E8`),
                                            // SetManifestPriority (`6A 01 68 E8 03 00 00 56 E8`), DispatchActorTeleport (`6A 04 50 E8`).
                                            if (textSec.start[i + 5] == 0xE8) {
                                                int32_t rel = 0;
                                                memcpy(&rel, textSec.start + i + 6, 4);
                                                g_fnCreateManifest = reinterpret_cast<PFN_CreateManifest>(textSec.start + i + 10 + rel);
                                            }
                                            for (size_t k = 0x20; k <= 0x55; ++k) {
                                                if (!g_fnSetManifestTransform &&
                                                    p[k] == 0x52 && p[k + 1] == 0x56 && p[k + 2] == 0xE8) {
                                                    int32_t rel = 0;
                                                    memcpy(&rel, p + k + 3, 4);
                                                    g_fnSetManifestTransform = reinterpret_cast<PFN_SetManifestTransform>(p + k + 7 + rel);
                                                }
                                                if (!g_fnSetManifestPriority &&
                                                    p[k] == 0x6A && p[k + 1] == 0x01 && p[k + 2] == 0x68 &&
                                                    p[k + 3] == 0xE8 && p[k + 4] == 0x03 && p[k + 5] == 0x00 && p[k + 6] == 0x00 &&
                                                    p[k + 7] == 0x56 && p[k + 8] == 0xE8) {
                                                    int32_t rel = 0;
                                                    memcpy(&rel, p + k + 9, 4);
                                                    g_fnSetManifestPriority = reinterpret_cast<PFN_SetManifestPriority>(p + k + 13 + rel);
                                                }
                                                if (!g_fnDispatchActorTeleport &&
                                                    p[k] == 0x6A && p[k + 1] == 0x04 && p[k + 2] == 0x50 && p[k + 3] == 0xE8) {
                                                    int32_t rel = 0;
                                                    memcpy(&rel, p + k + 4, 4);
                                                    g_fnDispatchActorTeleport = reinterpret_cast<PFN_DispatchActorTeleport>(p + k + 8 + rel);
                                                }
                                            }
                                            Logf("[PATCH] OK Hook_PlaceAvatar @ %p (Create=%p SetXform=%p SetPrio=%p DispatchTp=%p)",
                                                 p,
                                                 reinterpret_cast<void*>(g_fnCreateManifest),
                                                 reinterpret_cast<void*>(g_fnSetManifestTransform),
                                                 reinterpret_cast<void*>(g_fnSetManifestPriority),
                                                 reinterpret_cast<void*>(g_fnDispatchActorTeleport));

                                            // Patch 13x: Follow SetManifestTransform -> GetOrCreateXformSubcomp -> XformSubcompCtor -> vtable[4] (XformApply10)
                                            // to extract direct ActorTableFind, DynActor::SetWorldPosRot, BaseActor::SetWorldPosRot, DynActor::FlushTransform (ZERO RVAs).
                                            if (g_fnSetManifestTransform) {
                                                auto* fnSetX = reinterpret_cast<uint8_t*>(g_fnSetManifestTransform);
                                                if (fnSetX >= textSec.start && fnSetX + 12 < textSec.start + textSec.size && fnSetX[5] == 0xE8) {
                                                    int32_t r1 = 0;
                                                    memcpy(&r1, fnSetX + 6, 4);
                                                    uint8_t* fnGetOrCreate = fnSetX + 10 + r1;
                                                    uint8_t* fnCtor = nullptr;
                                                    if (fnGetOrCreate >= textSec.start && fnGetOrCreate + 0x60 < textSec.start + textSec.size) {
                                                        for (size_t k = 0x20; k <= 0x55; ++k) {
                                                            if (fnGetOrCreate[k] == 0x53 && fnGetOrCreate[k + 1] == 0x8B &&
                                                                fnGetOrCreate[k + 2] == 0xC8 && fnGetOrCreate[k + 3] == 0xE8) {
                                                                int32_t r2 = 0;
                                                                memcpy(&r2, fnGetOrCreate + k + 4, 4);
                                                                fnCtor = fnGetOrCreate + k + 8 + r2;
                                                                break;
                                                            }
                                                        }
                                                    }
                                                    uint8_t* fnApply10 = nullptr;
                                                    if (fnCtor && fnCtor >= textSec.start && fnCtor + 0x20 < textSec.start + textSec.size) {
                                                        for (size_t k = 0x06; k <= 0x1A; ++k) {
                                                            if (fnCtor[k] == 0xC7 && fnCtor[k + 1] == 0x02) {
                                                                uint32_t vtAddr = 0;
                                                                memcpy(&vtAddr, fnCtor + k + 2, 4);
                                                                auto* vt = reinterpret_cast<uint32_t*>(static_cast<uintptr_t>(vtAddr));
                                                                if (reinterpret_cast<uint8_t*>(vt) >= rdataSec.start &&
                                                                    reinterpret_cast<uint8_t*>(vt + 5) <= rdataSec.start + rdataSec.size) {
                                                                    fnApply10 = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(vt[4]));
                                                                }
                                                                break;
                                                            }
                                                        }
                                                    }
                                                    if (fnApply10 && fnApply10 >= textSec.start && fnApply10 + 0x1B0 < textSec.start + textSec.size) {
                                                        for (size_t k = 0xD0; k <= 0x190; ++k) {
                                                            if (!g_fnActorTableFind &&
                                                                fnApply10[k] == 0x8B && fnApply10[k + 1] == 0x0D &&
                                                                fnApply10[k + 6] == 0x89 && fnApply10[k + 7] == 0x54 &&
                                                                fnApply10[k + 8] == 0x24 && fnApply10[k + 9] == 0x14 &&
                                                                fnApply10[k + 10] == 0xE8) {
                                                                uint32_t tblAddr = 0;
                                                                int32_t r3 = 0;
                                                                memcpy(&tblAddr, fnApply10 + k + 2, 4);
                                                                memcpy(&r3, fnApply10 + k + 11, 4);
                                                                g_ppActorTable = reinterpret_cast<void**>(static_cast<uintptr_t>(tblAddr));
                                                                g_fnActorTableFind = reinterpret_cast<PFN_ActorTableFind>(fnApply10 + k + 15 + r3);
                                                            }
                                                            if (!g_fnDynActorSetPosRot &&
                                                                fnApply10[k] == 0x66 && fnApply10[k + 1] == 0x3B && fnApply10[k + 2] == 0x15 &&
                                                                fnApply10[k + 7] == 0x75 && fnApply10[k + 8] == 0x07 &&
                                                                fnApply10[k + 9] == 0xE8 && fnApply10[k + 14] == 0xEB &&
                                                                fnApply10[k + 15] == 0x05 && fnApply10[k + 16] == 0xE8) {
                                                                uint32_t tidAddr = 0;
                                                                int32_t rDyn = 0, rBase = 0;
                                                                memcpy(&tidAddr, fnApply10 + k + 3, 4);
                                                                memcpy(&rDyn, fnApply10 + k + 10, 4);
                                                                memcpy(&rBase, fnApply10 + k + 17, 4);
                                                                g_pDynActorTypeId = reinterpret_cast<uint16_t*>(static_cast<uintptr_t>(tidAddr));
                                                                g_fnDynActorSetPosRot = reinterpret_cast<PFN_ActorSetPosRot>(fnApply10 + k + 14 + rDyn);
                                                                g_fnBaseActorSetPosRot = reinterpret_cast<PFN_ActorSetPosRot>(fnApply10 + k + 21 + rBase);
                                                            }
                                                            if (!g_fnDynActorFlush &&
                                                                fnApply10[k] == 0xF6 && fnApply10[k + 1] == 0x47 && fnApply10[k + 2] == 0x51 &&
                                                                fnApply10[k + 3] == 0x01 && fnApply10[k + 4] == 0x74 && fnApply10[k + 5] == 0x07 &&
                                                                fnApply10[k + 6] == 0x8B && fnApply10[k + 7] == 0xCF && fnApply10[k + 8] == 0xE8) {
                                                                int32_t rFl = 0;
                                                                memcpy(&rFl, fnApply10 + k + 9, 4);
                                                                g_fnDynActorFlush = reinterpret_cast<PFN_DynActorFlush>(fnApply10 + k + 13 + rFl);
                                                            }
                                                        }
                                                        Logf("[SCAN] OK Patch 13x DirectSetPosRot: tbl**=%p find=%p tid*=%p dyn=%p base=%p flush=%p",
                                                             g_ppActorTable, reinterpret_cast<void*>(g_fnActorTableFind),
                                                             g_pDynActorTypeId, reinterpret_cast<void*>(g_fnDynActorSetPosRot),
                                                             reinterpret_cast<void*>(g_fnBaseActorSetPosRot),
                                                             reinterpret_cast<void*>(g_fnDynActorFlush));
                                                    }
                                                }
                                            }
                                        }
                                        break;
                                    }
                                }
                                if (g_origPlaceAvatar) break;
                            }
                        }
                    }
                }
                // 13r-a2. Dynamic scan & hook for SpaceTravel::Manager::PlanetToCloud, SpaceToCloud,
                // and null-node crash guards on PlaceAtNode4/PlaceAtNode8/Node4Action (ZERO hardcoded RVAs).
                // Fixes Client crash (READ @ 0x0E in 0x006ABCA0) when PlanetToCloud runs after EnterSpace is blocked
                // and SpaceTravel::Manager+[+0x04] is NULL.
                {
                    auto resolveCloudTransition = [&](const char* msgName) -> uint8_t* {
                        uint8_t* sMsg = findRawStr(msgName);
                        if (!sMsg) return nullptr;
                        uint32_t a = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(sMsg));
                        for (size_t i = 0; i + 0x28 <= textSec.size; ++i) {
                            if (textSec.start[i] == 0x68) {
                                uint32_t imm = 0;
                                memcpy(&imm, textSec.start + i + 1, 4);
                                if (imm == a) {
                                    for (size_t k = 0x0E; k <= 0x22; ++k) {
                                        uint8_t* q = textSec.start + i + k;
                                        if (q[0] == 0x8B && q[1] == 0x0D && q[6] == 0x57 && q[7] == 0xE8) {
                                            int32_t rel = 0;
                                            memcpy(&rel, q + 8, 4);
                                            uint8_t* target = q + 12 + rel;
                                            if (target >= textSec.start && target + 0x20 <= textSec.start + textSec.size) {
                                                return target;
                                            }
                                        }
                                    }
                                }
                            }
                        }
                        return nullptr;
                    };

                    uint8_t* pPlanetToCloud = resolveCloudTransition("PlanetToCloud");
                    uint8_t* pNode4 = nullptr;
                    if (pPlanetToCloud && pPlanetToCloud + 0xE0 <= textSec.start + textSec.size &&
                        pPlanetToCloud[0] == 0x56 && pPlanetToCloud[1] == 0x8B && pPlanetToCloud[2] == 0xF1 &&
                        pPlanetToCloud[3] == 0x80 && pPlanetToCloud[4] == 0xBE &&
                        pPlanetToCloud[5] == 0xB9 && pPlanetToCloud[6] == 0x00 &&
                        pPlanetToCloud[7] == 0x00 && pPlanetToCloud[8] == 0x00 && pPlanetToCloud[9] == 0x00) {
                        // Extract PlaceAtNode4 callee BEFORE hooking PlanetToCloud
                        for (size_t k = 0xA0; k + 7 <= 0xDF; ++k) {
                            if (pPlanetToCloud[k] == 0x8B && pPlanetToCloud[k + 1] == 0xCE && pPlanetToCloud[k + 2] == 0xE8) {
                                int32_t rel = 0;
                                memcpy(&rel, pPlanetToCloud + k + 3, 4);
                                uint8_t* cand = pPlanetToCloud + k + 7 + rel;
                                if (cand >= textSec.start && cand + 0x10 <= textSec.start + textSec.size &&
                                    cand[0] == 0x83 && cand[1] == 0xEC && cand[2] == 0x40 &&
                                    cand[3] == 0x56 && cand[4] == 0x8B && cand[5] == 0xF1 &&
                                    cand[6] == 0x8B && cand[7] == 0x4E && cand[8] == 0x04) {
                                    pNode4 = cand;
                                    break;
                                }
                            }
                        }
                        void* tr = InstallTrampolineHook(pPlanetToCloud, 10, reinterpret_cast<void*>(&Hook_PlanetToCloud));
                        if (tr) {
                            g_origPlanetToCloud = reinterpret_cast<PFN_SpaceTravelPtrFn>(tr);
                            Logf("[PATCH] OK Hook_PlanetToCloud @ %p", pPlanetToCloud);
                        }
                    }

                    uint8_t* pSpaceToCloud = resolveCloudTransition("SpaceToCloud");
                    if (pSpaceToCloud &&
                        pSpaceToCloud[0] == 0x53 && pSpaceToCloud[1] == 0x56 && pSpaceToCloud[2] == 0x57 &&
                        pSpaceToCloud[3] == 0x6A && pSpaceToCloud[4] == 0x00 &&
                        pSpaceToCloud[5] == 0x8B && pSpaceToCloud[6] == 0xF1) {
                        void* tr = InstallTrampolineHook(pSpaceToCloud, 7, reinterpret_cast<void*>(&Hook_SpaceToCloud));
                        if (tr) {
                            g_origSpaceToCloud = reinterpret_cast<PFN_SpaceTravelPtrFn>(tr);
                            Logf("[PATCH] OK Hook_SpaceToCloud @ %p", pSpaceToCloud);
                        }
                    }

                    if (pNode4) {
                        void* tr4 = InstallTrampolineHook(pNode4, 6, reinterpret_cast<void*>(&Hook_SpaceTravelPlaceAtNode4));
                        if (tr4) {
                            g_origSpaceTravelPlaceAtNode4 = reinterpret_cast<PFN_SpaceTravelVoidFn>(tr4);
                            Logf("[PATCH] OK Hook_SpaceTravelPlaceAtNode4 @ %p", pNode4);
                        }
                        uint8_t* pNode8 = pNode4 + 0x50;
                        if (pNode8 + 0x10 <= textSec.start + textSec.size &&
                            pNode8[0] == 0x83 && pNode8[1] == 0xEC && pNode8[2] == 0x40 &&
                            pNode8[3] == 0x56 && pNode8[4] == 0x8B && pNode8[5] == 0xF1 &&
                            pNode8[6] == 0x8B && pNode8[7] == 0x4E && pNode8[8] == 0x08) {
                            void* tr8 = InstallTrampolineHook(pNode8, 6, reinterpret_cast<void*>(&Hook_SpaceTravelPlaceAtNode8));
                            if (tr8) {
                                g_origSpaceTravelPlaceAtNode8 = reinterpret_cast<PFN_SpaceTravelVoidFn>(tr8);
                                Logf("[PATCH] OK Hook_SpaceTravelPlaceAtNode8 @ %p", pNode8);
                            }
                        }
                        uint8_t* pNode4Act = pNode4 + 0xA0;
                        if (pNode4Act + 0x10 <= textSec.start + textSec.size &&
                            pNode4Act[0] == 0x83 && pNode4Act[1] == 0xEC && pNode4Act[2] == 0x08 &&
                            pNode4Act[3] == 0x56 && pNode4Act[4] == 0x8B && pNode4Act[5] == 0xF1 &&
                            pNode4Act[6] == 0xE8) {
                            void* trAct = InstallTrampolineHook(pNode4Act, 6, reinterpret_cast<void*>(&Hook_SpaceTravelNode4Action));
                            if (trAct) {
                                g_origSpaceTravelNode4Action = reinterpret_cast<PFN_SpaceTravelVoidFn>(trAct);
                                Logf("[PATCH] OK Hook_SpaceTravelNode4Action @ %p", pNode4Act);
                            }
                        }
                    }
                }
                // 13r-b/13s. Dynamic scan & hook for VirtualReaderPC::PlaceCharacter + OnWorldEnter (ZERO hardcoded RVAs)
                uint8_t* sActChg = findRawStr("VirtualReaderPC_ActivateChanges");
                if (sActChg) {
                    uint32_t strAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(sActChg));
                    uint8_t* fnAct = nullptr;
                    for (size_t i = 8; i + 5 <= textSec.size; ++i) {
                        if (textSec.start[i] == 0x68) {
                            uint32_t imm = 0;
                            memcpy(&imm, textSec.start + i + 1, 4);
                            if (imm != strAddr) continue;
                            if (textSec.start[i - 7] == 0xB8 && textSec.start[i - 2] == 0x33 && textSec.start[i - 1] == 0xC9) {
                                uint32_t fnAddr = 0;
                                memcpy(&fnAddr, textSec.start + i - 6, 4);
                                fnAct = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(fnAddr));
                                break;
                            }
                        }
                    }
                    if (fnAct && fnAct >= textSec.start && fnAct + 0x80 < textSec.start + textSec.size) {
                        for (size_t k = 0x30; k <= 0x70; ++k) {
                            if (fnAct[k] == 0x8B && fnAct[k + 1] == 0x0D &&
                                fnAct[k + 6] == 0x50 && fnAct[k + 7] == 0x53 && fnAct[k + 8] == 0xE8) {
                                uint32_t vrpc2Ptr = 0;
                                int32_t rel = 0;
                                memcpy(&vrpc2Ptr, fnAct + k + 2, 4);
                                memcpy(&rel, fnAct + k + 9, 4);
                                g_ppVRPC2 = reinterpret_cast<void**>(static_cast<uintptr_t>(vrpc2Ptr));
                                uint8_t* target = fnAct + k + 13 + rel;
                                if (target >= textSec.start && target + 16 < textSec.start + textSec.size &&
                                    target[0] == 0x56 && target[1] == 0x8B && target[2] == 0x74 &&
                                    target[3] == 0x24 && target[4] == 0x0C && target[5] == 0x57 &&
                                    target[6] == 0x8B && target[7] == 0xF9) {
                                    void* tr = InstallTrampolineHook(target, 5, reinterpret_cast<void*>(&Hook_VRPCPlaceCharacter));
                                    if (tr) {
                                        g_origVRPCPlaceCharacter = reinterpret_cast<PFN_VRPCPlaceCharacter>(tr);
                                        // Dynamically resolve VirtualToyPad** (+0x1A: `8B 0D <ptr>`) & RemoveFigure (+0x23: `E8 <rel32>`)
                                        if (target[0x1A] == 0x8B && target[0x1B] == 0x0D) {
                                            uint32_t tpPtr = 0;
                                            memcpy(&tpPtr, target + 0x1C, 4);
                                            BaseRevival::State().ppVRToyPad =
                                                reinterpret_cast<void**>(static_cast<uintptr_t>(tpPtr));
                                        }
                                        if (target[0x23] == 0xE8) {
                                            int32_t remRel = 0;
                                            memcpy(&remRel, target + 0x24, 4);
                                            uint8_t* remFn = target + 0x28 + remRel;
                                            if (remFn >= textSec.start && remFn < textSec.start + textSec.size) {
                                                BaseRevival::State().fnRemoveFigure =
                                                    reinterpret_cast<BaseRevival::PFN_VRRemoveFigure>(remFn);
                                                Logf("[PATCH] OK BaseRevival::RemoveFigure @ %p (ppVRToyPad=%p)",
                                                     remFn, BaseRevival::State().ppVRToyPad);
                                            }
                                        }
                                        if (target[0x41] == 0xE8) {
                                            int32_t plcRel = 0;
                                            memcpy(&plcRel, target + 0x42, 4);
                                            uint8_t* plcFn = target + 0x46 + plcRel;
                                            if (plcFn >= textSec.start && plcFn < textSec.start + textSec.size) {
                                                BaseRevival::State().fnPlaceFigure =
                                                    reinterpret_cast<BaseRevival::PFN_VRPlaceFigure>(plcFn);
                                                Logf("[PATCH] OK BaseRevival::PlaceFigure @ %p", plcFn);
                                            }
                                        }
                                        Logf("[PATCH] OK Hook_VRPCPlaceCharacter @ %p (g_ppVRPC2=%p)", target, g_ppVRPC2);
                                    }
                                }
                                break;
                            }
                        }
                    }
                }
                // Locate VirtualReaderPC::OnWorldEnter via "IGP_PLAYSET_" + "WorldIsPlayset" inside same function,
                // then find its caller (`8B 0D <g_ppVRPC3> E8 <rel32>`) for g_ppVRPC3!
                uint8_t* sIgpPs = findRawStr("IGP_PLAYSET_");
                uint8_t* sWorldIsPs = findRawStr("WorldIsPlayset");
                if (sIgpPs && sWorldIsPs) {
                    uint32_t aIgp = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(sIgpPs));
                    uint32_t aWis = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(sWorldIsPs));
                    for (size_t i = 0xA0; i + 5 <= textSec.size; ++i) {
                        if (textSec.start[i] != 0x68) continue;
                        uint32_t imm = 0;
                        memcpy(&imm, textSec.start + i + 1, 4);
                        if (imm != aIgp) continue;
                        // Verify "WorldIsPlayset" push is 0x18..0x38 bytes before "IGP_PLAYSET_"
                        bool hasWis = false;
                        for (int b = 0x10; b <= 0x40; ++b) {
                            if (textSec.start[i - b] == 0x68) {
                                uint32_t imm2 = 0;
                                memcpy(&imm2, textSec.start + i - b + 1, 4);
                                if (imm2 == aWis) { hasWis = true; break; }
                            }
                        }
                        if (!hasWis) continue;
                        // Walk back to SEH prologue: 64 A1 00 00 00 00 6A FF 68 ?? ?? ?? ?? 50 64 89 25
                        for (int back = 0x50; back <= 0xB0; ++back) {
                            uint8_t* p = textSec.start + i - back;
                            if (p[0] == 0x64 && p[1] == 0xA1 && p[2] == 0x00 && p[3] == 0x00 &&
                                p[6] == 0x6A && p[7] == 0xFF && p[8] == 0x68 &&
                                p[13] == 0x50 && p[14] == 0x64 && p[15] == 0x89 && p[16] == 0x25) {
                                g_fnVRPCOnWorldEnter = reinterpret_cast<PFN_VRPCOnWorldEnter>(p);
                                // Find caller `8B 0D <g_ppVRPC3> E8 <rel32 -> p>`
                                uintptr_t targetVa = reinterpret_cast<uintptr_t>(p);
                                for (size_t c = 6; c + 5 <= textSec.size; ++c) {
                                    if (textSec.start[c] == 0xE8 && textSec.start[c - 6] == 0x8B && textSec.start[c - 5] == 0x0D) {
                                        int32_t rel = 0;
                                        memcpy(&rel, textSec.start + c + 1, 4);
                                        if (reinterpret_cast<uintptr_t>(textSec.start + c + 5) + rel == targetVa) {
                                            uint32_t vrpc3Ptr = 0;
                                            memcpy(&vrpc3Ptr, textSec.start + c - 4, 4);
                                            g_ppVRPC3 = reinterpret_cast<void**>(static_cast<uintptr_t>(vrpc3Ptr));
                                            break;
                                        }
                                    }
                                }
                                Logf("[SCAN] OK VRPC::OnWorldEnter @ %p (g_ppVRPC3=%p)", p, g_ppVRPC3);
                                break;
                            }
                        }
                        if (g_fnVRPCOnWorldEnter) break;
                    }
                }
                // 13u. Dynamic scan for g_ppInputMgr, PlayerMgr::Lock/UnlockPlayerControls, and Carbonite-Teleport (ZERO RVAs)
                {
                    // g_ppInputMgr via UIMgr_OnKeyDown: 8B 0D ?? ?? ?? ?? 8B 01 8B 50 44 6A 66 FF D2
                    const uint8_t imPat[] = {0x8B, 0x0D, 0, 0, 0, 0, 0x8B, 0x01, 0x8B, 0x50, 0x44, 0x6A, 0x66, 0xFF, 0xD2};
                    const char* imMask = "xx????xxxxxxxxx";
                    if (uint8_t* m = FindPattern(textSec, imPat, imMask)) {
                        uint32_t imPtr = 0;
                        memcpy(&imPtr, m + 2, 4);
                        g_ppInputMgr = reinterpret_cast<void**>(static_cast<uintptr_t>(imPtr));
                        Logf("[SCAN] OK g_ppInputMgr @ %p", g_ppInputMgr);
                    }
                    // PlayerMgr::LockPlayerControls (0x0139B8D0): 83 3D ?? ?? ?? ?? 00 55 8B E9 74 ?? 53 8B 5C 24 0C
                    const uint8_t lpcPat[] = {0x83, 0x3D, 0, 0, 0, 0, 0x00, 0x55, 0x8B, 0xE9, 0x74, 0, 0x53, 0x8B, 0x5C, 0x24, 0x0C};
                    const char* lpcMask = "xx????xxxxx?xxxxx";
                    if (uint8_t* p = FindPattern(textSec, lpcPat, lpcMask)) {
                        void* tr = InstallTrampolineHook(p, 7, reinterpret_cast<void*>(&Hook_LockPlayerControls));
                        if (tr) {
                            g_origLockPlayerControls = reinterpret_cast<PFN_LockUnlockPlayerControls>(tr);
                            Logf("[PATCH] OK Hook_LockPlayerControls @ %p", p);
                        }
                        // UnlockPlayerControls follows right after (within +0x80..+0xB0): 55 57 8B 7C 24 0C 8B E9
                        for (size_t off = 0x70; off <= 0xC0; ++off) {
                            uint8_t* u = p + off;
                            if (u[0] == 0x55 && u[1] == 0x57 && u[2] == 0x8B && u[3] == 0x7C &&
                                u[4] == 0x24 && u[5] == 0x0C && u[6] == 0x8B && u[7] == 0xE9) {
                                void* tru = InstallTrampolineHook(u, 6, reinterpret_cast<void*>(&Hook_UnlockPlayerControls));
                                if (tru) {
                                    g_origUnlockPlayerControls = reinterpret_cast<PFN_LockUnlockPlayerControls>(tru);
                                    Logf("[PATCH] OK Hook_UnlockPlayerControls @ %p", u);
                                }
                                break;
                            }
                        }
                    }
                    // Carbonite-Teleport (0x01452CD0): 56 68 <"Carbonite-Teleport"> E8 ...
                    uint8_t* sCarbTp = findRawStr("Carbonite-Teleport");
                    if (sCarbTp) {
                        uint32_t a = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(sCarbTp));
                        for (size_t i = 1; i + 6 <= textSec.size; ++i) {
                            if (textSec.start[i] == 0x68 && textSec.start[i - 1] == 0x56 && textSec.start[i + 5] == 0xE8) {
                                uint32_t imm = 0;
                                memcpy(&imm, textSec.start + i + 1, 4);
                                if (imm == a) {
                                    uint8_t* p = textSec.start + i - 1;
                                    void* tr = InstallTrampolineHook(p, 6, reinterpret_cast<void*>(&Hook_CarboniteTeleport));
                                    if (tr) {
                                        g_origCarboniteTeleport = reinterpret_cast<PFN_CarboniteTeleport>(tr);
                                        Logf("[PATCH] OK Hook_CarboniteTeleport @ %p", p);
                                    }
                                    break;
                                }
                            }
                        }
                    }

                    // 14a. Dynamic scan for PropertyBag::GetInt (via "SFNetSyncType" XREF) and g_pNetCompId (via "ActorIsNetworked" XREF)
                    uint8_t* sSfNet = findRawStr("SFNetSyncType");
                    if (sSfNet) {
                        uint32_t a = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(sSfNet));
                        for (size_t i = 2; i + 12 <= textSec.size; ++i) {
                            if (textSec.start[i] == 0x68 && textSec.start[i + 5] == 0x8B &&
                                textSec.start[i + 6] == 0xC8 && textSec.start[i + 7] == 0xE8) {
                                uint32_t imm = 0;
                                memcpy(&imm, textSec.start + i + 1, 4);
                                if (imm == a) {
                                    int32_t rel = 0;
                                    memcpy(&rel, textSec.start + i + 8, 4);
                                    uint8_t* fnGetInt = textSec.start + i + 12 + rel;
                                    if (fnGetInt >= textSec.start && fnGetInt + 12 < textSec.start + textSec.size &&
                                        fnGetInt[0] == 0x8B && fnGetInt[1] == 0x44 && fnGetInt[2] == 0x24 && fnGetInt[3] == 0x0C &&
                                        fnGetInt[4] == 0x8B && fnGetInt[5] == 0x54 && fnGetInt[6] == 0x24 && fnGetInt[7] == 0x04) {
                                        void* tr = InstallTrampolineHook(fnGetInt, 8, reinterpret_cast<void*>(&Hook_PropBagGetInt));
                                        if (tr) {
                                            g_origPropBagGetInt = reinterpret_cast<PFN_PropBagGetInt>(tr);
                                            Logf("[PATCH] OK Hook_PropBagGetInt @ %p", fnGetInt);
                                        }
                                    }
                                    break;
                                }
                            }
                        }
                    }
                    uint8_t* sActNet = findRawStr("ActorIsNetworked");
                    if (sActNet) {
                        uint32_t a = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(sActNet));
                        for (size_t i = 6; i + 5 <= textSec.size; ++i) {
                            if (textSec.start[i] == 0x68 && textSec.start[i - 5] == 0x68) {
                                uint32_t imm = 0;
                                memcpy(&imm, textSec.start + i + 1, 4);
                                if (imm == a) {
                                    uint32_t fnAddr = 0;
                                    memcpy(&fnAddr, textSec.start + i - 4, 4);
                                    auto* fn = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(fnAddr));
                                    if (fn >= textSec.start && fn + 0x28 < textSec.start + textSec.size) {
                                        for (size_t k = 0x08; k <= 0x20; ++k) {
                                            if (fn[k] == 0x0F && fn[k + 1] == 0xB7 && fn[k + 2] == 0x0D) {
                                                uint32_t cidAddr = 0;
                                                memcpy(&cidAddr, fn + k + 3, 4);
                                                g_pNetCompId = reinterpret_cast<uint16_t*>(static_cast<uintptr_t>(cidAddr));
                                                Logf("[SCAN] OK g_pNetCompId @ %p", g_pNetCompId);
                                                break;
                                            }
                                        }
                                    }
                                    break;
                                }
                            }
                        }
                    }

                    // 14b. Dynamic scan for PropertyBag::GetBool (via "SyncHealth" XREF), PosQuantizer + UncompressPos, and SlaveMovCompId
                    uint8_t* sSyncH = findRawStr("SyncHealth");
                    if (sSyncH) {
                        uint32_t a = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(sSyncH));
                        for (size_t i = 4; i + 10 <= textSec.size; ++i) {
                            if (textSec.start[i] == 0x68 && textSec.start[i - 4] == 0x6A && textSec.start[i - 3] == 0x00 &&
                                textSec.start[i - 2] == 0x6A && textSec.start[i - 1] == 0x00 && textSec.start[i + 5] == 0xE8) {
                                uint32_t imm = 0;
                                memcpy(&imm, textSec.start + i + 1, 4);
                                if (imm == a) {
                                    int32_t rel = 0;
                                    memcpy(&rel, textSec.start + i + 6, 4);
                                    uint8_t* fnGetBool = textSec.start + i + 10 + rel;
                                    if (fnGetBool >= textSec.start && fnGetBool + 10 < textSec.start + textSec.size &&
                                        fnGetBool[0] == 0x8B && fnGetBool[1] == 0x44 && fnGetBool[2] == 0x24 && fnGetBool[3] == 0x0C &&
                                        fnGetBool[4] == 0x33 && fnGetBool[5] == 0xD2) {
                                        void* tr = InstallTrampolineHook(fnGetBool, 6, reinterpret_cast<void*>(&Hook_PropBagGetBool));
                                        if (tr) {
                                            g_origPropBagGetBool = reinterpret_cast<PFN_PropBagGetBool>(tr);
                                            Logf("[PATCH] OK Hook_PropBagGetBool @ %p", fnGetBool);
                                        }
                                    }
                                    break;
                                }
                            }
                        }
                    }
                    // PosQuantizer + UncompressPos via unique DOChar_vt0[+0x78] pattern
                    {
                        const uint8_t pqPat[] = {
                            0x0F, 0xB7, 0x8E, 0xC6, 0x06, 0x00, 0x00,
                            0x8B, 0x44, 0x24, 0x08,
                            0x0F, 0xB7, 0x96, 0xC4, 0x06, 0x00, 0x00,
                            0x50,
                            0x0F, 0xB7, 0x86, 0xC2, 0x06, 0x00, 0x00,
                            0x51,
                            0x8B, 0x0D, 0, 0, 0, 0,
                            0x52, 0x50, 0xE8
                        };
                        const char* pqMask = "xxxxxxxxxxxxxxxxxxxxxxxxxxxxx????xxx";
                        if (uint8_t* m = FindPattern(textSec, pqPat, pqMask)) {
                            uint32_t pqAddr = 0;
                            int32_t rel = 0;
                            memcpy(&pqAddr, m + 29, 4);
                            memcpy(&rel, m + 36, 4);
                            g_ppPosQuantizer = reinterpret_cast<void**>(static_cast<uintptr_t>(pqAddr));
                            g_fnUncompressPos = reinterpret_cast<PFN_UncompressPos>(m + 40 + rel);
                            Logf("[SCAN] OK PosQuantizer**=%p UncompressPos=%p", g_ppPosQuantizer, reinterpret_cast<void*>(g_fnUncompressPos));
                        }
                    }
                    // SlaveMovCompId via DOChar_Init2 pattern: 8D 8E A0 01 00 00 E8 ?? ?? ?? ?? 0F B7 15 ?? ?? ?? ?? 8B 40 04 52 50 E8
                    {
                        const uint8_t smPat[] = {
                            0x8D, 0x8E, 0xA0, 0x01, 0x00, 0x00,
                            0xE8, 0, 0, 0, 0,
                            0x0F, 0xB7, 0x15, 0, 0, 0, 0,
                            0x8B, 0x40, 0x04, 0x52, 0x50, 0xE8
                        };
                        const char* smMask = "xxxxxxx????xxx????xxxxxx";
                        if (uint8_t* m = FindPattern(textSec, smPat, smMask)) {
                            uint32_t smAddr = 0;
                            memcpy(&smAddr, m + 14, 4);
                            g_pSlaveMovCompId = reinterpret_cast<uint16_t*>(static_cast<uintptr_t>(smAddr));
                            Logf("[SCAN] OK g_pSlaveMovCompId @ %p", g_pSlaveMovCompId);
                        }
                    }
                    // Patch 14c: Dynamic AOB hooks for DeadReckoning::IsInSync, DO6B0_OnExtract, MasterMovSend, DO_DispatchUpd
                    {
                        const uint8_t isPat[] = {
                            0x83, 0xEC, 0x64, 0x55, 0x56, 0x8B, 0xF1, 0x8B, 0x8C, 0x24, 0x88, 0x00, 0x00, 0x00,
                            0xE8, 0, 0, 0, 0, 0x8B, 0xE8, 0x85, 0xED, 0x75, 0x19, 0xC6, 0x46
                        };
                        const char* isMask = "xxxxxxxxxxxxxxx????xxxxxxxx";
                        if (uint8_t* m = FindPattern(textSec, isPat, isMask)) {
                            int32_t relCfg = 0;
                            memcpy(&relCfg, m + 15, 4);
                            uint8_t* fnCfg = m + 19 + relCfg;
                            if (fnCfg >= textSec.start && fnCfg + 44 < textSec.start + textSec.size &&
                                fnCfg[33] == 0x0F && fnCfg[34] == 0xB7 && fnCfg[35] == 0x0D) {
                                g_fnGetMovUpdCfg = reinterpret_cast<PFN_GetMovUpdCfg>(fnCfg);
                                uint32_t cfgIdAddr = 0;
                                memcpy(&cfgIdAddr, fnCfg + 36, 4);
                                g_pMovUpdCfgCompId = reinterpret_cast<uint16_t*>(static_cast<uintptr_t>(cfgIdAddr));
                            }
                            uint8_t* fnIs = m - 0x15;
                            if (fnIs >= textSec.start && fnIs[0] == 0x64 && fnIs[1] == 0xA1 && fnIs[2] == 0x00 && fnIs[3] == 0x00) {
                                void* tr = InstallTrampolineHook(fnIs, 6, reinterpret_cast<void*>(&Hook_DeadReckIsInSync));
                                if (tr) {
                                    g_origDeadReckIsInSync = reinterpret_cast<PFN_DeadReckIsInSync>(tr);
                                    Logf("[PATCH] OK Hook_DeadReckIsInSync @ %p (GetCfg=%p cfgId*=%p)",
                                         fnIs, reinterpret_cast<void*>(g_fnGetMovUpdCfg), g_pMovUpdCfgCompId);
                                }
                            }
                        }
                        const uint8_t extPat[] = {
                            0x56, 0x8B, 0xF1, 0x8B, 0x4C, 0x24, 0x08, 0x8B, 0x01, 0x8B, 0x50, 0x08, 0xFF, 0xD2,
                            0x83, 0xE8, 0x06, 0x74, 0x05, 0x83, 0xE8, 0x02, 0x75, 0x2F, 0xC6, 0x46, 0x24, 0x01
                        };
                        if (uint8_t* p = FindPattern(textSec, extPat, "xxxxxxxxxxxxxxxxxxxxxxxxxxxx")) {
                            void* tr = InstallTrampolineHook(p, 7, reinterpret_cast<void*>(&Hook_DO6B0OnExtract));
                            if (tr) {
                                g_origDO6B0OnExtract = reinterpret_cast<PFN_DO6B0OnExtract>(tr);
                                Logf("[PATCH] OK Hook_DO6B0OnExtract @ %p", p);
                            }
                        }
                        const uint8_t mmsPat[] = {
                            0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF0, 0x81, 0xEC, 0xB4, 0x00, 0x00, 0x00,
                            0x53, 0x56, 0x8B, 0x75, 0x0C, 0x8B, 0x46, 0x04, 0x57, 0x8D, 0x4C, 0x24, 0x18, 0x51, 0x8B, 0x0D
                        };
                        if (uint8_t* p = FindPattern(textSec, mmsPat, "xxxxxxxxxxxxxxxxxxxxxxxxxxxx")) {
                            void* tr = InstallTrampolineHook(p, 6, reinterpret_cast<void*>(&Hook_MasterMovSend));
                            if (tr) {
                                g_origMasterMovSend = reinterpret_cast<PFN_MasterMovSend>(tr);
                                Logf("[PATCH] OK Hook_MasterMovSend @ %p", p);
                            }
                        }
                        const uint8_t dispPat[] = {
                            0x56, 0x57, 0x8B, 0xF9, 0x8D, 0x8F, 0x60, 0xFE, 0xFF, 0xFF, 0xE8, 0, 0, 0, 0,
                            0x8D, 0x8F, 0x60, 0xFE, 0xFF, 0xFF, 0xE8, 0, 0, 0, 0, 0x84, 0xC0, 0x74, 0x42, 0xF6, 0x87
                        };
                        if (uint8_t* p = FindPattern(textSec, dispPat, "xxxxxxxxxxx????xxxxxxx????xxxxxx")) {
                            void* tr = InstallTrampolineHook(p, 10, reinterpret_cast<void*>(&Hook_DODispatchUpd));
                            if (tr) {
                                g_origDODispatchUpd = reinterpret_cast<PFN_DODispatchUpd>(tr);
                                Logf("[PATCH] OK Hook_DODispatchUpd @ %p", p);
                            }
                        }
                    }
                    // Patch 14d: Unlock CCast::UpdateNetwork in Play Sets (CStage::Update skips NetworkComponent::Update when WorldIsPlayset == true!)
                    // Dynamic "WorldIsPlayset" XREF scan (ZERO hardcoded RVAs):
                    //   68 <"WorldIsPlayset"> E8 <GetBoolProp> 84 C0 [75 1F] 8B 96 C4 00 00 00 F3 0F 10 05
                    if (sWorldIsPs) {
                        uint32_t aWis = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(sWorldIsPs));
                        for (size_t i = 0; i + 24 <= textSec.size; ++i) {
                            if (textSec.start[i] == 0x68 &&
                                textSec.start[i + 5] == 0xE8 &&
                                textSec.start[i + 10] == 0x84 && textSec.start[i + 11] == 0xC0 &&
                                textSec.start[i + 12] == 0x75 && textSec.start[i + 13] == 0x1F &&
                                textSec.start[i + 14] == 0x8B && textSec.start[i + 15] == 0x96 &&
                                textSec.start[i + 16] == 0xC4 && textSec.start[i + 17] == 0x00 &&
                                textSec.start[i + 18] == 0x00 && textSec.start[i + 19] == 0x00) {
                                uint32_t imm = 0;
                                memcpy(&imm, textSec.start + i + 1, 4);
                                if (imm != aWis) continue;
                                uint8_t nops[2] = { 0x90, 0x90 };
                                if (WriteProtectedBytes(textSec.start + i + 12, nops, 2)) {
                                    Logf("[PATCH] OK Patch 14d PlaysetStageNetUpdate (NOP WorldIsPlayset skip of CCast::UpdateNetwork) @ %p",
                                         textSec.start + i + 12);
                                }
                                break;
                            }
                        }
                    }

                    // Patch 15c: Hook MissionManager::SetSelectedMission via "SelectedMissionSet" string XREF (ZERO hardcoded RVAs)
                    // Prologue: 83 EC 0C 53 8B 5C 24 14 56 8B F1 (0x3CA bytes before "SelectedMissionSet" push)
                    if (uint8_t* sSelMis = findRawStr("SelectedMissionSet")) {
                        uint32_t aSel = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(sSelMis));
                        for (size_t i = 0x500; i + 5 <= textSec.size; ++i) {
                            if (textSec.start[i] != 0x68) continue;
                            uint32_t imm = 0;
                            memcpy(&imm, textSec.start + i + 1, 4);
                            if (imm != aSel) continue;
                            for (size_t back = 0x100; back <= 0x480; ++back) {
                                uint8_t* p = textSec.start + i - back;
                                if (p[0] == 0x83 && p[1] == 0xEC && p[2] == 0x0C &&
                                    p[3] == 0x53 && p[4] == 0x8B && p[5] == 0x5C &&
                                    p[6] == 0x24 && p[7] == 0x14 && p[8] == 0x56 &&
                                    p[9] == 0x8B && p[10] == 0xF1) {
                                    void* tr = InstallTrampolineHook(p, 8, reinterpret_cast<void*>(&Hook_SetSelectedMission));
                                    if (tr) {
                                        g_origSetSelectedMission = reinterpret_cast<PFN_SetSelectedMission>(tr);
                                        Logf("[PATCH] OK Patch 15c Hook_SetSelectedMission @ %p", p);
                                    }
                                    break;
                                }
                            }
                            if (g_origSetSelectedMission) break;
                        }
                    }

                    // Patch 15d-1: Client local-only prop spawning in Meridian_Spawner + StageInitActor filter (ZERO hardcoded RVAs)
                    if (uint8_t* sCk = findRawStr("CreationKey")) {
                        uint32_t aCk = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(sCk));
                        for (size_t i = 2; i + 12 <= textSec.size; ++i) {
                            // 6A 00 68 <"CreationKey"> 8B CF E8 <ParamSet::GetString>
                            if (textSec.start[i - 2] == 0x6A && textSec.start[i - 1] == 0x00 &&
                                textSec.start[i] == 0x68 && textSec.start[i + 5] == 0x8B &&
                                textSec.start[i + 6] == 0xCF && textSec.start[i + 7] == 0xE8) {
                                uint32_t imm = 0;
                                memcpy(&imm, textSec.start + i + 1, 4);
                                if (imm != aCk) continue;
                                int32_t rel = 0;
                                memcpy(&rel, textSec.start + i + 8, 4);
                                g_fnParamSetGetStr = reinterpret_cast<PFN_ParamSetGetStr>(textSec.start + i + 7 + 5 + rel);
                                Logf("[SCAN] OK ParamSet::GetString @ %p", reinterpret_cast<void*>(g_fnParamSetGetStr));
                                break;
                            }
                        }
                    }
                    if (uint8_t* sInteracts = findRawStr("interacts")) {
                        uint32_t aInt = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(sInteracts));
                        for (size_t i = 0xD0; i + 5 <= textSec.size; ++i) {
                            if (textSec.start[i] != 0x68) continue;
                            uint32_t imm = 0;
                            memcpy(&imm, textSec.start + i + 1, 4);
                            if (imm != aInt) continue;
                            for (size_t back = 0x60; back <= 0xE0; ++back) {
                                uint8_t* p = textSec.start + i - back;
                                // StageInitActor prologue: 8B 44 24 04 56 50 E8 <GetActor> 8B F0 83 C4 04 85 F6
                                if (p[0] == 0x8B && p[1] == 0x44 && p[2] == 0x24 && p[3] == 0x04 &&
                                    p[4] == 0x56 && p[5] == 0x50 && p[6] == 0xE8 &&
                                    p[11] == 0x8B && p[12] == 0xF0 && p[13] == 0x83 && p[14] == 0xC4 && p[15] == 0x04) {
                                    void* tr = InstallTrampolineHook(p, 6, reinterpret_cast<void*>(&Hook_StageInitActor));
                                    if (tr) {
                                        g_origStageInitActor = reinterpret_cast<PFN_StageInitActor>(tr);
                                        Logf("[PATCH] OK Patch 15d Hook_StageInitActor @ %p", p);
                                    }
                                    break;
                                }
                            }
                            if (g_origStageInitActor) break;
                        }
                    }
                    if (uint8_t* sGhosted = findRawStr("_Ghosted")) {
                        uint32_t aGh = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(sGhosted));
                        for (size_t i = 0; i + 0x240 <= textSec.size; ++i) {
                            if (textSec.start[i] != 0x68) continue;
                            uint32_t imm = 0;
                            memcpy(&imm, textSec.start + i + 1, 4);
                            if (imm != aGh) continue;
                            uint8_t* isHostCall = nullptr;
                            uint8_t* asyncCall = nullptr;
                            uint8_t* syncCall = nullptr;
                            for (size_t j = 0x20; j <= 0x60; ++j) {
                                uint8_t* q = textSec.start + i + j;
                                // 8B 4E 08 E8 <IsHost> 3C 01 0F 85
                                if (q[0] == 0x8B && q[1] == 0x4E && q[2] == 0x08 && q[3] == 0xE8 &&
                                    q[8] == 0x3C && q[9] == 0x01 && q[10] == 0x0F && q[11] == 0x85) {
                                    isHostCall = q + 3;
                                    break;
                                }
                            }
                            if (isHostCall) {
                                for (size_t k = 0x80; k <= 0x200; ++k) {
                                    uint8_t* q = isHostCall + k;
                                    // Async call: E8 <rel32> 83 C4 2C EB
                                    if (!asyncCall && q[0] == 0xE8 && q[5] == 0x83 && q[6] == 0xC4 && q[7] == 0x2C && q[8] == 0xEB) {
                                        asyncCall = q;
                                    }
                                    // Sync call: E8 <rel32> 8B 40 04 83 C4 30
                                    if (!syncCall && q[0] == 0xE8 && q[5] == 0x8B && q[6] == 0x40 && q[7] == 0x04 &&
                                        q[8] == 0x83 && q[9] == 0xC4 && q[10] == 0x30) {
                                        syncCall = q;
                                    }
                                }
                            }
                            if (isHostCall && asyncCall && syncCall) {
                                int32_t relH = 0, relA = 0, relS = 0;
                                memcpy(&relH, isHostCall + 1, 4);
                                memcpy(&relA, asyncCall + 1, 4);
                                memcpy(&relS, syncCall + 1, 4);
                                g_fnOrigMeridianIsHost = reinterpret_cast<PFN_MeridianIsHost>(isHostCall + 5 + relH);
                                g_fnOrigStageSpawnAsync = reinterpret_cast<PFN_StageSpawnActorAsync>(asyncCall + 5 + relA);
                                g_fnOrigStageSpawnSync = reinterpret_cast<PFN_StageSpawnActorSync>(syncCall + 5 + relS);

                                int32_t newRelH = static_cast<int32_t>(reinterpret_cast<uint8_t*>(&Hook_MeridianSpawner_IsHost) - (isHostCall + 5));
                                int32_t newRelA = static_cast<int32_t>(reinterpret_cast<uint8_t*>(&Hook_MerSpawner_SpawnAsync) - (asyncCall + 5));
                                int32_t newRelS = static_cast<int32_t>(reinterpret_cast<uint8_t*>(&Hook_MerSpawner_SpawnSync) - (syncCall + 5));
                                bool okH = WriteProtectedBytes(isHostCall + 1, &newRelH, 4);
                                bool okA = WriteProtectedBytes(asyncCall + 1, &newRelA, 4);
                                bool okS = WriteProtectedBytes(syncCall + 1, &newRelS, 4);
                                Logf("[PATCH] OK Patch 15d Meridian_Spawner local props (IsHost=%d@%p Async=%d@%p Sync=%d@%p)",
                                     okH ? 1 : 0, isHostCall, okA ? 1 : 0, asyncCall, okS ? 1 : 0, syncCall);
                                break;
                            }
                        }
                    }

                    // Patch 15d-2: Resolve Blockhead/Movement comp IDs + SendAnimTreeEventStr + hook NpcMovCompUpdate (ZERO hardcoded RVAs)
                    if (uint8_t* sBhWalk = findRawStr("BH_GetWalkAnimEventName")) {
                        uint32_t aStr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(sBhWalk));
                        for (size_t i = 5; i + 5 <= textSec.size; ++i) {
                            if (textSec.start[i] == 0x68 && textSec.start[i - 5] == 0x68) {
                                uint32_t imm = 0;
                                memcpy(&imm, textSec.start + i + 1, 4);
                                if (imm != aStr) continue;
                                uint32_t fnAddr = 0;
                                memcpy(&fnAddr, textSec.start + i - 4, 4);
                                uint8_t* fn = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(fnAddr));
                                for (size_t j = 0; j + 6 <= 0x30; ++j) {
                                    if (fn[j] == 0x0F && fn[j + 1] == 0xB7 && fn[j + 2] == 0x0D) {
                                        uint32_t cidAddr = 0;
                                        memcpy(&cidAddr, fn + j + 3, 4);
                                        g_pBlockheadCompId = reinterpret_cast<uint16_t*>(static_cast<uintptr_t>(cidAddr));
                                        Logf("[SCAN] OK g_pBlockheadCompId @ %p", g_pBlockheadCompId);
                                        break;
                                    }
                                }
                                break;
                            }
                        }
                    }
                    if (uint8_t* sMovSpd = findRawStr("MovementGetSpeed")) {
                        uint32_t aStr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(sMovSpd));
                        for (size_t i = 5; i + 5 <= textSec.size; ++i) {
                            if (textSec.start[i] == 0x68 && textSec.start[i - 5] == 0x68) {
                                uint32_t imm = 0;
                                memcpy(&imm, textSec.start + i + 1, 4);
                                if (imm != aStr) continue;
                                uint32_t fnAddr = 0;
                                memcpy(&fnAddr, textSec.start + i - 4, 4);
                                uint8_t* fn = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(fnAddr));
                                for (size_t j = 0; j + 6 <= 0x25; ++j) {
                                    if (fn[j] == 0x0F && fn[j + 1] == 0xB7 && fn[j + 2] == 0x0D) {
                                        uint32_t cidAddr = 0;
                                        memcpy(&cidAddr, fn + j + 3, 4);
                                        g_pMovementCompId = reinterpret_cast<uint16_t*>(static_cast<uintptr_t>(cidAddr));
                                        Logf("[SCAN] OK g_pMovementCompId @ %p", g_pMovementCompId);
                                        break;
                                    }
                                }
                                break;
                            }
                        }
                    }
                    if (uint8_t* sAnimEv = findRawStr("SendAnimTreeEvent")) {
                        uint32_t aStr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(sAnimEv));
                        for (size_t i = 5; i + 5 <= textSec.size; ++i) {
                            if (textSec.start[i] == 0x68 && textSec.start[i - 5] == 0x68) {
                                uint32_t imm = 0;
                                memcpy(&imm, textSec.start + i + 1, 4);
                                if (imm != aStr) continue;
                                uint32_t fnAddr = 0;
                                memcpy(&fnAddr, textSec.start + i - 4, 4);
                                uint8_t* fn = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(fnAddr));
                                for (size_t j = 0x18; j + 9 <= 0x45; ++j) {
                                    // 6A 00 51 57 E8 <SendAnimTreeEventStr>
                                    if (fn[j] == 0x6A && fn[j + 1] == 0x00 && fn[j + 2] == 0x51 &&
                                        fn[j + 3] == 0x57 && fn[j + 4] == 0xE8) {
                                        int32_t rel = 0;
                                        memcpy(&rel, fn + j + 5, 4);
                                        g_fnSendAnimTreeEventStr = reinterpret_cast<PFN_SendAnimTreeEventStr>(fn + j + 4 + 5 + rel);
                                        Logf("[SCAN] OK SendAnimTreeEventStr @ %p", reinterpret_cast<void*>(g_fnSendAnimTreeEventStr));
                                        break;
                                    }
                                }
                                break;
                            }
                        }
                    }
                    // Patch 15f: Blockhead walk/idle anims are driven directly from Hook_DODispatchUpd (no extra hook needed)

                    // Patch 15g: LoadChoreography preload relax + ChoreoMgr/SX/BigButton diagnostics (ZERO hardcoded RVAs)
                    if (uint8_t* sLoadCho = findRawStr("LoadChoreography")) {
                        uint32_t aLoadCho = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(sLoadCho));
                        for (size_t i = 5; i + 5 <= textSec.size; ++i) {
                            if (textSec.start[i] == 0x68 && textSec.start[i - 5] == 0x68) {
                                uint32_t imm = 0;
                                memcpy(&imm, textSec.start + i + 1, 4);
                                if (imm != aLoadCho) continue;
                                uint32_t fnAddr = 0;
                                memcpy(&fnAddr, textSec.start + i - 4, 4);
                                g_origSxLoadChoreo = reinterpret_cast<PFN_SxLoadChoreo>(static_cast<uintptr_t>(fnAddr));
                                uint32_t hookAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&Hook_SxLoadChoreo));
                                bool okReg = WriteProtectedBytes(textSec.start + i - 4, &hookAddr, 4);
                                uint8_t* fn = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(fnAddr));
                                bool okCho = false;
                                for (size_t j = 0x70; j + 8 <= 0x110; ++j) {
                                    // 83 3D <g_pChoreoPreloadStrict> 00 74
                                    if (!g_pChoreoPreloadStrict && fn[j] == 0x83 && fn[j + 1] == 0x3D &&
                                        fn[j + 6] == 0x00 && fn[j + 7] == 0x74) {
                                        uint32_t strictAddr = 0;
                                        memcpy(&strictAddr, fn + j + 2, 4);
                                        g_pChoreoPreloadStrict = reinterpret_cast<uint32_t*>(static_cast<uintptr_t>(strictAddr));
                                    }
                                    // 56 8D 54 24 ?? 52 E8 <ChoreoMgr::LoadChoreography>
                                    if (!okCho && fn[j] == 0x56 && fn[j + 1] == 0x8D && fn[j + 2] == 0x54 &&
                                        fn[j + 3] == 0x24 && fn[j + 5] == 0x52 && fn[j + 6] == 0xE8) {
                                        int32_t rel = 0;
                                        memcpy(&rel, fn + j + 7, 4);
                                        g_origChoreoMgrLoad = reinterpret_cast<PFN_ChoreoMgrLoad>(fn + j + 6 + 5 + rel);
                                        int32_t newRel = static_cast<int32_t>(
                                            reinterpret_cast<uint8_t*>(&Hook_ChoreoMgrLoad) - (fn + j + 6 + 5));
                                        okCho = WriteProtectedBytes(fn + j + 7, &newRel, 4);
                                    }
                                }
                                Logf("[PATCH] OK Patch 15g LoadChoreography (reg=%d@%p strict=%p cho=%d)",
                                     okReg ? 1 : 0, reinterpret_cast<void*>(g_origSxLoadChoreo),
                                     reinterpret_cast<void*>(g_pChoreoPreloadStrict), okCho ? 1 : 0);
                                break;
                            }
                        }
                    }
                    if (uint8_t* sScriptName = findRawStr("ScriptName")) {
                        uint32_t aSN = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(sScriptName));
                        for (size_t i = 0; i + 0x90 <= textSec.size; ++i) {
                            if (textSec.start[i] != 0x68) continue;
                            uint32_t imm = 0;
                            memcpy(&imm, textSec.start + i + 1, 4);
                            if (imm != aSN) continue;
                            for (size_t j = 0x50; j + 8 <= 0x88; ++j) {
                                uint8_t* q = textSec.start + i + j;
                                // 6A 02 52 E8 <StartSxScript>
                                if (q[0] == 0x6A && q[1] == 0x02 && q[2] == 0x52 && q[3] == 0xE8) {
                                    int32_t rel = 0;
                                    memcpy(&rel, q + 4, 4);
                                    g_origStartSxScript = reinterpret_cast<PFN_StartSxScript>(q + 3 + 5 + rel);
                                    int32_t newRel = static_cast<int32_t>(
                                        reinterpret_cast<uint8_t*>(&Hook_StartSxScript) - (q + 3 + 5));
                                    bool okSx = WriteProtectedBytes(q + 4, &newRel, 4);
                                    // Patch 19a: Extract g_pScriptCompId right after call StartSxScript (0F B7 05 <addr>)
                                    for (size_t m = 0x08; m + 7 <= 0x38; ++m) {
                                        uint8_t* r = (q + 3) + m;
                                        if (r[0] == 0x0F && r[1] == 0xB7 && (r[2] == 0x05 || r[2] == 0x0D || r[2] == 0x15)) {
                                            uint32_t cidAddr = 0;
                                            memcpy(&cidAddr, r + 3, 4);
                                            g_pScriptCompId = reinterpret_cast<uint16_t*>(static_cast<uintptr_t>(cidAddr));
                                            break;
                                        }
                                    }
                                    Logf("[PATCH] OK Patch 15g/19a StartSxScript (ok=%d@%p scriptCid*=%p)",
                                         okSx ? 1 : 0, q + 3, g_pScriptCompId);
                                    break;
                                }
                            }
                            if (g_origStartSxScript) break;
                        }
                    }
                    if (uint8_t* sBigBtn = findRawStr("big button")) {
                        uint32_t aBB = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(sBigBtn));
                        for (size_t i = 0x100; i + 5 <= textSec.size; ++i) {
                            if (textSec.start[i] != 0x68) continue;
                            uint32_t imm = 0;
                            memcpy(&imm, textSec.start + i + 1, 4);
                            if (imm != aBB) continue;
                            // Scan backward for SEH prologue: 64 A1 00 00 00 00 6A FF
                            uint8_t* cbFn = nullptr;
                            for (size_t b = 0x80; b <= 0x110; ++b) {
                                uint8_t* q = textSec.start + i - b;
                                if (q[0] == 0x64 && q[1] == 0xA1 && q[2] == 0x00 && q[3] == 0x00 &&
                                    q[4] == 0x00 && q[5] == 0x00 && q[6] == 0x6A && q[7] == 0xFF) {
                                    cbFn = q;
                                    break;
                                }
                            }
                            if (cbFn) {
                                uint32_t cbAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(cbFn));
                                for (size_t k = 0; k + 5 <= textSec.size; ++k) {
                                    if (textSec.start[k] != 0x68) continue;
                                    uint32_t cImm = 0;
                                    memcpy(&cImm, textSec.start + k + 1, 4);
                                    if (cImm != cbAddr) continue;
                                    g_origBigButtonNetCb = reinterpret_cast<PFN_BigButtonNetCb>(cbFn);
                                    uint32_t hkAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&Hook_BigButtonNetCb));
                                    bool okBB = WriteProtectedBytes(textSec.start + k + 1, &hkAddr, 4);
                                    Logf("[PATCH] OK Patch 15g BigButtonNetCb (ok=%d fn=%p reg=%p)",
                                         okBB ? 1 : 0, cbFn, textSec.start + k);
                                    break;
                                }
                            }
                            if (g_origBigButtonNetCb) break;
                        }
                    }

                    // Patch 16: Dynamic AOB hooks for SerializerMgr (SerializeGroup, DeserializeGroup, FlushPending->FreeStream),
                    // BigButton::Serialize, and ChoreoMgr::FireImpulse (ZERO hardcoded RVAs)
                    {
                        // 1. SerializerMgr::SerializeGroup (7 stolen bytes)
                        const uint8_t serGrpPat[] = {
                            0x51, 0x53, 0x55, 0x8B, 0x6C, 0x24, 0x10, 0x57, 0x8B, 0xF9,
                            0x8B, 0x4F, 0x38, 0xC1, 0xE5, 0x05, 0x8B, 0x44, 0x29, 0x0C,
                            0x03, 0xCD, 0x85, 0xC0, 0x74, 0x0A, 0x0F, 0xB7, 0x50, 0x02
                        };
                        if (uint8_t* p = FindPattern(textSec, serGrpPat, "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxx")) {
                            void* tr = InstallTrampolineHook(p, 7, reinterpret_cast<void*>(&Hook_SerSerializeGroup));
                            if (tr) {
                                g_origSerSerializeGroup = reinterpret_cast<PFN_SerSerializeGroup>(tr);
                                Logf("[PATCH] OK Patch 16 Hook_SerSerializeGroup @ %p", p);
                            }
                        }

                        // 2. SerializerMgr::FlushPending -> resolve g_fnFreeBitStream (call at +0xDC after prologue)
                        const uint8_t flushPat[] = {
                            0x83, 0xEC, 0x08, 0x53, 0x55, 0x56, 0x8B, 0xF1,
                            0x8B, 0xAE, 0x60, 0x80, 0x00, 0x00, 0x57, 0x83,
                            0xCB, 0xFF, 0x33, 0xFF, 0x85, 0xED, 0x74, 0x2A
                        };
                        if (uint8_t* pFl = FindPattern(textSec, flushPat, "xxxxxxxxxxxxxxxxxxxxxxxx")) {
                            // Scan within FlushPending (+0xC0..+0xF0) for: 85 C9 74 07 6A 00 E8 <FreeBitStream>
                            for (size_t k = 0xB0; k + 12 <= 0xF8; ++k) {
                                if (pFl[k] == 0x85 && pFl[k + 1] == 0xC9 && pFl[k + 2] == 0x74 &&
                                    pFl[k + 4] == 0x6A && pFl[k + 5] == 0x00 && pFl[k + 6] == 0xE8) {
                                    int32_t rel = 0;
                                    memcpy(&rel, pFl + k + 7, 4);
                                    g_fnFreeBitStream = reinterpret_cast<PFN_FreeBitStream>(pFl + k + 6 + 5 + rel);
                                    Logf("[SCAN] OK Patch 16 g_fnFreeBitStream @ %p (via FlushPending @ %p)",
                                         reinterpret_cast<void*>(g_fnFreeBitStream), pFl);
                                    break;
                                }
                            }
                        }

                        // 3. SerializerMgr::DeserializeGroup (8 stolen bytes) + resolve FindGroupIdx & BitStream helpers
                        const uint8_t deserPat[] = {
                            0x83, 0xEC, 0x08, 0x56, 0x8B, 0x74, 0x24, 0x14, 0x8B, 0x06,
                            0x57, 0x8B, 0xF9, 0x8D, 0x4C, 0x24, 0x18, 0x51, 0x8B, 0x0D,
                            0, 0, 0, 0, 0x8D, 0x54, 0x24, 0x0C, 0x52, 0x89, 0x44, 0x24
                        };
                        if (uint8_t* pDe = FindPattern(textSec, deserPat, "xxxxxxxxxxxxxxxxxxxx????xxxxxxxx")) {
                            if (pDe[0x3B] == 0xE8 && pDe[0x6F] == 0xE8 && pDe[0x7D] == 0xE8 && pDe[0x90] == 0xE8) {
                                int32_t rFind = 0, rTB = 0, rRB = 0, rTE = 0;
                                memcpy(&rFind, pDe + 0x3C, 4);
                                memcpy(&rTB, pDe + 0x70, 4);
                                memcpy(&rRB, pDe + 0x7E, 4);
                                memcpy(&rTE, pDe + 0x91, 4);
                                g_fnSerFindGroupIdx = reinterpret_cast<PFN_SerFindGroupIdx>(pDe + 0x3B + 5 + rFind);
                                g_fnBitStreamTagBegin = reinterpret_cast<PFN_BitStreamTag>(pDe + 0x6F + 5 + rTB);
                                g_fnBitStreamReadBits = reinterpret_cast<PFN_BitStreamReadBits>(pDe + 0x7D + 5 + rRB);
                                g_fnBitStreamTagEnd = reinterpret_cast<PFN_BitStreamTag>(pDe + 0x90 + 5 + rTE);
                            }
                            if (pDe[0x10C] == 0xE8) {
                                int32_t rLk = 0;
                                memcpy(&rLk, pDe + 0x10D, 4);
                                g_fnSerLookupCb = reinterpret_cast<PFN_SerLookupCb>(pDe + 0x10C + 5 + rLk);
                            }
                            void* tr = InstallTrampolineHook(pDe, 8, reinterpret_cast<void*>(&Hook_SerDeserializeGroup));
                            if (tr) {
                                g_origSerDeserializeGroup = reinterpret_cast<PFN_SerDeserializeGroup>(tr);
                                Logf("[PATCH] OK Patch 16 Hook_SerDeserializeGroup @ %p (Find=%p RB=%p Free=%p Lk=%p)",
                                     pDe, reinterpret_cast<void*>(g_fnSerFindGroupIdx),
                                     reinterpret_cast<void*>(g_fnBitStreamReadBits),
                                     reinterpret_cast<void*>(g_fnFreeBitStream),
                                     reinterpret_cast<void*>(g_fnSerLookupCb));
                            }
                        }

                        // 4. BigButton::Serialize (7 stolen bytes) + extract g_pBigButtonCompId & g_fnBigButtonActivate
                        const uint8_t bbSerPat[] = {
                            0x0F, 0xB7, 0x05, 0, 0, 0, 0, 0x53, 0x55, 0x56, 0x57, 0x8B, 0xE9,
                            0x8B, 0x4D, 0x00, 0x50, 0x51, 0xE8, 0, 0, 0, 0, 0x8B, 0xF8,
                            0x83, 0xC4, 0x08, 0xB3, 0x01, 0x85, 0xFF
                        };
                        if (uint8_t* pBB = FindPattern(textSec, bbSerPat, "xxx????xxxxxxxxxxxx????xxxxxxxxx")) {
                            uint32_t cidAddr = 0;
                            memcpy(&cidAddr, pBB + 3, 4);
                            g_pBigButtonCompId = reinterpret_cast<uint16_t*>(static_cast<uintptr_t>(cidAddr));
                            // Patch 17a: Extract BigButton::Activate call at +0x70 (8B CF E8 <rel32>)
                            if (pBB[0x6E] == 0x8B && pBB[0x6F] == 0xCF && pBB[0x70] == 0xE8) {
                                int32_t rAct = 0;
                                memcpy(&rAct, pBB + 0x71, 4);
                                g_fnBigButtonActivate = reinterpret_cast<PFN_BigButtonActivate>(pBB + 0x70 + 5 + rAct);
                            }
                            void* tr = InstallTrampolineHook(pBB, 7, reinterpret_cast<void*>(&Hook_BigButtonSer));
                            if (tr) {
                                g_origBigButtonSer = reinterpret_cast<PFN_BigButtonSer>(tr);
                                Logf("[PATCH] OK Patch 16/17a Hook_BigButtonSer @ %p (cid*=%p Act=%p)",
                                     pBB, g_pBigButtonCompId, reinterpret_cast<void*>(g_fnBigButtonActivate));
                            }
                        }

                        // 5. ChoreoMgr::FireImpulse (7 stolen bytes) + extract g_fnChoreoFindByHandle
                        const uint8_t choFirePat[] = {
                            0x8B, 0x44, 0x24, 0x04, 0x6A, 0x01, 0x50, 0xE8, 0, 0, 0, 0,
                            0x85, 0xC0, 0x74, 0x14, 0x8B, 0x4C, 0x24, 0x0C, 0x8B, 0x54, 0x24, 0x08
                        };
                        if (uint8_t* pCF = FindPattern(textSec, choFirePat, "xxxxxxxx????xxxxxxxxxxxx")) {
                            int32_t rFind = 0;
                            memcpy(&rFind, pCF + 8, 4);
                            g_fnChoreoFindByHandle = reinterpret_cast<PFN_ChoreoFindByHandle>(pCF + 7 + 5 + rFind);
                            void* tr = InstallTrampolineHook(pCF, 7, reinterpret_cast<void*>(&Hook_ChoreoFireImpulse));
                            if (tr) {
                                g_origChoreoFireImpulse = reinterpret_cast<PFN_ChoreoFireImpulse>(tr);
                                Logf("[PATCH] OK Patch 16/17e Hook_ChoreoFireImpulse @ %p (Find=%p)",
                                     pCF, reinterpret_cast<void*>(g_fnChoreoFindByHandle));
                            }
                        }

                        // 6. Patch 17d + 18c: SerializerMgr::OnPacketRecv (7 stolen bytes) + OnPacketHeader call hook + SerCompMap
                        const uint8_t pktRecvPat[] = {
                            0x51, 0x8B, 0x44, 0x24, 0x08, 0x53, 0x55, 0x6A, 0x00, 0x6A, 0x00,
                            0x8B, 0xD9, 0x50, 0x8D, 0x4C, 0x24, 0x17, 0x51, 0x8B, 0xCB
                        };
                        if (uint8_t* pPR = FindPattern(textSec, pktRecvPat, "xxxxxxxxxxxxxxxxxxxxx")) {
                            bool okHdr = false;
                            if (pPR[0x1A] == 0xE8) {
                                int32_t rHdr = 0;
                                memcpy(&rHdr, pPR + 0x1B, 4);
                                uint8_t* pHdr = pPR + 0x1A + 5 + rHdr;
                                g_origSerOnPacketHeader = reinterpret_cast<PFN_SerOnPacketHeader>(pHdr);
                                int32_t newHdrRel = static_cast<int32_t>(
                                    reinterpret_cast<uint8_t*>(&Hook_SerOnPacketHeader) - (pPR + 0x1A + 5));
                                okHdr = WriteProtectedBytes(pPR + 0x1B, &newHdrRel, 4);
                                // Inside OnPacketHeader: +0x10: 8B 0D <g_ppSerCompMap>, +0x1F: E8 <g_fnSerCompFind>
                                if (pHdr[0x10] == 0x8B && pHdr[0x11] == 0x0D && pHdr[0x1F] == 0xE8) {
                                    uint32_t mapAddr = 0;
                                    int32_t rFindC = 0;
                                    memcpy(&mapAddr, pHdr + 0x12, 4);
                                    memcpy(&rFindC, pHdr + 0x20, 4);
                                    g_ppSerCompMap = reinterpret_cast<void**>(static_cast<uintptr_t>(mapAddr));
                                    g_fnSerCompFind = reinterpret_cast<PFN_SerCompFind>(pHdr + 0x1F + 5 + rFindC);
                                }
                            }
                            void* tr = InstallTrampolineHook(pPR, 7, reinterpret_cast<void*>(&Hook_SerOnPacketRecv));
                            if (tr) {
                                g_origSerOnPacketRecv = reinterpret_cast<PFN_SerOnPacketRecv>(tr);
                                Logf("[PATCH] OK Patch 17d/18c Hook_SerOnPacketRecv @ %p (hdr=%d map*=%p Find=%p)",
                                     pPR, okHdr ? 1 : 0, reinterpret_cast<void*>(g_ppSerCompMap), reinterpret_cast<void*>(g_fnSerCompFind));
                            }
                        }

                        // 7. Patch 17e: Choreo::PlaceAnchor (6 stolen bytes) + extract g_fnChoreoFindAnchor
                        const uint8_t placeAncPat[] = {
                            0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF0, 0x8B, 0x45, 0x08, 0x81, 0xEC,
                            0xF8, 0x00, 0x00, 0x00, 0x56, 0x57, 0x50, 0xE8, 0, 0, 0, 0, 0x8B, 0xF0, 0x85, 0xF6
                        };
                        if (uint8_t* pPA = FindPattern(textSec, placeAncPat, "xxxxxxxxxxxxxxxxxxx????xxxx")) {
                            int32_t rAnc = 0;
                            memcpy(&rAnc, pPA + 0x13, 4);
                            g_fnChoreoFindAnchor = reinterpret_cast<PFN_ChoreoFindAnchor>(pPA + 0x12 + 5 + rAnc);
                            void* tr = InstallTrampolineHook(pPA, 6, reinterpret_cast<void*>(&Hook_ChoreoPlaceAnchor));
                            if (tr) {
                                g_origChoreoPlaceAnchor = reinterpret_cast<PFN_ChoreoPlaceAnchor>(tr);
                                Logf("[PATCH] OK Patch 17e Hook_ChoreoPlaceAnchor @ %p (FindAnc=%p)",
                                     pPA, reinterpret_cast<void*>(g_fnChoreoFindAnchor));
                            }
                        }

                        // 8. Patch 17c: Resolve NetMgr::GetLocalStationId via ClientInvSync send site
                        const uint8_t invSyncPat[] = {
                            0x8B, 0x0D, 0, 0, 0, 0, 0x8B, 0x11, 0x8B, 0x82, 0xDC, 0x01, 0x00, 0x00,
                            0x6A, 0x04, 0xFF, 0xD0, 0x8B, 0x0D, 0, 0, 0, 0, 0x8B, 0xF0, 0xE8
                        };
                        if (uint8_t* pIS = FindPattern(textSec, invSyncPat, "xx????xxxxxxxxxxxxxx????xxx")) {
                            int32_t rSid = 0;
                            memcpy(&rSid, pIS + 0x1B, 4);
                            g_fnGetLocalStationId = reinterpret_cast<PFN_GetLocalStationId>(pIS + 0x1A + 5 + rSid);
                            Logf("[SCAN] OK Patch 17c g_fnGetLocalStationId @ %p",
                                 reinterpret_cast<void*>(g_fnGetLocalStationId));
                        }

                        // 9. Patch 19b-1: SpawnActorNode::OnSpawn KeepActorAlive gate -> allow Client local-only mission props!
                        const uint8_t sanIsHostPat[] = {
                            0x8B, 0x55, 0x00, 0x8B, 0x42, 0x14, 0x8B, 0xCD, 0xFF, 0xD0, 0x84, 0xC0, 0x75, 0x20
                        };
                        if (uint8_t* pSan = FindPattern(textSec, sanIsHostPat, "xxxxxxxxxxxxxx")) {
                            uint8_t* pIsHost7 = pSan + 3; // 8B 42 14 8B CD FF D0 (7 bytes)
                            uint8_t* pSanAsync = nullptr;
                            uint8_t* pSanSync = nullptr;
                            for (size_t k = 0x280; k + 12 <= 0x300; ++k) {
                                uint8_t* q = pIsHost7 + k;
                                // 50 E8 <Stage::SpawnActorAsync> 83 C4 28 8B CF
                                if (q[0] == 0x50 && q[1] == 0xE8 && q[6] == 0x83 && q[7] == 0xC4 &&
                                    q[8] == 0x28 && q[9] == 0x8B && q[10] == 0xCF) {
                                    pSanAsync = q + 1;
                                    break;
                                }
                            }
                            for (size_t k = 0x380; k + 12 <= 0x3F0; ++k) {
                                uint8_t* q = pIsHost7 + k;
                                // 50 E8 <Stage::SpawnActorSync> 83 C4 2C 85 C0
                                if (q[0] == 0x50 && q[1] == 0xE8 && q[6] == 0x83 && q[7] == 0xC4 &&
                                    q[8] == 0x2C && q[9] == 0x85 && q[10] == 0xC0) {
                                    pSanSync = q + 1;
                                    break;
                                }
                            }
                            if (pSanAsync && pSanSync) {
                                int32_t rAsync = 0, rSync = 0;
                                memcpy(&rAsync, pSanAsync + 1, 4);
                                memcpy(&rSync, pSanSync + 1, 4);
                                g_fnSpawnNodeOrigAsync = pSanAsync + 5 + rAsync;
                                g_fnSpawnNodeOrigSync = pSanSync + 5 + rSync;

                                int32_t newRelAsync = static_cast<int32_t>(
                                    reinterpret_cast<uint8_t*>(&Hook_SpawnActorNode_SpawnAsync_Naked) - (pSanAsync + 5));
                                int32_t newRelSync = static_cast<int32_t>(
                                    reinterpret_cast<uint8_t*>(&Hook_SpawnActorNode_SpawnSync_Naked) - (pSanSync + 5));
                                bool okA = WriteProtectedBytes(pSanAsync + 1, &newRelAsync, 4);
                                bool okS = WriteProtectedBytes(pSanSync + 1, &newRelSync, 4);

                                // Replace 7 bytes (8B 42 14 8B CD FF D0) with: 8B CD E8 <rel32 Hook_SpawnActorNode_IsHost>
                                uint8_t patch7[7]{ 0x8B, 0xCD, 0xE8, 0, 0, 0, 0 };
                                int32_t newRelH = static_cast<int32_t>(
                                    reinterpret_cast<uint8_t*>(&Hook_SpawnActorNode_IsHost) - (pIsHost7 + 7));
                                memcpy(patch7 + 3, &newRelH, 4);
                                bool okH = (okA && okS) ? WriteProtectedBytes(pIsHost7, patch7, 7) : false;
                                Logf("[PATCH] OK Patch 19b-1 SpawnActorNode local props (IsHost=%d@%p Async=%d@%p Sync=%d@%p)",
                                     okH ? 1 : 0, pIsHost7, okA ? 1 : 0, pSanAsync, okS ? 1 : 0, pSanSync);
                            }
                        }

                        // 10. Patch 19b-2: Resolve MeridianNodeSerThunk & SpawnActorNode::Serialize for SerializerMgr compaction
                        const uint8_t merThunkPat[] = {
                            0x8B, 0x01, 0x8B, 0x54, 0x24, 0x08, 0x8B, 0x40, 0x60, 0x52, 0xFF, 0xD0, 0xC2, 0x08, 0x00
                        };
                        if (uint8_t* pMT = FindPattern(textSec, merThunkPat, "xxxxxxxxxxxxxxx")) {
                            g_fnMeridianNodeSerThunk = pMT;
                        }
                        const uint8_t sanSerPat[] = {
                            0x83, 0xEC, 0x28, 0x0F, 0x57, 0xC0, 0x57, 0x8B, 0xF9, 0x66, 0x83, 0x7F, 0x0E, 0x01
                        };
                        if (uint8_t* pSS = FindPattern(textSec, sanSerPat, "xxxxxxxxxxxxxx")) {
                            g_fnSpawnActorNodeSer = pSS;
                            void* trSan = InstallTrampolineHook(pSS, 6, reinterpret_cast<void*>(&Hook_SpawnActorNodeSer));
                            if (trSan) g_origSpawnActorNodeSer = reinterpret_cast<PFN_SpawnActorNodeSer>(trSan);
                        }
                        Logf("[SCAN] OK Patch 19b-2/21d MerSerThunk=%p SpawnActorNodeSer=%p(hook=%d)",
                             g_fnMeridianNodeSerThunk, g_fnSpawnActorNodeSer, g_origSpawnActorNodeSer ? 1 : 0);

                        // 11. Patch 19c: Fix TagManager Host recording (StationCount<=1) & Client HostLateJoinTag application
                        if (uint8_t* sHlj = findRawStr("HostLateJoinTag")) {
                            uint32_t aHlj = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(sHlj));
                            for (size_t i = 0; i + 0x90 <= textSec.size; ++i) {
                                if (textSec.start[i] != 0x68) continue;
                                uint32_t imm = 0;
                                memcpy(&imm, textSec.start + i + 1, 4);
                                if (imm != aHlj) continue;
                                // Scan forward +0x38..+0x70 for: 8B 35 <g_ppTagManager> E8 <GetBuf> 50 8B CE E8 <DeserializeLateJoin>
                                for (size_t k = 0x38; k + 20 <= 0x78; ++k) {
                                    uint8_t* q = textSec.start + i + k;
                                    if (q[0] == 0x8B && q[1] == 0x35 && q[6] == 0xE8 &&
                                        q[11] == 0x50 && q[12] == 0x8B && q[13] == 0xCE && q[14] == 0xE8) {
                                        uint32_t tmAddr = 0;
                                        int32_t rDes = 0;
                                        memcpy(&tmAddr, q + 2, 4);
                                        memcpy(&rDes, q + 15, 4);
                                        g_ppTagManager = reinterpret_cast<void**>(static_cast<uintptr_t>(tmAddr));
                                        g_origTagMgrDeserializeLateJoin =
                                            reinterpret_cast<PFN_TagMgrDeserializeLateJoin>(q + 14 + 5 + rDes);
                                        int32_t newRel = static_cast<int32_t>(
                                            reinterpret_cast<uint8_t*>(&Hook_TagMgrDeserializeLateJoin) - (q + 14 + 5));
                                        bool okDes = WriteProtectedBytes(q + 15, &newRel, 4);
                                        Logf("[PATCH] OK Patch 19c HostLateJoinTag (ok=%d@%p tagMgr*=%p orig=%p)",
                                             okDes ? 1 : 0, q + 14, reinterpret_cast<void*>(g_ppTagManager),
                                             reinterpret_cast<void*>(g_origTagMgrDeserializeLateJoin));
                                        break;
                                    }
                                }
                                if (g_origTagMgrDeserializeLateJoin) break;
                            }
                        }
                        // Patch 19g-1: Iterate ALL occurrences of "MissionTagSync" in .rdata (first copy at 0x1CD4B4F has 0 XREFs;
                        // second copy at 0x1CD4B60 is the real string used by TagManager::RecordAndSendNetworkTag!)
                        {
                            const char* kMts = "MissionTagSync";
                            const size_t kMtsLen = 15; // including NUL
                            for (size_t sOff = 0; !g_origTagMgrSendNetTag && sOff + kMtsLen <= rdataSec.size; ++sOff) {
                                if (memcmp(rdataSec.start + sOff, kMts, kMtsLen) != 0) continue;
                                uint32_t aMts = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(rdataSec.start + sOff));
                                for (size_t i = 0x1B0; i + 10 <= textSec.size; ++i) {
                                    // 68 <"MissionTagSync"> 8B CE E8 <MsgDispSend> inside TagManager::RecordAndSendNetworkTag
                                    if (textSec.start[i] != 0x68 || textSec.start[i + 5] != 0x8B ||
                                        textSec.start[i + 6] != 0xCE || textSec.start[i + 7] != 0xE8) {
                                        continue;
                                    }
                                    uint32_t imm = 0;
                                    memcpy(&imm, textSec.start + i + 1, 4);
                                    if (imm != aMts) continue;
                                    uint8_t* fnStart = nullptr;
                                    for (size_t b = 0x180; b <= 0x1B0; ++b) {
                                        uint8_t* q = textSec.start + i - b;
                                        if (q[0] == 0x64 && q[1] == 0xA1 && q[2] == 0x00 && q[3] == 0x00 &&
                                            q[4] == 0x00 && q[5] == 0x00 && q[6] == 0x6A && q[7] == 0xFF) {
                                            fnStart = q;
                                            break;
                                        }
                                    }
                                    if (fnStart) {
                                        PFN_TagMgrRecordLateJoin candRec = nullptr;
                                        PFN_TagMgrRemoveLateJoin candRem = nullptr;
                                        for (size_t k = 0xE0; k + 12 <= 0x150; ++k) {
                                            uint8_t* q = fnStart + k;
                                            // 57 52 8B CD E8 <RecordLateJoin>
                                            if (!candRec && q[0] == 0x57 && q[1] == 0x52 &&
                                                q[2] == 0x8B && q[3] == 0xCD && q[4] == 0xE8) {
                                                int32_t rel = 0;
                                                memcpy(&rel, q + 5, 4);
                                                candRec = reinterpret_cast<PFN_TagMgrRecordLateJoin>(q + 4 + 5 + rel);
                                            }
                                            // 57 50 8B CD E8 <RemoveLateJoin>
                                            if (!candRem && q[0] == 0x57 && q[1] == 0x50 &&
                                                q[2] == 0x8B && q[3] == 0xCD && q[4] == 0xE8) {
                                                int32_t rel = 0;
                                                memcpy(&rel, q + 5, 4);
                                                candRem = reinterpret_cast<PFN_TagMgrRemoveLateJoin>(q + 4 + 5 + rel);
                                            }
                                        }
                                        // Patch 19h-1: Skip DOLevel::SendMissionTag (0x00A67D80, has no Rec/Rem);
                                        // only hook TagManager::RecordAndSendNetworkTag (0x014A9070, has both Rec & Rem)!
                                        if (candRec && candRem) {
                                            g_fnTagMgrRecordLateJoin = candRec;
                                            g_fnTagMgrRemoveLateJoin = candRem;
                                            void* tr = InstallTrampolineHook(fnStart, 6, reinterpret_cast<void*>(&Hook_TagMgrSendNetTag));
                                            if (tr) {
                                                g_origTagMgrSendNetTag = reinterpret_cast<PFN_TagMgrSendNetTag>(tr);
                                                Logf("[PATCH] OK Patch 19c/19h-1 Hook_TagMgrSendNetTag @ %p (Rec=%p Rem=%p)",
                                                     fnStart, reinterpret_cast<void*>(g_fnTagMgrRecordLateJoin),
                                                     reinterpret_cast<void*>(g_fnTagMgrRemoveLateJoin));
                                            }
                                            break;
                                        }
                                    }
                                }
                            }
                        }

                        // Patch 19g-2: Hook SerializerMgr::AddCallback so async-spawned Client actors whose parent
                        // SerComp already has [comp+8]!=0 can still register callbacks into pending deferred groups!
                        const uint8_t serAddCbPat[] = {
                            0x56, 0x8B, 0xF1, 0x8B, 0x4C, 0x24, 0x10, 0x85, 0xC9, 0x74, 0x34,
                            0x8B, 0x01, 0x8B, 0x50, 0x10, 0xFF, 0xD2, 0x84, 0xC0, 0x74, 0x29, 0x8B, 0x44, 0x24, 0x14
                        };
                        if (uint8_t* pAddCb = FindPattern(textSec, serAddCbPat, "xxxxxxxxxxxxxxxxxxxxxxxxxx")) {
                            if (pAddCb[0x24] == 0xE8) {
                                int32_t rCur = 0;
                                memcpy(&rCur, pAddCb + 0x25, 4);
                                g_fnSerGetCurrentGroupId = reinterpret_cast<PFN_SerGetCurrentGroupId>(pAddCb + 0x24 + 5 + rCur);
                            }
                            void* tr = InstallTrampolineHook(pAddCb, 7, reinterpret_cast<void*>(&Hook_SerAddCallback));
                            if (tr) {
                                g_origSerAddCallback = reinterpret_cast<PFN_SerAddCallback>(tr);
                                Logf("[PATCH] OK Patch 19g-2 Hook_SerAddCallback @ %p", pAddCb);
                            }
                        }
                        // Resolve Client MissionTagSync tag-application helpers via unique 1-hit AOB
                        const uint8_t mtsCliPat[] = {
                            0x8D, 0x44, 0x24, 0x1C, 0x50, 0x57, 0xE8, 0, 0, 0, 0,
                            0xEB, 0x6A, 0x8B, 0x4C, 0x24, 0x1C, 0x8B, 0x35
                        };
                        if (uint8_t* pMC = FindPattern(textSec, mtsCliPat, "xxxxxxx????xxxxxxxx")) {
                            // pMC is 0x00A67CEC:
                            // +0x1A: 8B 0D <g_ppInternPool> (6 bytes)
                            // +0x20: 6A 01 (2 bytes)
                            // +0x22: 68 <g_pTagPoolName> (5 bytes)
                            // +0x27: E8 <g_fnGetTagPoolId> (5 bytes)
                            // +0x2F: E8 <g_fnTagMgrGetOrCreateNode> (5 bytes)
                            // +0x49: E8 <g_fnTagMgrApplyActorTag> (5 bytes)
                            // +0x59: E8 <g_fnTagMgrNotifyTagAdded> (5 bytes)
                            if (pMC[0x1A] == 0x8B && pMC[0x1B] == 0x0D && pMC[0x22] == 0x68 &&
                                pMC[0x27] == 0xE8 && pMC[0x2F] == 0xE8 && pMC[0x49] == 0xE8 && pMC[0x59] == 0xE8) {
                                uint32_t poolAddr = 0, poolNameAddr = 0;
                                int32_t rInt = 0, rNode = 0, rApp = 0, rNot = 0;
                                memcpy(&poolAddr, pMC + 0x1C, 4);
                                memcpy(&poolNameAddr, pMC + 0x23, 4);
                                memcpy(&rInt, pMC + 0x28, 4);
                                memcpy(&rNode, pMC + 0x30, 4);
                                memcpy(&rApp, pMC + 0x4A, 4);
                                memcpy(&rNot, pMC + 0x5A, 4);
                                g_ppInternPool = reinterpret_cast<void**>(static_cast<uintptr_t>(poolAddr));
                                g_pTagPoolName = reinterpret_cast<const char*>(static_cast<uintptr_t>(poolNameAddr));
                                g_fnGetTagPoolId = reinterpret_cast<PFN_GetTagPoolId>(pMC + 0x27 + 5 + rInt);
                                g_fnTagMgrGetOrCreateNode = reinterpret_cast<PFN_TagMgrGetOrCreateNode>(pMC + 0x2F + 5 + rNode);
                                g_fnTagMgrApplyActorTag = reinterpret_cast<PFN_TagMgrApplyActorTag>(pMC + 0x49 + 5 + rApp);
                                g_fnTagMgrNotifyTagAdded = reinterpret_cast<PFN_TagMgrNotifyTagAdded>(pMC + 0x59 + 5 + rNot);
                                // Patch 19i-2: Resolve GetCActorFromHandle (0x0074B200) from pMC - 0x12 (E8 <rel32>)
                                if (pMC > textSec.start + 0x12 && pMC[-0x12] == 0xE8) {
                                    int32_t rGetAct = 0;
                                    memcpy(&rGetAct, pMC - 0x11, 4);
                                    g_fnGetCActorFromHandle = reinterpret_cast<PFN_GetCActorFromHandle>(pMC - 0x12 + 5 + rGetAct);
                                }
                                // Patch 20a: Resolve RemoveActorTag (pMC+0x72), GetMsgBuf (pMC-0x70) and hook TagSyncRecv (pMC-0x8C)
                                if (pMC[0x72] == 0xE8) {
                                    int32_t rRem = 0;
                                    memcpy(&rRem, pMC + 0x73, 4);
                                    g_fnTagMgrRemoveActorTag = reinterpret_cast<PFN_TagMgrRemoveActorTag>(pMC + 0x72 + 5 + rRem);
                                }
                                if (pMC > textSec.start + 0x8C && pMC[-0x70] == 0xE8 &&
                                    pMC[-0x8C] == 0x64 && pMC[-0x8B] == 0xA1) {
                                    int32_t rBuf = 0;
                                    memcpy(&rBuf, pMC - 0x6F, 4);
                                    g_fnGetMsgBuf = reinterpret_cast<PFN_GetMsgBuf>(pMC - 0x70 + 5 + rBuf);
                                    void* tr = InstallTrampolineHook(pMC - 0x8C, 6, reinterpret_cast<void*>(&Hook_TagSyncRecv));
                                    if (tr) g_origTagSyncRecv = reinterpret_cast<PFN_TagSyncRecv>(tr);
                                }
                                Logf("[SCAN] OK Patch 20a TagMgr client helpers (Pool*=%p PoolId=%p Node=%p Apply=%p Rem=%p Notify=%p GetCAct=%p RecvHook=%d)",
                                     reinterpret_cast<void*>(g_ppInternPool),
                                     reinterpret_cast<void*>(g_fnGetTagPoolId),
                                     reinterpret_cast<void*>(g_fnTagMgrGetOrCreateNode),
                                     reinterpret_cast<void*>(g_fnTagMgrApplyActorTag),
                                     reinterpret_cast<void*>(g_fnTagMgrRemoveActorTag),
                                     reinterpret_cast<void*>(g_fnTagMgrNotifyTagAdded),
                                     reinterpret_cast<void*>(g_fnGetCActorFromHandle),
                                     g_origTagSyncRecv ? 1 : 0);
                            }
                        }

                        // Patch 20b: Hook SpawnGroupNode::PreDeserialize & SerializerMgr::UnregisterGroup (1-hit ASLR-safe AOBs)
                        const uint8_t sgPrePat[] = {
                            0x8B, 0x44, 0x24, 0x10, 0x53, 0x8B, 0x5C, 0x24, 0x08, 0x55,
                            0x8B, 0x6C, 0x24, 0x14, 0x56, 0x57, 0x8B, 0x7C, 0x24, 0x18,
                            0x50, 0x55, 0x57, 0x53, 0x8B, 0xF1, 0xE8, 0, 0, 0, 0,
                            0x8B, 0x45, 0x08, 0x83, 0xF8, 0x02
                        };
                        const uint8_t serUnregPat[] = {
                            0x53, 0x56, 0x8B, 0x74, 0x24, 0x0C, 0x57, 0x6A, 0x00, 0x56,
                            0x8B, 0xD9, 0xE8, 0, 0, 0, 0, 0x8B, 0xF8, 0x85, 0xFF, 0x78, 0x3F,
                            0x8B, 0x0D, 0, 0, 0, 0, 0xC1, 0xEE, 0x10, 0x56, 0xE8, 0, 0, 0, 0,
                            0x8B, 0x4B, 0x38, 0x8D, 0x73, 0x38
                        };
                        uint8_t* pSgPre = FindPattern(textSec, sgPrePat, "xxxxxxxxxxxxxxxxxxxxxxxxxxx????xxxxxx");
                        uint8_t* pSerUnreg = FindPattern(textSec, serUnregPat, "xxxxxxxxxxxxx????xxxxxxxx????xxxxx????xxxxxx");
                        if (pSgPre && pSerUnreg) {
                            void* tr1 = InstallTrampolineHook(pSgPre, 5, reinterpret_cast<void*>(&Hook_SpawnGroupPreDeser));
                            void* tr2 = InstallTrampolineHook(pSerUnreg, 6, reinterpret_cast<void*>(&Hook_SerUnregisterGroup));
                            if (tr1) g_origSpawnGroupPreDeser = reinterpret_cast<PFN_SpawnGroupPreDeser>(tr1);
                            if (tr2) g_origSerUnregisterGroup = reinterpret_cast<PFN_SerUnregisterGroup>(tr2);
                            Logf("[PATCH] OK Patch 20b SpawnGroupPreDeser=%p(%d) SerUnregGroup=%p(%d)",
                                 pSgPre, g_origSpawnGroupPreDeser ? 1 : 0, pSerUnreg, g_origSerUnregisterGroup ? 1 : 0);
                        }

                        // Patch 20d: Resolve BaseActor::FlushTransform (0x0189CA90) + Hook CCast::ShutdownActor (0x007534C0) + ChoreoMgr::StopChoreo
                        const uint8_t baseFlushPat[] = {
                            0x80, 0x7C, 0x24, 0x04, 0x00, 0x56, 0x8B, 0xF1, 0x75, 0x09,
                            0xF7, 0x46, 0x0C, 0x80, 0x0F, 0x00, 0x00, 0x74, 0x2E, 0xE8,
                            0, 0, 0, 0, 0x0F, 0xB7, 0x0D, 0, 0, 0, 0, 0x8B, 0x06, 0x51, 0x50, 0xE8
                        };
                        if (uint8_t* pBF = FindPattern(textSec, baseFlushPat, "xxxxxxxxxxxxxxxxxxxx????xxx????xxxxx")) {
                            g_fnBaseActorFlush = reinterpret_cast<PFN_BaseActorFlush>(pBF);
                        }
                        const uint8_t castShutPat[] = {
                            0x56, 0x8B, 0x74, 0x24, 0x08, 0x8B, 0x46, 0x04, 0x57, 0x8B, 0xF9,
                            0x0F, 0xB7, 0x0D, 0, 0, 0, 0, 0x51, 0x50, 0xE8, 0, 0, 0, 0,
                            0x83, 0xC4, 0x08, 0x85, 0xC0, 0x74, 0x0B, 0x8B, 0xC8, 0xE8, 0, 0, 0, 0, 0x84, 0xC0, 0x74, 0x23
                        };
                        for (size_t off = 0; off + 0x70 <= textSec.size; ) {
                            decltype(textSec) sub{ textSec.start + off, textSec.size - off };
                            uint8_t* hit = FindPattern(sub, castShutPat, "xxxxxxxxxxxxxx????xxx????xxxxxxxxxx????xxxx");
                            if (!hit) break;
                            // Distinguish ShutdownActor (+0x63: 83 C8 08 = or eax, 8) from StartupActor (83 E0 F7)
                            if (hit[0x63] == 0x83 && hit[0x64] == 0xC8 && hit[0x65] == 0x08) {
                                void* tr = InstallTrampolineHook(hit, 5, reinterpret_cast<void*>(&Hook_CCastShutdownActor));
                                if (tr) g_origCCastShutdownActor = reinterpret_cast<PFN_CCastShutdownActor>(tr);
                                break;
                            }
                            off = static_cast<size_t>((hit - textSec.start) + 1);
                        }
                        if (uint8_t* sKC = findRawStr("KillChoreography")) {
                            uint32_t aKC = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(sKC));
                            for (size_t i = 5; i + 5 <= textSec.size; ++i) {
                                if (textSec.start[i] == 0x68) {
                                    uint32_t imm = 0;
                                    memcpy(&imm, textSec.start + i + 1, 4);
                                    if (imm == aKC && textSec.start[i - 5] == 0x68) {
                                        uint32_t sxFnAddr = 0;
                                        memcpy(&sxFnAddr, textSec.start + i - 4, 4);
                                        uint8_t* sxFn = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(sxFnAddr));
                                        // sxFn+0x0D: E9 <rel32 wrapper>; wrapper+0x0B: E8 <rel32 ChoreoMgr::StopChoreo>
                                        if (sxFn >= textSec.start && sxFn + 0x12 < textSec.start + textSec.size && sxFn[0x0D] == 0xE9) {
                                            int32_t rW = 0;
                                            memcpy(&rW, sxFn + 0x0E, 4);
                                            uint8_t* wrap = sxFn + 0x0D + 5 + rW;
                                            if (wrap >= textSec.start && wrap + 0x10 < textSec.start + textSec.size && wrap[0x0B] == 0xE8) {
                                                int32_t rStop = 0;
                                                memcpy(&rStop, wrap + 0x0C, 4);
                                                uint8_t* pStop = wrap + 0x0B + 5 + rStop;
                                                void* tr = InstallTrampolineHook(pStop, 5, reinterpret_cast<void*>(&Hook_ChoreoMgrStop));
                                                if (tr) g_origChoreoMgrStop = reinterpret_cast<PFN_ChoreoMgrStop>(tr);
                                            }
                                        }
                                        break;
                                    }
                                }
                            }
                        }
                        Logf("[PATCH] OK Patch 20d KioskFix (BaseFlush=%p ShutHook=%d ChoStopHook=%d)",
                             reinterpret_cast<void*>(g_fnBaseActorFlush),
                             g_origCCastShutdownActor ? 1 : 0,
                             g_origChoreoMgrStop ? 1 : 0);

                        // Patch 21a + 21d: Resolve g_ppCCast (for stationary Mission Giver DO scan) and
                        // g_pRenderCompId + SetDistFadeStart/End (to disable low-distance screen-door fade on Client)
                        const uint8_t castRefPat[] = {
                            0x53, 0x56, 0x8B, 0x74, 0x24, 0x0C, 0x8B, 0xCE, 0xE8, 0, 0, 0, 0,
                            0x8B, 0xCE, 0x8A, 0xD8, 0xE8, 0, 0, 0, 0, 0x85, 0xC0, 0x74, 0x18,
                            0x8B, 0x0D, 0, 0, 0, 0, 0x50, 0x84, 0xDB, 0x74, 0x08, 0xE8
                        };
                        if (uint8_t* pCR = FindPattern(textSec, castRefPat, "xxxxxxxxx????xxxxx????xxxxxx????xxxxxx")) {
                            uint32_t castAddr = 0;
                            memcpy(&castAddr, pCR + 0x1C, 4);
                            g_ppCCast = reinterpret_cast<void**>(static_cast<uintptr_t>(castAddr));
                        }
                        const uint8_t distFadePat[] = {
                            0xF3, 0x0F, 0x10, 0x42, 0x38, 0x0F, 0xB7, 0x15, 0, 0, 0, 0,
                            0x8B, 0x06, 0x52, 0x50, 0xF3, 0x0F, 0x2C, 0xE8, 0xE8, 0, 0, 0, 0,
                            0x8B, 0xF8, 0x83, 0xC4, 0x08, 0x85, 0xFF, 0x74, 0x13,
                            0x8D, 0x45, 0xFB, 0x50, 0x8B, 0xCF, 0xE8, 0, 0, 0, 0,
                            0x55, 0x8B, 0xCF, 0xE8
                        };
                        if (uint8_t* pDF = FindPattern(textSec, distFadePat, "xxxxxxxx????xxxxxxxxx????xxxxxxxxxxxxxxxx????xxxx")) {
                            uint32_t rcIdAddr = 0;
                            int32_t rStart = 0, rEnd = 0;
                            memcpy(&rcIdAddr, pDF + 8, 4);
                            memcpy(&rStart, pDF + 41, 4);
                            memcpy(&rEnd, pDF + 49, 4);
                            g_pRenderCompId = reinterpret_cast<uint16_t*>(static_cast<uintptr_t>(rcIdAddr));
                            uint8_t* fnStart = pDF + 40 + 5 + rStart;
                            uint8_t* fnEnd = pDF + 48 + 5 + rEnd;
                            g_fnSetDistFadeEnd = reinterpret_cast<PFN_SetDistFade>(fnEnd);
                            if (fnStart[0] == 0x6A && fnStart[1] == 0xFF && fnStart[2] == 0x68) {
                                void* trFade = InstallTrampolineHook(fnStart, 7, reinterpret_cast<void*>(&Hook_SetDistFadeStart));
                                if (trFade) g_origSetDistFadeStart = reinterpret_cast<PFN_SetDistFade>(trFade);
                            }
                            if (fnEnd[0] == 0x6A && fnEnd[1] == 0xFF && fnEnd[2] == 0x68) {
                                void* trFadeEnd = InstallTrampolineHook(fnEnd, 7, reinterpret_cast<void*>(&Hook_SetDistFadeEnd));
                                if (trFadeEnd) g_fnSetDistFadeEnd = reinterpret_cast<PFN_SetDistFade>(trFadeEnd);
                            }
                        }
                        Logf("[PATCH] OK Patch 21a/21d CCast**=%p RenderCompId*=%p SetDistFadeStartHook=%d End=%p",
                             reinterpret_cast<void*>(g_ppCCast), g_pRenderCompId,
                             g_origSetDistFadeStart ? 1 : 0, reinterpret_cast<void*>(g_fnSetDistFadeEnd));

                        // Patch 22a: Guest Read-Only Save Isolation (1-hit AOBs via SaveGameManager::DoAutoSaveWorld/Profile)
                        const uint8_t autoSaveWorldMsgPat[] = {
                            0x8B, 0x49, 0x20, 0x6A, 0x00, 0x6A, 0xFF, 0x6A, 0x00,
                            0x6A, 0x01, 0x6A, 0x01, 0x6A, 0x00, 0x6A, 0x00, 0xE8,
                            0, 0, 0, 0, 0xC2, 0x0C, 0x00
                        };
                        if (uint8_t* pASW = FindPattern(textSec, autoSaveWorldMsgPat, "xxxxxxxxxxxxxxxxxx????xxx")) {
                            int32_t rel = 0;
                            memcpy(&rel, pASW + 18, 4);
                            uint8_t* fnSaveWorld = pASW + 17 + 5 + rel;
                            if (fnSaveWorld[0] == 0x6A && fnSaveWorld[1] == 0xFF && fnSaveWorld[2] == 0x68) {
                                void* trSW = InstallTrampolineHook(fnSaveWorld, 7, reinterpret_cast<void*>(&Hook_AutoSaveWorld));
                                if (trSW) g_origAutoSaveWorld = reinterpret_cast<PFN_AutoSaveWorld>(trSW);
                            }
                        }
                        const uint8_t autoSaveProfMsgPat[] = {
                            0x0F, 0x57, 0xC0, 0x6A, 0x01, 0x6A, 0x01, 0x6A, 0x01,
                            0x6A, 0x00, 0x6A, 0x00, 0x51, 0x8B, 0x49, 0x20,
                            0xF3, 0x0F, 0x11, 0x04, 0x24, 0xE8, 0, 0, 0, 0, 0xC2, 0x0C, 0x00
                        };
                        if (uint8_t* pASP = FindPattern(textSec, autoSaveProfMsgPat, "xxxxxxxxxxxxxxxxxxxxxxx????xxx")) {
                            int32_t rel = 0;
                            memcpy(&rel, pASP + 23, 4);
                            uint8_t* fnSaveProf = pASP + 22 + 5 + rel;
                            if (fnSaveProf[0] == 0x6A && fnSaveProf[1] == 0xFF && fnSaveProf[2] == 0x68) {
                                void* trSP = InstallTrampolineHook(fnSaveProf, 7, reinterpret_cast<void*>(&Hook_AutoSaveProfile));
                                if (trSP) g_origAutoSaveProfile = reinterpret_cast<PFN_AutoSaveProfile>(trSP);
                            }
                        }
                        Logf("[PATCH] OK Patch 22a GuestReadOnly AutoSaveWorldHook=%d AutoSaveProfileHook=%d",
                             g_origAutoSaveWorld ? 1 : 0, g_origAutoSaveProfile ? 1 : 0);

                        // Patch 22b: Resolve HostLockSync, HostStatSync, HostMissionSync deserializers & singletons (1-hit AOBs)
                        const uint8_t hostLockSyncPat[] = {
                            0x8B, 0x49, 0x20, 0xE8, 0, 0, 0, 0, 0x84, 0xC0, 0x74, 0x2B,
                            0x56, 0x8B, 0x74, 0x24, 0x08, 0x85, 0xF6, 0x74, 0x21,
                            0x57, 0x8B, 0x3D, 0, 0, 0, 0, 0x6A, 0x00, 0x8B, 0xCE, 0xE8
                        };
                        if (uint8_t* pHL = FindPattern(textSec, hostLockSyncPat, "xxxx????xxxxxxxxxxxxxxxx????xxxxx")) {
                            // +24: g_ppLockManager, +33: call rel GetSize, +41: call rel GetBuf, +49: call rel LockMgr::Deserialize
                            uint32_t lmAddr = 0;
                            int32_t relSz = 0, relBuf = 0, relDes = 0;
                            memcpy(&lmAddr, pHL + 24, 4);
                            memcpy(&relSz, pHL + 33, 4);
                            memcpy(&relBuf, pHL + 41, 4);
                            memcpy(&relDes, pHL + 49, 4);
                            g_ppLockManager = reinterpret_cast<void**>(static_cast<uintptr_t>(lmAddr));
                            g_fnNetMsgGetSize = reinterpret_cast<PFN_NetMsgGetSize>(pHL + 32 + 5 + relSz);
                            g_fnNetMsgGetBuf = reinterpret_cast<PFN_NetMsgGetBuf>(pHL + 40 + 5 + relBuf);
                            g_fnLockMgrDeser = reinterpret_cast<PFN_LockMgrDeser>(pHL + 48 + 5 + relDes);
                        }
                        const uint8_t hostStatSyncPat[] = {
                            0x8B, 0x49, 0x20, 0xE8, 0, 0, 0, 0, 0x84, 0xC0, 0x74, 0x36,
                            0x56, 0x8B, 0x74, 0x24, 0x08, 0x85, 0xF6, 0x74, 0x2C,
                            0x57, 0x8B, 0x3D, 0, 0, 0, 0, 0x8B, 0xCE, 0xE8
                        };
                        if (uint8_t* pHS = FindPattern(textSec, hostStatSyncPat, "xxxx????xxxxxxxxxxxxxxxx????xxx")) {
                            // +24: g_ppStatsManager, +39: call rel Deser1, +60: call rel Deser2
                            uint32_t smAddr = 0;
                            int32_t relD1 = 0, relD2 = 0;
                            memcpy(&smAddr, pHS + 24, 4);
                            memcpy(&relD1, pHS + 39, 4);
                            memcpy(&relD2, pHS + 60, 4);
                            g_ppStatsManager = reinterpret_cast<void**>(static_cast<uintptr_t>(smAddr));
                            g_fnStatsMgrDeser1 = reinterpret_cast<PFN_StatsMgrDeser>(pHS + 38 + 5 + relD1);
                            g_fnStatsMgrDeser2 = reinterpret_cast<PFN_StatsMgrDeser>(pHS + 59 + 5 + relD2);
                        }
                        const uint8_t hostMissSyncPat[] = {
                            0x8B, 0x4C, 0x24, 0x04, 0x85, 0xC9, 0x74, 0x15, 0x56, 0x8B, 0x35,
                            0, 0, 0, 0, 0xE8, 0, 0, 0, 0, 0x50, 0x8B, 0xCE, 0xE8,
                            0, 0, 0, 0, 0x5E, 0xC2, 0x0C, 0x00,
                            0x8B, 0x4C, 0x24, 0x04, 0x56, 0x85, 0xC9, 0x74, 0x34, 0xE8
                        };
                        if (uint8_t* pHM = FindPattern(textSec, hostMissSyncPat, "xxxxxxxxxxx????x????xxxx????xxxxxxxxxxxxxx")) {
                            uint32_t mmAddr = 0;
                            int32_t relDes = 0;
                            memcpy(&mmAddr, pHM + 11, 4);
                            memcpy(&relDes, pHM + 24, 4);
                            g_ppMissionManager = reinterpret_cast<void**>(static_cast<uintptr_t>(mmAddr));
                            g_fnMissionMgrDeser = reinterpret_cast<PFN_MissionMgrDeser>(pHM + 23 + 5 + relDes);
                        }
                        Logf("[PATCH] OK Patch 22b SnapshotDesers lock=%d stat=%d miss=%d getBuf=%d getSz=%d",
                             (g_ppLockManager && g_fnLockMgrDeser) ? 1 : 0,
                             (g_ppStatsManager && g_fnStatsMgrDeser1) ? 1 : 0,
                             (g_ppMissionManager && g_fnMissionMgrDeser) ? 1 : 0,
                             g_fnNetMsgGetBuf ? 1 : 0, g_fnNetMsgGetSize ? 1 : 0);

                        // Patch 22e: Resolve CustomBitMask MissionGiver '!' helpers (1-hit AOB + CrabeLoader kStateBitmaskDataType)
                        g_pStateBitmaskCompId = reinterpret_cast<uint16_t*>(
                            reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr)) + 0x1E8E5D0u);
                        const uint8_t mgBitPat[] = {
                            0x68, 0x9D, 0x1B, 0x00, 0x00, 0xE8, 0, 0, 0, 0,
                            0x83, 0xC4, 0x04, 0x50, 0x8B, 0xCF, 0xE8, 0, 0, 0, 0,
                            0x84, 0xC0, 0x74, 0x16
                        };
                        if (uint8_t* pMG = FindPattern(textSec, mgBitPat, "xxxxxx????xxxxxxx????xxxx")) {
                            int32_t relIdx = 0, relTest = 0;
                            memcpy(&relIdx, pMG + 6, 4);
                            memcpy(&relTest, pMG + 17, 4);
                            g_fnGetBitMaskByIndex = reinterpret_cast<PFN_GetBitMaskByIndex>(pMG + 5 + 5 + relIdx);
                            g_fnCustomBitMaskTest = reinterpret_cast<PFN_CustomBitMaskOp>(pMG + 16 + 5 + relTest);
                            uint8_t* pSetSite = pMG + 0x117;
                            if (pSetSite[0] == 0x68 && pSetSite[1] == 0x13 && pSetSite[2] == 0x02 && pSetSite[16] == 0xE8) {
                                int32_t relSet = 0;
                                memcpy(&relSet, pSetSite + 17, 4);
                                uint8_t* fnSet = pSetSite + 16 + 5 + relSet;
                                g_fnCustomBitMaskSet = reinterpret_cast<PFN_CustomBitMaskOp>(fnSet);
                                g_fnCustomBitMaskClear = reinterpret_cast<PFN_CustomBitMaskOp>(fnSet + 0x30);
                            }
                        }
                        Logf("[PATCH] OK Patch 22e MissionGiverBits idx=%d test=%d set=%d clr=%d cid*=%p",
                             g_fnGetBitMaskByIndex ? 1 : 0, g_fnCustomBitMaskTest ? 1 : 0,
                             g_fnCustomBitMaskSet ? 1 : 0, g_fnCustomBitMaskClear ? 1 : 0,
                             g_pStateBitmaskCompId);

                        // Patch 22i: Hook MissionManager::BroadcastMsg (0x11768F0, 6 stolen bytes) to capture
                        // SyncMissionGiverRemote (msgId=0x0C) even when Host is alone, and resolve
                        // MissionManager::SyncMissionGiverRemote (0x1176700) for Client TCP replay!
                        const uint8_t syncMgRemPat[] = {
                            0x8B, 0x44, 0x24, 0x04, 0x57, 0x6A, 0xFF, 0x50, 0xE8, 0, 0, 0, 0,
                            0x8B, 0xF8, 0x85, 0xFF, 0x74, 0x52, 0x8B, 0x4C, 0x24, 0x0C, 0x56
                        };
                        if (uint8_t* pSmr = FindPattern(textSec, syncMgRemPat, "xxxxxxxxx????xxxxxxxxxxx")) {
                            g_fnSyncMissionGiverRemote = reinterpret_cast<PFN_SyncMissionGiverRemote>(pSmr);
                        }
                        const uint8_t mmBcastPat[] = {
                            0x8B, 0x0D, 0, 0, 0, 0, 0xE8, 0, 0, 0, 0, 0x83, 0xF8, 0x01, 0x7E, 0x2E,
                            0x8B, 0x54, 0x24, 0x18, 0x8B, 0x0D, 0, 0, 0, 0, 0x8B, 0x01, 0x8B, 0x80, 0x04, 0x01, 0x00, 0x00
                        };
                        if (uint8_t* pMmb = FindPattern(textSec, mmBcastPat, "xx????x????xxxxxxxxxxx????xxxxxxxx")) {
                            void* tr = InstallTrampolineHook(pMmb, 6, reinterpret_cast<void*>(&Hook_MissionBroadcastMsg));
                            if (tr) g_origMissionBroadcastMsg = reinterpret_cast<PFN_MissionBroadcastMsg>(tr);
                        }
                        // Patch 23a: Resolve MissionManager::SendHostMissionSyncToLateJoiner (0x11D02B0, 1-hit AOB)
                        const uint8_t lateJoinMissPat[] = {
                            0x64, 0xA1, 0x00, 0x00, 0x00, 0x00, 0x6A, 0xFF, 0x68, 0, 0, 0, 0,
                            0x50, 0x64, 0x89, 0x25, 0x00, 0x00, 0x00, 0x00, 0x8B, 0x44, 0x24, 0x10,
                            0x83, 0xEC, 0x2C, 0x56, 0x57, 0x6A, 0x01
                        };
                        if (uint8_t* pLjM = FindPattern(textSec, lateJoinMissPat, "xxxxxxxxx????xxxxxxxxxxxxxxxxxxx")) {
                            g_fnSendHostMissionSyncLateJoin = reinterpret_cast<PFN_SendHostMissionSyncLateJoin>(pLjM);
                        }
                        // Patch 23g: Resolve CActor::PublishNetActor (0x345680, 1-hit AOB) to publish Host
                        // MissionGiver DOActors stuck at ncFl=0x01 (missing bit 0x04) so Net-Z replicates them!
                        const uint8_t pubNetPat[] = {
                            0x56, 0x8B, 0xF1, 0x8B, 0x0D, 0, 0, 0, 0, 0x85, 0xC9, 0x74, 0x2B,
                            0x8B, 0x01, 0x8B, 0x50, 0x20, 0xFF, 0xD2, 0x84, 0xC0, 0x74, 0x20
                        };
                        if (uint8_t* pPub = FindPattern(textSec, pubNetPat, "xxxxx????xxxxxxxxxxxxxxx")) {
                            g_fnActorPublishNet = reinterpret_cast<PFN_ActorPublishNet>(pPub);
                        }
                        // Patch 23j/23k: Guard BehaviorComponent UAF at 0x01407529 (13 bytes: 8B 11 8B 46 10 8B 52 08 6A F9 50 FF D2)
                        // Validates both vt in .rdata AND vt[2] in .text right before the indirect call!
                        g_rdataStartAddr = reinterpret_cast<uintptr_t>(rdataSec.start);
                        g_rdataEndAddr = g_rdataStartAddr + rdataSec.size;
                        g_textStartAddr = reinterpret_cast<uintptr_t>(textSec.start);
                        g_textEndAddr = g_textStartAddr + textSec.size;
                        bool behSitePatched = false;
                        const uint8_t behSitePat[] = {
                            0x8B, 0x4E, 0x08, 0x3B, 0xCB, 0x74, 0x69,
                            0x8B, 0x11, 0x8B, 0x46, 0x10, 0x8B, 0x52, 0x08, 0x6A, 0xF9, 0x50, 0xFF, 0xD2
                        };
                        if (uint8_t* pBS = FindPattern(textSec, behSitePat, "xxxxxxxxxxxxxxxxxxxx")) {
                            uint8_t* patchAt = pBS + 7; // 0x01407528 (13 bytes)
                            uint8_t stub[13];
                            stub[0] = 0x56; // push esi
                            stub[1] = 0xE8; // call SafeBehSubRelease (returns EAX=1 valid, 0 freed)
                            int32_t rel = static_cast<int32_t>(
                                reinterpret_cast<uint8_t*>(&SafeBehSubRelease) - (patchAt + 6));
                            memcpy(stub + 2, &rel, 4);
                            stub[6] = 0x85; stub[7] = 0xC0; // test eax, eax
                            stub[8] = 0x74; stub[9] = static_cast<uint8_t>(pBS[6] - 10); // jz 0x01407591 (skip 2nd BehSub vcall at 0x01407572)
                            stub[10] = 0x90; stub[11] = 0x90; stub[12] = 0x90;
                            behSitePatched = WriteProtectedBytes(patchAt, stub, 13);
                        }
                        Logf("[PATCH] OK Patch 22i/23a/23g/23k MissionBroadcastHook=%d SyncMissionGiverRemote=%d LateJoinMissSync=%d ActorPublishNet=%d BehUafSite=%d",
                             g_origMissionBroadcastMsg ? 1 : 0, g_fnSyncMissionGiverRemote ? 1 : 0,
                             g_fnSendHostMissionSyncLateJoin ? 1 : 0, g_fnActorPublishNet ? 1 : 0,
                             behSitePatched ? 1 : 0);

                        // 12. Patch 19d-1: Resolve g_pMovSyncCompId & g_pMovUpdCfg2CompId from .sx SetMovementSync (1-hit AOB)
                        const uint8_t sxMovSyncPat[] = {
                            0x51, 0x53, 0x56, 0x8B, 0x74, 0x24, 0x10, 0x8B, 0xCE, 0xE8,
                            0, 0, 0, 0, 0x8B, 0xCE, 0x88, 0x44, 0x24, 0x0B, 0xE8
                        };
                        if (uint8_t* pSM = FindPattern(textSec, sxMovSyncPat, "xxxxxxxxxx????xxxxxxx")) {
                            // +0x28: 0F B7 0D <g_pMovSyncCompId>, +0x4B: 0F B7 0D <g_pMovUpdCfg2CompId>
                            if (pSM[0x28] == 0x0F && pSM[0x29] == 0xB7 && pSM[0x2A] == 0x0D) {
                                uint32_t a1 = 0;
                                memcpy(&a1, pSM + 0x2B, 4);
                                g_pMovSyncCompId = reinterpret_cast<uint16_t*>(static_cast<uintptr_t>(a1));
                            }
                            if (pSM[0x4B] == 0x0F && pSM[0x4C] == 0xB7 && pSM[0x4D] == 0x0D) {
                                uint32_t a2 = 0;
                                memcpy(&a2, pSM + 0x4E, 4);
                                g_pMovUpdCfg2CompId = reinterpret_cast<uint16_t*>(static_cast<uintptr_t>(a2));
                            }
                            void* tr = InstallTrampolineHook(pSM, 7, reinterpret_cast<void*>(&Hook_SxSetMovSync));
                            if (tr) {
                                g_origSxSetMovSync = reinterpret_cast<PFN_SxSetMovSync>(tr);
                            }
                            Logf("[PATCH] OK Patch 19d-1 SxSetMovSync @ %p (movSyncCid*=%p movUpd2Cid*=%p)",
                                 pSM, g_pMovSyncCompId, g_pMovUpdCfg2CompId);
                        }
                    }
                }
            }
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

        // Patch 22b: Hybrid HTTP/TCP Snapshot Upload (Host) & Download (Client)
        if (g_cfg.playsetMultiplayer) {
            std::string sessCode;
            {
                std::lock_guard<std::mutex> lk(g_snapMutex);
                sessCode = g_activeSessionCode;
            }
            if (!sessCode.empty()) {
                if (!IsClientInPlayset() && g_hostSnapDirty.exchange(false)) {
                    std::vector<uint8_t> blob;
                    {
                        std::lock_guard<std::mutex> lk(g_snapMutex);
                        blob = BuildHostSnapshotBlobLocked();
                    }
                    if (!blob.empty()) {
                        if (!hConn) {
                            hConn = orig_WinHttpConnect
                                ? orig_WinHttpConnect(hSession, g_cfg.serverHost.c_str(), g_cfg.serverPort, 0)
                                : WinHttpConnect(hSession, g_cfg.serverHost.c_str(), g_cfg.serverPort, 0);
                        }
                        if (hConn) {
                            std::string upPath = "/api/v1/sessions/" + UrlEncode(sessCode) + "/snapshot?layer=campaign";
                            std::wstring upPathW = Utf8ToWide(upPath);
                            HINTERNET hUp = orig_WinHttpOpenRequest
                                ? orig_WinHttpOpenRequest(hConn, L"POST", upPathW.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0)
                                : WinHttpOpenRequest(hConn, L"POST", upPathW.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
                            if (hUp) {
                                const wchar_t* hdr = L"Content-Type: application/octet-stream\r\n";
                                DWORD len = static_cast<DWORD>(blob.size());
                                BOOL ok = orig_WinHttpSendRequest
                                    ? orig_WinHttpSendRequest(hUp, hdr, static_cast<DWORD>(-1L), blob.data(), len, len, 0)
                                    : WinHttpSendRequest(hUp, hdr, static_cast<DWORD>(-1L), blob.data(), len, len, 0);
                                if (ok && WinHttpReceiveResponse(hUp, nullptr)) {
                                    DWORD av = 0; char dr[256];
                                    while (WinHttpQueryDataAvailable(hUp, &av) && av > 0) {
                                        DWORD rd = 0;
                                        if (!WinHttpReadData(hUp, dr, av > sizeof(dr) ? sizeof(dr) : av, &rd) || rd == 0) break;
                                    }
                                    Logf("[PLAYSET-SNAPSHOT] Host uploaded TCP snapshot to %s (%u bytes)", upPath.c_str(), len);
                                } else {
                                    g_hostSnapDirty.store(true);
                                }
                                closeHandleRaw(hUp);
                            }
                        }
                    }
                } else if (IsClientInPlayset()) {
                    static uint64_t s_lastSnapPollTick = 0;
                    uint64_t tNow = GetTickCount64();
                    if (tNow - s_lastSnapPollTick >= 1000) {
                        s_lastSnapPollTick = tNow;
                        if (!hConn) {
                            hConn = orig_WinHttpConnect
                                ? orig_WinHttpConnect(hSession, g_cfg.serverHost.c_str(), g_cfg.serverPort, 0)
                                : WinHttpConnect(hSession, g_cfg.serverHost.c_str(), g_cfg.serverPort, 0);
                        }
                        if (hConn) {
                            uint64_t sinceGen = g_clientSnapAppliedGen.load();
                            std::string dlPath = "/api/v1/sessions/" + UrlEncode(sessCode) + "/snapshot?since=" + std::to_string(sinceGen);
                            std::wstring dlPathW = Utf8ToWide(dlPath);
                            HINTERNET hDl = orig_WinHttpOpenRequest
                                ? orig_WinHttpOpenRequest(hConn, L"GET", dlPathW.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0)
                                : WinHttpOpenRequest(hConn, L"GET", dlPathW.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
                            if (hDl) {
                                BOOL ok = orig_WinHttpSendRequest
                                    ? orig_WinHttpSendRequest(hDl, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0)
                                    : WinHttpSendRequest(hDl, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
                                if (ok && WinHttpReceiveResponse(hDl, nullptr)) {
                                    DWORD statusCode = 0, scSz = sizeof(statusCode);
                                    WinHttpQueryHeaders(hDl, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                                        WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &scSz, WINHTTP_NO_HEADER_INDEX);
                                    if (statusCode == 200) {
                                        wchar_t genBuf[32]{};
                                        DWORD genSz = sizeof(genBuf);
                                        uint64_t dlGen = sinceGen + 1;
                                        if (WinHttpQueryHeaders(hDl, WINHTTP_QUERY_CUSTOM, L"x-snapshot-generation",
                                                                genBuf, &genSz, WINHTTP_NO_HEADER_INDEX)) {
                                            dlGen = _wcstoui64(genBuf, nullptr, 10);
                                        }
                                        std::vector<uint8_t> dlBytes;
                                        DWORD av = 0;
                                        while (WinHttpQueryDataAvailable(hDl, &av) && av > 0) {
                                            size_t oldS = dlBytes.size();
                                            if (oldS + av > 16u * 1024u * 1024u) break;
                                            dlBytes.resize(oldS + av);
                                            DWORD rd = 0;
                                            if (!WinHttpReadData(hDl, dlBytes.data() + oldS, av, &rd) || rd == 0) {
                                                dlBytes.resize(oldS);
                                                break;
                                            }
                                            dlBytes.resize(oldS + rd);
                                        }
                                        if (dlBytes.size() >= 12) {
                                            std::lock_guard<std::mutex> lk(g_snapMutex);
                                            if (dlGen > g_clientSnapPendingGen) {
                                                g_clientSnapPending = std::move(dlBytes);
                                                g_clientSnapPendingGen = dlGen;
                                                Logf("[PLAYSET-SNAPSHOT] Client downloaded TCP snapshot gen=%llu (%u bytes)",
                                                     static_cast<unsigned long long>(dlGen),
                                                     static_cast<unsigned>(g_clientSnapPending.size()));
                                            }
                                        }
                                    }
                                }
                                closeHandleRaw(hDl);
                            }
                        }
                    }
                }
            }
        }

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
                if (!mp.sessionCode.empty()) {
                    std::lock_guard<std::mutex> lk(g_snapMutex);
                    if (g_activeSessionCode != mp.sessionCode) {
                        g_hostSnapLocks.clear();
                        g_hostSnapStats.clear();
                        g_hostSnapMiss.clear();
                    }
                    g_activeSessionCode = mp.sessionCode;
                }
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
                if (!mp.sessionCode.empty()) {
                    std::lock_guard<std::mutex> lk(g_snapMutex);
                    g_activeSessionCode = mp.sessionCode;
                    g_clientSnapPending.clear();
                    g_clientSnapPendingGen = 0;
                    g_clientSnapAppliedGen.store(0);
                }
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
    bool f7WasDown = false;
    bool f8WasDown = false;
    bool f9WasDown = false;
    bool f10WasDown = false;
    while (!g_stopThreads.load()) {
        Sleep(50);
        HWND fg = GetForegroundWindow();
        DWORD fgPid = 0;
        if (fg) GetWindowThreadProcessId(fg, &fgPid);
        bool focused = (fgPid == myPid);

        bool f7Down = (GetAsyncKeyState(VK_F7) & 0x8000) != 0;
        if (focused && f7Down && !f7WasDown) {
            Logf("[HOTKEY] F7 -> enfileirando abertura de VirtualReaderPC_Loadout na thread principal...");
            g_reqOpenVRLoadout.store(true);
        }
        f7WasDown = f7Down;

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
    BaseRevival::Start(&Logf);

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
        BaseRevival::Stop();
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
