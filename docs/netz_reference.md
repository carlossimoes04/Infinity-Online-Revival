# Quazal Net-Z & Replication Reference (`DisneyInfinity3.exe`)

> Auto-extracted MSVC RTTI, VTable RVAs, and key strings from **`DisneyInfinity3.exe`** (Disney Infinity 3.0: Gold Edition — Steam, `TimeDateStamp = 0x5851C5D1`, `ImageBase = 0x00400000`), paired with verified RVAs from `playset_sync_problems.md` and Quazal Net-Z architectural notes.
> Companion to CrabeLoader's `rva_reference.md` to avoid repeated binary scans during Play Set multiplayer reverse engineering.

- **Quazal:: RTTI classes**: `354` (`39` DOClassTemplates, `81` DO/Duplication, `90` Datasets, `144` Core/Transport)
- **Avalanche Net-Z / Session / DOLevel Sync classes**: `104`
- **Mission / Zone / PlaySet classes (with vtables/key)**: `184`

---

## 1. Quazal Net-Z Architecture & External References

### External Community References
- **Kinnay / NintendoClients Wiki** (`https://github.com/kinnay/NintendoClients/wiki`) — Most detailed open documentation on Quazal's transport & RPC layers (**PRUDP** v0/v1, **RMC**, binary serialization, session flow; Nintendo NEX is built on Quazal Rendez-Vous/Net-Z).
- **ReHamster / AlcatrazServer (`QNetZ`)** (`https://github.com/ReHamster/AlcatrazServer`) — Open-source C# implementation of Quazal Net-Z / Rendez-Vous packets and session handling.

### How Replication Works in Quazal Net-Z
- **`DuplicatedObject` (DO) & `DOHandle`**: Every networked entity is a `DuplicatedObject` identified globally by a `DOHandle` and defined via DDL (`Quazal::AvalancheDDLDeclarations`, `DOClassTemplate<DO, DOC>`).
- **`DuplicationMaster` vs. `Duplica`**: Each DO has 1 authoritative **Master** (normally Host) and 0+ remote **Duplicas** on other `Station`s. Authority can transfer via *Role Change / Migration*.
- **`Dataset` (`DS*`)**: Synchronized fields live in DDL-generated Datasets (`DSHealthData`, `DSCellData`, `DSEditorState`, etc.). The Master replicates deltas when a Dataset is updated.
- **`DuplicationSpace` (`DupSpace`, Publish / Subscribe, `CellMatch` / `PSMatch`)**: Creating a DO locally does **not** automatically replicate it — the Master must **Publish** it into a `DupSpace` that the client subscribes to and matches spatially/logically.
- **Avalanche Layer**: `DisneyInfinity3.exe` wraps Net-Z in `CNetZSession`, `CNetZConnection`, `CNetZMessageDispatcher`, `CNetActor`, `CSessionMgr`, plus `DOMessageOwner` / `DOLevel` / `DOWorld` / `DOCell` / `DOActor` / `DOPlayer` / `DOCharacter`.

---

## 2. Verified Play Set / Sync Function RVAs (from `playset_sync_problems.md`)

> Note: Addresses below are **VAs** with default `ImageBase = 0x00400000` (subtract `0x400000` for RVA). Always resolve via AOB/XREF in `dllmain.cpp` for ASLR safety.

| Symbol / Function | Default VA | RVA | Notes |
| :--- | :--- | :--- | :--- |
| `SerializerMgr::DeserializeGroup` | `0x0068C0D0` | `0x28C0D0` | Deserializes Meridian/SpawnGroup BitStream |
| `SerializerMgr::UnregisterGroup` | `0x00698530` | `0x298530` | Removes group from `serMgr+0x38` |
| `SpawnGroupNode::PreDeserialize` | `0x006EEFF0` | `0x2EEFF0` | Calls `Spawn(gid, bs)` -> `Despawn` -> `UnregisterGroup` |
| `GetTagPoolId` | `0x006FF690` | `0x2FF690` | 2 args (`ret 8`); pool `0` is valid (`"ActorTag"`), fail = `0xFFFFFFFF` |
| `CCast::ShutdownActor` | `0x007534C0` | `0x3534C0` | Shuts down actor by distance/lifecycle |
| `CCast::UpdateShutdown` | `0x00753750` | `0x353750` | Periodic distance-shutdown check |
| `TagSyncRecv` | `0x00A67C60` | `0x667C60` | 3 args (`ret 0Ch`), receives networked actor tags |
| `ChoreoMgr::StopChoreo` | `0x01451D70` | `0x1051D70` | Stops choreography (e.g. kiosk choreos) |
| `TagManager::GetOrCreateNode` | `0x0148D260` | `0x108D260` | 3 args (`poolId`, `tagStr`, `createFlag`, `ret 0Ch`) |
| `TagManager::RecordAndSendNetworkTag` | `0x014A9070` | `0x10A9070` | Records & broadcasts network actor tags |
| `MissionGiverIconCheck` | `0x015D3340` | `0x11D3340` | Calls `0x015B9AA0`; checks `MissionAvailable_*` tags (`0x1B9C..0x1BA5`) |
| `BaseActor::FlushTransform` | `0x0189CA90` | `0x149CA90` | Updates spatial/render bounds for `BaseActor` |

---

## 3. Avalanche Net-Z Wrapper & Session Classes (59)

| Class | VTable RVA(s) | First VFunc RVA (`vtable[0]`) | TypeDescriptor RVA |
| :--- | :--- | :--- | :--- |
| `$0A::UP2PSessionRequest_t::VSteamworksConnection::?$CCallback` | `0x17258a8` | `0x2d980` | `0x1babfc8` |
| `ActivitySystem::NetworkObject` | `0x1915cb0` | `0x9ad850` | `0x1c79674` |
| `ActivitySystem::NetworkObject::CallbackInterface` | `0x1901df4` | `0xeb9b85` | `0x1c7207c` |
| `AiAvatarNetworkBot` | `0x19003e4` | `0x895210` | `0x1c71154` |
| `AiAvatarNetworkBot::JumpLanded` | `0x19003d0` | `0x7dbc90` | `0x1c71128` |
| `AiAvatarNetworkBotCreator` | `0x1900904` | `0x14c27b0` | `0x1c71414` |
| `CNetActor` | `0x19fd5fc` | `0x1442170` | `0x1c5704c` |
| `CNetZConnection` | `0x1a00e2c` | `0x145f300` | `0x1d205e4` |
| `CNetZMessageDispatcher` | `0x18d26b4` | `0x28f420` | `0x1c57128` |
| `CNetZSession` | `0x19fe224` | `0x144f6a0` | `0x1c59348` |
| `CNetZSession::CLog` | `0x19fd2b0` | `0x7dbc90` | `0x1d187ec` |
| `CNetZSession::DisableMultiplayer` | `0x19fd2c4` | `0x7dbc90` | `0x1d1880c` |
| `CNetZSession::EnableMultiplayer` | `0x19fd2d8` | `0x7dbc90` | `0x1d1883c` |
| `CNetZSession::MyTestRequest` | `0x19fd29c` | `0x7dbc90` | `0x1d187c0` |
| `CNetZSession::ProcessSwitchLevel` | `0x19fd288` | `0x7dbc90` | `0x1d18790` |
| `CNetZSession::SwitchLevel` | `0x19fd274` | `0x7dbc90` | `0x1d18768` |
| `CSession` | `0x19fe004` | `0x1446c60` | `0x1c59364` |
| `CSessionLockRequest` | `0x19fd0a8` | `0x1437da0` | `0x1c88d1c` |
| `CSessionMgr` | `0x19fd0b4` | `0x143c9b0` | `0x1d184e0` |
| `CarsAvatarNetworkControl` | `0x190094c` | `0x10c6a30` | `0x1c7146c` |
| `CarsAvatarNetworkControlCreator` | `0x1900918` | `0x14c27b0` | `0x1c7143c` |
| `DOPhysicsRumpusBlockAI::OutOfSync` | `0x18fc140` | `0x7dbc90` | `0x1c6de18` |
| `DOPlayer::OutOfSync` | `0x18fc160` | `0x7dbc90` | `0x1c6de48` |
| `DevLobby` | `0x19b0104` | `0x10306c0` | `0x1cfb7a0` |
| `DevLobby::Backup` | `0x19affb0` | `0x7dbc90` | `0x1cfb4b8` |
| `DevLobby::Invite` | `0x19affc4` | `0x7dbc90` | `0x1cfb4d8` |
| `DevLobby::Launch` | `0x19aff9c` | `0x7dbc90` | `0x1cfb498` |
| `Diffusinator::Daemon::NetworkColorData` | `0x18ef12c` | `0x7dbc90` | `0x1c5dedc` |
| `Diffusinator::Daemon::NetworkColorDataRequest` | `0x18ef140` | `0x7dbc90` | `0x1c5df10` |
| `Diffusinator::Daemon::NetworkColorImpact` | `0x18ef154` | `0x7dbc90` | `0x1c5df4c` |
| `FocusPoint_Base::AddNetworkActorBeacon` | `0x19c7338` | `0x7dbc90` | `0x1d073c0` |
| `FocusPoint_Base::AddNetworkPositionBeacon` | `0x19c7360` | `0x7dbc90` | `0x1d0742c` |
| `FocusPoint_Base::RemoveNetworkActorBeacon` | `0x19c734c` | `0x7dbc90` | `0x1d073f4` |
| `FocusPoint_Base::RemoveNetworkPositionBeacon` | `0x19c7374` | `0x7dbc90` | `0x1d07464` |
| `GameInterruptMonitor::SwitchOffNetwork` | `0x1942c8c` | `0x7dbc90` | `0x1c880c4` |
| `GameInterruptMonitor::SwitchOnNetwork` | `0x1942ca0` | `0x7dbc90` | `0x1c880f8` |
| `GameNetworkLoop` | `0x1944080` (+0x308), `0x194408c` (+0x58), `0x194409c` | `0xccbec0`, `0xccbeb0`, `0xccbed0` | `0x1c88cdc` |
| `GameNetworkLoop::HostMigrated` | `0x1943f64` | `0x7dbc90` | `0x1c88b90` |
| `GameNetworkLoop::ObjectNotification` | `0x1943f78` | `0xb98d40` | `0x1c88bbc` |
| `GameNetworkLoop::SwitchLevelHostOrClient` | `0x1944014` | `0x7dbc90` | `0x1c88ca4` |
| `ModApplyNetworkDeadReckoning` | `0x1943010` | `0x11282f0` | `0x1c88520` |
| `MunitionNetStreamHandler::Network` | `0x19c6db0` | `0x7dbc90` | `0x1d06f7c` |
| `RumpusObjectNetworking` | `0x1930cfc` | `0xb71df0` | `0x1c838b0` |
| `RumpusToy::LobbyToy` | `0x192340c` (+0xC), `0x1923418` | `0xa66870`, `0xa5d220` | `0x1c7fe54` |
| `RumpusToy::LobbyToy::AvatarRemovedMsg` | `0x191f690` | `0x7dbc90` | `0x1c7eba8` |
| `RumpusToy::LobbyToy::LobbyReset` | `0x191f6b8` | `0x7dbc90` | `0x1c7ec0c` |
| `RumpusToy::LobbyToy::LobbySuccessHandler` | `0x191f67c` | `0x7dbc90` | `0x1c7eb70` |
| `RumpusToy::LobbyToy::Notify` | `0x191f66c` | `0xb98d40` | `0x1c7eb48` |
| `RumpusToy::LobbyToy::ToyboxReset` | `0x191f6a4` | `0x7dbc90` | `0x1c7ebdc` |
| `RumpusToy::LobbyToy::UpdateRemoteLobbyToy` | `0x191f6cc` | `0x7dbc90` | `0x1c7ec38` |
| `RumpusToy::NetworkIndividualToySupport` | `0x1924994` | `0x1037630` | `0x1c80134` |
| `RumpusToy::NetworkMultiTestToy` | `0x1924b4c` | `0x1037630` | `0x1c801c0` |
| `RumpusToy::NetworkMultiTestToy::Notify` | `0x191f248` | `0xb98d40` | `0x1c7e0a0` |
| `RumpusToy::NetworkMultiToySupport` | `0x1924af8` | `0x1037630` | `0x1c80190` |
| `RumpusToy::NetworkTestToy` | `0x1924aa8` | `0x1037630` | `0x1c80168` |
| `RumpusToy::NetworkTestToy::Notify` | `0x191f238` | `0xb98d40` | `0x1c7e070` |
| `RumpusToy::NetworkTestToy::ZoneIsFullyLoaded` | `0x191f224` | `0x7dbc90` | `0x1c7e034` |
| `RumpusToy::ToyNetworkData` | `0x1923df4` | `0xa8de80` | `0x1c7ff70` |
| `StatusFXNet::Network` | `0x19d07a8` | `0x7dbc90` | `0x1d08d98` |

---

## 4. `DOLevel` / `DO*` Sync Message Handlers (45)

| Class | VTable RVA(s) | First VFunc RVA (`vtable[0]`) |
| :--- | :--- | :--- |
| `DOLevel::BroadCastLobbyToyState` | `0x18d2a28` | `0x7dbc90` |
| `DOLevel::ClientEconToySync` | `0x18d2974` | `0x7dbc90` |
| `DOLevel::ClientFarmToySync` | `0x18d2988` | `0x7dbc90` |
| `DOLevel::ClientInvSync` | `0x18d2960` | `0x7dbc90` |
| `DOLevel::ClientInvToySync` | `0x18d299c` | `0x7dbc90` |
| `DOLevel::ClientLockSync` | `0x18d294c` | `0x7dbc90` |
| `DOLevel::ClientLootChestToySync` | `0x18d29ec` | `0x7dbc90` |
| `DOLevel::ClientLootToySync` | `0x18d29b0` | `0x7dbc90` |
| `DOLevel::ClientSideKickToySync` | `0x18d2a00` | `0x7dbc90` |
| `DOLevel::ClientStatSync` | `0x18d2938` | `0x7dbc90` |
| `DOLevel::ClientStoreFrontToySync` | `0x18d29c4` | `0x7dbc90` |
| `DOLevel::ClientToolsPacksToySync` | `0x18d29d8` | `0x7dbc90` |
| `DOLevel::HoH_HostReadyForStatuesSync` | `0x18d2f3c` | `0x7dbc90` |
| `DOLevel::HoH_IsHostReadyForStatuesSync` | `0x18d2f28` | `0x7dbc90` |
| `DOLevel::HostEconToySync` | `0x18d2b2c` | `0x7dbc90` |
| `DOLevel::HostFarmToySync` | `0x18d2b40` | `0x7dbc90` |
| `DOLevel::HostInvSync` | `0x18d2b18` | `0x7dbc90` |
| `DOLevel::HostInvToySync` | `0x18d2b54` | `0x7dbc90` |
| `DOLevel::HostLockSync` | `0x18d2b04` | `0x7dbc90` |
| `DOLevel::HostLootChestToySync` | `0x18d2bcc` | `0x7dbc90` |
| `DOLevel::HostLootToySync` | `0x18d2b7c` | `0x7dbc90` |
| `DOLevel::HostSideKickToySync` | `0x18d2be0` | `0x7dbc90` |
| `DOLevel::HostStatSync` | `0x18d2af0` | `0x7dbc90` |
| `DOLevel::HostStoreFrontToySync` | `0x18d2b90` | `0x7dbc90` |
| `DOLevel::HostToolsPacksToySync` | `0x18d2bb8` | `0x7dbc90` |
| `DOLevel::LobbyToyResetLobby` | `0x18d3b60` | `0x7dbc90` |
| `DOLevel::MasterSyncDialogResponse` | `0x18d3108` | `0x7dbc90` |
| `DOLevel::MissAbortRequestSync` | `0x18d2848` | `0x7dbc90` |
| `DOLevel::MissAbortSync` | `0x18d2834` | `0x7dbc90` |
| `DOLevel::MissEvalSync` | `0x18d27e4` | `0x7dbc90` |
| `DOLevel::MissEventSync` | `0x18d27d0` | `0x7dbc90` |
| `DOLevel::MissRequestEvalSync` | `0x18d27f8` | `0x7dbc90` |
| `DOLevel::NetworkSimpleCameraReset` | `0x18d3248` | `0x7dbc90` |
| `DOLevel::PlayerStatExpendableSync` | `0x18d2cd0` | `0x7dbc90` |
| `DOLevel::PresTalkSync` | `0x18d280c` | `0x7dbc90` |
| `DOLevel::SerializerGroupAddStation` | `0x18d30cc` | `0x7dbc90` |
| `DOLevel::SerializerGroupRemoveStation` | `0x18d30e0` | `0x7dbc90` |
| `DOLevel::SessionOpened` | `0x18d3a70` | `0x7dbc90` |
| `DOLevel::SyncDungeonResults` | `0x18d3270` | `0x7dbc90` |
| `DOLevel::SyncHandleSuccessOrFail` | `0x18d311c` | `0x7dbc90` |
| `DOLevel::SyncUIReward` | `0x18d3b4c` | `0x7dbc90` |
| `DOWorld::AsyncAllComplete` | `0x19fd584` | `0x7dbc90` |
| `DOWorld::AsyncEventComplete` | `0x19fd570` | `0x7dbc90` |
| `DOWorld::AsyncRequestCreateEvent` | `0x19fd548` | `0x7dbc90` |
| `DOWorld::AsyncStartEvent` | `0x19fd55c` | `0x7dbc90` |

---

## 5. Quazal `DOClassTemplate` Hierarchy (39)

Shows the exact DDL inheritance tree of all Duplicated Objects compiled into `DisneyInfinity3.exe`:

| Template (`DOClassTemplate<DOClass, BaseDOC>`) | VTable RVA | TypeDescriptor RVA |
| :--- | :--- | :--- |
| `Quazal::DOClassTemplate<DO_RootDO, DOClass>` | `0x18f8fb4` | `0x1c6a4b0` |
| `Quazal::DOClassTemplate<DO_DOCustomizable, DOC_DOActor>` | — | `0x1c6d2c8` |
| `Quazal::DOClassTemplate<DO_DOFlippyTurret, DOC_DOActor>` | — | `0x1c6cec0` |
| `Quazal::DOClassTemplate<DO_DOPhysicsRigidBody, DOC_DOActor>` | — | `0x1c6cf90` |
| `Quazal::DOClassTemplate<DO_DORigidBody, DOC_DOActor>` | — | `0x1c6cfe8` |
| `Quazal::DOClassTemplate<DO_DORumpusScoreBoard, DOC_DOActor>` | — | `0x1c6d040` |
| `Quazal::DOClassTemplate<DO_DORumpusToy, DOC_DOActor>` | — | `0x1c6d098` |
| `Quazal::DOClassTemplate<DO_DOTurret, DOC_DOActor>` | — | `0x1c6d0f0` |
| `Quazal::DOClassTemplate<DO_DOWidgetBase, DOC_DOActor>` | — | `0x1d20358` |
| `Quazal::DOClassTemplate<DO_DOCustBuilding, DOC_DOCustomizable>` | — | `0x1c6d240` |
| `Quazal::DOClassTemplate<DO_DOCustInterior, DOC_DOCustomizable>` | — | `0x1c6d320` |
| `Quazal::DOClassTemplate<DO_DOMovement, DOC_DOCustomizable>` | — | `0x1c6d580` |
| `Quazal::DOClassTemplate<DO_DORumpusEditor, DOC_DOCustomizable>` | — | `0x1c6d660` |
| `Quazal::DOClassTemplate<DO_DOActor, DOC_DOMessageOwner>` | — | `0x1c6cf38` |
| `Quazal::DOClassTemplate<DO_DOCell, DOC_DOMessageOwner>` | — | `0x1c6cd88` |
| `Quazal::DOClassTemplate<DO_DOExpendablesManager, DOC_DOMessageOwner>` | — | `0x1c6cde0` |
| `Quazal::DOClassTemplate<DO_DOHost, DOC_DOMessageOwner>` | — | `0x1d201e8` |
| `Quazal::DOClassTemplate<DO_DOLevel, DOC_DOMessageOwner>` | — | `0x1c6ccb0` |
| `Quazal::DOClassTemplate<DO_DOMachine, DOC_DOMessageOwner>` | — | `0x1d20240` |
| `Quazal::DOClassTemplate<DO_DOWorld, DOC_DOMessageOwner>` | — | `0x1d20298` |
| `Quazal::DOClassTemplate<DO_DOPlayer, DOC_DOMovement>` | — | `0x1c6d500` |
| `Quazal::DOClassTemplate<DO_DOPhysicsRumpusBlock, DOC_DOPhysicsRigidBody>` | — | `0x1c6d3e0` |
| `Quazal::DOClassTemplate<DO_DOPhysicsWeapon, DOC_DOPhysicsRigidBody>` | — | `0x1c6d380` |
| `Quazal::DOClassTemplate<DO_DOPhysicsRumpusBlockAI, DOC_DOPhysicsRumpusBlock>` | — | `0x1c6d780` |
| `Quazal::DOClassTemplate<DO_DOPhysicsBomb, DOC_DOPhysicsWeapon>` | — | `0x1c6d6c0` |
| `Quazal::DOClassTemplate<DO_DOPhysicsMissile, DOC_DOPhysicsWeapon>` | — | `0x1c6d720` |
| `Quazal::DOClassTemplate<DO_DOCharacter, DOC_DOPlayer>` | — | `0x1c6d8f0` |
| `Quazal::DOClassTemplate<DO_DOVehicle, DOC_DOPlayer>` | — | `0x1c6d948` |
| `Quazal::DOClassTemplate<DO_DOGameEditor, DOC_DORumpusEditor>` | — | `0x1c6d5d8` |
| `Quazal::DOClassTemplate<DO_DOActivity, DOC_RootDO>` | — | `0x1d1ff98` |
| `Quazal::DOClassTemplate<DO_DOAgentBudgetManager, DOC_RootDO>` | — | `0x1d1ffe8` |
| `Quazal::DOClassTemplate<DO_DOCamera, DOC_RootDO>` | — | `0x1d20048` |
| `Quazal::DOClassTemplate<DO_DOExplosion, DOC_RootDO>` | — | `0x1c6a518` |
| `Quazal::DOClassTemplate<DO_DOInviteOwner, DOC_RootDO>` | — | `0x1c6a5c0` |
| `Quazal::DOClassTemplate<DO_DOMessageOwner, DOC_RootDO>` | — | `0x1c6cd30` |
| `Quazal::DOClassTemplate<DO_DOPacketStream, DOC_RootDO>` | — | `0x1d20098` |
| `Quazal::DOClassTemplate<DO_DOPhysicsMessage, DOC_RootDO>` | — | `0x1c6a618` |
| `Quazal::DOClassTemplate<DO_DOProjectile, DOC_RootDO>` | — | `0x1c6a670` |
| `Quazal::DOClassTemplate<DO_DORaceOwner, DOC_RootDO>` | — | `0x1c6a6c8` |

---

## 6. Quazal `DO*` & Duplication Classes (81)

| Class | VTable RVA(s) | First VFunc RVA (`vtable[0]`) | TypeDescriptor RVA |
| :--- | :--- | :--- | :--- |
| `Quazal::DOClass` | — | — | `0x1c6a4f8` |
| `Quazal::DuplicatedObject` | — | — | `0x1c56f0c` |
| `Quazal::DuplicationSpace` | — | — | `0x1c6a3b8` |
| `Quazal::_DOC_DOActivity` | `0x1a00904` | `0x145bbb0` | `0x1d20190` |
| `Quazal::_DOC_DOActor` | `0x1a00b34` | `0x145bbb0` | `0x1c6cf14` |
| `Quazal::_DOC_DOAgentBudgetManager` | `0x1a00974` | `0x145bbb0` | `0x1d201b8` |
| `Quazal::_DOC_DOCamera` | `0x1a00894` | `0x145bbb0` | `0x1d2016c` |
| `Quazal::_DOC_DOCell` | `0x18fb4fc` | `0x145bbb0` | `0x1c6ce68` |
| `Quazal::_DOC_DOCharacter` | `0x18fbcac` | `0x145bbb0` | `0x1c6da24` |
| `Quazal::_DOC_DOCustBuilding` | `0x18fb95c` | `0x145bbb0` | `0x1c6d4a4` |
| `Quazal::_DOC_DOCustInterior` | `0x18fb9cc` | `0x145bbb0` | `0x1c6d4d0` |
| `Quazal::_DOC_DOCustomizable` | `0x1a00c14` | `0x145bbb0` | `0x1c6d29c` |
| `Quazal::_DOC_DOExpendablesManager` | `0x18fb56c` | `0x145bbb0` | `0x1c6ce8c` |
| `Quazal::_DOC_DOExplosion` | `0x18fa634` | `0x145bbb0` | `0x1c6c0ec` |
| `Quazal::_DOC_DOFlippyTurret` | `0x18fb64c` | `0x145bbb0` | `0x1c6d164` |
| `Quazal::_DOC_DOGameEditor` | `0x18fbc14` | `0x145bbb0` | `0x1c6d8c4` |
| `Quazal::_DOC_DOHost` | `0x1a00a54` | `0x145bbb0` | `0x1d20310` |
| `Quazal::_DOC_DOInviteOwner` | `0x18fa45c` | `0x145bbb0` | `0x1c6c09c` |
| `Quazal::_DOC_DOLevel` | `0x18fb48c` | `0x145bbb0` | `0x1c6ce44` |
| `Quazal::_DOC_DOMachine` | `0x1a00ac4` | `0x145bbb0` | `0x1d20334` |
| `Quazal::_DOC_DOMessageOwner` | `0x1a007b4` | `0x145bbb0` | `0x1c6cd04` |
| `Quazal::_DOC_DOMovement` | `0x1a00d0c` | `0x145bbb0` | `0x1c6d554` |
| `Quazal::_DOC_DOPacketStream` | `0x1a00824` | `0x145bbb0` | `0x1d20140` |
| `Quazal::_DOC_DOPhysicsBomb` | `0x18fbac4` | `0x145bbb0` | `0x1c6d83c` |
| `Quazal::_DOC_DOPhysicsMessage` | `0x18f9f9c` | `0x145bbb0` | `0x1c6bfe0` |
| `Quazal::_DOC_DOPhysicsMissile` | `0x18fbb34` | `0x145bbb0` | `0x1c6d864` |
| `Quazal::_DOC_DOPhysicsRigidBody` | `0x18fb72c` | `0x145bbb0` | `0x1c6d1b8` |
| `Quazal::_DOC_DOPhysicsRumpusBlock` | `0x18fb8ec` | `0x145bbb0` | `0x1c6d474` |
| `Quazal::_DOC_DOPhysicsRumpusBlockAI` | `0x18fbba4` | `0x145bbb0` | `0x1c6d890` |
| `Quazal::_DOC_DOPhysicsWeapon` | `0x18fb87c` | `0x145bbb0` | `0x1c6d448` |
| `Quazal::_DOC_DOPlayer` | `0x18fba54` | `0x145bbb0` | `0x1c6d818` |
| `Quazal::_DOC_DOProjectile` | `0x18fa52c` | `0x145bbb0` | `0x1c6c0c4` |
| `Quazal::_DOC_DORaceOwner` | `0x18fa38c` | `0x145bbb0` | `0x1c6c074` |
| `Quazal::_DOC_DORigidBody` | `0x18fb6bc` | `0x145bbb0` | `0x1c6d190` |
| `Quazal::_DOC_DORumpusEditor` | `0x1a00c9c` | `0x145bbb0` | `0x1c6d634` |
| `Quazal::_DOC_DORumpusScoreBoard` | `0x18fb79c` | `0x145bbb0` | `0x1c6d1e8` |
| `Quazal::_DOC_DORumpusToy` | `0x18fb80c` | `0x145bbb0` | `0x1c6d218` |
| `Quazal::_DOC_DOTurret` | `0x18fb5dc` | `0x145bbb0` | `0x1c6d140` |
| `Quazal::_DOC_DOVehicle` | `0x18fbd1c` | `0x145bbb0` | `0x1c6da4c` |
| `Quazal::_DOC_DOWidgetBase` | `0x1a00ba4` | `0x145bbb0` | `0x1d203ac` |
| `Quazal::_DOC_DOWorld` | `0x1a009e4` | `0x145bbb0` | `0x1d202ec` |
| `Quazal::_DOC_RootDO` | — | — | `0x1c6a568` |
| `Quazal::_DO_DOActivity` | `0x19fd764` | `0x14388a0` | `0x1d18d4c` |
| `Quazal::_DO_DOActor` | `0x18d412c` | `0x662680` | `0x1c57008` |
| `Quazal::_DO_DOAgentBudgetManager` | `0x19fd164` | `0x1433fc0` | `0x1d186f0` |
| `Quazal::_DO_DOCamera` | `0x19fd7b4` | `0x1438fa0` | `0x1d18d70` |
| `Quazal::_DO_DOCell` | `0x18d5dd4` | `0x66f180` | `0x1c5956c` |
| `Quazal::_DO_DOCharacter` | `0x18d41b4` (+0x1A0), `0x18d4214` | `0x6627c0`, `0x6627d0` | `0x1c59238` |
| `Quazal::_DO_DOCustBuilding` | `0x18d42f4` (+0x1A0), `0x18d4354` | `0x6627f0`, `0x662800` | `0x1c592dc` |
| `Quazal::_DO_DOCustInterior` | `0x18d243c` (+0x1A0), `0x18d249c` | `0x65bfb0`, `0x65a470` | `0x1c56f80` |
| `Quazal::_DO_DOCustomizable` | `0x19fe8ec` (+0x1A0), `0x19fe94c` | `0x144c1a0`, `0x144c1b0` | `0x1c56fc8` |
| `Quazal::_DO_DOExpendablesManager` | `0x18fa6ec` | `0x1434ae0` | `0x1c6c114` |
| `Quazal::_DO_DOExplosion` | `0x18d3ca4` | `0x65dcb0` | `0x1c59144` |
| `Quazal::_DO_DOFlippyTurret` | `0x18d5bf4` (+0x1A0), `0x18d5c54` | `0x66ecc0`, `0x66ecd0` | `0x1c59498` |
| `Quazal::_DO_DOGameEditor` | `0x18d33dc` (+0x1A0), `0x18d343c` | `0x65bfa0`, `0x65aec0` | `0x1c58b2c` |
| `Quazal::_DO_DOHost` | `0x19fd6ac` | `0x1437d10` | `0x1d18d2c` |
| `Quazal::_DO_DOInviteOwner` | `0x18d3d44` | `0x65e100` | `0x1c59188` |
| `Quazal::_DO_DOLevel` | `0x18d5d44` | `0x66f010` | `0x1c59504` |
| `Quazal::_DO_DOMachine` | `0x19fe4cc` | `0x1446c10` | `0x1d18eec` |
| `Quazal::_DO_DOMessageOwner` | `0x18d23ec` | `0x1434ae0` | `0x1c56ea8` |
| `Quazal::_DO_DOMovement` | `0x19feb5c` (+0x1A0), `0x19febbc` | `0x144c330`, `0x144c340` | `0x1c592b8` |
| `Quazal::_DO_DOPacketStream` | `0x19fcfe4` | `0x1432770` | `0x1d183b0` |
| `Quazal::_DO_DOPhysicsBomb` | `0x18d2574` (+0x1A0), `0x18d25d4` | `0x65bfd0`, `0x65a4c0` | `0x1c57064` |
| `Quazal::_DO_DOPhysicsMessage` | `0x18d3f4c` | `0x661490` | `0x1c591cc` |
| `Quazal::_DO_DOPhysicsMissile` | `0x18d3914` (+0x1A0), `0x18d3974` | `0x65c0f0`, `0x65c100` | `0x1c58d08` |
| `Quazal::_DO_DOPhysicsRigidBody` | `0x18fae7c` (+0x1A0), `0x18faedc` | `0x847700`, `0x847810` | `0x1c570fc` |
| `Quazal::_DO_DOPhysicsRumpusBlock` | `0x18fafb4` (+0x1A0), `0x18fb014` | `0x847a80`, `0x847af0` | `0x1c6cb98` |
| `Quazal::_DO_DOPhysicsRumpusBlockAI` | `0x18fbe44` (+0x1A0), `0x18fbea4` | `0x84d9c0`, `0x84da30` | `0x1c6dc44` |
| `Quazal::_DO_DOPhysicsWeapon` | `0x18fa0bc` (+0x1A0), `0x18fa11c` | `0x83f470`, `0x83f440` | `0x1c570ac` |
| `Quazal::_DO_DOPlayer` | `0x18fbf84` (+0x1A0), `0x18fbfe4` | `0x84e0e0`, `0x84e230` | `0x1c59278` |
| `Quazal::_DO_DOProjectile` | `0x18fb294` | `0x8486e0` | `0x1c6cc60` |
| `Quazal::_DO_DORaceOwner` | `0x18fb244` | `0x848520` | `0x1c6cc38` |
| `Quazal::_DO_DORigidBody` | `0x18fad44` (+0x1A0), `0x18fada4` | `0x847490`, `0x847540` | `0x1c6cb70` |
| `Quazal::_DO_DORumpusEditor` | `0x19fedd4` (+0x1A0), `0x19fee34` | `0x144c4b0`, `0x144c4c0` | `0x1c58b74` |
| `Quazal::_DO_DORumpusScoreBoard` | `0x18fb0f4` (+0x1A0), `0x18fb154` | `0x847c30`, `0x847ce0` | `0x1c6cbc8` |
| `Quazal::_DO_DORumpusToy` | `0x18fb354` (+0x1A0), `0x18fb3b4` | `0x848ab0`, `0x848b60` | `0x1c6cc88` |
| `Quazal::_DO_DOTurret` | `0x18d5914` (+0x1A0), `0x18d5974` | `0x66cf30`, `0x66cf40` | `0x1c5945c` |
| `Quazal::_DO_DOVehicle` | `0x18fac04` (+0x1A0), `0x18fac64` | `0x8472d0`, `0x847370` | `0x1c6cb4c` |
| `Quazal::_DO_DOWidgetBase` | `0x19fdc3c` (+0x1A0), `0x19fdc9c` | `0x143e9e0`, `0x143e9f0` | `0x1d18e1c` |
| `Quazal::_DO_DOWorld` | `0x19fe85c` | `0x144c0d0` | `0x1d19014` |
| `Quazal::_DO_RootDO` | — | — | `0x1c56eec` |

---

## 7. Quazal `DS*` (Dataset) Classes (90)

| Dataset Class | VTable RVA(s) | First VFunc RVA (`vtable[0]`) | TypeDescriptor RVA |
| :--- | :--- | :--- | :--- |
| `Quazal::DSActivityResults` | `0x19fd148` | `0x1433b70` | `0x1d18650` |
| `Quazal::DSCellData` | `0x18d5dc8` | `0x66f0e0` | `0x1c59528` |
| `Quazal::DSConstantInt` | `0x19fd13c` | `0x1433ad0` | `0x1d18604` |
| `Quazal::DSDLCData` | `0x19fcfb0` | `0x14326d0` | `0x1d1830c` |
| `Quazal::DSEditorState` | `0x19fd400` | `0x1434fb0` | `0x1d1895c` |
| `Quazal::DSHealthData` | `0x18d38f0` | `0x65c010` | `0x1c58bd4` |
| `Quazal::DSMessage` | `0x18d5d38` | `0x66ee10` | `0x1c594c0` |
| `Quazal::DSMovementData` | `0x19fd370` | `0x1434b60` | `0x1d1886c` |
| `Quazal::DSNetworkTime` | `0x19fd154` | `0x1433c00` | `0x1d186a4` |
| `Quazal::DSPausableNetworkTime` | `0x19fcfa4` | `0x14325f0` | `0x1d182b0` |
| `Quazal::DSPhysicsMissileData` | `0x18d3908` | `0x65c0c0` | `0x1c58cac` |
| `Quazal::DSRumpusScoreBoard` | `0x18f99b4` | `0x839770` | `0x1c6bf40` |
| `Quazal::DSRumpusToy` | `0x18f99cc` | `0x839800` | `0x1c6bfbc` |
| `Quazal::DSShieldData` | `0x18f999c` | `0x839630` | `0x1c6bea8` |
| `Quazal::DSSpectData` | `0x18f99a8` | `0x839670` | `0x1c6bef4` |
| `Quazal::DSTargetData` | `0x18d38fc` | `0x65c050` | `0x1c58c60` |
| `Quazal::DSToyHandle` | `0x18d3a64` | `0x65c300` | `0x1c58d60` |
| `Quazal::_DS_DSAITree` | `0x18fbe08` | `0x84d7b0` | `0x1c6dbb4` |
| `Quazal::_DS_DSActivity` | `0x19fd130` | `0x1458420` | `0x1d185e0` |
| `Quazal::_DS_DSActivityResults` | `0x1a006c8` | `0x1458310` | `0x1d18678` |
| `Quazal::_DS_DSActorFlags` | `0x19fd050` | `0x1458420` | `0x1d183ec` |
| `Quazal::_DS_DSActorMigrate` | `0x19fd074` | `0x1458420` | `0x1d1845c` |
| `Quazal::_DS_DSActorProps` | `0x19ff1d0` | `0x1452bd0` | `0x1d1f160` |
| `Quazal::_DS_DSActorStateFlags` | `0x18fa78c` | `0x1458420` | `0x1c6c1e8` |
| `Quazal::_DS_DSAsyncEventManager` | — | — | `0x1d18280` |
| `Quazal::_DS_DSAvatarData` | `0x18fa7a4` | `0x1458420` | `0x1c6c234` |
| `Quazal::_DS_DSBashData` | `0x18fa7bc` | `0x1458420` | `0x1c6c278` |
| `Quazal::_DS_DSCamera` | `0x19fd200` | `0x1458420` | `0x1d18744` |
| `Quazal::_DS_DSCellData` | `0x18fc0c0` | `0x84e380` | `0x1c59548` |
| `Quazal::_DS_DSChatData` | `0x18fa7d4` | `0x1458420` | `0x1c6c2b8` |
| `Quazal::_DS_DSConstantInt` | — | — | `0x1d18628` |
| `Quazal::_DS_DSContentData` | `0x18fa8e4` | `0x1458420` | `0x1c6c56c` |
| `Quazal::_DS_DSCostumeData` | `0x18fa7ec` | `0x1458420` | `0x1c6c2f8` |
| `Quazal::_DS_DSCustBuildingData` | `0x18f9840` | `0x1458420` | `0x1c6bcfc` |
| `Quazal::_DS_DSCustomizationSet` | `0x19fe8e0` | `0x144c0f0` | `0x1d19038` |
| `Quazal::_DS_DSDLCData` | `0x1a00710` | `0x1458420` | `0x1d1832c` |
| `Quazal::_DS_DSEditorState` | `0x1a00734` | `0x1458420` | `0x1d18980` |
| `Quazal::_DS_DSEncryptionKey` | `0x1a006ec` | `0x1458420` | `0x1d1fe34` |
| `Quazal::_DS_DSExplosionData` | `0x18fa804` | `0x1458420` | `0x1c6c33c` |
| `Quazal::_DS_DSFlippyTurretData` | `0x18fa9e0` | `0x1458420` | `0x1c6c87c` |
| `Quazal::_DS_DSHealthData` | `0x1a006e0` | `0x1458420` | `0x1c58bf8` |
| `Quazal::_DS_DSHostState` | `0x1a00704` | `0x1458420` | `0x1d1fe88` |
| `Quazal::_DS_DSIGPData` | `0x19fe4c0` | `0x1446a70` | `0x1d18ec8` |
| `Quazal::_DS_DSIGPProgressionBits` | `0x18fa81c` | `0x1458420` | `0x1c6c388` |
| `Quazal::_DS_DSInvisibilityEffectBits` | `0x18fa834` | `0x1458420` | `0x1c6c3dc` |
| `Quazal::_DS_DSInviteData` | `0x18fa84c` | `0x845e30` | `0x1c6c438` |
| `Quazal::_DS_DSLevelData` | `0x18fa870` | `0x845f70` | `0x1c6c47c` |
| `Quazal::_DS_DSMachineState` | `0x1a0071c` | `0x1458d30` | `0x1d1feb0` |
| `Quazal::_DS_DSMasterZoneData` | `0x18fa8a8` | `0x1458420` | `0x1c6c4c0` |
| `Quazal::_DS_DSMatchmakingData` | `0x18fa8b4` | `0x1458420` | `0x1c6c4ec` |
| `Quazal::_DS_DSMessage` | `0x18fbe14` | `0x84de90` | `0x1c594e0` |
| `Quazal::_DS_DSMovementData` | `0x1a00728` | `0x1458420` | `0x1d18890` |
| `Quazal::_DS_DSNavmeshData` | `0x19fd37c` | `0x1458420` | `0x1d188b8` |
| `Quazal::_DS_DSNetworkTime` | `0x1a006d4` | `0x1458420` | `0x1d186c8` |
| `Quazal::_DS_DSPausableNetworkTime` | `0x1a00740` | `0x1458420` | `0x1d182dc` |
| `Quazal::_DS_DSPhysicsMessageData` | `0x18fa908` | `0x1458420` | `0x1c6c5f8` |
| `Quazal::_DS_DSPhysicsMissileData` | `0x18faaf8` | `0x1458420` | `0x1c58cd8` |
| `Quazal::_DS_DSPhysicsRumpusBlockData` | `0x18fa920` | `0x1458420` | `0x1c6c64c` |
| `Quazal::_DS_DSPortionManager` | `0x1a00de0` | `0x145dc00` | `0x1d2048c` |
| `Quazal::_DS_DSProjectileData` | `0x18fa938` | `0x1458420` | `0x1c6c6a8` |
| `Quazal::_DS_DSRaceData` | `0x18fa950` | `0x846450` | `0x1c6c6f4` |
| `Quazal::_DS_DSRealmData` | `0x18fbc8c` | `0x84b960` | `0x1c6d9e0` |
| `Quazal::_DS_DSRigidBodyData` | `0x18fa968` | `0x1458420` | `0x1c6c734` |
| `Quazal::_DS_DSRumpusData` | `0x18fa8c0` | `0x8466e0` | `0x1c6c518` |
| `Quazal::_DS_DSRumpusObject` | `0x19fd40c` | `0x1458420` | `0x1d189a8` |
| `Quazal::_DS_DSRumpusScoreBoard` | `0x18fab04` | `0x1458420` | `0x1c6bf68` |
| `Quazal::_DS_DSRumpusToy` | `0x18f99c0` | `0x1458420` | `0x1c6bf94` |
| `Quazal::_DS_DSSessionLock` | `0x1a006f8` | `0x1458420` | `0x1d1fe60` |
| `Quazal::_DS_DSShieldData` | `0x18faae0` | `0x1458420` | `0x1c6becc` |
| `Quazal::_DS_DSSixDOF` | — | — | `0x1c6db90` |
| `Quazal::_DS_DSSpectData` | `0x18faaec` | `0x1458420` | `0x1c6bf18` |
| `Quazal::_DS_DSSpectatorData` | `0x18fa8cc` | `0x1458420` | `0x1c6c540` |
| `Quazal::_DS_DSStartTime` | `0x1a0074c` | `0x1458420` | `0x1d1fed8` |
| `Quazal::_DS_DSStateSerializer` | `0x1a00dec` | `0x145dc20` | `0x1d204b8` |
| `Quazal::_DS_DSTargetData` | `0x18faad4` | `0x1458420` | `0x1c58c84` |
| `Quazal::_DS_DSToolData` | `0x18fa998` | `0x1458420` | `0x1c6c7bc` |
| `Quazal::_DS_DSTowData` | `0x18fa9b0` | `0x1458420` | `0x1c6c7fc` |
| `Quazal::_DS_DSToyHandle` | `0x18fa8d8` | `0x1458420` | `0x1c58d84` |
| `Quazal::_DS_DSTurretData` | `0x18fa9c8` | `0x1458420` | `0x1c6c838` |
| `Quazal::_DS_DSTurretHandlesData` | `0x18fbe20` | `0x84d700` | `0x1c6dbd8` |
| `Quazal::_DS_DSVector` | `0x19fd068` | `0x1458420` | `0x1d18438` |
| `Quazal::_DS_DSVectorFourCompressedData` | `0x18faa40` | `0x1458420` | `0x1c6c9c8` |
| `Quazal::_DS_DSVectorFourData` | `0x18faa10` | `0x1458420` | `0x1c6c918` |
| `Quazal::_DS_DSVectorThreeCompressedData` | `0x18faa28` | `0x1458420` | `0x1c6c964` |
| `Quazal::_DS_DSVectorThreeData` | `0x18fa9f8` | `0x1458420` | `0x1c6c8cc` |
| `Quazal::_DS_DSVehicleData` | `0x18faa58` | `0x1458420` | `0x1c6ca28` |
| `Quazal::_DS_DSVehiclePhysics` | `0x18faa70` | `0x1458420` | `0x1c6ca6c` |
| `Quazal::_DS_DSVehicleTurretData` | `0x18faa88` | `0x1458420` | `0x1c6cab8` |
| `Quazal::_DS_DSZoneData` | `0x19fd05c` | `0x1458420` | `0x1d18414` |
| `Quazal::_DS_DSZoneInfo` | `0x1a00c80` | `0x1446a70` | `0x1d203d4` |

---

## 8. Quazal Core / Transport / DDL / Session Classes (144)

| Class | VTable RVA(s) | First VFunc RVA (`vtable[0]`) |
| :--- | :--- | :--- |
| `Quazal::AvalancheDDLDeclarations` | `0x19ff30c` | `0x838890` |
| `Quazal::CallbackRoot` | `0x18fc120` | `0x84f2f0` |
| `Quazal::ConstFilter` | `0x19ff144` | `0xe360e0` |
| `Quazal::DDLDeclarations` | `0x18f9834` | `0x838890` |
| `Quazal::GameDDLDeclarations` | `0x18f808c` | `0x838890` |
| `Quazal::GlobalUpdateFilter` | `0x18f8a90` | `0x14582d0` |
| `Quazal::I::VDOActivity::?$Callback` | `0x19fd528` | `0x84f2f0` |
| `Quazal::MessageByte` | `0x18fb238` | `0x838ea0` |
| `Quazal::MessageFloat` | `0x18fa2e0` | `0x838ea0` |
| `Quazal::MessageInt` | `0x18fa2e8` | `0x838ea0` |
| `Quazal::MessageString` | `0x18fa2f0` | `0x8416c0` |
| `Quazal::OperationCallback` | `0x19fcf98` | `0xe37ff0` |
| `Quazal::PacketRecognizer` | `0x1a00e10` | `0x145e3a0` |
| `Quazal::Quazal::PAVMigrationContext::VDOActor::?$Callback` | `0x19fd518` | `0x84f2f0` |
| `Quazal::Quazal::PAVRMCContext::VDOPhysicsRumpusBlock::?$Callback` | `0x18fc130` | `0x84f2f0` |
| `Quazal::Quazal::VAvalancheDDLDeclarations::?$PseudoGlobalVariable` | `0x1a00794` | `0x145a630` |
| `Quazal::Quazal::VDRSixDOFModelPolicy::VDSSixDOF::V?$DRModel::VDSSixDOF::V?$DeadReckoningDSDecl::?$BasicUpdateProtocol` | `0x18f9138` | `0x845ab0` |
| `Quazal::Quazal::VDSActivityResults::?$BasicUpdateProtocol` | `0x1a00670` | `0x845ab0` |
| `Quazal::Quazal::VDSCellData::?$BasicUpdateProtocol` | `0x18f9794` | `0x845ab0` |
| `Quazal::Quazal::VDSConstantInt::?$BasicUpdateProtocol` | `0x1a00618` | `0x845ab0` |
| `Quazal::Quazal::VDSDLCData::?$BasicUpdateProtocol` | `0x1a00384` | `0x845ab0` |
| `Quazal::Quazal::VDSEditorState::?$BasicUpdateProtocol` | `0x1a0052c` | `0x845ab0` |
| `Quazal::Quazal::VDSHealthData::?$BasicUpdateProtocol` | `0x1a0048c` | `0x845ab0` |
| `Quazal::Quazal::VDSMessage::?$BasicUpdateProtocol` | `0x18f9608` | `0x845ab0` |
| `Quazal::Quazal::VDSMovementData::?$BasicUpdateProtocol` | `0x1a00584` | `0x845ab0` |
| `Quazal::Quazal::VDSNetworkTime::?$BasicUpdateProtocol` | `0x1a0069c` | `0x845ab0` |
| `Quazal::Quazal::VDSPausableNetworkTime::?$BasicUpdateProtocol` | `0x1a00250` | `0x845ab0` |
| `Quazal::Quazal::VDSPhysicsMissileData::?$BasicUpdateProtocol` | `0x18f94d4` | `0x845ab0` |
| `Quazal::Quazal::VDSRumpusScoreBoard::?$BasicUpdateProtocol` | `0x18f952c` | `0x845ab0` |
| `Quazal::Quazal::VDSRumpusToy::?$BasicUpdateProtocol` | `0x18f9808` | `0x845ab0` |
| `Quazal::Quazal::VDSShieldData::?$BasicUpdateProtocol` | `0x18f91bc` | `0x845ab0` |
| `Quazal::Quazal::VDSSpectData::?$BasicUpdateProtocol` | `0x18f91e8` | `0x845ab0` |
| `Quazal::Quazal::VDSTargetData::?$BasicUpdateProtocol` | `0x18f9240` | `0x845ab0` |
| `Quazal::Quazal::VDSToyHandle::?$BasicUpdateProtocol` | `0x18f9634` | `0x845ab0` |
| `Quazal::Quazal::VGameDDLDeclarations::?$PseudoGlobalVariable` | `0x18fa770` | `0x845a20` |
| `Quazal::Quazal::V_Type_byte::?$MemberContainer` | `0x19fe740` | `0x1449960` |
| `Quazal::Quazal::V_Type_byte::?$MemberVector` | `0x19fe824` | `0x144be00` |
| `Quazal::Quazal::V_Type_int32::?$MemberContainer` | `0x18d58e4` | `0x66cb60` |
| `Quazal::Quazal::V_Type_int32::?$MemberVector` | `0x18fbdc8` | `0x84d4b0` |
| `Quazal::Quazal::V_Type_string::?$MemberContainer` | `0x19fe7ac` | `0x14498f0` |
| `Quazal::Quazal::V_Type_string::?$MemberVector` | `0x1a00dac` | `0x145d950` |
| `Quazal::Quazal::V_Type_uint16::?$MemberContainer` | `0x18d58b8` | `0x66caf0` |
| `Quazal::Quazal::V_Type_uint16::?$MemberQueue` | `0x1a00d78` | `0x145cbe0` |
| `Quazal::Quazal::V_Type_uint16::?$MemberVector` | `0x18fbd94` | `0x84d410` |
| `Quazal::RealmJobEntry` | `0x18d4668` | `0x6631d0` |
| `Quazal::RealmStackEntry` | `0x18f998c` | `0x839260` |
| `Quazal::RealmTransition` | `0x18d3bb8` | `0x65c3f0` |
| `Quazal::SimpleMessage` | `0x18f9918` | `0x838ea0` |
| `Quazal::StationUpdateFilter` | `0x18f8a80` | `0x14582f0` |
| `Quazal::UpdateProtocol` | `0x18f8ce8` | `0x845ab0` |
| `Quazal::VDRSixDOFModelPolicy::VDSSixDOF::V?$DRModel::VDSSixDOF::?$DeadReckoningDSDecl` | `0x18fbdfc` | `0x84de50` |
| `Quazal::VDSAITree::?$BasicUpdateProtocol` | `0x18f9088` | `0x845ab0` |
| `Quazal::VDSActivity::?$BasicUpdateProtocol` | `0x1a00634` | `0x845ab0` |
| `Quazal::VDSActivity::?$StationFilter` | `0x1a00660` | `0x14582f0` |
| `Quazal::VDSActivityResults::?$DSUpdateFilter` | `0x1a0068c` | `0x14582d0` |
| `Quazal::VDSActorFlags::?$BasicUpdateProtocol` | `0x1a00434` | `0x845ab0` |
| `Quazal::VDSActorMigrate::?$BasicUpdateProtocol` | `0x1a004b8` | `0x845ab0` |
| `Quazal::VDSActorProps::?$BasicUpdateProtocol` | `0x1a004e4` | `0x845ab0` |
| `Quazal::VDSActorStateFlags::?$BasicUpdateProtocol` | `0x18f905c` | `0x845ab0` |
| `Quazal::VDSAsyncEventManager::?$BasicUpdateProtocol` | `0x1a00224` | `0x845ab0` |
| `Quazal::VDSAsyncEventManager::?$UponRequestFilter` | `0x1a00240` | `0x14582d0` |
| `Quazal::VDSAvatarData::?$BasicUpdateProtocol` | `0x18f90b4` | `0x845ab0` |
| `Quazal::VDSBashData::?$BasicUpdateProtocol` | `0x18f931c` | `0x845ab0` |
| `Quazal::VDSCamera::?$BasicUpdateProtocol` | `0x1a005dc` | `0x845ab0` |
| `Quazal::VDSCamera::?$StationFilter` | `0x1a00608` | `0x14582f0` |
| `Quazal::VDSChatData::?$BasicUpdateProtocol` | `0x18f9558` | `0x845ab0` |
| `Quazal::VDSContentData::?$BasicUpdateProtocol` | `0x18f968c` | `0x845ab0` |
| `Quazal::VDSCostumeData::?$BasicUpdateProtocol` | `0x18f90e0` | `0x845ab0` |
| `Quazal::VDSCustBuildingData::?$BasicUpdateProtocol` | `0x18f97dc` | `0x845ab0` |
| `Quazal::VDSCustomizationSet::?$BasicUpdateProtocol` | `0x1a00500` | `0x845ab0` |
| `Quazal::VDSDLCData::?$DSUpdateFilter` | `0x1a003a0` | `0x14582d0` |
| `Quazal::VDSEditorState::?$DSUpdateFilter` | `0x1a00548` | `0x14582d0` |
| `Quazal::VDSEncryptionKey::?$BasicUpdateProtocol` | `0x1a00300` | `0x845ab0` |
| `Quazal::VDSExplosionData::?$BasicUpdateProtocol` | `0x18f9768` | `0x845ab0` |
| `Quazal::VDSFlippyTurretData::?$BasicUpdateProtocol` | `0x18f92c4` | `0x845ab0` |
| `Quazal::VDSHealthData::?$DSUpdateFilter` | `0x1a004a8` | `0x14582d0` |
| `Quazal::VDSHostState::?$BasicUpdateProtocol` | `0x1a00358` | `0x845ab0` |
| `Quazal::VDSIGPData::?$BasicUpdateProtocol` | `0x1a003b0` | `0x845ab0` |
| `Quazal::VDSIGPProgressionBits::?$BasicUpdateProtocol` | `0x18f9190` | `0x845ab0` |
| `Quazal::VDSInvisibilityEffectBits::?$BasicUpdateProtocol` | `0x18f9164` | `0x845ab0` |
| `Quazal::VDSInviteData::?$BasicUpdateProtocol` | `0x18f9710` | `0x845ab0` |
| `Quazal::VDSLevelData::?$BasicUpdateProtocol` | `0x18f9584` | `0x845ab0` |
| `Quazal::VDSMachineState::?$BasicUpdateProtocol` | `0x1a003dc` | `0x845ab0` |
| `Quazal::VDSMasterZoneData::?$BasicUpdateProtocol` | `0x18f9660` | `0x845ab0` |
| `Quazal::VDSMatchmakingData::?$BasicUpdateProtocol` | `0x18f96b8` | `0x845ab0` |
| `Quazal::VDSMessage::?$DSUpdateFilter` | `0x18f9624` | `0x14582d0` |
| `Quazal::VDSMovementData::?$DSUpdateFilter` | `0x1a005a0` | `0x14582d0` |
| `Quazal::VDSNavmeshData::?$BasicUpdateProtocol` | `0x1a005b0` | `0x845ab0` |
| `Quazal::VDSNetworkTime::?$DSUpdateFilter` | `0x1a006b8` | `0x14582d0` |
| `Quazal::VDSPausableNetworkTime::?$DSUpdateFilter` | `0x1a0026c` | `0x14582d0` |
| `Quazal::VDSPhysicsMessageData::?$BasicUpdateProtocol` | `0x18f93f8` | `0x845ab0` |
| `Quazal::VDSPhysicsMissileData::?$DSUpdateFilter` | `0x18f94f0` | `0x14582d0` |
| `Quazal::VDSPhysicsRumpusBlockData::?$BasicUpdateProtocol` | `0x18f9500` | `0x845ab0` |
| `Quazal::VDSPortionManager::?$BasicUpdateProtocol` | `0x1a0027c` | `0x845ab0` |
| `Quazal::VDSProjectileData::?$BasicUpdateProtocol` | `0x18f973c` | `0x845ab0` |
| `Quazal::VDSRaceData::?$BasicUpdateProtocol` | `0x18f96e4` | `0x845ab0` |
| `Quazal::VDSRealmData::?$BasicUpdateProtocol` | `0x18f97b0` | `0x845ab0` |
| `Quazal::VDSRigidBodyData::?$BasicUpdateProtocol` | `0x18f93cc` | `0x845ab0` |
| `Quazal::VDSRumpusData::?$BasicUpdateProtocol` | `0x18f95b0` | `0x845ab0` |
| `Quazal::VDSRumpusObject::?$BasicUpdateProtocol` | `0x1a00558` | `0x845ab0` |
| `Quazal::VDSRumpusScoreBoard::?$DSUpdateFilter` | `0x18f9548` | `0x14582d0` |
| `Quazal::VDSRumpusToy::?$DSUpdateFilter` | `0x18f9824` | `0x14582d0` |
| `Quazal::VDSSessionLock::?$BasicUpdateProtocol` | `0x1a0032c` | `0x845ab0` |
| `Quazal::VDSShieldData::?$DSUpdateFilter` | `0x18f91d8` | `0x14582d0` |
| `Quazal::VDSSixDOF::V?$DRModel::Quazal::VDRSixDOFModelPolicy::VDSSixDOF::V?$DRModel::VDSSixDOF::V?$DeadReckoningDSDecl::?$DeadReckoningFilter` | `0x18f9154` | `0x14582f0` |
| `Quazal::VDSSpectData::?$DSUpdateFilter` | `0x18f9204` | `0x14582d0` |
| `Quazal::VDSSpectatorData::?$BasicUpdateProtocol` | `0x18f95dc` | `0x845ab0` |
| `Quazal::VDSStartTime::?$BasicUpdateProtocol` | `0x1a002d4` | `0x845ab0` |
| `Quazal::VDSStateSerializer::?$BasicUpdateProtocol` | `0x1a002a8` | `0x845ab0` |
| `Quazal::VDSStateSerializer::?$UponRequestFilter` | `0x1a002c4` | `0x14582d0` |
| `Quazal::VDSTargetData::?$DSUpdateFilter` | `0x18f925c` | `0x14582d0` |
| `Quazal::VDSToolData::?$BasicUpdateProtocol` | `0x18f926c` | `0x845ab0` |
| `Quazal::VDSTowData::?$BasicUpdateProtocol` | `0x18f9348` | `0x845ab0` |
| `Quazal::VDSToyHandle::?$DSUpdateFilter` | `0x18f9650` | `0x14582d0` |
| `Quazal::VDSTurretData::?$BasicUpdateProtocol` | `0x18f9298` | `0x845ab0` |
| `Quazal::VDSTurretHandlesData::?$BasicUpdateProtocol` | `0x18f92f0` | `0x845ab0` |
| `Quazal::VDSTurretHandlesData::?$UponRequestFilter` | `0x18f930c` | `0x14582d0` |
| `Quazal::VDSVector::?$BasicUpdateProtocol` | `0x18f910c` | `0x845ab0` |
| `Quazal::VDSVectorFourCompressedData::?$BasicUpdateProtocol` | `0x18f9450` | `0x845ab0` |
| `Quazal::VDSVectorFourData::?$BasicUpdateProtocol` | `0x18f9424` | `0x845ab0` |
| `Quazal::VDSVectorThreeCompressedData::?$BasicUpdateProtocol` | `0x18f94a8` | `0x845ab0` |
| `Quazal::VDSVectorThreeData::?$BasicUpdateProtocol` | `0x18f947c` | `0x845ab0` |
| `Quazal::VDSVehicleData::?$BasicUpdateProtocol` | `0x18f9374` | `0x845ab0` |
| `Quazal::VDSVehiclePhysics::?$BasicUpdateProtocol` | `0x18f93a0` | `0x845ab0` |
| `Quazal::VDSVehicleTurretData::?$BasicUpdateProtocol` | `0x18f9214` | `0x845ab0` |
| `Quazal::VDSZoneData::?$BasicUpdateProtocol` | `0x1a00460` | `0x845ab0` |
| `Quazal::VDSZoneInfo::?$BasicUpdateProtocol` | `0x1a00408` | `0x845ab0` |
| `Quazal::_DDL_MessageString` | `0x18f9920` | `0x8416c0` |
| `Quazal::_DDL_RealmJobEntry` | `0x18d442c` | `0x6631d0` |
| `Quazal::_DDL_RealmStackEntry` | `0x18f9928` | `0x839260` |
| `Quazal::_DDL_RealmTransition` | `0x18d3bb0` | `0x65c3f0` |
| `Quazal::_DDL_SimpleMessage` | `0x18f9910` | `0x838ea0` |
| `Quazal::_DUPSPACE_InfinitySpace` | `0x18f7fe8` | `0x846ce0` |
| `Quazal::_N::VCNetZSession::?$Callback` | `0x19fd538` | `0x84f2f0` |

---

## 9. Mission, Zone & PlaySet Classes (184)

| Class | VTable RVA(s) | First VFunc RVA (`vtable[0]`) |
| :--- | :--- | :--- |
| `AchievementHelper::MissionComplete` | `0x19061d0` | `0x7dbc90` |
| `ActiveMoves::JumpTrickMissionFail` | `0x1909ba4` | `0x7dbc90` |
| `ActiveMoves::JumpTrickMissionRestart` | `0x1909b90` | `0x7dbc90` |
| `ActiveMoves::JumpTrickMissionStart` | `0x1909b7c` | `0x7dbc90` |
| `ActiveMoves::JumpTrickMissionSucceed` | `0x1909bb8` | `0x7dbc90` |
| `DOLevel::ClientMissionSync` | `0x18d2a78` | `0x7dbc90` |
| `DOLevel::EvalSpawnSendMissionGiver` | `0x18d2fb4` | `0x7dbc90` |
| `DOLevel::HostMissionSync` | `0x18d2c08` | `0x7dbc90` |
| `DOLevel::LateJoinMissionSync` | `0x18d2aa0` | `0x7dbc90` |
| `DOLevel::MarkDestroyMission` | `0x18d2c44` | `0x7dbc90` |
| `DOLevel::MissionContext_SetState` | `0x18d2794` | `0x7dbc90` |
| `DOLevel::MissionTagSync` | `0x18d2ab4` | `0x7dbc90` |
| `DOLevel::RequestMarkMissionDestroy` | `0x18d2c58` | `0x7dbc90` |
| `DOLevel::RequestMissionTagSync` | `0x18d2ac8` | `0x7dbc90` |
| `DOLevel::Request_MissionContext_SetState` | `0x18d27a8` | `0x7dbc90` |
| `DOLevel::SyncControlledMissionState` | `0x18d28c0` | `0x7dbc90` |
| `DOLevel::SyncMissionGiverRemote` | `0x18d2f78` | `0x7dbc90` |
| `DOLevel::SyncSelectedMissionSync` | `0x18d2f64` | `0x7dbc90` |
| `DOLevel::WorldMissionSync` | `0x18d2adc` | `0x7dbc90` |
| `DOLevel::ZoneChangeMission` | `0x18d2a8c` | `0x7dbc90` |
| `Eval_BlockAlertMissionGroup` | `0x19dce0c` | `0x12fb3a0` |
| `Eval_BlockMissionPresentations` | `0x19dceec` | `0x12fb3c0` |
| `Eval_LogicExclusiveMissionCheck` | `0x19decac` | `0x12fd160` |
| `Eval_LogicMissionCompleteDelta` | `0x19e0f6c` | `0x13019d0` |
| `Eval_MissionHardcoreCheck` | `0x19ded8c` | `0x12fd2e0` |
| `Eval_MissionInteract` | `0x19df80c` | `0x12fd460` |
| `Eval_MissionLogPlaceholder` | `0x19dee6c` | `0x12fd300` |
| `Eval_MissionPerformanceRatingCheck` | `0x19def4c` | `0x12fd320` |
| `Eval_MissionPlayerAttackTypeCheck` | `0x19df10c` | `0x12fd360` |
| `Eval_MissionPlayerAttackTypeCheck::ActorStartingAttack_Melee` | `0x19dad74` | `0x7dbc90` |
| `Eval_MissionPlayerAttackTypeCheck::ActorStartingAttack_Range` | `0x19dad88` | `0x7dbc90` |
| `Eval_MissionPlayerNotDeadCheck` | `0x19df02c` | `0x12fd340` |
| `Eval_MissionPlayerStateCheck` | `0x19df1ec` | `0x12fd380` |
| `Eval_MissionPlayerTypeCheck` | `0x19df2cc` | `0x12fd3a0` |
| `Eval_MissionScoreCheck` | `0x19df3ac` | `0x12fd3c0` |
| `Eval_MissionState` | `0x19df48c` | `0x12fd3e0` |
| `Eval_MissionSubTask` | `0x19df56c` | `0x12fd400` |
| `Eval_MissionSubTaskLevelTransition` | `0x19df64c` | `0x12fd420` |
| `Eval_MissionTimerCheck` | `0x19df72c` | `0x12fd440` |
| `Eval_ReplayMission` | `0x19dfd5c` | `0x12fe0c0` |
| `Eval_StateResetMission` | `0x19e03ec` | `0x12ffa30` |
| `Eval_StateSetMissionGiver` | `0x19182f4` | `0x9cb430` |
| `Eval_StateWaitForMission` | `0x19e443c` | `0x131db00` |
| `FeatManager::MissionComplete` | `0x19021e0` | `0x7dbc90` |
| `GameFrontEndLayer::PlaysetTagChange` | `0x18e42a8` | `0x7dbc90` |
| `GameFrontEndLayer::ShowMissionAccept` | `0x18e4078` | `0x7dbc90` |
| `HelpManager::MissionCelebrationMsg` | `0x19b9d98` | `0x7dbc90` |
| `HelpManager::MissionPassedMsg` | `0x19b9dac` | `0x7dbc90` |
| `IGPGameFlow::GotoPlayset` | `0x1915f5c` | `0x7dbc90` |
| `Meridian::BlockheadStealthMissionNode` | `0x1950494` (+0x118), `0x19504a4` | `0xd7d360`, `0xd758c0` |
| `Meridian::BlockheadStealthMissionNode::BlockheadStealthMissionDetected` | `0x1950458` | `0x7dbc90` |
| `Meridian::BlockheadStealthMissionNode::BlockheadStealthMissionFailed` | `0x1950444` | `0x7dbc90` |
| `Meridian::BlockheadStealthMissionNode::BlockheadStealthMissionOutOfRange` | `0x195046c` | `0x7dbc90` |
| `Meridian::BlockheadStealthMissionNode::BlockheadStealthMissionSafe` | `0x1950480` | `0x7dbc90` |
| `Meridian::BlockheadStealthMissionNodeDefinition` | `0x194ee7c` | `0x13c46d0` |
| `Meridian::BrawlSideMissionHubManagerNode` | `0x195eeec` (+0x60), `0x195eefc` (+0x18), `0x195ef04` (+0x14), `0x195ef14` | `0xdff800`, `0xe044a0`, `0xdff810`, `0x13e0400` |
| `Meridian::BrawlSideMissionHubManagerNode::GatewayTagChangeHandler` | `0x195dadc` | `0x7dbc90` |
| `Meridian::BrawlSideMissionHubManagerNodeDefinition` | `0x195daf0` | `0x13c46d0` |
| `Meridian::ChallengeTalkToMissionGiverNode` | `0x195592c` (+0x2C), `0x195593c` (+0x14), `0x1955944` | `0xdab7f0`, `0xdacf00`, `0xd87070` |
| `Meridian::ChallengeTalkToMissionGiverNodeDefinition` | `0x19554c8` | `0x13c46d0` |
| `Meridian::ExclusiveMissionActiveQueryDefinition` | `0x1955050` | `0x13c46d0` |
| `Meridian::ExclusiveMissionActiveQueryNode` | `0x1955094` (+0x14), `0x19550a4` | `0xdac050`, `0x174530` |
| `Meridian::ExclusiveMissionCheckNode` | `0x19e88dc` (+0x6C), `0x19e88ec` | `0x1346740`, `0x103e80` |
| `Meridian::ExclusiveMissionCheckNodeDefinition` | `0x19e66a8` | `0x13c46d0` |
| `Meridian::JonMPlaysetNode` | `0x194c668` (+0x20), `0x194c67c` | `0xd5af50`, `0x134d5d0` |
| `Meridian::JonMPlaysetNodeDefinition` | `0x194b8a8` | `0x13c46d0` |
| `Meridian::MissionCompetencyTracker` | `0x19e75bc` (+0x48), `0x19e75cc` | `0x1341a40`, `0x133e2a0` |
| `Meridian::MissionCompetencyTrackerDefinition` | `0x19e6428` | `0x13c46d0` |
| `Meridian::MissionMonitorNode` | `0x19e6e60` (+0xEC), `0x19e6e70` (+0x28), `0x19e6e7c` | `0x133f5f0`, `0x1344090`, `0x3e8840` |
| `Meridian::MissionMonitorNode::MISSION_ABORT_MESSAGE` | `0x19e5fd4` | `0x7dbc90` |
| `Meridian::MissionMonitorNode::MISSION_DELETED_MESSAGE` | `0x19e5fe8` | `0x7dbc90` |
| `Meridian::MissionMonitorNodeDefinition` | `0x19e5ffc` | `0x13c46d0` |
| `Meridian::MissionNodeBase` | `0x19e7090` (+0x44), `0x19e70a4` | `0x1340290`, `0x1367eb0` |
| `Meridian::MissionParentGraphNode` | `0x195f568` (+0x20), `0x195f57c` | `0x1068990`, `0x134d5d0` |
| `Meridian::MissionParentGraphNodeDefinition` | `0x195e29c` | `0x13c46d0` |
| `Meridian::MissionPresentationListNode` | `0x19e8080` (+0xD4), `0x19e8094` | `0x1343420`, `0x133b830` |
| `Meridian::MissionPresentationListNode::PRESENTATION_ACTIVATE_MESSAGE` | `0x19e6b30` | `0x7dbc90` |
| `Meridian::MissionPresentationListNode::PRESENTATION_COMPLETE` | `0x19e6b1c` | `0x7dbc90` |
| `Meridian::MissionPresentationListNodeDefinition` | `0x19e6b44` | `0x13c46d0` |
| `Meridian::MissionProgressHUD` | `0x19e7650` (+0x48), `0x19e7664` | `0x1341ad0`, `0x133e2a0` |
| `Meridian::MissionProgressHUDDefinition` | `0x19e646c` | `0x13c46d0` |
| `Meridian::MissionQueryDefinition` | `0x1955018` | `0x13c46d0` |
| `Meridian::MissionQueryNode` | `0x1955e38` (+0x2C), `0x1955e4c` | `0xdb29b0`, `0xd87070` |
| `Meridian::MissionReplay` | `0x19e7774` (+0x54), `0x19e7784` | `0x1341bf0`, `0x106fd50` |
| `Meridian::MissionReplayDefinition` | `0x19e64f0` | `0x13c46d0` |
| `Meridian::MissionRumpusObjectTriggerNode` | `0x1955b3c` (+0x5C), `0x1955b4c` (+0x28), `0x1955b54` | `0xdb21a0`, `0xdb5350`, `0x13af950` |
| `Meridian::MissionRumpusObjectTriggerNode::ObjectNotification` | `0x1954dcc` | `0xb98d40` |
| `Meridian::MissionRumpusObjectTriggerNodeDefinition` | `0x1954ddc` | `0x13c46d0` |
| `Meridian::MissionSubtaskLevelTransition` | `0x19e76e4` (+0x48), `0x19e76f4` | `0x1341b60`, `0x133e2a0` |
| `Meridian::MissionSubtaskLevelTransitionDefinition` | `0x19e64a8` | `0x13c46d0` |
| `Meridian::MissionTimer` | `0x19e7894` (+0x54), `0x19e78a4` | `0x1341d10`, `0x106fd50` |
| `Meridian::MissionTimerAdjust` | `0x19e7924` (+0x48), `0x19e7934` | `0x1341da0`, `0x133e2a0` |
| `Meridian::MissionTimerAdjustDefinition` | `0x19e65b8` | `0x13c46d0` |
| `Meridian::MissionTimerDefinition` | `0x19e6580` | `0x13c46d0` |
| `Meridian::MissionZoneCheck` | `0x19e7804` (+0x54), `0x19e7814` | `0x1341c80`, `0x106fd50` |
| `Meridian::MissionZoneCheckDefinition` | `0x19e6528` | `0x13c46d0` |
| `MissionContext` | `0x19d473c` | `0x12769b0` |
| `MissionEncounterController` | `0x19c9c38` | `0x3fa50` |
| `MissionEncounterController::MissionEncounterControllerData` | `0x19c6d30` | `0x1172440` |
| `MissionEncounterController::MissionGenericControllerData` | `0x19c73c4` | `0x11782f0` |
| `MissionEncounterController::MissionInteractControllerData` | `0x19ccf7c` | `0x11ca8e0` |
| `MissionFeat` | `0x1902a9c` | `0x8b94e0` |
| `MissionGiverChallengeData::SelectionScreen` | `0x19bf880` | `0x8aa1c0` |
| `MissionGiverDataMessage::StepOff` | `0x19bf144` | `0x7dbc90` |
| `MissionLoadTask` | `0x19d3520` | `0x1260760` |
| `MissionManager` | `0x19cb5b4` (+0x8), `0x19cb5c0` (+0x4), `0x19cb5cc` | `0x11b9a60`, `0x117bee0`, `0x11bac10` |
| `MissionManager::ActiveMissionSelected` | `0x19c6d38` | `0x7dbc90` |
| `MissionManager::CustomBitMask_Delete` | `0x19c6d9c` | `0x7dbc90` |
| `MissionManager::DestroyTaggedMissions` | `0x19c6d74` | `0x7dbc90` |
| `MissionManager::FocusPointDisable` | `0x19c6d4c` | `0x7dbc90` |
| `MissionManager::FocusPointEnable` | `0x19c6d60` | `0x7dbc90` |
| `MissionManager::MissionHealSender` | `0x19c6d88` | `0x7dbc90` |
| `MissionManagerGame` | `0x1917cd8` (+0x8), `0x1917ce4` (+0x4), `0x1917cf4` | `0x9c1580`, `0x117bee0`, `0x11bac10` |
| `MissionManagerGame::ActorTossedInWell` | `0x1916604` | `0x7dbc90` |
| `MissionManagerGame::AvatarHitWater` | `0x1916654` | `0x7dbc90` |
| `MissionManagerGame::BlockheadHitWater` | `0x1916668` | `0x7dbc90` |
| `MissionManagerGame::BullseyeRaceStarted` | `0x1916708` | `0x7dbc90` |
| `MissionManagerGame::DriverBailed` | `0x19166f4` | `0x7dbc90` |
| `MissionManagerGame::ExitCarParks` | `0x1916758` | `0x7dbc90` |
| `MissionManagerGame::FinishedRespawn` | `0x191667c` | `0x7dbc90` |
| `MissionManagerGame::GoldPilePicked` | `0x1916618` | `0x7dbc90` |
| `MissionManagerGame::LoadedSavedGame` | `0x1916744` | `0x7dbc90` |
| `MissionManagerGame::SmashCrate` | `0x191662c` | `0x7dbc90` |
| `MissionManagerGame::SmashPumpkin` | `0x1916640` | `0x7dbc90` |
| `MissionManagerGame::UnlockSlideViewer` | `0x1916730` | `0x7dbc90` |
| `MissionManagerGame::VehicleFlip` | `0x19166a4` | `0x7dbc90` |
| `MissionManagerGame::VehicleRoll` | `0x1916690` | `0x7dbc90` |
| `MissionManagerGame::VehicleSpin` | `0x19166b8` | `0x7dbc90` |
| `MissionManagerGame::VehicleStart` | `0x19166e0` | `0x7dbc90` |
| `MissionManagerGame::VehicleStop` | `0x19166cc` | `0x7dbc90` |
| `MissionManagerGame::flushStart` | `0x191671c` | `0x7dbc90` |
| `MissionNavData::MessageHandlerData::ChallengeActivate` | `0x18f332c` | `0x7dbc90` |
| `MissionNavData::MessageHandlerData::CheckCompass` | `0x18f3368` | `0x7dbc90` |
| `MissionNavData::MessageHandlerData::DisableHudMarkerShowMe` | `0x18f3390` | `0x7dbc90` |
| `MissionNavData::MessageHandlerData::EnableHudMarkerShowMe` | `0x18f337c` | `0x7dbc90` |
| `MissionNavData::MessageHandlerData::HideCompassOverride` | `0x18f3340` | `0x7dbc90` |
| `MissionNavData::MessageHandlerData::HidePlayerCompassOverride` | `0x18f3354` | `0x7dbc90` |
| `MissionNavData::MessageHandlerData::UpdateHudMarkerShowMe` | `0x18f33a4` | `0x7dbc90` |
| `MissionNavEventSender` | `0x18f3e48` | `0x7fbb10` |
| `MissionNode` | `0x19cd234` | `0x11bddb0` |
| `MissionNode::ActivateMissionHelp` | `0x19c6ce0` | `0x7dbc90` |
| `MissionNode::DeclineMissionHelp` | `0x19c6cf4` | `0x7dbc90` |
| `MissionNode::EvaluatorActivated` | `0x19c6c90` | `0x7dbc90` |
| `MissionNode::EvaluatorDeactivated` | `0x19c6ca4` | `0x7dbc90` |
| `MissionNode::EvaluatorLoadFromSave_Fail` | `0x19c6ccc` | `0x7dbc90` |
| `MissionNode::EvaluatorLoadFromSave_Success` | `0x19c6cb8` | `0x7dbc90` |
| `MissionNode::TriggerPrimedRewardEffects` | `0x19c6c7c` | `0x7dbc90` |
| `MissionNode::TriggerPrimedRewards` | `0x19c6c68` | `0x7dbc90` |
| `MissionNodeGame` | `0x191676c` | `0x11bddb0` |
| `MissionReplayManager` | `0x19cb870` | `0x11cedf0` |
| `MissionReplayManagerGame` | `0x19165f4` | `0x9b2b80` |
| `MissionResourceManager` | `0x19c751c` | `0x1185910` |
| `MissionTagManager` | `0x19bbd9c` | `0x10b9ae0` |
| `MissionUnlockGraph` | `0x19cbf4c` (+0x4), `0x19cbf64` | `0x11c1eb0`, `0x11d0260` |
| `MissionUnlockGraph::BitmaskSetLoadedData` | `0x19c6e48` | `0x7dbc90` |
| `MissionUnlockGraph::BitmaskSetUnloadedData` | `0x19c6e5c` | `0x7dbc90` |
| `MissionUnlockGraph::CleanZoneData` | `0x19c6e84` | `0x7dbc90` |
| `MissionUnlockGraph::EnemyAttackedByAvatar` | `0x19c6ed4` | `0x7dbc90` |
| `MissionUnlockGraph::LoadZoneData` | `0x19c6e70` | `0x7dbc90` |
| `MissionUnlockGraph::OUTJanglesTotalGameTime` | `0x19c6f24` | `0x7dbc90` |
| `MissionUnlockGraph::PrepForClient` | `0x19c6efc` | `0x7dbc90` |
| `MissionUnlockGraph::PrepForHost` | `0x19c6ee8` | `0x7dbc90` |
| `MissionUnlockGraph::RequestSaveData` | `0x19c6eac` | `0x7dbc90` |
| `MissionUnlockGraph::RequestSerializedData` | `0x19c6e98` | `0x7dbc90` |
| `MissionUnlockGraph::ResetCampaignMissions` | `0x19c6f10` | `0x7dbc90` |
| `MissionUnlockGraph::StartingZoneLauncher` | `0x19c6ec0` | `0x7dbc90` |
| `MissionUnlockGraphGame` | `0x19165a4` (+0x4), `0x19165bc` | `0x11c1eb0`, `0x9b2b60` |
| `Missions::AbortInterface` | `0x1901e08` | `0xeb9b85` |
| `ModQueryPlayset` | `0x19c24dc` | `0x11356f0` |
| `PresentationListElement_DialogGame::ActivateMissionHelp` | `0x191623c` | `0x7dbc90` |
| `PresentationListElement_DialogGame::TriggerMissionCompleteMsg` | `0x1916228` | `0x7dbc90` |
| `RumpusGameplay::MissionPassHandler` | `0x192ecdc` | `0x7dbc90` |
| `RumpusToy::RoomMission` | `0x192428c` | `0xa3e6b0` |
| `RumpusToy::RoomMission::Notify` | `0x191f3f8` | `0xb98d40` |
| `SaveGameManager::SaveAndContinuePlayset` | `0x19a40e0` | `0x7dbc90` |
| `TS3Hud::ShowMissionLogTutorial` | `0x193403c` | `0x7dbc90` |
| `Tardis::MissionResetRule` | `0x19c1534` | `0x1125680` |
| `UI_DataI::MissionGetter` | `0x18e6570` | `0x76ac90` |
| `WorldMissionController` | `0x19c9ce4` | `0x3fa50` |
| `WorldMissionController::AttemptActivateAlertMission` | `0x19c6d1c` | `0x7dbc90` |
| `WorldMissionController::WorldMissionControllerData` | `0x19d3464` | `0x125fc60` |
| `ZoneManager::ZoneLoadTask` | `0x19a6574` | `0x10c46a0` |
| `ZoneManager::ZoneTransitionCompletedTask` | `0x19a63bc` | `0x10c46a0` |
| `ZoneManager::ZoneUnloadTask` | `0x19a6a0c` | `0x10c46a0` |

---

## 10. Key `.rdata` Anchor Strings for XREF Scanning

### Network Sync & PlaySet/ToyBox Strings
| RVA | String |
| :--- | :--- |
| `0x1746190` | `IsMaster` |
| `0x18d5228` | `LevelUnpublishStarted` |
| `0x18d5240` | `LevelPublishStarted` |
| `0x18e83b0` | `Scn_HostOnlyMessage_SelectRace` |
| `0x1906318` | `LevelPublishDone` |
| `0x190e92c` | `MagnetActor` |
| `0x19641b8` | `Duplicated object already published` |
| `0x1964294` | `Duplicated object (generic) cannot publish` |
| `0x1966488` | `JobProcessJoinRequest::PublishStation` |
| `0x19a5594` | `SharedText_HostOnly` |
| `0x19a6af4` | `publish/auth/` |
| `0x19a78bc` | `TargetIsMasterOfMaster` |
| `0x19ad824` | `BrainSyncStateUID` |
| `0x19b101c` | `UNPUBLISH` |
| `0x19b105c` | `PUBLISH` |
| `0x19b1064` | `WAIT_TO_PUBLISH` |
| `0x19c3c5c` | `hostonly` |
| `0x19c7488` | `HostOnly` |
| `0x19d8770` | `p:BrainSyncState` |
| `0x19d8c28` | `BTActionSetBrainSyncState` |
| `0x19fda2c` | `GenericNetActor` |

### Mission & Zone Strings
| RVA | String |
| :--- | :--- |
| `0x18d4890` | `SyncControlledMissionState` |
| `0x18d49d8` | `SyncMissionGiverRemote` |
| `0x18d9354` | `Enemy_MissionManagerCloneActorTags` |
| `0x18ddf0c` | `MissionManager_AbandonMission` |
| `0x18ddf2c` | `MissionManager_AbortExclusiveMission` |
| `0x18ddf54` | `MissionManager_TalkToMissionGiver` |
| `0x18e492c` | `QuestObjective` |
| `0x18e8764` | `objectives` |
| `0x18e9100` | `Objective` |
| `0x18eb99c` | `Mission_GetMissionObjectives` |
| `0x18ec0fc` | `Prestige_GetObjectives` |
| `0x1917d64` | `MissionManager` |
| `0x1930ca8` | `objective` |
| `0x19468b8` | `specialObjectiveComplete` |
| `0x195630c` | `MissionState` |
| `0x19a5150` | `ReceiveObjectives` |
| `0x19a6a4c` | `D:\in3\Main\Octane\Code\GameCommon\main/ZoneManager.cpp` |
| `0x19a7bd4` | `ZoneManager_IsPrefixInZoneName` |
| `0x19a7bf4` | `ZoneManager_GetActorsZoneDataString` |
| `0x19a7c18` | `ZoneManager_GetActorsZoneDataBool` |
| `0x19a7c3c` | `ZoneManager_GetZoneDataFloat` |
| `0x19a7c5c` | `ZoneManager_GetZoneDataBool` |
| `0x19a7c78` | `ZoneManager_GetZoneDataString` |
| `0x19a95c0` | `MissionManager_IsMissionActive` |
| `0x19aa388` | `ZoneEvents` |
| `0x19c8ab4` | `MissionStateChanged` |
| `0x19ca008` | `%s %d Objective` |
| `0x19d5228` | `ObjectiveUnlocking` |
| `0x19db984` | `MissionState_FAILED` |
| `0x19db998` | `MissionState_COMPLETEDHARD` |
| `0x19db9b4` | `MissionState_COMPLETEDMEDIUM` |
| `0x19db9d4` | `MissionState_COMPLETED` |
| `0x19db9ec` | `MissionState_ACTIVE` |
| `0x19dba00` | `MissionState_AVAILABLE` |
| `0x19dba18` | `MissionState_LOCKED` |
| `0x19dba2c` | `Eval_MissionState` |

### High-Signal Quazal / Net-Z Strings (first 100 of 328)
| RVA | String |
| :--- | :--- |
| `0x172660c` | `MOUSEMIDDLE` |
| `0x172d910` | `TransformComponentCopy` |
| `0x1730a44` | `ProcessorNode::TransformComponentProcessorDecompose` |
| `0x1730a78` | `ProcessorNode::TransformComponentProcessorCompose` |
| `0x1734b48` | `TransformCopyProcessor` |
| `0x173657c` | `Samurai::TransformCopyProcessor` |
| `0x173d884` | `g_carEyes_eyeLids_bottom_right_middle` |
| `0x173d8f4` | `g_carEyes_eyeLids_bottom_left_middle` |
| `0x173d940` | `g_carEyes_eyeLids_top_right_middle` |
| `0x173d9cc` | `g_carEyes_eyeLids_top_left_middle` |
| `0x1748e30` | `D:\in3\Main\Octane\ThirdParty\NetZ\win32\include\NetZ/src/Core/DOCore/SelectionIteratorTemplate.h` |
| `0x1760710` | `MIDDLE_BUTTON` |
| `0x17618d4` | `MIDDLE_MOUSE_UP` |
| `0x17618e4` | `MIDDLE_MOUSE_DOWN` |
| `0x17618f8` | `MIDDLE_CLICK` |
| `0x176403c` | `middleMouseUp` |
| `0x176404c` | `middleMouseDown` |
| `0x176405c` | `middleClick` |
| `0x1784666` | `DDDDL4` |
| `0x1784806` | `DDDDLt@@` |
| `0x18d3e24` | `D:\in3\Main\Game\Code\Network/NetZ/DOLevel.cpp` |
| `0x18d6764` | `PlatformCreatureQuarterback_GROUP` |
| `0x18d6b58` | `Cntrl_SaddleAttach` |
| `0x18dd654` | `PlatformCreatureQB_TestActorOn` |
| `0x18dd674` | `PlatformCreatureQB_GetHideVars` |
| `0x18dd694` | `PlatformCreatureQB_SetHideVars` |
| `0x18dd6b4` | `PlatformCreatureQB_SetState` |
| `0x18dd6d0` | `PlatformCreatureQB_GetIsMaster` |
| `0x18e4600` | `Middle` |
| `0x18ebc3c` | `Customize_InformCustomizeEnd` |
| `0x18ebc5c` | `Customize_InformCustomizeBegin` |
| `0x18ecf30` | `UI_IsCloudMigrationEnabled` |
| `0x18ecf4c` | `UI_IsCloudMigrationComplete` |
| `0x18f18f8` | `AddLightEnergy` |
| `0x18f80a8` | `D:\in3\Main\Game\.builds\in3\win32\.intermediates\consumer\Game\Network\NetZ\doplayerddl.cpp` |
| `0x18f8118` | `D:\in3\Main\Game\.builds\in3\win32\.intermediates\consumer\Game\Network\NetZ\docharacterddl.cpp` |
| `0x18f8198` | `D:\in3\Main\Game\.builds\in3\win32\.intermediates\consumer\Game\Network\NetZ\doturretddl.cpp` |
| `0x18f8208` | `D:\in3\Main\Game\.builds\in3\win32\.intermediates\consumer\Game\Network\NetZ\doflippyturretddl.cpp` |
| `0x18f8280` | `D:\in3\Main\Game\.builds\in3\win32\.intermediates\consumer\Game\Network\NetZ\dovehicleddl.cpp` |
| `0x18f8318` | `D:\in3\Main\Game\.builds\in3\win32\.intermediates\consumer\Game\Network\NetZ\dorigidbodyddl.cpp` |
| `0x18f8388` | `D:\in3\Main\Game\.builds\in3\win32\.intermediates\consumer\Game\Network\NetZ\dophysicsmessageddl.cpp` |
| `0x18f8418` | `D:\in3\Main\Game\.builds\in3\win32\.intermediates\consumer\Game\Network\NetZ\dophysicsrigidbodyddl.cpp` |
| `0x18f8498` | `D:\in3\Main\Game\.builds\in3\win32\.intermediates\consumer\Game\Network\NetZ\dophysicsweaponddl.cpp` |
| `0x18f8510` | `D:\in3\Main\Game\.builds\in3\win32\.intermediates\consumer\Game\Network\NetZ\dophysicsbombddl.cpp` |
| `0x18f8588` | `D:\in3\Main\Game\.builds\in3\win32\.intermediates\consumer\Game\Network\NetZ\dophysicsmissileddl.cpp` |
| `0x18f8608` | `D:\in3\Main\Game\.builds\in3\win32\.intermediates\consumer\Game\Network\NetZ\dophysicsrumpusblockddl.cpp` |
| `0x18f86a0` | `D:\in3\Main\Game\.builds\in3\win32\.intermediates\consumer\Game\Network\NetZ\dophysicsrumpusblockaiddl.cpp` |
| `0x18f8728` | `D:\in3\Main\Game\.builds\in3\win32\.intermediates\consumer\Game\Network\NetZ\dorumpusscoreboardddl.cpp` |
| `0x18f87a8` | `D:\in3\Main\Game\.builds\in3\win32\.intermediates\consumer\Game\Network\NetZ\dolevelddl.cpp` |
| `0x18f88b0` | `D:\in3\Main\Game\.builds\in3\win32\.intermediates\consumer\Game\Network\NetZ\doraceownerddl.cpp` |
| `0x18f8980` | `D:\in3\Main\Game\.builds\in3\win32\.intermediates\consumer\Game\Network\NetZ\doinviteownerddl.cpp` |
| `0x18f8a08` | `D:\in3\Main\Game\.builds\in3\win32\.intermediates\consumer\Game\Network\NetZ\doprojectileddl.cpp` |
| `0x18f8aa0` | `D:\in3\Main\Game\.builds\in3\win32\.intermediates\consumer\Game\Network\NetZ\doexplosionddl.cpp` |
| `0x18f8b28` | `D:\in3\Main\Game\.builds\in3\win32\.intermediates\consumer\Game\Network\NetZ\docellddl.cpp` |
| `0x18f8d00` | `D:\in3\Main\Game\.builds\in3\win32\.intermediates\consumer\Game\Network\NetZ\dogameeditorddl.cpp` |
| `0x18f8e00` | `D:\in3\Main\Game\.builds\in3\win32\.intermediates\consumer\Game\Network\NetZ\docustbuildingddl.cpp` |
| `0x18f8eb0` | `D:\in3\Main\Game\.builds\in3\win32\.intermediates\consumer\Game\Network\NetZ\docustinteriorddl.cpp` |
| `0x18f8f38` | `D:\in3\Main\Game\.builds\in3\win32\.intermediates\consumer\Game\Network\NetZ\dorumpustoyddl.cpp` |
| `0x18f901c` | `Invalid dataset index` |
| `0x18f98d8` | `D:\in3\Main\Game\Code\Network/NetZ/DSLevelData.cpp` |
| `0x18f9950` | `D:\in3\Main\Game\Code\Network/NetZ/DSContentData.cpp` |
| `0x18fab98` | `D:\in3\Main\Game\.builds\in3\win32\.intermediates\consumer\Game\Network\NetZ\infinityspaceddl.cpp` |
| `0x18fb2e0` | `D:\in3\Main\Game\.builds\in3\win32\.intermediates\consumer\Game\Network\NetZ\doexpendablesmanagerddl.cpp` |
| `0x18fc7fc` | `D:\in3\Main\Game\Code\Network/NetZ/DOPhysicsRumpusBlock.cpp` |
| `0x18ffcb8` | `RumpusEditorTransformCommand` |
| `0x1908b18` | `ConfirmCondition` |
| `0x190f978` | `DesiredLeadAtMiddleForMaxSkill` |
| `0x191710c` | `Stat_MIS_SADDLE_BLANKET` |
| `0x1928b3c` | `BH_EnableDistanceMigration` |
| `0x1929f8c` | `ConfirmComboReaction` |
| `0x192bc70` | `Combat_EnableDistanceMigration` |
| `0x1935a1c` | `AddListItem` |
| `0x1942924` | `MiddleCarCreationKeys` |
| `0x1942d6c` | `PlatformCreatureQuarterback` |
| `0x1959f80` | `AddLavaControl` |
| `0x1962c68` | `m_strStationURL1` |
| `0x1962c7c` | `m_strStationURL2` |
| `0x1962c90` | `m_strStationURL3` |
| `0x1962ca4` | `m_strStationURL4` |
| `0x1962cb8` | `m_strStationURL5` |
| `0x1962d1c` | `D:/ava-netz/NetZ/src/Core/DOCore/IDGeneratorDDL.cpp` |
| `0x1962e44` | `D:/ava-netz/NetZ/src/Core/DOCore/PromotionRefereeDDL.cpp` |
| `0x1962fb8` | `D:/ava-netz/NetZ/src/Core/DOCore/RootDODDL.cpp` |
| `0x1963130` | `D:/ava-netz/NetZ/src/Core/DOCore/SessionDDL.cpp` |
| `0x1963180` | `ReportFault` |
| `0x1963420` | `D:/ava-netz/NetZ/src/Core/DOCore/StationDDL.cpp` |
| `0x1963694` | `D:/ava-netz/NetZ/src/Core/SessionClock/SessionClockDDL.cpp` |
| `0x19636d0` | `SessionClock` |
| `0x19637bc` | `D:/ava-netz/NetZ/src/Core/DupSpace/DefaultCellDDL.cpp` |
| `0x196387c` | `m_idDupSpace` |
| `0x196388c` | `D:/ava-netz/NetZ/src/Core/DOCore/AddToStoreOperation.cpp` |
| `0x1963968` | `D:/ava-netz/NetZ/src/Core/DOCore/BundlingPolicy.cpp` |
| `0x196399c` | `D:/ava-netz/NetZ/src/Core/DOCore/CallMethodOperation.cpp` |
| `0x1963ac8` | `D:/ava-netz/NetZ/src/Core/DOCore/CallRegister.cpp` |
| `0x1963ba0` | `D:/ava-netz/NetZ/src/Core/DOCore/ChangeDupSetOperation.cpp` |
| `0x1963bdc` | `D:/ava-netz/NetZ/src/Core/DOCore/CreateMasterOperation.cpp` |
| `0x1963c18` | `D:/ava-netz/NetZ/src/Core/DOCore/ChangeMasterStationOperation.cpp` |
| `0x1963d2c` | `D:/ava-netz/NetZ/src/Core/DOCore/DataSetPerfCounters.cpp` |
| `0x1963e98` | `ErrorRMCDispatchFailed` |
| `0x1963ec4` | `ErrorMigrationInProgress` |

---

## 11. Play Set Campaign, Save, Lock & Mission Sync Map (for `PLAYSET_MAP_SYNC_ARCHITECTURE.md`)

Extracted directly from `DisneyInfinity3.exe` (`ImageBase = 0x00400000`) to map the 4 layers of Play Set synchronization:

### Layer 1: Campaign & Progression (Locks, Stats, Mission Graph)
| Component / Message | VTable RVA | String RVA | Code XREF Function RVAs | Role |
| :--- | :--- | :--- | :--- | :--- |
| `LockManager` | `0x19d027c` | `0x1907420` | `0x8df620` | Core lock registry (`PrepForClient` `0x19d0194`, `PrepForHost` `0x19d01a8`, `RequestSerializedData` `0x19d016c`) |
| `DOLevel::HostLockSync` / `ClientLockSync` | `0x18d2b04` / `0x18d294c` | `0x18d4d24` / `0x18d4e30` | `0x66591e`, `0x1210d90`, `0x1210f50` | Native lock synchronization messages |
| `StatsManager::LoadZoneData` | `0x19b9ed8` | — | — | Loads zone/playset stats |
| `DOLevel::HostStatSync` / `ClientStatSync` | `0x18d2af0` / `0x18d2938` | `0x18d3e60` / `0x18d4e40` | `0x65ed40`, `0x66591e`, `0x10a0e90` | Native stats synchronization messages |
| `MissionManager` / `MissionManagerGame` | `0x19cb5b4` / `0x1917cd8` | `0x1917d64` | `0x9c13f0`, `0x1185090` | Mission graph, active/available states, `LoadedSavedGame` (`0x1916744`) |
| `MissionUnlockGraph::LoadZoneData` / `CleanZoneData` | `0x19c6e70` / `0x19c6e84` | — | — | Mission unlock graph per zone |
| `DOLevel::HostMissionSync` / `ClientMissionSync` | `0x18d2c08` / `0x18d2a78` | `0x18d4b70` / `0x18d4d5c` | `0x66591e` | Native mission sync handlers in `DOLevel` |
| `LateJoinMissionSync` / `WorldMissionSync` / `SyncSelectedMissionSync` | — | `0x18d4d48` / `0x18d4a8c` / `0x18d4904` | `0x66591e`, `0x666ac1`, `0x1174e1a`, `0x1174e8a` | Built-in mission sync & late-join message hooks |
| `MissionSave` (`ZONE` / `PLAYSET` / `GLOBAL`) | — | `0x19cc018`..`0x19cc064` | `0x11c1eb0` | Mission persistence scopes |

### Layer 2: Zone Save & Placed Object State
| Component / String | VTable RVA | String RVA | Code XREF Function RVAs | Role |
| :--- | :--- | :--- | :--- | :--- |
| `DOLevel::LoadZoneData` | `0x18d3234` | `0x18d46e8` | `0x6672fc`, `0x78354d`, `0x8f31a0`, `0x99d5f0`, `0x9a3407`, `0xa04f30`, `0xb29930` | Triggers zone data load across subsystems |
| `SaveZoneData` / `LoadZoneDataComplete` | — | `0x1915958` / `0x1915928` | `0x9a3407`, `0xb29930`, `0xfaa630`, `0xfaa800` | Zone save/load lifecycle messages |
| `DSMasterZoneData` / `DSZoneData` | `0x18fb22c` / `0x19fd48c` | — | — | Quazal Net-Z Datasets for zone state |
| `RumpusObjEx` (`Load`/`Save`/`Send`/`ProcessZoneData`) | `0x192e6a8`..`0x192e6f8` | — | — | Placed object zone serialization & network send |
| `CMeridianSaveGameSerializer` | `0x173ea70` | — | — | Serializes Meridian logic graph persistent variables |
| `RequestSaveData` | — | `0x19a6584` | `0xf81190`, `0x11d5311` | Requests in-memory save data buffer |

### Guest Read-Only Save Isolation & Loading Screen Barrier
| Component / String | VTable RVA | String RVA | Code XREF Function RVAs | Role |
| :--- | :--- | :--- | :--- | :--- |
| `CSaveGameSlot` / `CSaveGameFile` / `CSaveGameObject` | `0x19a3f3c` / `0x19a554c` / `0x173e7f8` | `0x19a3f50` | `0xf3ca40`, `0xf4f140`, `0xf5ddf0`..`0xf5e8b0` | Slot & file-level save I/O (hook target for Guest Read-Only) |
| `SaveGameManager` handlers (`DoAutoSaveWorld`, `DoAutoSaveProfile`, `SaveAndContinuePlayset`, `SaveAndSwitchLevel`, `StorageDisabled`) | `0x19a40b8`..`0x19a411c` | `0x19a5ed8` / `0x19026b0` | `0xf707a5`, `0x13a2000`, `0x8a9550` | Disk write triggers to suppress on joining Client |
| `AutoSaveEnabled` / `ZoneSaveEnabled` / `SaveZoneOverride` | — | `0x1922d38` / `0x19086f4` / `0x19a5a18` | `0xf4f760`, `0xf60970`, `0xfaa4c0`, `0xfa6750`, `0x11bae40` | Runtime save/zone-save gating flags |
| `ZoneManager` tasks (`ZoneLoadTask`, `ZoneTransitionCompletedTask`, `ZoneUnloadTask`) | `0x19a6574` / `0x19a63bc` / `0x19a6a0c` | `0x19aa2f8`..`0x19aa314` | `0xfa4aa0` | Loading screen & zone transition barrier anchors |

---

## 12. Mission Giver `!` Beacon & Emoticon Pipeline (Verified RVAs)

- **`MissionGiverData::UpdateEmoticonAndBeacon` (`0x11D2D80..0x11D3480`)**:
  - Obtains `StateBitmaskComponent*` via `GetComponent(ah, *g_pStateBitmaskCompId)` (`kStateBitmaskDataType` = `0x1E8E5D0` at `0x15D2515`), then dereferences **`*(CustomBitMask**)((uint8_t*)comp + 8)`** — passing `comp` directly instead of `*(comp + 8)` always returns `0`.
  - Evaluates 11 `CustomBitMask` bits (`0x1B9C..0x1BA6`) via `GetBitMaskByIndex` (`0x30F700`) and `CustomBitMask::TestState` (`0x1469200`).
  - Sets/clears bits via `CustomBitMask::SetState` (`0x1461110`) and `CustomBitMask::ClearState` (`0x1461140`).
  - Calls `0x11B9AA0` (maps `0x1BA3` -> `"MissionAvailable_Story"` yellow `!` beam; `0x1BA4`/`0x1B9C..0x1BA6` -> `"MissionAvailableDefault"` blue `!` beam).
  - Applies/removes `TagManager` (`0x1E896F4`) tags `"MissionGivers_Available_Story"` (`0x19CC86C`), `"MissionGivers_Available_Side"` (`0x19CC830`), `"MissionGivers_Available_OpenWorld"` (`0x19CC7F0`), `"MissionGivers_Active_*"` via `TagManager::AddTag` (`0x10A92C0`) / `RemoveTag` (`0x10AC240`) which drive the minimap `!` icons.
  - Note: delayed after zone load by `m_curMissionGiverEmoticonUpdateDelay` (~1–2s), so Host-side scanning must tick periodically after `loadSt == 3`, not only at the instant of initial `HostLockSync`.
- **`LockManager::Deserialize` (`0x1212980`)**: verified `ret 0x0C` (3 stack args: `const void* buf, uint32_t size, uint32_t flags = 0`).
- **`MissionManager::DeserializeHostMissionSync` (`0x1187130`)**: reads `uint32_t count`, skips 28-byte header (`+0x1C`), allocates `0x4C`-byte `MissionRecord`s (`0x1269470`), deserializes each (`0x126CCC0`), applies state (`0x1186BC0`), and appends to `MissionManager+0x1D0`.
- **The ONLY 3 stubbed `DOLevel` handlers in `DisneyInfinity3.exe` (`vt[3] == 0x0043FA50`, `ret 0x0C`)**:
  1. `DOLevel::SessionOpened` (`VTable 0x18D3A70`)
  2. `DOLevel::ClientMissionSync` (`VTable 0x18D2A78`)
  3. `DOLevel::EvalSpawnSendMissionGiver` (`VTable 0x18D2FB4`)
- **Real (non-stubbed) `DOLevel` Mission Giver / Late-Join handlers**:
  - `DOLevel::LateJoinMissionSync` (`VTable 0x18D2AA0`, `vt[3] = 0x65FC00`): Host-only (`IsZoneHost(zoneId)`), calls **`MissionManager::SendHostMissionSyncToLateJoiner` (`0x11D02B0`, `ret 0x18`, 6 args: `zoneId, mode, stationId, 0, 0, 0`)**.
    - `mode == 1`: calls `MissionManager::SerializeMissionChunk` (`0x1176220`, 28-byte `0x1C` header matching `DeserializeHostMissionSync` `0x1187130`) and `MissionManager::SendHostMissionSync` (`0x11764B0`) to send live in-memory `HostMissionSync`!
    - `mode == 2`: reads `"save/playset/mission/zone%..."` from `SaveGameManager`.
  - `DOLevel::SyncMissionGiverRemote` (`VTable 0x18D2F78`, `vt[3] = 0x6606A0`): Client-only (`!IsZoneHost(zoneId)`), unpacks `[zoneId(4B), missionId(4B), action(1B), tagStr]` and calls `MissionManager::SyncMissionGiverRemote` (`0x1176700`, `ret 0x0C`), which resolves `FindMission(missionId, -1)` (`0x1176120`) + `TagManager::FindActorByTag(tagStr)` and calls `MissionRecord::AssignMissionGiver` (`0x1264AB0`, `MissionRecord+0x160 = m_missionGiverHandle`) or `RemoveMissionGiver` (`0x1264BB0`).
  - `MissionManager::BroadcastMsg` (`0x11768F0`, `ret 0x18`, 6 args: `msgId, buf, size, prio, dest, flags`): early-outs when `NetMgr::GetNumStations() <= 1`, so hooking it on Host captures `msgId == 0x0C` (`SyncMissionGiverRemote`) even before Player 2 joins!
  - Note on `CustomBitMask::TestState` (`0x1469200`): internally dereferences `[ecx + 8]` (`BitMask::Test` at `0x2F9AB0`), so `CustomBitMask::TestState` expects `StateBitmaskComponent*` (not `*(comp+8)`), whereas `UpdateEmoticonAndBeacon` (`0x11D252B`) tests `0x1B9C..0x1BA6` on `MissionGiverData`'s own `CustomBitMask`, not on `CCast` `CActor`s.

---

## 13. `SerializerMgr` Packet Flow & `SpawnGroupNode::PreDeserialize` (Verified RVAs)

- **`SerializerMgr::OnPacketRecv` (`0x295D70`, VA `0x00695D70`)**:
  - Calls `OnPacketHeader` (`0x295C60`, VA `0x00695C60`) to read group ID and `outHasMore`.
  - Appends `(gid, bitStream)` to `SerializerMgr+0x805C` (`pendArr`, count at `+0x8060`).
  - When `outHasMore == 0`, calls **`SerializerMgr::FlushPending` (`0x295B60`, VA `0x00695B60`)**.
- **`SerializerMgr::FlushPending` (`0x295B60`) — 3-Loop Pipeline**:
  1. **Loop 1 (`0x295B80`)**: Calls `PreDeserializeGroup(gid, bs, 0, 0)` (`0x294770`, VA `0x00694770`) for every queued `(gid, bs)`.
  2. **Loop 2 (`0x295BB0`)**: Looks up each group's `SerComp` in `*g_ppSerCompMap` (`0x1E028E4`) and calls `comp->vt[0x0C/4](gid)` (`OnGroupPreDeserialized`).
  3. **Loop 3 (`0x295C10`)**: Calls `DeserializeGroup(gid, bs, 0, 0)` (`0x28C0D0`, VA `0x0068C0D0`) for every queued `(gid, bs)`, then frees `bs` if non-null.
- **`SpawnGroupNode::PreDeserialize` (`0x2EEFF0`, VA `0x006EEFF0`)**:
  - Calls `BaseNode::PreDeserialize` (`0x28F4A0`), then when `bs->mode == 1` (deserialize) and `(bs->flags & 1) == 0`, calls `SpawnGroupNode::Spawn(gid, bs)` (`0x2EEA5D`).
  - For `0x001B0001` (`TCW_Coruscant_MASTER`), `OnPacketHeader` leaves `bs` at `raw=0/4, bits=105, bytes=14, tot=44`, Loop 1's 12 child `SpawnGroupNode::PreDeserialize` calls advance `bs` to `raw=4/4, bits=215, bytes=44, tot=44` (~27 bytes of bit-data + 4 raw bytes), and Loop 3 reads `hostCbs=0` (while Client has `cliCbs=51`).
- **`SerializerMgr::AddCallback` (`0x294CA0`, VA `0x00694CA0`) & `GetCurrentGroupId` (`0x283F50`, VA `0x00683F50`)**:
  - Called at `pAddCb + 0x24` when `groupId == 0`. On Play Set Client, `GetCurrentGroupId()` stays stuck on `0x00110017` when async-spawned `StaticFeature` (`0x01504330`) and `BigButton/Toy` (`0x00BB8700`) actors register, dumping all 52 callbacks into `0x00110017` instead of `0x003C0001..28`, `0x00880001..05`, and `0x00200013..1A`.

---

## 14. `NetworkComponent` Publish Flag (`+0x18` bit `0x04`) & `CActor::PublishNetActor` (Verified RVAs)

- **`g_pNetCompId`**: RVA `0x1E8E56C` (Static VA `0x0228E56C`).
- **`NetworkComponent` (`nc`) layout**:
  - `nc + 0x08`: `uint32_t doHandle` (e.g. `0x0E000001..2F`)
  - `nc + 0x14`: `void* ncDo` (`doBase = (uint8_t*)ncDo - 0x1A0`, `doBase + 0x8C = dZone`)
  - **`nc + 0x18`: `uint8_t ncFl` (publish flags!)**:
    - `0x05` (`0x01 | 0x04`) = Published Player `DOCharacter` (e.g. Darth Maul)
    - `0x0D` (`0x01 | 0x04 | 0x08`) = Published Ambient NPC `DOCharacter` (replicated to Client!)
    - **`0x01` (missing bit `0x04`!)** = Unpublished Mission Giver `DOCharacter` (`0x70064000..06`, `0xF0038000..02`, `0x44041000..02`, `0x9C06C000..0x4809F000`) — created on Host with a real `DOCharacter` (`0x01CD53E4`) in `dZ=0x812`, but **never published** to Quazal Net-Z!
- **`CActor::PublishNetActor` (`0x345680`, VA `0x00745680`, `__thiscall`, 0 stack args, 1-hit AOB)**:
  - Checks `NetMgr::IsNetworkActive()`, fetches `NetworkComponent*`, and tail-calls `NetworkComponent::Publish()` (`0x14670F0`, VA `0x018670F0`).
  - All 6 native publish sites (`0xAEB1A8`, `0xAEB864`, `0xD4B694`, `0xD4BE0A`, `0xD4C2EB`, `0xD548C1`) execute `nc[0x18] |= 0x04; CActor::PublishNetActor(cactor);`.
