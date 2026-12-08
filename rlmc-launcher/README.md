# RLMC Launcher

The launcher is a Windows WPF application. It handles installation, launch setup, configuration, and removal of RLMC. Its build also packages the native Input Router and the component files from `BuildResources/`.

## Main responsibilities

- Installation for Prism Launcher and manual Minecraft setups.
- Launch instructions and setup checks for Rocket League and Minecraft.
- Starting, pausing, and stopping the Input Router.
- RLMC balance settings, including import and export.
- Minecraft host administration.
- Component removal and cleanup.
- UI localization: Russian, English, Spanish, German, French, and Brazilian Portuguese.

## Requirements

Build on Windows 10/11 x64 with:

- .NET SDK 8.0 or later.
- Visual Studio 2022 or Build Tools with the Desktop development with C++ workload.
- MSVC v143 and the Windows SDK.

## Build

Run `build_windows.bat` from this directory. The script builds `rlmc_input_router/RLMCInputRouter.sln` in `Release | x64`, then publishes the launcher as a self-contained, single-file `win-x64` application.

Output: `dist/RLMCLauncher.exe`.

The target machine does not need a separate .NET runtime.

## Build resources

The files in `BuildResources/` are embedded into the packaged launcher. Keep them in sync with the launcher resource definitions and with the other components in the same RLMC revision. The launcher can compile when some files are missing, but the related installation steps will not have those files. Such a build is not a complete release package.

See [`BuildResources/README.md`](BuildResources/README.md) for the expected files.

## Before making a release

- Check that all required resources are present and belong to the same revision.
- Build the Input Router and launcher.
- Check that the expected installers, DLLs, add-ons, JARs, and ZIP files are embedded.
- Test installation and launch on a clean Windows setup.
- Publish the complete package, not just `RLMCLauncher.exe` without its required resources.

## User data

- Launcher settings: `%AppData%\RLMC\launcher-settings.json`
- Selected language: `%LocalAppData%\RLMC\Launcher\language.txt`
- Balance settings: `%AppData%\bakkesmod\bakkesmod\data\rlmc-balance.ini`
