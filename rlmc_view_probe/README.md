# RLMCViewProbe

RLMCViewProbe is the Rocket League-side plugin for RLMC. It runs through BakkesMod and exchanges data with the local Minecraft Bridge. It also provides camera and projection data to the ReShade add-on and handles Rocket League-side gameplay and collision logic.

## Launcher control pipe

The plugin opens this local Windows named pipe:

`\\.\pipe\RLMCViewProbeControl`

It is separate from the data channels:

- Minecraft pose/FOV bridge: `127.0.0.1:31416`
- Input Router: `127.0.0.1:31417`

Connections from remote pipe clients are rejected. Each connection sends one command:

| Command | What it does |
|---|---|
| `START_SETUP` | Schedules setup on the BakkesMod game thread, starts the geometry-test publisher if needed, enables test rendering, and requests Minecraft collision activation. The request can remain active until ReShade collision geometry arrives. |
| `SYNC_CENTER` | Schedules the existing `SyncCenter()` flow on the game thread. CameraControl may load later. |
| `GET_STATUS` | Returns the plugin version and publisher, rendering, collision, and collision-requested status. |
| `BALANCE_RELOAD` | Reloads `rlmc-balance.ini` on the game thread and reports success or failure. |

Pipe requests are dispatched through `GameWrapper::Execute`. The pipe worker must not call game wrappers directly.

## Co-op synchronization

In source version `0.6.76`, the Rocket League host calculates authoritative vehicle HP. HP snapshots pass through the local Minecraft Bridge to the Minecraft server, which validates and distributes the current value. Clients display the host-provided snapshot; they do not independently change authoritative HP.

The Minecraft server also distributes Steve-role state. The linked vehicle is hidden locally for the RLMC participant. The host disables physics for the server-side copy and restores the saved vehicle state when that role ends.

## Build

Requirements:

- Windows and Visual Studio 2022 with MSVC v143.
- BakkesMod SDK.
- `BAKKESMOD_SDK_DIR` set to the SDK root.

Open `RLMCViewProbe.sln`, select `Release | x64`, and build. The plugin DLL is written under `bin\Release\`.

Build and test on Windows with the configured BakkesMod SDK and Rocket League installation.
