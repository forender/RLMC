# ReShade Integration

This directory contains the shader and native ReShade add-on that draw Minecraft visuals in Rocket League.

## Source files

- `RLMC_Overlay.fx` — shader source.
- `reshade-addon/RLMCOverlayAddon.cpp` — native add-on implementation.
- `reshade-addon/RLMCOverlayAddon.vcxproj` — Visual Studio project.

The add-on uses visual and collision data shared with RLMCViewProbe and the Fabric Bridge. Keep these components and their protocol definitions on the same RLMC revision.

## Build requirements

- Windows and Visual Studio 2022 with MSVC v143.
- ReShade add-on SDK.
- `RESHADE_SDK_ROOT` set to the SDK root. The project includes headers from `$(RESHADE_SDK_ROOT)\include`.

## Build

Open `reshade-addon/RLMCOverlayAddon.vcxproj`, select `Release | x64`, and build.

The output is `reshade-addon/bin/x64/Release/RLMCOverlayAddon.addon64`, relative to the project solution directory.

The shader source is `RLMC_Overlay.fx`. Installation and runtime configuration are handled by the matching RLMC package and launcher.

## Test in game

A successful compile does not confirm that rendering works correctly. Test the add-on in Rocket League with the matching BakkesMod plugin, Fabric Bridge, and ReShade runtime. Check rendering, depth, transparency, and performance.
