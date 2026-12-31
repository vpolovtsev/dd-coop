# Steam platform verification

## Integration

Construct a lobby after the game initializes Steam. Check `isValid()`, then pass the lobby by reference to its transport. The transport borrows the lobby and must be destroyed first. The thread that binds Steam owns both objects. Calls from other threads return false, zero or empty results, or do nothing. Steam callbacks can enqueue data from other threads. The game owns Steam initialization, callback dispatch and shutdown.

Call `shutdown()` on either object on the owner thread when callback dispatch is quiescent and Steam is still available. It unregisters call results and callbacks, closes sessions and leaves the lobby. Both objects become invalid. Repeated calls are harmless. If you omit explicit shutdown, destroy the lobby under the same conditions.

If a different thread destroys the lobby while callbacks are registered, the lobby intentionally leaks its runtime to keep Steam's callback pointers valid. `Lobby::wrongThreadLeakCount()` counts these incidents. The registrations remain active, so always shut down on the owner thread before unloading the adapter.

Use `SteamLegacyLobby` with `SteamLegacyTransport` on x86 and `SteamMessagesLobby` with `SteamMessagesTransport` on x64. Both pairs live in `ddcoop::platform`. The shared sources and mock module live under `platform/steam_legacy` and compile for both targets.

- `parseConnectLobby(GetCommandLineW())` returns zero for a missing or invalid lobby ID. Pass a nonzero result to `joinLobby` when ready. Overlay invitations surface as `InviteReceived` events.
- Create and join operations complete asynchronously. Set `setPendingTimeoutMs(value)` before starting a request to change the 15,000 ms default. Tests can supply a steady clock with `setClockForTesting` and restore it with `nullptr`. Both settings are ignored during a request.
- `pollEvents`, `poll` and `send` check the deadline. Expiration unregisters the request, queues one `JoinFailed` event and permits a retry. Continue polling after cancellation or timeout. The adapter matches late results by Steam call handle. It leaves a successful late membership unless the lobby is already active or a pending retry targets it. Once shut down, it cannot observe a later Steam completion.
- Creating a lobby pins the local peer as host. Joining pins the owner returned by the first `GetLobbyOwner` call. If the host leaves, guests receive `MemberLeft` for that peer and stay in the lobby. `hostPeerId()` keeps returning the original ID until the local player leaves or shuts down, even if Steam assigns ownership to a guest.
- `pollEvents` and `poll` drain the callback queue. Only `pollEvents` consumes lobby events. Steam data updates identify the lobby and member. Call `getMetadata` for the keys of interest.
- New lobbies are friends-only, capped at four players. The host publishes `version` and reserves `net_backend` for the lobby's lifetime. DD1 publishes `legacy`. DD2 selects `messages` or `legacy` at creation. Both transports reserve channel `0x4444`.
- Guests follow `net_backend` on entry. A missing key defaults to `legacy` for older lobbies. An unknown value or a requirement for an unavailable Messages interface causes `JoinFailed` and leaves the lobby. Later metadata updates cannot switch the backend.
- Both transports expose `sessionFailureCount(peer)`. Each failure callback for a known peer on the active backend increments that peer's count and closes only their session. Counts survive reconnects and reset when the local player leaves the lobby.
- `SteamMessagesTransport::backend()` reports `Messages`, `LegacyP2P` or `Unavailable`. On AppID 2054970, `fallbackReason()` records why the host selected legacy at creation. Possible reasons are `InterfaceUnavailable`, `RelayUnavailable` and `AuthenticationUnavailable`. It returns `None` for guests and resets on leave.
- `isRelayDegraded()` reports a relay or authentication status at or below -100 in the latest probe. `lastRelayStatus()` returns the raw relay status. Messages sessions stay on Messages through status dips, failed sends and peer failures. Callers can retry on the same backend.

## Local DLL checks

The exact symbol strings below matched read-only `dumpbin /exports` output, including case. The interface strings were also present in the corresponding binaries.

| Game | DLL | Interface versions |
| --- | --- | --- |
| DD1 v02.77 | `M:\SteamLibrary\steamapps\common\DDDA\steam_api.dll` | SteamClient017, SteamFriends015, SteamMatchMaking009, SteamNetworking005, SteamUser018, SteamUtils007 |
| DD2 v07.40 | `L:\SteamLibrary\steamapps\common\Dragons Dogma 2\steam_api64.dll` | SteamClient020, SteamFriends017, SteamMatchMaking009, SteamNetworking006, SteamNetworkingMessages002, SteamNetworkingSockets012, SteamNetworkingUtils004, SteamUser021, SteamUtils010 |

### Common to both adapters (26)

```text
SteamAPI_GetHSteamUser
SteamAPI_GetHSteamPipe
SteamAPI_ISteamClient_GetISteamUser
SteamAPI_ISteamClient_GetISteamFriends
SteamAPI_ISteamClient_GetISteamMatchmaking
SteamAPI_ISteamClient_GetISteamNetworking
SteamAPI_ISteamClient_GetISteamUtils
SteamAPI_ISteamUser_GetSteamID
SteamAPI_RegisterCallback
SteamAPI_UnregisterCallback
SteamAPI_RegisterCallResult
SteamAPI_UnregisterCallResult
SteamAPI_ISteamMatchmaking_CreateLobby
SteamAPI_ISteamMatchmaking_JoinLobby
SteamAPI_ISteamMatchmaking_LeaveLobby
SteamAPI_ISteamFriends_ActivateGameOverlayInviteDialog
SteamAPI_ISteamMatchmaking_SetLobbyData
SteamAPI_ISteamMatchmaking_GetLobbyData
SteamAPI_ISteamMatchmaking_GetNumLobbyMembers
SteamAPI_ISteamMatchmaking_GetLobbyMemberByIndex
SteamAPI_ISteamMatchmaking_GetLobbyOwner
SteamAPI_ISteamNetworking_SendP2PPacket
SteamAPI_ISteamNetworking_ReadP2PPacket
SteamAPI_ISteamNetworking_AcceptP2PSessionWithUser
SteamAPI_ISteamNetworking_CloseP2PSessionWithUser
SteamAPI_ISteamNetworking_GetP2PSessionState
```

### Optional on both adapters

Both installed DLLs export these [ISteamUtils functions](https://partner.steamgames.com/doc/api/ISteamUtils#GetAPICallResult). They let the owner poll expired calls after unregistering the call result. Without them, late cleanup can only handle callbacks that Steam still delivers.

```text
SteamAPI_ISteamUtils_IsAPICallCompleted
SteamAPI_ISteamUtils_GetAPICallResult
```

### Additional DD1 binding

```text
SteamClient
```

DD1 lacks `SteamInternal_CreateInterface`. Its `SteamClient` returns the existing client pointer. The x86 flat wrappers for `GetSteamID`, `GetLobbyMemberByIndex` and `GetLobbyOwner` allocate their own hidden return buffers and return the resulting ID in EDX:EAX. Their disassembly starts at RVAs 0x3D20, 0x2A90 and 0x2AE0 respectively.

### Additional DD2 bindings

```text
SteamAPI_SteamNetworkingMessages_SteamAPI_v002
SteamAPI_SteamNetworkingSockets_SteamAPI_v012
SteamAPI_SteamNetworkingUtils_SteamAPI_v004
SteamAPI_ISteamNetworkingUtils_InitRelayNetworkAccess
SteamAPI_ISteamNetworkingUtils_GetRelayNetworkStatus
SteamAPI_ISteamNetworkingSockets_GetAuthenticationStatus
SteamAPI_ISteamNetworkingMessages_SendMessageToUser
SteamAPI_ISteamNetworkingMessages_ReceiveMessagesOnChannel
SteamAPI_ISteamNetworkingMessages_AcceptSessionWithUser
SteamAPI_ISteamNetworkingMessages_CloseSessionWithUser
SteamAPI_ISteamNetworkingMessages_GetSessionConnectionInfo
SteamAPI_SteamNetworkingMessage_t_Release
SteamInternal_CreateInterface
SteamAPI_ISteamUtils_GetAppID
```

## MSVC ABI checks

The [callback declarations](src/common/callbacks.hpp) use Windows pack 8 with byte-packed SteamID payloads. The test dispatcher calls raw vtable slots 0, 1 and 2 for the three-argument Run, single-argument Run and GetCallbackSizeBytes respectively. Field offsets and sizes are in bytes.

| Layout | x86 | x64 |
| --- | ---: | ---: |
| CCallbackBase size | 12 | 16 |
| m_nCallbackFlags offset | 4 | 8 |
| m_iCallback offset | 8 | 12 |
| CCallResult size | 32 | 40 |
| m_hAPICall offset | 16 | 16 |
| m_pObj offset | 24 | 24 |
| m_Func offset | 28 | 32 |

Both builds assert sizes for LobbyCreated (16), LobbyEnter (24), LobbyChatUpdate (32), LobbyDataUpdate (24), GameLobbyJoinRequested (16), P2PSessionRequest (8), P2PSessionConnectFail (9) and P2P session state (20). The [x64 layouts](../steam_messages/src/messages_abi.hpp) also check the identity and request (136), session failure (696), message prefix (152) and real-time status (120).

## Offline verification

Clean Ninja Release builds with MSVC 19.44, C++20, `/MT /W4 /WX` compiled without warnings. Both executables imported only KERNEL32.dll. The standalone runs and CTest runs passed. These checks use mock function tables and do not exercise live Steam sessions.

| Target | Architecture | Standalone checks | CTest |
| --- | --- | ---: | ---: |
| steam_legacy_tests | x86 | 914 | 1/1 |
| steam_messages_tests | x64 | 1622 | 1/1 |
