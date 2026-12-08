# Fabric Bridge

The Fabric Bridge is the Minecraft-side part of RLMC. It runs on Minecraft Java **1.21.11** with **Java 21**. It reads Minecraft world and player state, sends the data needed by the other RLMC components, and handles incoming input and gameplay messages.

The bridge must use compatible protocol definitions with RLMCViewProbe and the ReShade add-on. Shared protocol headers and the corresponding native code are kept in the repository and component source directories.

## Build requirements

- 64-bit JDK 21 on `PATH`.
- Internet access for the first build if the Gradle distribution is not already cached.

## Build

Run `build.bat` from this directory. It downloads Gradle `9.7.1` into the user's Gradle bootstrap directory if needed, then runs the build.

The remapped mod JAR is placed in `build/libs/`.

## Compatibility notes

- The current source targets Minecraft `1.21.11`. Other Minecraft or Fabric versions need separate testing.
- Install the same mod build on the Minecraft server and on participating clients.
- The mod registers the custom block `rlmc_bridge_capture:invisible_bedrock`.
- The arena boundary datapack uses this block. The mod must therefore be installed wherever the datapack functions run.
- Keep the Fabric Bridge, RLMCViewProbe, ReShade add-on, and shared protocol definitions on the same RLMC revision.

## Logs

Client logs are in `.minecraft/logs/latest.log`. Mining diagnostics, when enabled by the external Steve-input mode, use the `[RLMC-MINING]` marker.
