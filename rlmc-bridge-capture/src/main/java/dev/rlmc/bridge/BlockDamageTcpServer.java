package dev.rlmc.bridge;

import net.minecraft.client.Minecraft;
import net.minecraft.core.BlockPos;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.block.Block;
import net.fabricmc.fabric.api.client.networking.v1.ClientPlayNetworking;

import java.io.BufferedReader;
import java.io.InputStreamReader;
import java.net.InetAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * Receives localhost-only block-break requests from Rocket League after the block's simulated HP
 * reaches zero. Each request is revalidated against the live state ID and sent to the modded server
 * for an authoritative world mutation without drops. If the server lacks the RLMC receiver, the
 * client deliberately skips the RL-originated break rather than using vanilla mining that can spawn drops.
 */
public final class BlockDamageTcpServer {
    private static final int PORT = 38765;
    private static final AtomicBoolean STARTED = new AtomicBoolean(false);
    private static volatile ServerSocket server;

    private BlockDamageTcpServer() {}

    public static void start() {
        if (!STARTED.compareAndSet(false, true)) return;
        Thread thread = new Thread(BlockDamageTcpServer::run, "RLMC-Block-Damage-TCP");
        thread.setDaemon(true);
        thread.start();
    }

    private static void run() {
        try (ServerSocket listener = new ServerSocket(PORT, 16, InetAddress.getByName("127.0.0.1"))) {
            listener.setSoTimeout(500);
            server = listener;
            RlMcBridgeClient.LOGGER.info("RLMC block damage listener ready on 127.0.0.1:{} (server-authoritative BREAK when supported).", PORT);
            while (STARTED.get()) {
                try (Socket socket = listener.accept()) {
                    socket.setSoTimeout(1000);
                    try (BufferedReader reader = new BufferedReader(new InputStreamReader(
                            socket.getInputStream(), StandardCharsets.US_ASCII))) {
                        String line = reader.readLine();
                        if (line == null || line.length() > 160) {
                            RlMcBridgeClient.LOGGER.warn("RLMC block damage: rejected empty/oversize request.");
                            continue;
                        }
                        handleLine(line.trim());
                    }
                } catch (java.net.SocketTimeoutException ignored) {
                    // Periodically check the stop flag without polling the game thread.
                } catch (Throwable error) {
                    if (STARTED.get()) RlMcBridgeClient.LOGGER.warn("RLMC block damage request failed.", error);
                }
            }
        } catch (Throwable error) {
            RlMcBridgeClient.LOGGER.error("RLMC block damage TCP listener could not bind 127.0.0.1:{}.", PORT, error);
            STARTED.set(false);
        } finally {
            server = null;
        }
    }

    private static void handleLine(String line) {
        String[] fields = line.split("\\s+");
        if (fields.length == 3 && "MOB_HIT".equals(fields[0])) {
            final int entityId;
            final float impactSpeed;
            try {
                entityId = Integer.parseInt(fields[1]);
                impactSpeed = Float.parseFloat(fields[2]);
            } catch (NumberFormatException invalid) {
                RlMcBridgeClient.LOGGER.warn("RLMC mob impact: invalid request '{}'.", line);
                return;
            }
            if (entityId < 0 || entityId > 10000000 || !Float.isFinite(impactSpeed) ||
                    impactSpeed <= 0.0f || impactSpeed > 5000.0f) {
                RlMcBridgeClient.LOGGER.warn("RLMC mob impact: rejected out-of-range request '{}'.", line);
                return;
            }
            Minecraft.getInstance().execute(() -> {
                Minecraft client = Minecraft.getInstance();
                if (client.level == null || client.player == null || client.getConnection() == null) return;
                if (ClientPlayNetworking.canSend(EntityImpactDamagePayload.TYPE)) {
                    ClientPlayNetworking.send(new EntityImpactDamagePayload(entityId, impactSpeed));
                    RlMcBridgeClient.LOGGER.debug("Forwarded RL car impact to authoritative MC server: entityId={}, speed={}", entityId, impactSpeed);
                }
            });
            return;
        }
        if (fields.length != 5 || !"BREAK".equals(fields[0])) {
            RlMcBridgeClient.LOGGER.warn("RLMC block damage: malformed request '{}'.", line);
            return;
        }
        final int x, y, z, requestedStateId;
        try {
            x = Integer.parseInt(fields[1]);
            y = Integer.parseInt(fields[2]);
            z = Integer.parseInt(fields[3]);
            requestedStateId = Integer.parseInt(fields[4]);
        } catch (NumberFormatException invalid) {
            RlMcBridgeClient.LOGGER.warn("RLMC block damage: non-integer request '{}'.", line);
            return;
        }
        if (Math.abs(x) > 4096 || Math.abs(z) > 4096 || y < -128 || y > 512) {
            RlMcBridgeClient.LOGGER.warn("RLMC block damage: rejected out-of-arena block=({}, {}, {}).", x, y, z);
            return;
        }
        Minecraft.getInstance().execute(() -> {
            Minecraft client = Minecraft.getInstance();
            if (client.level == null || client.player == null || client.gameMode == null || client.getConnection() == null) {
                RlMcBridgeClient.LOGGER.warn("RLMC block damage: cannot break ({}, {}, {}) because no world/player/gameMode is active.", x, y, z);
                return;
            }
            BlockPos pos = new BlockPos(x, y, z);
            BlockState liveState = client.level.getBlockState(pos);
            int liveStateId = Block.getId(liveState);
            if (liveState.isAir() || liveStateId != requestedStateId) {
                RlMcBridgeClient.LOGGER.debug("RLMC block damage: stale request ignored at ({}, {}, {}), requestedStateId={}, liveStateId={}, air={}.",
                        x, y, z, requestedStateId, liveStateId, liveState.isAir());
                return;
            }
            if (ClientPlayNetworking.canSend(BlockBreakRequestPayload.TYPE)) {
                // The server-side receiver validates the state ID and removes the block in the
                // authoritative world. This prevents a client-only predicted break from being
                // rolled back when the Minecraft player is outside normal reach of the RL contact.
                ClientPlayNetworking.send(new BlockBreakRequestPayload(x, y, z, liveStateId));
                RlMcBridgeClient.LOGGER.debug("Sent authoritative RL block-break request at ({}, {}, {}) stateId={}",
                        x, y, z, liveStateId);
                return;
            }

            // Do not use vanilla client-side destroyBlock here: vanilla can spawn drops, which
            // violates the RL-originated no-drops contract. An unmodded server cannot safely
            // perform this special action, so leave the block untouched instead.
            RlMcBridgeClient.LOGGER.debug("RLMC break at ({}, {}, {}) skipped: server has no RLMC receiver; preserving no-drop guarantee.", x, y, z);
        });
    }
}
