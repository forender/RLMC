# Invisible Arena Boundary Datapack

This datapack creates and removes the physical boundary around the RLMC arena.

**Target:** Minecraft Java 1.21.11, with RLMC Fabric Bridge 0.3.81 or later installed on the server and participating clients. The arena uses a scale of 120 Rocket League units per Minecraft block.

## Dependency

The datapack places `rlmc_bridge_capture:invisible_bedrock`, a custom block registered by the RLMC Fabric mod. It is invisible, has full-cube collision, and has bedrock-like resistance.

The Fabric Bridge must be installed wherever the datapack functions are run. The datapack cannot register this block on its own.

## Geometry and behavior

- Wall, bevel, and gate geometry is symmetrical.
- The side bevel starts at `(±3984, ±3744)` Rocket League units; the diagonal section ends at `(±2784, ±4944)` Rocket League units.
- `build_boundary` runs `clear_boundary` first. This removes old `minecraft:barrier` blocks and existing `rlmc_bridge_capture:invisible_bedrock` blocks before building the boundary.
- Water-bucket use is not specially intercepted. Liquid placement and flow follow normal Minecraft behavior.

## Install and use

1. Copy `rlmc-arena-invisible-boundary-v0.7.0.zip` into `world/datapacks/`.
2. Restart the world/server or run `/reload`.
3. Run `/function rlmc_arena:build_boundary` as an operator.

To remove the boundary, run `/function rlmc_arena:clear_boundary`.

## When changing the geometry

Keep the layout symmetrical. Test both functions in the target Minecraft version with the matching Fabric Bridge, and check that `clear_boundary` also removes any old barrier blocks.
