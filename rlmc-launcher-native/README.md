# RLMC Launcher 0.2 — Native

Native launcher rewrite for Windows, based on C++20, Win32, Direct2D and DirectWrite.

## Build on Windows

Requirements: Visual Studio 2022 (Desktop development with C++), Windows 10/11 SDK, and CMake 3.24+.

Run `build_windows.bat` from Explorer or a terminal. The script first builds `RLMCInputRouter.exe`, then CMake embeds it as a resource in the launcher before linking the single EXE.

For a manual CMake build, build `../rlmc_input_router/RLMCInputRouter.sln` in Release|x64 first, then run:

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
```

The output is `build/Release/RLMCLauncher.exe` (depending on the selected CMake generator). If the helper has not been built first, CMake warns that the native launcher will not contain Input Router.

## Current native features

- Custom Win32 window with Direct2D/DirectWrite rendering. Layout uses device-independent pixels, mouse hit-testing converts physical pixels back to DIPs, and window dimensions/minimum size are scaled for the active monitor DPI. Text in buttons, navigation, headers and status labels is vertically centered using DirectWrite text layouts to avoid inconsistent baseline placement across fonts and languages.
- Six launcher sections with vector-drawn icons (no emoji or symbol-font dependency).
- Full UI localization for Russian, English, Spanish, German, French and Brazilian Portuguese. Every Russian/English `S(...)` string used by the native launcher is present in the translation catalog; no UI string from that call path falls back to English because of a missing catalog key. Source files are compiled as UTF-8; DirectWrite receives the matching locale.
- Language selection is saved in `%LOCALAPPDATA%\RLMC\Launcher\language.txt`.
- The embedded `BalanceDefaults.ini` supplies the same first-run defaults as the WPF launcher. The 28 balance sliders load and save `%APPDATA%\bakkesmod\bakkesmod\data\rlmc-balance.ini`, retaining unknown entries and comments. Reset and save are connected.
- Installation progress, selected Rocket League/BakkesMod paths, launch-wizard progress and Input Router auto-start preferences are saved between sessions. Existing WPF installation progress and paths are imported on first native launch.
- Input Router is built and embedded by the Windows build script, then extracted to the per-user cache and tied to the launcher lifetime with a Windows Job Object. Start, pause/resume, restart, stop, automatic start, live process-state checking and configurable pause hotkey are connected. The hotkey can be changed directly in Minecraft Input and is saved in the existing launcher settings file. The launcher watches for the actual Minecraft-input mode and shows the one-time topmost warning only when control really switches to Minecraft; pausing restores Rocket League input. Camera synchronization state is queried from ViewProbe when the Input page opens.
- ViewProbe camera controls and Minecraft host TCP commands use the same local protocols as the WPF launcher. Host effect levels are adjustable from 1 to 5.

- The Installation tab follows the nine-step setup workflow: download BakkesMod and the ReShade Add-on build from their official websites, configure Rocket League, install RLMC files and plugins, then prepare Minecraft through Prism or a manual setup. The launcher opens the official download pages directly and explains which ReShade build to choose. **Do not place BakkesMod or ReShade installer EXEs in `BuildResources`**; those installers are downloaded by the user and are not embedded. The folder is only for RLMC payloads such as the add-on, DLLs, JAR and world/modpack archives.
- The Launch tab follows the previous staged flow: no-EAC Rocket League launch, host/client match choice, ViewProbe setup, Minecraft world readiness, Steve/car role, ReShade configuration, Steve synchronization or car-player positioning, then Host Dashboard. Each step keeps its short description visible even while collapsed; the active step also shows the full instructions.
- The exact `RLMCLauncher.ico` asset is used by the native window and title bar. Button sizing, centered labels, navigation hover and language-menu hover are aligned with the WPF launcher theme. Dialogs, confirmations and warnings use the same dark surface, accent colors and button styling. Semantic colors are grouped in `src/main.cpp` under `Palette` so text, fields, warnings and controls can be recolored from one place.

The WPF launcher remains unchanged as the functional reference. A Windows MSVC build and runtime/UI verification are still required. See `BuildResources/README_RU.txt` for the current native resource list; it deliberately excludes third-party installer executables.

## Build logs

`build_windows.bat` writes the complete output of both the Input Router and launcher build to `logs/build_YYYYMMDD_HHMMSS.log` next to the script. After the build finishes, the same log is printed to the console. Keep this file when reporting a build failure.
