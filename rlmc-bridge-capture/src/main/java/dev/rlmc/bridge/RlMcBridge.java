package dev.rlmc.bridge;

import net.fabricmc.api.ModInitializer;
import net.fabricmc.fabric.api.networking.v1.PayloadTypeRegistry;
import net.fabricmc.fabric.api.networking.v1.ServerPlayNetworking;
import net.fabricmc.fabric.api.networking.v1.ServerPlayConnectionEvents;
import net.fabricmc.fabric.api.event.lifecycle.v1.ServerTickEvents;
import java.util.HashMap;
import java.util.Map;
import java.util.UUID;
import java.util.Iterator;
import java.util.ArrayList;
import java.util.List;
import net.minecraft.network.chat.Component;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.core.BlockPos;
import net.minecraft.world.level.Level;
import net.minecraft.world.level.GameType;
import net.minecraft.world.level.block.Block;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.server.level.ServerPlayer;
import net.minecraft.world.entity.Relative;
import net.minecraft.world.entity.Entity;
import net.minecraft.world.entity.LivingEntity;
import net.minecraft.world.level.levelgen.Heightmap;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

import java.util.Set;

/** Common/server entrypoint. The server, not the client, performs the authoritative teleport. */
public final class RlMcBridge implements ModInitializer {
    public static final String MOD_ID = "rlmc_bridge_capture";
    public static final Logger LOGGER = LoggerFactory.getLogger("RL-MC-Bridge");
    private static final Map<String, RlmcCarStatePayload> latestCarStates = new HashMap<>();
    private static final Map<String, RlmcSteveRolePayload> activeSteveRoles = new HashMap<>();
    private static final Map<String, UUID> activeSteveRoleSenders = new HashMap<>();
    private static final Map<String, Long> activeSteveRoleUpdatedAt = new HashMap<>();
    private static final Map<String, UUID> carStateSenders = new HashMap<>();
    private static final Map<String, Long> carStateUpdatedAt = new HashMap<>();
    private static final List<RlmcSteveRolePayload> pendingRoleReleases = new ArrayList<>();
    private static final List<RlmcCarStatePayload> pendingHealthResets = new ArrayList<>();

    @Override
    public void onInitialize() {
        RlMcBlocks.initialize();
        LauncherAdminServer.initialize();
        PayloadTypeRegistry.playC2S().register(CenterRequestPayload.TYPE, CenterRequestPayload.CODEC);
        PayloadTypeRegistry.playC2S().register(CarPlayerPositionPayload.TYPE, CarPlayerPositionPayload.CODEC);
        PayloadTypeRegistry.playC2S().register(BlockBreakRequestPayload.TYPE, BlockBreakRequestPayload.CODEC);
        PayloadTypeRegistry.playC2S().register(EntityImpactDamagePayload.TYPE, EntityImpactDamagePayload.CODEC);
        PayloadTypeRegistry.playC2S().register(KickoffLockPayload.TYPE, KickoffLockPayload.CODEC);
        PayloadTypeRegistry.playC2S().register(RlmcCarStatePayload.TYPE, RlmcCarStatePayload.CODEC);
        PayloadTypeRegistry.playS2C().register(RlmcCarStatePayload.TYPE, RlmcCarStatePayload.CODEC);
        PayloadTypeRegistry.playC2S().register(RlmcSteveRolePayload.TYPE, RlmcSteveRolePayload.CODEC);
        PayloadTypeRegistry.playS2C().register(RlmcSteveRolePayload.TYPE, RlmcSteveRolePayload.CODEC);
        ServerPlayConnectionEvents.JOIN.register((handler, sender, server) -> {
            ServerPlayer joining = handler.player;
            if (!(joining.level() instanceof ServerLevel level) || !level.dimension().equals(Level.OVERWORLD)) return;
            for (RlmcCarStatePayload state : latestCarStates.values())
                if (ServerPlayNetworking.canSend(joining, RlmcCarStatePayload.TYPE)) ServerPlayNetworking.send(joining, state);
            for (RlmcSteveRolePayload role : activeSteveRoles.values())
                if (ServerPlayNetworking.canSend(joining, RlmcSteveRolePayload.TYPE)) ServerPlayNetworking.send(joining, role);
        });
        ServerPlayConnectionEvents.DISCONNECT.register((handler, server) -> {
            UUID leavingId = handler.player.getUUID();
            List<RlmcSteveRolePayload> releases = new ArrayList<>();
            List<RlmcCarStatePayload> healthResets = new ArrayList<>();
            Iterator<Map.Entry<String, UUID>> roles = activeSteveRoleSenders.entrySet().iterator();
            while (roles.hasNext()) {
                Map.Entry<String, UUID> entry = roles.next();
                if (!leavingId.equals(entry.getValue())) continue;
                String owner = entry.getKey();
                RlmcSteveRolePayload previous = activeSteveRoles.remove(owner);
                activeSteveRoleUpdatedAt.remove(owner);
                roles.remove();
                if (previous != null) releases.add(new RlmcSteveRolePayload(previous.sequence() + 1, owner, false));
            }
            Iterator<Map.Entry<String, UUID>> states = carStateSenders.entrySet().iterator();
            while (states.hasNext()) {
                Map.Entry<String, UUID> entry = states.next();
                if (leavingId.equals(entry.getValue())) {
                    RlmcCarStatePayload previous = latestCarStates.remove(entry.getKey());
                    if (previous != null) healthResets.add(new RlmcCarStatePayload(previous.sequence() + 1, entry.getKey(), 20.0f, false));
                    states.remove();
                }
            }
            // DISCONNECT is too late to write packets directly. Queue releases for END_SERVER_TICK.
            pendingRoleReleases.addAll(releases);
            pendingHealthResets.addAll(healthResets);
        });
        ServerTickEvents.END_SERVER_TICK.register(server -> {
            ServerLevel broadcastLevel = server.getLevel(Level.OVERWORLD);
            if (broadcastLevel != null && (!pendingRoleReleases.isEmpty() || !pendingHealthResets.isEmpty())) {
                for (ServerPlayer recipient : broadcastLevel.players()) {
                    for (RlmcSteveRolePayload release : pendingRoleReleases)
                        if (ServerPlayNetworking.canSend(recipient, RlmcSteveRolePayload.TYPE)) ServerPlayNetworking.send(recipient, release);
                    for (RlmcCarStatePayload reset : pendingHealthResets)
                        if (ServerPlayNetworking.canSend(recipient, RlmcCarStatePayload.TYPE)) ServerPlayNetworking.send(recipient, reset);
                }
                pendingRoleReleases.clear();
                pendingHealthResets.clear();
            }
            long now = System.currentTimeMillis();
            List<RlmcSteveRolePayload> expired = new ArrayList<>();
            List<RlmcCarStatePayload> expiredHealth = new ArrayList<>();
            Iterator<Map.Entry<String, Long>> healthIt = carStateUpdatedAt.entrySet().iterator();
            while (healthIt.hasNext()) {
                Map.Entry<String, Long> entry = healthIt.next();
                if (now - entry.getValue() < 5000L) continue;
                RlmcCarStatePayload previous = latestCarStates.remove(entry.getKey());
                carStateSenders.remove(entry.getKey());
                healthIt.remove();
                if (previous != null) expiredHealth.add(new RlmcCarStatePayload(previous.sequence() + 1, entry.getKey(), 20.0f, false));
            }
            Iterator<Map.Entry<String, Long>> it = activeSteveRoleUpdatedAt.entrySet().iterator();
            while (it.hasNext()) {
                Map.Entry<String, Long> entry = it.next();
                if (now - entry.getValue() < 5000L) continue;
                RlmcSteveRolePayload previous = activeSteveRoles.remove(entry.getKey());
                activeSteveRoleSenders.remove(entry.getKey());
                it.remove();
                if (previous != null) expired.add(new RlmcSteveRolePayload(previous.sequence() + 1, entry.getKey(), false));
            }
            if (broadcastLevel != null && (!expired.isEmpty() || !expiredHealth.isEmpty())) {
                for (ServerPlayer recipient : broadcastLevel.players()) {
                    for (RlmcSteveRolePayload release : expired)
                        if (ServerPlayNetworking.canSend(recipient, RlmcSteveRolePayload.TYPE)) ServerPlayNetworking.send(recipient, release);
                    for (RlmcCarStatePayload reset : expiredHealth)
                        if (ServerPlayNetworking.canSend(recipient, RlmcCarStatePayload.TYPE)) ServerPlayNetworking.send(recipient, reset);
                }
            }
        });

        ServerPlayNetworking.registerGlobalReceiver(CarPlayerPositionPayload.TYPE, (payload, context) -> {
            ServerPlayer player = context.player();
            if (!(player.level() instanceof ServerLevel level) || !level.dimension().equals(Level.OVERWORLD)) return;
            player.teleportTo(level, 0.0, 0.0, 0.0, Set.of(), 90.0F, 90.0F, true);
            player.setDeltaMovement(0.0, 0.0, 0.0);
            player.fallDistance = 0.0F;
            // Apply the game mode on the authoritative server to this request's sender only.
            // This deliberately does not require operator permissions or host ownership.
            boolean spectatorApplied = player.setGameMode(GameType.SPECTATOR);
            player.sendSystemMessage(Component.literal(spectatorApplied
                    ? "[RL-MC] Car-player position set and game mode changed to Spectator. Do not move in Minecraft while playing as the car."
                    : "[RL-MC] Car-player position set, but Spectator mode could not be applied. Ask the Minecraft host to check server settings."));
            LOGGER.info("Prepared car-player position for {} at 0,0,0 yaw=90 pitch=90 spectatorApplied={}",
                    player.getName().getString(), spectatorApplied);
        });

        ServerPlayNetworking.registerGlobalReceiver(CenterRequestPayload.TYPE, (payload, context) -> {
            ServerPlayer player = context.player();

            // This payload can only move the player who sent it; it cannot target other players.
            // For the prototype, no operator permission is required so normal LAN participants work.

            ServerLevel level = player.level();
            int floorY = level.getHeight(Heightmap.Types.MOTION_BLOCKING_NO_LEAVES, 0, 0);
            double x = 0.5;
            double z = 0.5;

            // Absolute position and angles: the center of Minecraft block (0, 0), standing
            // on the existing superflat surface at that location, facing yaw 0 (Minecraft +Z).
            player.teleportTo(level, x, floorY, z, Set.of(), 0.0F, 0.0F, true);
            player.setDeltaMovement(0.0, 0.0, 0.0);
            player.fallDistance = 0.0F;
            player.sendSystemMessage(Component.literal(
                    "[RL-MC] Teleported to arena origin: X=0.5, Z=0.5, Y=" + floorY));
            LOGGER.info("Teleported {} to arena origin at 0.5, {}, 0.5", player.getName().getString(), floorY);
        });

        ServerPlayNetworking.registerGlobalReceiver(KickoffLockPayload.TYPE, (payload, context) -> {
            ServerPlayer player = context.player();
            if (!(player.level() instanceof ServerLevel level) || !level.dimension().equals(Level.OVERWORLD)) return;
            if (!player.getAbilities().mayBuild) return;
            ArenaBoundary.startServerKickoffLock(player, payload.x(), payload.z(), payload.durationTicks());
        });

        // Fabric invokes this receiver on the authoritative server thread.
        ServerPlayNetworking.registerGlobalReceiver(BlockBreakRequestPayload.TYPE,
                (payload, context) -> handleRocketLeagueBlockBreak(context.player(), payload));
        ServerPlayNetworking.registerGlobalReceiver(EntityImpactDamagePayload.TYPE,
                (payload, context) -> handleRocketLeagueMobImpact(context.player(), payload));
        ServerPlayNetworking.registerGlobalReceiver(RlmcSteveRolePayload.TYPE, (payload, context) -> {
            ServerPlayer sender = context.player();
            if (!(sender.level() instanceof ServerLevel level) || !level.dimension().equals(Level.OVERWORLD) ||
                    !sender.getAbilities().mayBuild || payload.owner().isBlank() || payload.owner().length() > 64 || payload.sequence() <= 0) return;
            RlmcSteveRolePayload previous = activeSteveRoles.get(payload.owner());
            UUID previousSender = activeSteveRoleSenders.get(payload.owner());
            if (previous != null && payload.sequence() <= previous.sequence()) return;
            if (previousSender != null && !previousSender.equals(sender.getUUID())) return;
            if (payload.enabled()) {
                activeSteveRoles.put(payload.owner(), payload);
                activeSteveRoleSenders.put(payload.owner(), sender.getUUID());
                activeSteveRoleUpdatedAt.put(payload.owner(), System.currentTimeMillis());
            } else {
                activeSteveRoles.remove(payload.owner());
                activeSteveRoleSenders.remove(payload.owner());
                activeSteveRoleUpdatedAt.remove(payload.owner());
            }
            for (ServerPlayer recipient : level.players())
                if (ServerPlayNetworking.canSend(recipient, RlmcSteveRolePayload.TYPE)) ServerPlayNetworking.send(recipient, payload);
        });
        ServerPlayNetworking.registerGlobalReceiver(RlmcCarStatePayload.TYPE, (payload, context) -> {
            ServerPlayer sender = context.player();
            if (!(sender.level() instanceof ServerLevel level) || !level.dimension().equals(Level.OVERWORLD) ||
                    !sender.getAbilities().mayBuild || payload.owner().isBlank() || payload.owner().length() > 64 ||
                    !Float.isFinite(payload.hp()) || payload.hp() < 0.0f || payload.hp() > 20.0f || payload.sequence() <= 0) return;
            RlmcCarStatePayload previous = latestCarStates.get(payload.owner());
            UUID previousSender = carStateSenders.get(payload.owner());
            if (previous != null && payload.sequence() <= previous.sequence()) return;
            if (previousSender != null && !previousSender.equals(sender.getUUID())) return;
            latestCarStates.put(payload.owner(), payload);
            carStateSenders.put(payload.owner(), sender.getUUID());
            carStateUpdatedAt.put(payload.owner(), System.currentTimeMillis());
            // The Rocket League host publishes the single authoritative HP stream. The server
            // relays and caches it so late joiners receive the current values immediately.
            for (ServerPlayer recipient : level.players())
                if (ServerPlayNetworking.canSend(recipient, RlmcCarStatePayload.TYPE)) ServerPlayNetworking.send(recipient, payload);
        });

        LOGGER.info("RL-MC Bridge common/server entrypoint loaded. Invisible bedrock boundary block/item, center teleport, kickoff gate teleport/freeze, RL car block breaks speed-based RL car living-entity impacts (including players) are handled on the authoritative server, and authoritative car HP/Steve-role state is relayed to all connected RLMC clients.");
    }

    /**
     * Applies an RL-car block break on the authoritative server. This is deliberately separate
     * from ordinary client mining: RL cars can hit blocks even when the Minecraft camera/player
     * is elsewhere, while normal Minecraft input and permissions remain unchanged.
     */
    private static void handleRocketLeagueBlockBreak(ServerPlayer player, BlockBreakRequestPayload payload) {
        if (!(player.level() instanceof ServerLevel level) || !level.dimension().equals(Level.OVERWORLD)) return;

        // The RLMC arena occupies this bounded region. Keeping the custom action inside it avoids
        // turning the packet into a general-purpose remote block editor.
        if (payload.x() < -64 || payload.x() > 64 || payload.z() < -64 || payload.z() > 64 ||
                payload.y() < -71 || payload.y() > 41 || !player.getAbilities().mayBuild) {
            return;
        }

        BlockPos pos = new BlockPos(payload.x(), payload.y(), payload.z());
        BlockState liveState = level.getBlockState(pos);
        int liveStateId = Block.getId(liveState);
        float destroySpeed = liveState.getDestroySpeed(level, pos);
        if (liveState.isAir() || liveStateId != payload.expectedStateId() || destroySpeed < 0.0F) {
            LOGGER.debug("Ignored stale/invalid RL block-break request at {}: expectedState={}, liveState={}, hardness={}",
                    pos, payload.expectedStateId(), liveStateId, destroySpeed);
            return;
        }

        // Level.destroyBlock mutates the authoritative server world and emits the normal block update without spawning block drops.
        // Unlike client-side destroyBlock prediction, this cannot leave a locally removed block that
        // the server restores the next time the cell is edited.
        boolean destroyed = level.destroyBlock(pos, false, player);
        if (destroyed) {
            LOGGER.debug("RL car broke block at {} (stateId={}, hardness={})", pos, liveStateId, destroySpeed);
        } else {
            LOGGER.debug("Server declined RL block-break request at {} (stateId={})", pos, liveStateId);
        }
    }
    /**
     * Apply a speed-scaled hit from an RL car to any living Minecraft entity, including players.
     * The target ID and speed are revalidated here on the authoritative server; entities outside
     * the arena are excluded.
     */
    private static void handleRocketLeagueMobImpact(ServerPlayer player, EntityImpactDamagePayload payload) {
        if (!(player.level() instanceof ServerLevel level) || !level.dimension().equals(Level.OVERWORLD)) return;
        if (payload.entityId() < 0 || payload.entityId() > 10000000 ||
                !Float.isFinite(payload.impactSpeedRLUnitsPerSecond()) ||
                payload.impactSpeedRLUnitsPerSecond() <= 0.0f ||
                payload.impactSpeedRLUnitsPerSecond() > 5000.0f || !player.getAbilities().mayBuild) return;

        Entity entity = level.getEntity(payload.entityId());
        if (!(entity instanceof LivingEntity target) || !target.isAlive() || target.isRemoved()) return;
        if (Math.abs(target.getX() - 0.5) > 64.0 || Math.abs(target.getZ() - 0.5) > 64.0 ||
                target.getY() < -71.0 || target.getY() > 41.0) return;

        float damage = Math.max(0.0f, Math.min(20.0f, payload.impactSpeedRLUnitsPerSecond() * 0.01f));
        if (damage <= 0.0f) return;
        if (target.hurtServer(level, level.damageSources().generic(), damage)) {
            LOGGER.debug("RL car hit Minecraft living entity {} ({}): speed={} RL units/s, damage={} HP.",
                    target.getId(), target.getType(), payload.impactSpeedRLUnitsPerSecond(), damage);
        }
    }

}
