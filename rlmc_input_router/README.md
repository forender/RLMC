# RLMCInputRouter

RLMCInputRouter is a native Windows helper that forwards keyboard and mouse input to the Minecraft bridge at `127.0.0.1:31417`. It handles keyboard input, Unicode text, mouse buttons and movement, the scroll wheel, and virtual GUI input.

When RLMC is installed as a package, `RLMCLauncher.exe` starts and controls the helper through this named pipe:

`\\.\pipe\RLMCInputRouterControl_v2`

## Commands

The pipe handles one command per request:

| Command | What it does |
|---|---|
| `PING` | Returns running, mode, and paused state. |
| `PAUSE`, `RESUME`, `TOGGLE` | Changes forwarding state and schedules a `ROUTER_RESET` message for Minecraft. |
| `HOTKEY <virtual-key> <modifier-mask>` | Changes the pause shortcut. |
| `STOP` | Requests a graceful shutdown. |

Modifier bits are Ctrl=`1`, Shift=`2`, and Alt=`4`.

The default pause shortcut is **Ctrl+Shift+F8**. It works while Minecraft Steve-input mode is enabled. The old fixed F6 pause behavior and Ctrl+Shift+F9 exit shortcut are not used by the current implementation.

The launcher stops the helper when it closes. A Windows Job Object with `KILL_ON_JOB_CLOSE` is also used as a fallback if the launcher exits unexpectedly.

## Build

Requirements: Windows, Visual Studio 2022 with the C++ workload, MSVC v143, and Windows SDK.

1. Open `RLMCInputRouter.sln`.
2. Select `Release` and `x64`.
3. Build the solution.

Output: `bin\Release\RLMCInputRouter.exe`.

## Logs

- Helper: `%TEMP%\rlmc-input-router.log`
- Launcher pipe communication: `%TEMP%\rlmc-launcher-control.log`
- Minecraft mining diagnostics: `.minecraft\logs\latest.log`, marked with `[RLMC-MINING]`

The pipe name includes `_v2` so an older helper process does not receive commands intended for this version.

## Keyboard layout handling

The helper lets Windows layout-switch shortcuts through while forwarding is active:

- `Win+Space` and `Alt+Shift` are passed to Windows.
- `Ctrl+Shift` is supported when configured in Windows.
- Regular Ctrl and Shift presses are still forwarded to Minecraft.
- Unicode text uses the foreground window's keyboard layout. The layout is checked again after forwarding is paused and resumed.
