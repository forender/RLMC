# RLMC — Rocket League and Minecraft in one arena

RLMC is a project that connects Rocket League and Minecraft so players from both games can take part in the same match.

A Rocket League player controls a car as usual. A Minecraft player joins the same arena as Steve and can move around the Minecraft world. The Minecraft environment is represented inside Rocket League: it is not just a video of someone's Minecraft screen placed over the game. The bridge sends world and player data between the two sides, while the Rocket League integration uses that data for rendering and supported gameplay interactions.

The idea is to let the two games meet in a practical way. You can drive around the arena in Rocket League while another player explores it on foot in Minecraft. Blocks and parts of the Minecraft world have corresponding geometry in the Rocket League environment, and certain actions in one game can affect what happens in the other.

## How it works

RLMC is made up of several components that work together:

- **RLMC Launcher** prepares the installation, checks the required setup, and starts or configures the RLMC components.
- **Fabric Bridge** runs on the Minecraft side. It reads the relevant world and player state and exchanges data with the other parts of RLMC.
- **RLMCViewProbe** runs through BakkesMod on the Rocket League side. It handles the Rocket League connection and gameplay-side logic, and provides camera information for rendering.
- **ReShade integration** draws the Minecraft view in Rocket League and uses the shared world data for depth and visual placement.
- **Input Router** forwards the controls intended for the Minecraft player while RLMC Steve controls are being used.
- **Arena datapack** creates the invisible physical boundary used by the arena. It relies on the custom block registered by the Fabric Bridge.

These components exchange data and depend on compatible versions of one another. For that reason, use the files from the same RLMC release rather than replacing individual files with versions from another package.

## What you can do

The main purpose of RLMC is to support a match with players using different games:

- Rocket League players drive their cars and interact with the arena through Rocket League.
- Minecraft players control Steve and move through the Minecraft environment.
- Minecraft world geometry is brought into the Rocket League view.
- Supported block, collision, and player interactions are shared between the two sides.

RLMC is still under development. The connection between the games does not mean that every Minecraft block, item, mob, or game mechanic is supported. Some features are specific to RLMC, and behavior may differ from an ordinary Minecraft or Rocket League session. Multiplayer behavior also depends on the host and participating clients using compatible component versions.

## Download and installation

The complete Windows package is published on [GitHub Releases](../../releases). Download one release package and follow the installation instructions included with it. The package is intended to contain the launcher and the components it needs; installing only one of the individual source components is not the normal setup process.

Before installing or updating, close Rocket League and Minecraft. When updating, use the files from one release together. Mixing a launcher, plugin, mod, or add-on from different releases can cause connection or compatibility problems.

The current source targets **Minecraft Java Edition 1.21.11**. Check the release notes and installation guide for the exact component versions and any additional requirements for that release.

## If something goes wrong

First, make sure that all RLMC components came from the same release and that the required Minecraft and Rocket League integrations are installed. If the problem continues, open an issue on [GitHub Issues](../../issues).

When reporting a problem, include:

- what you were doing when it happened;
- whether you were hosting or joining;
- which parts of RLMC were running;
- any error message or relevant log files.

A short description of the steps that reproduce the problem is usually more useful than saying only that something does not work.

## Project source

This repository contains the source code and supporting files for the RLMC components. The ready-to-use Windows package is distributed separately through [GitHub Releases](../../releases).
