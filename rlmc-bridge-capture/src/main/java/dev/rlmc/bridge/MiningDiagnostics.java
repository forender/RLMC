package dev.rlmc.bridge;

import dev.rlmc.bridge.mixin.MouseHandlerInputAccessor;
import net.minecraft.client.Minecraft;
import net.minecraft.core.BlockPos;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.world.phys.BlockHitResult;
import net.minecraft.world.phys.HitResult;

import java.util.Locale;

/**
 * Focused, transition-based diagnostics for the external Steve mining path.
 * These probes are observational only: they never synthesize input or mutate game-mode state.
 */
public final class MiningDiagnostics {
    private static long lastHeartbeatMs;
    private static long lastMinecraftContinueLogMs;
    private static long lastGameModeContinueLogMs;
    private static String lastStateKey = "";
    private static String lastMinecraftContinueKey = "";
    private static String lastGameModeContinueKey = "";
    private static String lastMiningOverrideKey = "";
    private static long lastMiningOverrideLogMs;
    private static int lastHealthHalfHearts = Integer.MIN_VALUE;

    private MiningDiagnostics() {}

    /** Runs on the Minecraft client thread after the external mouse state has been mirrored. */
    public static void onClientTick(Minecraft client) {
        if (!BridgeTcpClient.isExternalInputMode() || client == null) {
            lastStateKey = "";
            lastHeartbeatMs = 0L;
            return;
        }

        String snapshot = snapshot(client);
        String stateKey = stateKey(client);
        if (!stateKey.equals(lastStateKey)) {
            lastStateKey = stateKey;
            RlMcBridgeClient.LOGGER.info("[RLMC-MINING] state-transition {}", snapshot);
        }

        long now = System.currentTimeMillis();
        if (now - lastHeartbeatMs >= 2000L) {
            lastHeartbeatMs = now;
            RlMcBridgeClient.LOGGER.info("[RLMC-MINING] heartbeat {}", snapshot);
        }
    }

    /** Records External Steve mode transitions, including an unexpected OFF after death. */
    public static void onExternalInputModeChanged(Minecraft client, boolean enabled, String source) {
        lastStateKey = "";
        if (!enabled) {
            lastMinecraftContinueKey = "";
            lastGameModeContinueKey = "";
            lastMiningOverrideKey = "";
        }
        logEvent(enabled ? "INPUT_MODE.ON" : "INPUT_MODE.OFF", client, "source=" + source);
    }

    /** Called on the input TCP thread; this method reads only the two primitive masks. */
    public static void onPhysicalMouseMaskChanged(int previousMask, int currentMask) {
        if (!BridgeTcpClient.isExternalInputMode() || ((previousMask ^ currentMask) & 0x01) == 0) return;
        RlMcBridgeClient.LOGGER.info(
                "[RLMC-MINING] physical-LMB {} source=INPUT heartbeat oldMask=0x{} newMask=0x{}",
                (currentMask & 0x01) != 0 ? "DOWN" : "UP",
                Integer.toHexString(previousMask), Integer.toHexString(currentMask));
    }

    /** Called on the Minecraft client thread after the ordered MBUTTON edge has been applied. */
    public static void onMouseButtonEvent(Minecraft client, boolean down, String target) {
        if (!BridgeTcpClient.isExternalInputMode()) return;
        logEvent(down ? "mouse-button-DOWN" : "mouse-button-UP", client,
                "button=0 delivery=" + target);
    }

    public static void onRouterResetApplied(Minecraft client) {
        logEvent("router-reset-applied", client,
                "physicalMask=0x" + Integer.toHexString(BridgeTcpClient.getExternalMouseButtonMask()));
    }

    public static void onMinecraftAttackStart(Minecraft client, String phase, Boolean result) {
        if (!BridgeTcpClient.isExternalInputMode()) return;
        String detail = result == null ? "" : " result=" + result;
        logEvent("Minecraft.startAttack." + phase, client, detail);
    }

    /** Logs only when vanilla's focus-gated flag disagrees with the physical external LMB. */
    public static void onMinecraftMiningInputOverride(Minecraft client, boolean vanillaBreaking,
                                                       boolean externalBreaking) {
        if (!BridgeTcpClient.isExternalInputMode()) return;
        if (vanillaBreaking == externalBreaking) {
            lastMiningOverrideKey = "";
            return;
        }
        long now = System.currentTimeMillis();
        String key = vanillaBreaking + ":" + externalBreaking;
        if (!key.equals(lastMiningOverrideKey) || now - lastMiningOverrideLogMs >= 1000L) {
            lastMiningOverrideKey = key;
            lastMiningOverrideLogMs = now;
            logEvent("Minecraft.continueAttack.input-override", client,
                    "vanillaBreaking=" + vanillaBreaking + " externalPhysicalLmb=" + externalBreaking);
        }
    }

    /** continueAttack runs every client tick, so only emit on breaking-state changes or once/sec. */
    public static void onMinecraftContinueAttack(Minecraft client, boolean breaking) {
        if (!BridgeTcpClient.isExternalInputMode()) return;
        long now = System.currentTimeMillis();
        String key = Boolean.toString(breaking);
        if (!key.equals(lastMinecraftContinueKey) || now - lastMinecraftContinueLogMs >= 1000L) {
            lastMinecraftContinueKey = key;
            lastMinecraftContinueLogMs = now;
            logEvent("Minecraft.continueAttack", client, "breakingArgument=" + breaking);
        }
    }

    public static void onGameModeEvent(String event, Minecraft client, BlockPos pos, String detail) {
        if (!BridgeTcpClient.isExternalInputMode()) return;
        logEvent(event, client, (pos == null ? "" : "pos=" + pos.toString() + " ") + detail);
    }

    /** continueDestroyBlock runs at tick cadence; log on target/stage changes and once/sec. */
    public static void onContinueDestroyBlock(Minecraft client, BlockPos pos, boolean result) {
        if (!BridgeTcpClient.isExternalInputMode()) return;
        int stage = client != null && client.gameMode != null ? client.gameMode.getDestroyStage() : -1;
        String key = String.valueOf(pos) + ":" + stage + ":" + result;
        long now = System.currentTimeMillis();
        if (!key.equals(lastGameModeContinueKey) || now - lastGameModeContinueLogMs >= 1000L) {
            lastGameModeContinueKey = key;
            lastGameModeContinueLogMs = now;
            onGameModeEvent("MultiPlayerGameMode.continueDestroyBlock", client, pos,
                    "result=" + result + " stage=" + stage);
        }
    }

    public static void onRespawnPacketApplied(Minecraft client) {
        // Log even when External Steve mode was unexpectedly disabled by the death/respawn path.
        lastStateKey = "";
        lastMinecraftContinueKey = "";
        lastGameModeContinueKey = "";
        lastMiningOverrideKey = "";
        lastMiningOverrideLogMs = 0L;
        lastMinecraftContinueLogMs = 0L;
        lastGameModeContinueLogMs = 0L;
        lastHealthHalfHearts = Integer.MIN_VALUE;
        logEvent("ClientPacketListener.handleRespawn.TAIL", client, "respawn-packet-applied");
    }

    public static void onHealthPacketApplied(Minecraft client) {
        if (!BridgeTcpClient.isExternalInputMode() || client == null || client.player == null) return;
        int halfHearts = Math.round(client.player.getHealth() * 2.0f);
        if (halfHearts == lastHealthHalfHearts && client.player.isAlive()) return;
        lastHealthHalfHearts = halfHearts;
        logEvent("ClientPacketListener.handleSetHealth.TAIL", client,
                "healthPacketApplied health=" + formatHealth(client.player.getHealth()));
    }

    private static void logEvent(String event, Minecraft client, String detail) {
        RlMcBridgeClient.LOGGER.info("[RLMC-MINING] {} {} {}", event, detail == null ? "" : detail, snapshot(client));
    }

    private static String stateKey(Minecraft client) {
        Object player = client.player;
        Object gameMode = client.gameMode;
        boolean alive = player != null && client.player.isAlive();
        boolean attackKey = client.options != null && client.options.keyAttack.isDown();
        boolean mouseLeft = false;
        if (client.mouseHandler != null) {
            mouseLeft = ((MouseHandlerInputAccessor) (Object) client.mouseHandler).rlmc$isLeftPressed();
        }
        int mouseMask = BridgeTcpClient.getExternalMouseButtonMask();
        long age = BridgeTcpClient.getExternalInputAgeMs();
        boolean stale = age < 0L || age > 250L;
        boolean destroying = gameMode != null && client.gameMode.isDestroying();
        int stage = gameMode != null ? client.gameMode.getDestroyStage() : -1;
        int health = player != null ? Math.round(client.player.getHealth() * 2.0f) : Integer.MIN_VALUE;
        boolean usingItem = player != null && client.player.isUsingItem();
        return System.identityHashCode(player) + ":" + System.identityHashCode(gameMode) + ":" + alive + ":" +
                health + ":" + attackKey + ":" + mouseLeft + ":" + (mouseMask & 1) + ":" + stale + ":" +
                (client.screen != null) + ":" + usingItem + ":" + destroying + ":" + stage;
    }

    private static String snapshot(Minecraft client) {
        if (client == null) return "client=null";

        String playerRef = "none";
        String playerId = "-";
        String alive = "-";
        String health = "-";
        String usingItem = "-";
        if (client.player != null) {
            playerRef = Integer.toHexString(System.identityHashCode(client.player));
            playerId = Integer.toString(client.player.getId());
            alive = Boolean.toString(client.player.isAlive());
            health = formatHealth(client.player.getHealth());
            usingItem = Boolean.toString(client.player.isUsingItem());
        }

        String world = client.level == null ? "none" : client.level.dimension().identifier().toString();
        String gameModeRef = client.gameMode == null ? "none" :
                Integer.toHexString(System.identityHashCode(client.gameMode));
        boolean destroying = client.gameMode != null && client.gameMode.isDestroying();
        int destroyStage = client.gameMode != null ? client.gameMode.getDestroyStage() : -1;
        boolean attackKey = client.options != null && client.options.keyAttack.isDown();
        boolean mouseLeft = false;
        if (client.mouseHandler != null) {
            mouseLeft = ((MouseHandlerInputAccessor) (Object) client.mouseHandler).rlmc$isLeftPressed();
        }
        int mouseMask = BridgeTcpClient.getExternalMouseButtonMask();
        long inputAge = BridgeTcpClient.getExternalInputAgeMs();
        boolean inputStale = inputAge < 0L || inputAge > 250L;
        String screen = client.screen == null ? "none" : client.screen.getClass().getSimpleName();
        String hit = "none";
        if (client.hitResult != null && client.hitResult.getType() == HitResult.Type.BLOCK && client.hitResult instanceof BlockHitResult blockHit) {
            BlockPos pos = blockHit.getBlockPos();
            String block = client.level == null ? "unknown" :
                    BuiltInRegistries.BLOCK.getKey(client.level.getBlockState(pos).getBlock()).toString();
            hit = pos.toString() + "/" + block;
        } else if (client.hitResult != null) {
            hit = client.hitResult.getType().name();
        }

        return "mode=" + BridgeTcpClient.isExternalInputMode() +
                " playerRef=" + playerRef + " playerId=" + playerId + " alive=" + alive + " hp=" + health +
                " usingItem=" + usingItem + " world=" + world + " gameModeRef=" + gameModeRef +
                " attackKey=" + attackKey + " mouseHandlerLmb=" + mouseLeft +
                " physicalMask=0x" + Integer.toHexString(mouseMask) + " physicalLmb=" + ((mouseMask & 1) != 0) +
                " inputAgeMs=" + inputAge + " inputStale=" + inputStale + " windowActive=" + client.isWindowActive() +
                " screen=" + screen + " gameModeDestroying=" + destroying + " destroyStage=" + destroyStage +
                " hit=" + hit;
    }

    private static String formatHealth(float health) {
        return String.format(Locale.ROOT, "%.1f", health);
    }
}
