package dev.rlmc.bridge;

import com.google.gson.Gson;
import com.google.gson.GsonBuilder;
import net.minecraft.client.Minecraft;
import net.minecraft.client.multiplayer.ServerData;
import net.minecraft.client.player.LocalPlayer;
import net.minecraft.core.BlockPos;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.resources.Identifier;
import net.minecraft.world.InteractionHand;
import net.minecraft.world.InteractionResult;
import net.minecraft.world.item.BlockItem;
import net.minecraft.world.item.ItemStack;
import net.minecraft.world.level.Level;
import net.minecraft.world.level.block.Block;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.block.state.properties.Property;
import net.minecraft.world.phys.BlockHitResult;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.TreeMap;
import java.util.UUID;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicReference;

/**
 * Tracks only blocks locally placed by the Minecraft player.
 * This is an initial client-side detector; a future multiplayer build must
 * replace predicted client ownership with server-authoritative placement events.
 */
public final class PlacedBlockTracker {
    private static final Gson GSON = new GsonBuilder().setPrettyPrinting().create();
    private static final Map<String, PlacedBlockRecord> PLACED = new LinkedHashMap<>();
    private static final ThreadLocal<PlacementAttempt> ACTIVE_ATTEMPT = new ThreadLocal<>();

    private static final AtomicReference<String> PENDING_JSON = new AtomicReference<>();
    private static final AtomicBoolean WRITER_SCHEDULED = new AtomicBoolean(false);
    private static final ExecutorService IO = Executors.newSingleThreadExecutor(runnable -> {
        Thread thread = new Thread(runnable, "RL-MC-Placed-Block-Export");
        thread.setDaemon(true);
        return thread;
    });

    private static String activeSessionKey = "";
    private static String activeSessionId = UUID.randomUUID().toString();
    private static long placementSequence = 0L;

    private PlacedBlockTracker() {}

    /** Called at HEAD of MultiPlayerGameMode.useItemOn, before client prediction. */
    public static void beginPlacement(LocalPlayer player, InteractionHand hand, BlockHitResult hitResult) {
        ACTIVE_ATTEMPT.remove();
        if (player == null || hitResult == null || player.isSpectator()) return;

        ItemStack stack = player.getItemInHand(hand);
        if (!(stack.getItem() instanceof BlockItem blockItem)) return;

        Level level = player.level();
        ensureSession(level);

        BlockPos center = hitResult.getBlockPos();
        Map<Long, BlockState> before = new LinkedHashMap<>();
        // A 3x3x3 neighborhood catches normal placements, replaceable targets,
        // and the paired half of doors/beds/plants without scanning the world.
        for (int dx = -1; dx <= 1; dx++) {
            for (int dy = -1; dy <= 1; dy++) {
                for (int dz = -1; dz <= 1; dz++) {
                    BlockPos pos = center.offset(dx, dy, dz);
                    before.put(pos.asLong(), level.getBlockState(pos));
                }
            }
        }

        ACTIVE_ATTEMPT.set(new PlacementAttempt(
                level,
                dimensionId(level),
                player.getUUID().toString(),
                blockItem.getBlock(),
                before
        ));
    }

    /** Called at RETURN of MultiPlayerGameMode.useItemOn, after local prediction. */
    public static void finishPlacement(LocalPlayer player, InteractionResult result) {
        PlacementAttempt attempt = ACTIVE_ATTEMPT.get();
        ACTIVE_ATTEMPT.remove();
        if (attempt == null || player == null || result == null || !result.consumesAction()) return;
        if (player.level() != attempt.level) return;

        boolean changed = false;
        for (Map.Entry<Long, BlockState> entry : attempt.before.entrySet()) {
            BlockPos pos = BlockPos.of(entry.getKey());
            BlockState before = entry.getValue();
            BlockState after = attempt.level.getBlockState(pos);
            if (before.equals(after) || !after.is(attempt.expectedBlock)) continue;

            String key = recordKey(attempt.dimension, pos);
            PlacedBlockRecord record = PlacedBlockRecord.from(
                    attempt.dimension,
                    pos,
                    after,
                    attempt.ownerUuid,
                    ++placementSequence
            );
            PLACED.put(key, record);
            changed = true;
            RlMcBridgeClient.LOGGER.debug("Tracked player-placed block {} at {} {} {}",
                    record.block, record.x, record.y, record.z);
        }

        if (changed) queueExport();
    }

    /** Remove tracked entries when the local player successfully breaks a block. */
    public static void afterBreak(LocalPlayer player, BlockPos brokenPos) {
        if (player == null || brokenPos == null) return;
        Level level = player.level();
        ensureSession(level);
        String dimension = dimensionId(level);
        boolean changed = false;

        // Check the broken position and immediate neighborhood so multi-block
        // structures (beds, doors, tall plants) do not leave stale records.
        for (int dx = -1; dx <= 1; dx++) {
            for (int dy = -1; dy <= 1; dy++) {
                for (int dz = -1; dz <= 1; dz++) {
                    BlockPos pos = brokenPos.offset(dx, dy, dz);
                    String key = recordKey(dimension, pos);
                    PlacedBlockRecord old = PLACED.get(key);
                    if (old == null) continue;
                    BlockState state = level.getBlockState(pos);
                    String currentId = BuiltInRegistries.BLOCK.getKey(state.getBlock()).toString();
                    if (state.isAir() || !old.block.equals(currentId)) {
                        PLACED.remove(key);
                        changed = true;
                    }
                }
            }
        }
        if (changed) queueExport();
    }

    /** Clear runtime data when the player leaves a world/server session. */
    public static void clearSession() {
        PLACED.clear();
        activeSessionKey = "";
        activeSessionId = UUID.randomUUID().toString();
        placementSequence = 0L;
        queueExport();
    }

    private static void ensureSession(Level level) {
        String sessionKey = currentSessionKey();
        if (!sessionKey.equals(activeSessionKey)) {
            PLACED.clear();
            activeSessionKey = sessionKey;
            activeSessionId = UUID.randomUUID().toString();
            placementSequence = 0L;
            queueExport();
        }
    }

    private static String currentSessionKey() {
        Minecraft minecraft = Minecraft.getInstance();
        ServerData server = minecraft.getCurrentServer();
        if (server != null) return "multiplayer:" + server.ip;
        if (minecraft.getSingleplayerServer() != null) {
            return "singleplayer:" + minecraft.getSingleplayerServer().getWorldData().getLevelName();
        }
        return "not-connected";
    }

    private static String dimensionId(Level level) {
        return level.dimension().identifier().toString();
    }

    private static String recordKey(String dimension, BlockPos pos) {
        return dimension + "|" + pos.asLong();
    }

    private static void queueExport() {
        PENDING_JSON.set(GSON.toJson(makeSnapshot()));
        scheduleWriter();
    }

    private static Snapshot makeSnapshot() {
        List<PlacedBlockRecord> records = new ArrayList<>(PLACED.values());
        records.sort(Comparator.comparing((PlacedBlockRecord record) -> record.dimension)
                .thenComparingInt(record -> record.x)
                .thenComparingInt(record -> record.y)
                .thenComparingInt(record -> record.z));
        return new Snapshot(1, activeSessionId, System.currentTimeMillis(), records.size(), records);
    }

    private static void scheduleWriter() {
        if (WRITER_SCHEDULED.compareAndSet(false, true)) {
            IO.execute(PlacedBlockTracker::writerLoop);
        }
    }

    private static void writerLoop() {
        try {
            while (true) {
                String json = PENDING_JSON.getAndSet(null);
                if (json == null) break;
                try {
                    Path directory = Minecraft.getInstance().gameDirectory.toPath().resolve("rlmc");
                    Files.createDirectories(directory);
                    Path target = directory.resolve("placed-blocks.json");
                    Path temporary = directory.resolve("placed-blocks.json.tmp");
                    Files.writeString(temporary, json, StandardCharsets.UTF_8);
                    try {
                        Files.move(temporary, target, StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE);
                    } catch (IOException atomicMoveUnsupported) {
                        Files.move(temporary, target, StandardCopyOption.REPLACE_EXISTING);
                    }
                } catch (IOException error) {
                    RlMcBridgeClient.LOGGER.warn("Could not export placed-block snapshot", error);
                }
            }
        } finally {
            WRITER_SCHEDULED.set(false);
            if (PENDING_JSON.get() != null) scheduleWriter();
        }
    }

    private record PlacementAttempt(
            Level level,
            String dimension,
            String ownerUuid,
            Block expectedBlock,
            Map<Long, BlockState> before
    ) {}

    private static final class Snapshot {
        public final int schemaVersion;
        public final String sessionId;
        public final long updatedAtUnixMs;
        public final int blockCount;
        public final List<PlacedBlockRecord> blocks;

        private Snapshot(int schemaVersion, String sessionId, long updatedAtUnixMs,
                         int blockCount, List<PlacedBlockRecord> blocks) {
            this.schemaVersion = schemaVersion;
            this.sessionId = sessionId;
            this.updatedAtUnixMs = updatedAtUnixMs;
            this.blockCount = blockCount;
            this.blocks = blocks;
        }
    }

    private static final class PlacedBlockRecord {
        public final String dimension;
        public final int x;
        public final int y;
        public final int z;
        public final String block;
        public final Map<String, String> properties;
        public final String ownerUuid;
        public final long sequence;

        private PlacedBlockRecord(String dimension, int x, int y, int z, String block,
                                  Map<String, String> properties, String ownerUuid, long sequence) {
            this.dimension = dimension;
            this.x = x;
            this.y = y;
            this.z = z;
            this.block = block;
            this.properties = properties;
            this.ownerUuid = ownerUuid;
            this.sequence = sequence;
        }

        private static PlacedBlockRecord from(String dimension, BlockPos pos, BlockState state,
                                              String ownerUuid, long sequence) {
            Map<String, String> properties = new TreeMap<>();
            for (Map.Entry<Property<?>, Comparable<?>> entry : state.getValues().entrySet()) {
                properties.put(entry.getKey().getName(), propertyValue(entry.getKey(), entry.getValue()));
            }
            Identifier id = BuiltInRegistries.BLOCK.getKey(state.getBlock());
            return new PlacedBlockRecord(dimension, pos.getX(), pos.getY(), pos.getZ(),
                    id.toString(), properties, ownerUuid, sequence);
        }

        @SuppressWarnings({"rawtypes", "unchecked"})
        private static String propertyValue(Property property, Comparable value) {
            return property.getName(value);
        }
    }
}
