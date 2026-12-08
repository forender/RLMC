package dev.rlmc.bridge;

import net.minecraft.client.Camera;
import net.minecraft.client.Minecraft;
import net.minecraft.client.model.Model;
import net.minecraft.client.model.geom.ModelPart;
import net.minecraft.client.renderer.rendertype.RenderType;
import net.minecraft.client.renderer.rendertype.RenderSetup;
import net.minecraft.client.renderer.ItemBlockRenderTypes;
import net.minecraft.client.renderer.block.MovingBlockRenderState;
import net.minecraft.client.renderer.block.model.BakedQuad;
import net.minecraft.client.renderer.block.model.BlockModelPart;
import net.minecraft.client.renderer.block.model.BlockStateModel;
import net.minecraft.client.renderer.blockentity.state.BlockEntityRenderState;
import net.minecraft.client.renderer.entity.state.EntityRenderState;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import net.minecraft.core.BlockPos;
import net.minecraft.core.Direction;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.resources.Identifier;
import net.minecraft.util.RandomSource;
import net.minecraft.world.item.ItemDisplayContext;
import net.minecraft.world.level.Level;
import net.minecraft.world.level.LightLayer;
import net.minecraft.world.level.block.RenderShape;
import net.minecraft.world.entity.Entity;
import net.minecraft.world.entity.LivingEntity;
import net.minecraft.world.level.block.state.BlockState;
import com.mojang.blaze3d.vertex.PoseStack;
import org.joml.Vector3f;
import org.joml.Vector3fc;
import org.joml.Matrix4f;
import net.minecraft.world.phys.Vec3;
import net.minecraft.world.phys.AABB;

import java.io.IOException;
import java.lang.reflect.Field;
import java.lang.reflect.Modifier;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.Arrays;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Deque;
import java.util.HashMap;
import java.util.HashSet;
import java.util.IdentityHashMap;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.Optional;
import java.util.Set;
import java.util.function.Supplier;
import java.util.WeakHashMap;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.ConcurrentLinkedQueue;
import java.util.concurrent.atomic.AtomicLong;

/**
 * Stage 6.5 entity geometry stream. This is a dedicated acknowledged shared-memory mailbox (RLME v1), separate
 * from the RLMV v7 section/particle mailbox and from RLM7 HUD+HAND shared memory. Entity geometry is
 * captured from Minecraft's prepared ModelPart trees, baked into camera-independent RL world
 * coordinates and coalesced by instance/model layer. Living entity meshes are refreshed at up to
 * 60 times/sec per layer (16 ms gate); block entities retain a 20 Hz gate. Pending queues retain
 * only the newest packet for each key to prevent backlog-induced lag.
 */
/** Legacy type/file name retained for existing mixin call sites; transport is RLME named shared memory, not TCP. */
public final class EntityVisualTcpClient {
    private static final String SHARED_MEMORY_NAME = "Local\\RLMC_PacketMailbox_RLME_v1";
    private static final int MAGIC = 0x454D4C52; // little-endian wire bytes: 52 4C 4D 45 ("RLME")
    private static final short VERSION = 1;
    private static final short MESH_UPSERT = 1;
    private static final short MESH_REMOVE = 2;
    private static final short WORLD_RESET = 3;
    private static final short HEARTBEAT = 4;
    private static final int HEADER_BYTES = 64;
    private static final int MAX_ENTITY_MESH_VERTICES = 6144;
    private static final int MAX_PACKET_BYTES = HEADER_BYTES + MAX_ENTITY_MESH_VERTICES * 32;
    private static final int MAX_TRACKED_MESHES = 768;
    private static final int[] BAKED_QUAD_TRIANGLE_ORDER = {0, 1, 2, 0, 2, 3};
    // Render-state/model poses are already interpolated by Minecraft on render frames. A 50 ms
    // gate forced every mob to look like 15-20 FPS even when the capture window rendered at 60 FPS.
    private static final long MIN_LAYER_CAPTURE_INTERVAL_MS = 16L;
    private static final long MIN_NON_ENTITY_BAKED_SCAN_INTERVAL_MS = 50L;
    private static final long MESH_EXPIRY_MS = 1500L;
    private static final long FALLBACK_ENTITY_LOST_MS = 300L;
    private static final long UNCHANGED_MESH_REFRESH_MS = 500L;
    private static final long CAPTURE_ERROR_RETRY_MS = 1000L;
    private static final int ENTITY_KIND = 0;
    private static final int BLOCK_ENTITY_KIND = 1;
    // Physics-only AABB proxies for live LivingEntity instances. Kind 3 is consumed by RLCX and never rendered.
    private static final int LIVING_ENTITY_COLLISION_PROXY_KIND = 3;
    private static final int LIVING_ENTITY_COLLISION_LAYER_KEY = 0x524C4C56; // "RLLV"
    private static final int MATERIAL_OPAQUE = 0;
    private static final int MATERIAL_CUTOUT = 1;
    private static final int MATERIAL_TRANSLUCENT = 2;
    private static final float RL_UNITS_PER_BLOCK = 120.0f;
    private static final float MODEL_COORDINATE_TO_BLOCK = 1.0f / 16.0f;
    private static final float ENTITY_VERTICAL_LIFT_RL_UNITS = 10.0f;
    private static final String SHARED_ATLAS_ID = "rlmc:block_atlas";

    private static final AtomicLong SEQUENCE = new AtomicLong(0L);
    private static final Object LOCK = new Object();
    private static final ConcurrentLinkedQueue<byte[]> CONTROL = new ConcurrentLinkedQueue<>();
    private static final LinkedHashMap<MeshKey, byte[]> PENDING = new LinkedHashMap<>();
    private static final LinkedHashMap<MeshKey, TimedPacket> CURRENT = new LinkedHashMap<>();
    private static final Map<MeshKey, Long> LAST_CAPTURE_MS = new HashMap<>();
    private static final Map<MeshKey, Long> LAST_FINGERPRINT = new HashMap<>();
    private static final Map<MeshKey, Long> RETRY_AFTER_MS = new HashMap<>();
    private static final LinkedHashMap<String, Long> LAST_BAKED_MODEL_SCAN_MS = new LinkedHashMap<>();
    private static final Map<RenderType, Optional<Identifier>> TEXTURE_BY_RENDER_TYPE =
            Collections.synchronizedMap(new WeakHashMap<>());
    private static final Map<EntityRenderState, Integer> ENTITY_IDS =
            Collections.synchronizedMap(new WeakHashMap<>());
    // Actual entity bounds let large models (notably Ender Dragon) pass the arena gate when their
    // origin is just outside the slab but their rendered body still overlaps the arena.
    private static final Map<Integer, AABB> ENTITY_WORLD_BOUNDS = new java.util.concurrent.ConcurrentHashMap<>();
    private static final Set<Integer> LOGGED_DRAGON_ARENA_DECISIONS = ConcurrentHashMap.newKeySet();
    // Used only if the dispatcher state-to-entity association is unavailable in a modded renderer.
    // Negative IDs are synthetic and must never be compared with live Minecraft entity IDs.
    private static final Map<Integer, Long> LAST_SEEN_ENTITY_MS = new java.util.concurrent.ConcurrentHashMap<>();
    private static final ThreadLocal<Deque<CaptureContext>> CONTEXT_STACK =
            ThreadLocal.withInitial(ArrayDeque::new);
    private static final ThreadLocal<MeshCaptureBuffer> MESH_SCRATCH =
            ThreadLocal.withInitial(MeshCaptureBuffer::new);
    private static final ThreadLocal<Vector3f> POSITION_SCRATCH =
            ThreadLocal.withInitial(Vector3f::new);

    private static volatile long worldGeneration = initialWorldGeneration();
    private static volatile boolean started;
    private static Object lastLevel;
    private static String lastDimension = "";
    private static boolean wasInWorld;
    private static long lastDiagnosticMs;
    private static long lastPresenceScanMs;
    private static long lastLivingEntityCollisionScanMs;
    private static long lastLivingEntityCollisionDiagnosticMs;
    private static long entitiesRemovedByPresence;
    private static long meshesCaptured;
    private static long meshesSkipped;
    private static long captureErrors;
    private static final Set<String> LOGGED = java.util.concurrent.ConcurrentHashMap.newKeySet();

    private EntityVisualTcpClient() {}

    // Make generations monotonic across client/mod restarts while keeping plenty of room for
    // in-session increments. This lets the native receiver reject delayed packets from old worlds.
    private static long initialWorldGeneration() {
        return (System.currentTimeMillis() << 12) | (System.nanoTime() & 0xFFFL);
    }

    public static synchronized void start() {
        if (started) return;
        started = true;
        Thread worker = new Thread(EntityVisualTcpClient::runSharedMemory, "RLMC-Entity-Visual-SHM");
        worker.setDaemon(true);
        worker.start();
        RlMcBridgeClient.LOGGER.info("RLMC entity visuals RLME v1: acknowledged named shared-memory publisher starting at {}; packets retain RLME magic/version.", SHARED_MEMORY_NAME);
    }

    public static void tick(Minecraft client) {
        if (client == null || client.level == null || client.player == null) {
            if (wasInWorld) {
                resetWorld("no-world");
                wasInWorld = false;
            }
            lastLevel = null;
            lastDimension = "";
            return;
        }
        wasInWorld = true;
        String dimension = client.level.dimension().identifier().toString();
        if (lastLevel != client.level || !dimension.equals(lastDimension)) {
            lastLevel = client.level;
            lastDimension = dimension;
            resetWorld(dimension);
        }
        if (!client.level.dimension().equals(Level.OVERWORLD)) return;
        long now = System.currentTimeMillis();
        pruneExpiredMeshes(now);
        if (now - lastPresenceScanMs >= 100L) {
            lastPresenceScanMs = now;
            Set<Integer> liveEntityIds = new HashSet<>();
            for (var entity : client.level.entitiesForRendering()) {
                if (entity != null) liveEntityIds.add(entity.getId());
            }
            reconcileEntityPresence(client, liveEntityIds, now);
        }
        // This scan is independent of the camera frustum and model-render callbacks: every live
        // LivingEntity in the loaded arena receives a small invisible AABB proxy for the RL host collision solver.
        refreshLivingEntityCollisionProxies(client, now);
        if (LAST_SEEN_ENTITY_MS.size() > MAX_TRACKED_MESHES * 4) {
            LAST_SEEN_ENTITY_MS.entrySet().removeIf(entry -> now >= entry.getValue() && now - entry.getValue() > MESH_EXPIRY_MS * 2L);
        }
        if (now - lastDiagnosticMs >= 5000L) {
            lastDiagnosticMs = now;
            long pending;
            int current;
            synchronized (LOCK) { pending = PENDING.size(); current = CURRENT.size(); }
            RlMcBridgeClient.LOGGER.info("RLMC entity capture perf: captured={} skipped={} errors={} liveModelLayers={} pendingCoalesced={} removedInstances={}; cadence={}ms; shared-memory packet publication.",
                    meshesCaptured, meshesSkipped, captureErrors, current, pending, entitiesRemovedByPresence, MIN_LAYER_CAPTURE_INTERVAL_MS);
            meshesCaptured = meshesSkipped = captureErrors = entitiesRemovedByPresence = 0L;
        }
    }

    private static void resetWorld(String dimension) {
        synchronized (LOCK) {
            worldGeneration++;
            PENDING.clear();
            CURRENT.clear();
            LAST_CAPTURE_MS.clear();
            LAST_FINGERPRINT.clear();
            RETRY_AFTER_MS.clear();
            LAST_BAKED_MODEL_SCAN_MS.clear();
            LAST_SEEN_ENTITY_MS.clear();
            ENTITY_WORLD_BOUNDS.clear();
            LOGGED_DRAGON_ARENA_DECISIONS.clear();
            CONTROL.clear();
            lastPresenceScanMs = 0L;
            lastLivingEntityCollisionScanMs = 0L;
            CONTROL.add(buildControl(WORLD_RESET, worldGeneration));
        }
        RlMcBridgeClient.LOGGER.info("RLMC entity visuals/living-entity contact proxies: world generation reset to {} ({}).", worldGeneration, dimension);
    }

    /** Associates a renderer-owned state with the real entity ID and live world-space bounds. */
    public static void associateEntityState(EntityRenderState state, Entity entity) {
        if (state == null || entity == null) return;
        int entityId = entity.getId();
        ENTITY_IDS.put(state, entityId);
        ENTITY_WORLD_BOUNDS.put(entityId, entity.getBoundingBox());
    }

    public static void beginEntityCapture(EntityRenderState state) {
        if (state == null) return;
        int id = entityId(state);
        long now = System.currentTimeMillis();
        LAST_SEEN_ENTITY_MS.put(id, now);
        if (LAST_SEEN_ENTITY_MS.size() > MAX_TRACKED_MESHES * 4) {
            LAST_SEEN_ENTITY_MS.entrySet().removeIf(entry -> now - entry.getValue() > MESH_EXPIRY_MS);
        }
        String type = state.entityType == null ? "unknown" : BuiltInRegistries.ENTITY_TYPE.getKey(state.entityType).toString();
        CONTEXT_STACK.get().push(new CaptureContext(ENTITY_KIND, id, 0, 0, state.x, state.y, state.z, type));
    }

    public static void beginBlockEntityCapture(BlockEntityRenderState state) {
        if (state == null || state.blockPos == null) return;
        var p = state.blockPos;
        String type = state.blockEntityType == null ? "unknown" : BuiltInRegistries.BLOCK_ENTITY_TYPE.getKey(state.blockEntityType).toString();
        CONTEXT_STACK.get().push(new CaptureContext(BLOCK_ENTITY_KIND, p.getX(), p.getY(), p.getZ(),
                p.getX() + 0.5, p.getY() + 0.5, p.getZ() + 0.5, type));
    }

    public static void endRenderCapture() {
        Deque<CaptureContext> stack = CONTEXT_STACK.get();
        if (!stack.isEmpty()) stack.pop();
        if (stack.isEmpty()) CONTEXT_STACK.remove();
    }

    public static void captureSubmittedModel(Minecraft client, Model<?> model, Object state, PoseStack poseStack,
                                             RenderType renderType, int packedLight, int tintedColor,
                                             TextureAtlasSprite sprite) {
        CaptureContext context = currentContext();
        if (context == null) context = contextForState(state);
        if (context != null && context.kind == ENTITY_KIND && context.instanceX < 0)
            LAST_SEEN_ENTITY_MS.put(context.instanceX, System.currentTimeMillis());
        captureModelGeometry(client, model == null ? null : model.root(), model, state, poseStack,
                renderType, packedLight, tintedColor, sprite, context);
    }

    public static void captureSubmittedModelPart(Minecraft client, ModelPart modelPart, PoseStack poseStack,
                                                 RenderType renderType, int packedLight, int tintedColor,
                                                 TextureAtlasSprite sprite) {
        captureModelGeometry(client, modelPart, modelPart, null, poseStack,
                renderType, packedLight, tintedColor, sprite, currentContext());
    }

    /** Captures baked item quads submitted by entity renderers (held items, dropped items, item frames, etc.). */
    public static void captureSubmittedItem(Minecraft client, PoseStack poseStack, ItemDisplayContext displayContext,
                                            int packedLight, int[] tintLayers, List<BakedQuad> quads,
                                            RenderType renderType) {
        CaptureContext context = currentContext();
        String discriminator = "item:" + String.valueOf(displayContext);
        if (!shouldScanBakedModel(context, renderType, discriminator, renderType)) return;
        captureBakedQuads(client, poseStack, renderType, quads, tintLayers, 0xFFFFFFFF,
                discriminator, renderType, packedLight, context);
    }

    /** Captures a baked block-state model submitted directly by an entity/block-entity renderer. */
    public static void captureSubmittedBlockModel(Minecraft client, PoseStack poseStack, RenderType renderType,
                                                  BlockStateModel model, float r, float g, float b,
                                                  int packedLight) {
        if (model == null) return;
        int argb = 0xFF000000 | (Math.max(0, Math.min(255, Math.round(r * 255.0f))) << 16)
                | (Math.max(0, Math.min(255, Math.round(g * 255.0f))) << 8)
                | Math.max(0, Math.min(255, Math.round(b * 255.0f)));
        CaptureContext context = currentContext();
        if (!shouldScanBakedModel(context, model, "block-model", renderType)) return;
        captureBlockStateModel(client, poseStack, renderType, model, RandomSource.create(0L), argb,
                "block-model", packedLight, context, null, null);
    }

    /** Captures the SubmitNodeStorage block path, whose actual draw is expanded later by BlockFeatureRenderer. */
    public static void captureSubmittedBlock(Minecraft client, PoseStack poseStack, BlockState state, int packedLight) {
        if (client == null || state == null || state.isAir() || state.getRenderShape() != RenderShape.MODEL) return;
        CaptureContext context = currentContext();
        if (context == null) return;
        try {
            BlockPos seedPos = BlockPos.containing(context.worldX, context.worldY, context.worldZ);
            BlockStateModel model = client.getBlockRenderer().getBlockModel(state);
            RenderType renderType = ItemBlockRenderTypes.getRenderType(state);
            if (!shouldScanBakedModel(context, model, "block-model", renderType)) return;
            int tint = client.getBlockColors().getColor(state, client.level, seedPos, 0);
            int argb = 0xFF000000 | (tint & 0x00FFFFFF);
            captureBlockStateModel(client, poseStack, renderType, model,
                    RandomSource.create(state.getSeed(seedPos)), argb, "block-model", packedLight, context, state, seedPos);
        } catch (Throwable error) {
            captureErrors++;
            logCaptureAdapterFailure("submit-block", error);
        }
    }

    /** Captures the moving-block path (falling blocks and other submitted moving block models). */
    public static void captureSubmittedMovingBlock(Minecraft client, PoseStack poseStack, MovingBlockRenderState movingState) {
        if (client == null || movingState == null || movingState.blockState == null || movingState.blockState.isAir()) return;
        CaptureContext context = currentContext();
        if (context == null) return;
        try {
            BlockState state = movingState.blockState;
            BlockPos seedPos = movingState.randomSeedPos != null ? movingState.randomSeedPos
                    : BlockPos.containing(context.worldX, context.worldY, context.worldZ);
            BlockStateModel model = client.getBlockRenderer().getBlockModel(state);
            RenderType renderType = ItemBlockRenderTypes.getMovingBlockRenderType(state);
            if (!shouldScanBakedModel(context, model, "block-model", renderType)) return;
            int skyLight = client.level.getBrightness(LightLayer.SKY, seedPos);
            int blockLight = client.level.getBrightness(LightLayer.BLOCK, seedPos);
            int packedLight = ((skyLight & 0xF) << 20) | ((blockLight & 0xF) << 4);
            int tint = client.getBlockColors().getColor(state, client.level, seedPos, 0);
            int argb = 0xFF000000 | (tint & 0x00FFFFFF);
            captureBlockStateModel(client, poseStack, renderType, model,
                    RandomSource.create(state.getSeed(seedPos)), argb, "block-model", packedLight, context, state, seedPos);
        } catch (Throwable error) {
            captureErrors++;
            logCaptureAdapterFailure("submit-moving-block", error);
        }
    }

    private static boolean shouldScanBakedModel(CaptureContext context, Object modelIdentity,
                                                String discriminator, RenderType renderType) {
        if (context == null || modelIdentity == null || renderType == null || !isContextInArena(context)) return false;
        long now = System.currentTimeMillis();
        String key = context.kind + ":" + context.instanceX + ":" + context.instanceY + ":" + context.instanceZ + ":" +
                System.identityHashCode(modelIdentity) + ":" + discriminator + ":" + System.identityHashCode(renderType) + ":" + materialMode(renderType);
        synchronized (LOCK) {
            Long previous = LAST_BAKED_MODEL_SCAN_MS.get(key);
            long scanInterval = context.kind == ENTITY_KIND ? MIN_LAYER_CAPTURE_INTERVAL_MS : MIN_NON_ENTITY_BAKED_SCAN_INTERVAL_MS;
            if (previous != null && now - previous < scanInterval) return false;
            LAST_BAKED_MODEL_SCAN_MS.remove(key);
            LAST_BAKED_MODEL_SCAN_MS.put(key, now);
            while (LAST_BAKED_MODEL_SCAN_MS.size() > MAX_TRACKED_MESHES * 4)
                LAST_BAKED_MODEL_SCAN_MS.remove(LAST_BAKED_MODEL_SCAN_MS.keySet().iterator().next());
            return true;
        }
    }

    private static void captureBlockStateModel(Minecraft client, PoseStack poseStack, RenderType renderType,
                                               BlockStateModel model, RandomSource random, int argb,
                                               String discriminator, int packedLight, CaptureContext context,
                                               BlockState tintState, BlockPos tintPos) {
        if (model == null || context == null) return;
        List<BlockModelPart> parts = model.collectParts(random);
        if (parts == null || parts.isEmpty()) return;
        List<BakedQuad> quads = new ArrayList<>();
        final int maxQuads = MAX_ENTITY_MESH_VERTICES / 6;
        for (BlockModelPart part : parts) {
            if (part == null || quads.size() >= maxQuads) continue;
            addBoundedQuads(quads, part.getQuads(null), maxQuads);
            for (Direction direction : Direction.values()) {
                if (quads.size() >= maxQuads) break;
                addBoundedQuads(quads, part.getQuads(direction), maxQuads);
            }
        }
        int[] tintLayers = null;
        if (tintState != null && tintPos != null) {
            int maxTintIndex = -1;
            for (BakedQuad quad : quads) {
                if (quad != null && quad.isTinted()) maxTintIndex = Math.max(maxTintIndex, quad.tintIndex());
            }
            if (maxTintIndex >= 0) {
                tintLayers = new int[maxTintIndex + 1];
                for (int tintIndex = 0; tintIndex <= maxTintIndex; tintIndex++) {
                    int tint = client.getBlockColors().getColor(tintState, client.level, tintPos, tintIndex);
                    tintLayers[tintIndex] = 0xFF000000 | (tint & 0x00FFFFFF);
                }
            }
        }
        captureBakedQuads(client, poseStack, renderType, quads, tintLayers, argb, discriminator,
                model, packedLight, context);
    }

    private static void addBoundedQuads(List<BakedQuad> target, List<BakedQuad> source, int limit) {
        if (source == null || target.size() >= limit) return;
        int remaining = limit - target.size();
        for (int i = 0, count = Math.min(source.size(), remaining); i < count; i++) {
            BakedQuad quad = source.get(i);
            if (quad != null) target.add(quad);
        }
    }

    /** Converts baked quads through the same atlas, transform, material and world mapping as ModelPart meshes. */
    private static void captureBakedQuads(Minecraft client, PoseStack poseStack, RenderType renderType,
                                          List<BakedQuad> quads, int[] tintLayers, int fallbackArgb,
                                          String discriminator, Object modelIdentity, int packedLight,
                                          CaptureContext context) {
        if (client == null || client.level == null || client.player == null || poseStack == null ||
                renderType == null || quads == null || quads.isEmpty() || context == null) {
            meshesSkipped++;
            return;
        }
        if (!client.level.dimension().equals(Level.OVERWORLD) || !isContextInArena(context)) return;
        int material = materialMode(renderType);
        Map<TextureAtlasSprite, List<BakedQuad>> bySprite = new LinkedHashMap<>();
        for (BakedQuad quad : quads) {
            if (quad == null || quad.sprite() == null) continue;
            bySprite.computeIfAbsent(quad.sprite(), ignored -> new ArrayList<>()).add(quad);
        }
        if (bySprite.isEmpty()) return;
        Camera camera = client.gameRenderer.getMainCamera();
        if (camera == null || !camera.isInitialized()) { meshesSkipped++; return; }
        Vec3 cameraPosition = camera.position();
        Matrix4f matrix = new Matrix4f(poseStack.last().pose());
        for (Map.Entry<TextureAtlasSprite, List<BakedQuad>> entry : bySprite.entrySet()) {
            TextureAtlasSprite sprite = entry.getKey();
            String textureKey = sprite.atlasLocation() + "|" + sprite.contents().name();
            String identity = context.kind + ":" + context.instanceX + ":" + context.instanceY + ":" + context.instanceZ + ":" +
                    context.type + ":" + modelIdentity.getClass().getName() + ":" + System.identityHashCode(modelIdentity) + ":" + discriminator + ":" +
                    System.identityHashCode(renderType) + ":" + textureKey + ":" + material;
            MeshKey key = new MeshKey(context.kind, context.instanceX, context.instanceY, context.instanceZ, identity.hashCode());
            long now = System.currentTimeMillis();
            synchronized (LOCK) {
                Long retry = RETRY_AFTER_MS.get(key);
                Long captured = LAST_CAPTURE_MS.get(key);
                if ((retry != null && now < retry) || (captured != null && now - captured < MIN_LAYER_CAPTURE_INTERVAL_MS)) {
                    meshesSkipped++;
                    continue;
                }
                LAST_CAPTURE_MS.put(key, now);
            }
            try {
                MinecraftVisualTcpClient.EntityAtlasRegion region = MinecraftVisualTcpClient.getEntityAtlasRegion(client, null, sprite);
                MeshCaptureBuffer output = MESH_SCRATCH.get();
                output.clear();
                float du = sprite.getU1() - sprite.getU0();
                float dv = sprite.getV1() - sprite.getV0();
                int faceFlags;
                for (BakedQuad quad : entry.getValue()) {
                    Direction face = quad.direction();
                    float nx = face == null ? 0.0f : face.getStepX();
                    float ny = face == null ? 1.0f : face.getStepY();
                    float nz = face == null ? 0.0f : face.getStepZ();
                    faceFlags = MinecraftVisualTcpClient.entityVertexFlags(client, packedLight, material, nx, ny, nz);
                    if (isNoCullRenderType(renderType)) faceFlags |= MinecraftVisualTcpClient.ENTITY_VERTEX_FLAG_DISABLE_BACKFACE_CULL;
                    int argb = fallbackArgb;
                    if (tintLayers != null && quad.isTinted()) {
                        int tint = quad.tintIndex();
                        if (tint >= 0 && tint < tintLayers.length) argb = ensureOpaqueArgb(tintLayers[tint]);
                    }
                    int color = minecraftArgbToRgba(argb);
                    for (int corner : BAKED_QUAD_TRIANGLE_ORDER) {
                        if (output.vertexCount >= MAX_ENTITY_MESH_VERTICES) break;
                        Vector3fc source = quad.position(corner);
                        Vector3f transformed = POSITION_SCRATCH.get().set(source.x(), source.y(), source.z());
                        matrix.transformPosition(transformed);
                        double mcX = transformed.x + cameraPosition.x;
                        double mcY = transformed.y + cameraPosition.y;
                        double mcZ = transformed.z + cameraPosition.z;
                        float rlX = (float) ((mcX - 0.5) * RL_UNITS_PER_BLOCK);
                        float rlY = (float) ((mcZ - 0.5) * RL_UNITS_PER_BLOCK);
                        float rlZ = (float) ((mcY - MinecraftVisualTcpClient.ARENA_GROUND_Y) * RL_UNITS_PER_BLOCK + ENTITY_VERTICAL_LIFT_RL_UNITS);
                        long packedUv = quad.packedUV(corner);
                        float rawU = Float.intBitsToFloat((int) (packedUv >>> 32));
                        float rawV = Float.intBitsToFloat((int) packedUv);
                        float localU = du != 0.0f ? (rawU - sprite.getU0()) / du : 0.0f;
                        float localV = dv != 0.0f ? (rawV - sprite.getV0()) / dv : 0.0f;
                        float u = mapUv(region.x(), region.width(), localU, region.atlasSize());
                        float v = mapUv(region.y(), region.height(), localV, region.atlasSize());
                        output.append(rlX, rlY, rlZ, u, v, color, packedLight, faceFlags);
                    }
                    if (output.vertexCount >= MAX_ENTITY_MESH_VERTICES) break;
                }
                if (output.vertexCount < 3) { meshesSkipped++; continue; }
                long fingerprint = output.fingerprint();
                long packetGeneration = worldGeneration;
                synchronized (LOCK) {
                    TimedPacket prev = CURRENT.get(key);
                    Long prevFingerprint = LAST_FINGERPRINT.get(key);
                    if (prev != null && prevFingerprint != null && prevFingerprint.longValue() == fingerprint &&
                            now - prev.timeMs < UNCHANGED_MESH_REFRESH_MS) {
                        RETRY_AFTER_MS.remove(key);
                        meshesSkipped++;
                        continue;
                    }
                }
                byte[] packet = buildMeshPacket(key, material, output, packetGeneration);
                if (packet == null) { meshesSkipped++; continue; }
                synchronized (LOCK) {
                    if (packetGeneration != worldGeneration) { meshesSkipped++; continue; }
                    RETRY_AFTER_MS.remove(key);
                    CURRENT.remove(key); // refresh insertion order, so the mesh cache acts as an LRU.
                    CURRENT.put(key, new TimedPacket(packet, now));
                    LAST_FINGERPRINT.put(key, fingerprint);
                    PENDING.remove(key);
                    PENDING.put(key, packet);
                    trimEntityCachesLocked();
                }
                meshesCaptured++;
            } catch (Throwable error) {
                captureErrors++;
                synchronized (LOCK) { RETRY_AFTER_MS.put(key, System.currentTimeMillis() + CAPTURE_ERROR_RETRY_MS); }
                logCaptureAdapterFailure(discriminator, error);
            }
        }
    }

    private static boolean isContextInArena(CaptureContext context) {
        if (context.kind == ENTITY_KIND && context.instanceX >= 0) {
            AABB bounds = ENTITY_WORLD_BOUNDS.get(context.instanceX);
            if (bounds != null) {
                double minY = MinecraftVisualTcpClient.ARENA_GROUND_Y - 8.0;
                double maxY = MinecraftVisualTcpClient.ARENA_GROUND_Y + 104.0;
                boolean intersects = bounds.maxX > -64.0 && bounds.minX < 64.0 &&
                        bounds.maxZ > -64.0 && bounds.minZ < 64.0 &&
                        bounds.maxY > minY && bounds.minY < maxY;
                if ("minecraft:ender_dragon".equals(context.type) &&
                        LOGGED_DRAGON_ARENA_DECISIONS.add(context.instanceX)) {
                    RlMcBridgeClient.LOGGER.info("RLMC dragon capture gate: id={} origin=({},{},{}) bounds=[({}, {}, {})..({}, {}, {})] intersectsArena={}; using entity bounds instead of origin-only filter.",
                            context.instanceX, context.worldX, context.worldY, context.worldZ,
                            bounds.minX, bounds.minY, bounds.minZ, bounds.maxX, bounds.maxY, bounds.maxZ, intersects);
                }
                return intersects;
            }
        }
        return context.worldX >= -64.0 && context.worldX <= 64.0 && context.worldZ >= -64.0 && context.worldZ <= 64.0 &&
                context.worldY >= MinecraftVisualTcpClient.ARENA_GROUND_Y - 8.0 &&
                context.worldY <= MinecraftVisualTcpClient.ARENA_GROUND_Y + 104.0;
    }

    private static int ensureOpaqueArgb(int color) { return (color & 0xFF000000) == 0 ? color | 0xFF000000 : color; }

    private static void logCaptureAdapterFailure(String path, Throwable error) {
        String key = "entity-adapter-error:" + path + ":" + error.getClass().getName();
        if (LOGGED.add(key)) RlMcBridgeClient.LOGGER.warn("RLMC entity visuals: {} adapter skipped a render layer ({}).", path, error.toString());
    }

    /**
     * Delete snapshots as soon as their backing instance leaves the client world. Relying on the
     * native 1500ms safety TTL left dead entities frozen in their final pose; RLMЕ has an explicit
     * MESH_REMOVE message, so use it and reserve TTL only for connection-loss recovery.
     */
    private static void reconcileEntityPresence(Minecraft client, Set<Integer> liveEntityIds, long now) {
        if (client == null || client.level == null) return;
        synchronized (LOCK) {
            Set<MeshKey> candidates = new HashSet<>(CURRENT.keySet());
            candidates.addAll(PENDING.keySet());
            for (MeshKey key : candidates) {
                byte[] pendingPacket = PENDING.get(key);
                if (CURRENT.containsKey(key) == false && isMeshRemovePacket(pendingPacket)) continue;

                boolean remove = false;
                if (key.kind == ENTITY_KIND && key.instanceY == 0 && key.instanceZ == 0) {
                    if (key.instanceX >= 0) {
                        remove = !liveEntityIds.contains(key.instanceX);
                    } else {
                        Long lastSeen = LAST_SEEN_ENTITY_MS.get(key.instanceX);
                        long referenceTime = lastSeen != null ? lastSeen :
                                (CURRENT.containsKey(key) ? CURRENT.get(key).timeMs : now);
                        remove = now >= referenceTime && now - referenceTime > FALLBACK_ENTITY_LOST_MS;
                    }
                } else if (key.kind == BLOCK_ENTITY_KIND) {
                    // getBlockEntity does not load a missing chunk. A missing BE means it was
                    // destroyed or its chunk unloaded, both of which should remove its snapshot.
                    remove = client.level.getBlockEntity(new BlockPos(key.instanceX, key.instanceY, key.instanceZ)) == null;
                }
                if (!remove) continue;

                PENDING.remove(key);
                CURRENT.remove(key);
                LAST_CAPTURE_MS.remove(key);
                LAST_FINGERPRINT.remove(key);
                RETRY_AFTER_MS.remove(key);
                LAST_BAKED_MODEL_SCAN_MS.keySet().removeIf(scanKey ->
                        scanKey.startsWith(key.kind + ":" + key.instanceX + ":" + key.instanceY + ":" + key.instanceZ + ":"));
                byte[] removePacket = buildPacket(MESH_REMOVE, key.instanceX, key.instanceY, key.instanceZ,
                        key.layerKey, 0, MATERIAL_OPAQUE, key.kind, new byte[0], worldGeneration);
                PENDING.put(key, removePacket); // coalesces any unsent upsert for this same layer.
                entitiesRemovedByPresence++;
            }
            while (PENDING.size() > MAX_TRACKED_MESHES) PENDING.remove(PENDING.keySet().iterator().next());
        }
    }

    private static boolean isMeshRemovePacket(byte[] packet) {
        return packet != null && packet.length >= HEADER_BYTES &&
                ByteBuffer.wrap(packet).order(ByteOrder.LITTLE_ENDIAN).getShort(6) == MESH_REMOVE;
    }

    private static void trimEntityCachesLocked() {
        while (CURRENT.size() > MAX_TRACKED_MESHES) {
            MeshKey victim = null;
            // Keep live-entity proxies ahead of decorative layers: they are needed for collision diagnostics.
            for (MeshKey candidate : CURRENT.keySet()) {
                if (candidate.kind != LIVING_ENTITY_COLLISION_PROXY_KIND) { victim = candidate; break; }
            }
            if (victim == null) victim = CURRENT.keySet().iterator().next();
            CURRENT.remove(victim); PENDING.remove(victim); LAST_CAPTURE_MS.remove(victim);
            LAST_FINGERPRINT.remove(victim); RETRY_AFTER_MS.remove(victim);
            if (victim.kind == LIVING_ENTITY_COLLISION_PROXY_KIND) {
                PENDING.put(victim, buildPacket(MESH_REMOVE, victim.instanceX, victim.instanceY, victim.instanceZ,
                        victim.layerKey, 0, MATERIAL_OPAQUE, victim.kind, new byte[0], worldGeneration));
            }
        }
        while (PENDING.size() > MAX_TRACKED_MESHES) PENDING.remove(PENDING.keySet().iterator().next());
    }

    /**
     * Publishes invisible, camera-independent collision proxies for every loaded living entity.
     * These packets are only used to log car/entity contacts; they never change either body's physics.
     */
    private static void refreshLivingEntityCollisionProxies(Minecraft client, long now) {
        if (client == null || client.level == null || client.player == null ||
                now - lastLivingEntityCollisionScanMs < 50L) return;
        lastLivingEntityCollisionScanMs = now;
        Set<Integer> liveProxyIds = new HashSet<>();
        int queriedLivingEntities = 0;
        int arenaLivingEntities = 0;
        int upsertQueued = 0;
        List<String> proxyDetails = new ArrayList<>();
        // Use the loaded Level entity index rather than the visibility-filtered render iteration.
        // Off-screen or otherwise unsubmitted mobs are still relevant to Rocket League car contacts.
        AABB arenaScanBounds = new AABB(-64.0, MinecraftVisualTcpClient.ARENA_GROUND_Y - 8.0, -64.0,
                64.0, MinecraftVisualTcpClient.ARENA_GROUND_Y + 104.0, 64.0);
        for (var entity : client.level.getEntities((net.minecraft.world.entity.Entity) null, arenaScanBounds,
                candidate -> candidate instanceof LivingEntity living && living.isAlive() && !living.isRemoved())) {
            if (!(entity instanceof LivingEntity living) || !living.isAlive() || living.isRemoved()) continue;
            queriedLivingEntities++;
            AABB bounds = living.getBoundingBox();
            double cx = (bounds.minX + bounds.maxX) * 0.5;
            double cy = (bounds.minY + bounds.maxY) * 0.5;
            double cz = (bounds.minZ + bounds.maxZ) * 0.5;
            String type = BuiltInRegistries.ENTITY_TYPE.getKey(living.getType()).toString();
            CaptureContext context = new CaptureContext(LIVING_ENTITY_COLLISION_PROXY_KIND, living.getId(), 0, 0,
                    cx, cy, cz, type);
            if (!isContextInArena(context)) continue;
            arenaLivingEntities++;
            liveProxyIds.add(living.getId());
            if (proxyDetails.size() < 12) {
                double rx0 = (bounds.minX - 0.5) * RL_UNITS_PER_BLOCK;
                double rx1 = (bounds.maxX - 0.5) * RL_UNITS_PER_BLOCK;
                double ry0 = (bounds.minZ - 0.5) * RL_UNITS_PER_BLOCK;
                double ry1 = (bounds.maxZ - 0.5) * RL_UNITS_PER_BLOCK;
                double rz0 = (bounds.minY - MinecraftVisualTcpClient.ARENA_GROUND_Y) * RL_UNITS_PER_BLOCK + ENTITY_VERTICAL_LIFT_RL_UNITS;
                double rz1 = (bounds.maxY - MinecraftVisualTcpClient.ARENA_GROUND_Y) * RL_UNITS_PER_BLOCK + ENTITY_VERTICAL_LIFT_RL_UNITS;
                proxyDetails.add(String.format(java.util.Locale.ROOT,
                        "id=%d type=%s mc=(%.2f,%.2f,%.2f) rlAabb=[(%.1f,%.1f,%.1f)..(%.1f,%.1f,%.1f)]",
                        living.getId(), type, cx, cy, cz, rx0, ry0, rz0, rx1, ry1, rz1));
            }

            MeshCaptureBuffer output = MESH_SCRATCH.get();
            output.clear();
            appendLivingEntityAabb(output, bounds);
            if (output.vertexCount != 36) continue;
            long fingerprint = output.fingerprint();
            MeshKey key = new MeshKey(LIVING_ENTITY_COLLISION_PROXY_KIND, living.getId(), 0, 0,
                    LIVING_ENTITY_COLLISION_LAYER_KEY);
            synchronized (LOCK) {
                TimedPacket old = CURRENT.get(key);
                Long oldFingerprint = LAST_FINGERPRINT.get(key);
                if (old != null && oldFingerprint != null && oldFingerprint.longValue() == fingerprint &&
                        now - old.timeMs < UNCHANGED_MESH_REFRESH_MS) continue;
                byte[] packet = buildMeshPacket(key, MATERIAL_OPAQUE, output, worldGeneration);
                if (packet == null) continue;
                CURRENT.remove(key);
                CURRENT.put(key, new TimedPacket(packet, now));
                LAST_CAPTURE_MS.put(key, now);
                LAST_FINGERPRINT.put(key, fingerprint);
                RETRY_AFTER_MS.remove(key);
                PENDING.remove(key);
                PENDING.put(key, packet);
                upsertQueued++;
                trimEntityCachesLocked();
            }
        }

        // Remove proxies when a living entity dies, leaves the supported arena, or despawns.
        synchronized (LOCK) {
            Set<MeshKey> candidates = new HashSet<>(CURRENT.keySet());
            candidates.addAll(PENDING.keySet());
            for (MeshKey key : candidates) {
                if (key.kind != LIVING_ENTITY_COLLISION_PROXY_KIND || liveProxyIds.contains(key.instanceX)) continue;
                byte[] pending = PENDING.get(key);
                if (!CURRENT.containsKey(key) && isMeshRemovePacket(pending)) continue;
                CURRENT.remove(key);
                PENDING.remove(key);
                LAST_CAPTURE_MS.remove(key);
                LAST_FINGERPRINT.remove(key);
                RETRY_AFTER_MS.remove(key);
                PENDING.put(key, buildPacket(MESH_REMOVE, key.instanceX, 0, 0,
                        key.layerKey, 0, MATERIAL_OPAQUE, key.kind, new byte[0], worldGeneration));
            }
        }
        if (now - lastLivingEntityCollisionDiagnosticMs >= 5000L) {
            lastLivingEntityCollisionDiagnosticMs = now;
            int cachedProxies;
            int pendingProxies;
            synchronized (LOCK) {
                cachedProxies = (int) CURRENT.keySet().stream().filter(key -> key.kind == LIVING_ENTITY_COLLISION_PROXY_KIND).count();
                pendingProxies = (int) PENDING.keySet().stream().filter(key -> key.kind == LIVING_ENTITY_COLLISION_PROXY_KIND).count();
            }
            RlMcBridgeClient.LOGGER.info("RLMC living-entity contact diagnostics: levelQuery={} arenaEntities={} cachedProxies={} pendingProxies={} upsertsQueued={} proxies=[{}] (first 12 entities; ids/types and mapped RL AABBs help diagnose contact misses; no car physics response).",
                    queriedLivingEntities, arenaLivingEntities, cachedProxies, pendingProxies, upsertQueued,
                    String.join("; ", proxyDetails));
        }
    }

    private static void appendLivingEntityAabb(MeshCaptureBuffer out, AABB box) {
        // Match the entity-render coordinate mapping: Minecraft X/Z become Rocket League X/Y,
        // Minecraft Y becomes RL Z. Proxy vertices are absolute RL world coordinates.
        float x0 = (float) ((box.minX - 0.5) * RL_UNITS_PER_BLOCK);
        float x1 = (float) ((box.maxX - 0.5) * RL_UNITS_PER_BLOCK);
        float y0 = (float) ((box.minZ - 0.5) * RL_UNITS_PER_BLOCK);
        float y1 = (float) ((box.maxZ - 0.5) * RL_UNITS_PER_BLOCK);
        float z0 = (float) ((box.minY - MinecraftVisualTcpClient.ARENA_GROUND_Y) * RL_UNITS_PER_BLOCK + ENTITY_VERTICAL_LIFT_RL_UNITS);
        float z1 = (float) ((box.maxY - MinecraftVisualTcpClient.ARENA_GROUND_Y) * RL_UNITS_PER_BLOCK + ENTITY_VERTICAL_LIFT_RL_UNITS);
        float[][] p = {
            {x0,y0,z0}, {x1,y0,z0}, {x1,y1,z0}, {x0,y1,z0},
            {x0,y0,z1}, {x1,y0,z1}, {x1,y1,z1}, {x0,y1,z1}
        };
        int[][] faces = {
            {0,2,1},{0,3,2}, {4,5,6},{4,6,7},
            {0,1,5},{0,5,4}, {1,2,6},{1,6,5},
            {2,3,7},{2,7,6}, {3,0,4},{3,4,7}
        };
        for (int[] face : faces) for (int index : face) {
            float[] v = p[index];
            out.append(v[0], v[1], v[2], 0.0f, 0.0f, 0xFFFFFFFF, 0, 0);
        }
    }

    private static CaptureContext contextForState(Object state) {
        if (state instanceof BlockEntityRenderState blockState && blockState.blockPos != null) {
            var p = blockState.blockPos;
            String type = blockState.blockEntityType == null ? "unknown" : BuiltInRegistries.BLOCK_ENTITY_TYPE.getKey(blockState.blockEntityType).toString();
            return new CaptureContext(BLOCK_ENTITY_KIND, p.getX(), p.getY(), p.getZ(),
                    p.getX() + 0.5, p.getY() + 0.5, p.getZ() + 0.5, type);
        }
        if (state instanceof EntityRenderState entityState) {
            int id = entityId(entityState);
            LAST_SEEN_ENTITY_MS.put(id, System.currentTimeMillis());
            String type = entityState.entityType == null ? "unknown" : BuiltInRegistries.ENTITY_TYPE.getKey(entityState.entityType).toString();
            return new CaptureContext(ENTITY_KIND, id, 0, 0, entityState.x, entityState.y, entityState.z, type);
        }
        return null;
    }

    private static CaptureContext currentContext() {
        Deque<CaptureContext> stack = CONTEXT_STACK.get();
        return stack.isEmpty() ? null : stack.peek();
    }

    private static int entityId(EntityRenderState state) {
        Integer known = ENTITY_IDS.get(state);
        if (known != null && known >= 0) return known;
        // A positive identityHashCode looked like a real Entity#getId to the presence sweep,
        // causing model meshes to be removed almost immediately (items could appear, mobs did not).
        // Keep a disjoint negative namespace until extractEntity associates the state with its real ID.
        int identity = System.identityHashCode(state) & 0x7FFFFFFF;
        return Integer.MIN_VALUE | (identity == 0 ? 1 : identity);
    }

    private static void captureModelGeometry(Minecraft client, ModelPart root, Object modelIdentity, Object state,
                                             PoseStack poseStack, RenderType renderType, int packedLight,
                                             int tintedColor, TextureAtlasSprite sprite, CaptureContext context) {
        if (client == null || client.level == null || client.player == null || root == null || poseStack == null || renderType == null || context == null) {
            meshesSkipped++;
            return;
        }
        if (!client.level.dimension().equals(Level.OVERWORLD)) return;
        if (state instanceof EntityRenderState entityState && entityState.isInvisible) return;
        if (!isContextInArena(context)) return;

        Identifier textureId = null;
        if (sprite == null) textureId = textureForRenderType(renderType);
        int materialMode = materialMode(renderType);
        String textureKey = sprite != null ? sprite.atlasLocation() + "|" + sprite.contents().name() : String.valueOf(textureId);
        String identityKey = context.kind + ":" + context.instanceX + ":" + context.instanceY + ":" + context.instanceZ + ":" +
                modelIdentity.getClass().getName() + ":" + System.identityHashCode(modelIdentity) + ":" +
                System.identityHashCode(renderType) + ":" + textureKey + ":" + materialMode;
        int layerKey = identityKey.hashCode();
        MeshKey meshKey = new MeshKey(context.kind, context.instanceX, context.instanceY, context.instanceZ, layerKey);
        long now = System.currentTimeMillis();
        synchronized (LOCK) {
            Long retryAfter = RETRY_AFTER_MS.get(meshKey);
            if (retryAfter != null && now < retryAfter) {
                meshesSkipped++;
                return;
            }
            Long previous = LAST_CAPTURE_MS.get(meshKey);
            long captureInterval = context.kind == ENTITY_KIND ? MIN_LAYER_CAPTURE_INTERVAL_MS : MIN_NON_ENTITY_BAKED_SCAN_INTERVAL_MS;
            if (previous != null && now - previous < captureInterval) {
                meshesSkipped++;
                return;
            }
            LAST_CAPTURE_MS.put(meshKey, now);
        }

        try {
            MinecraftVisualTcpClient.EntityAtlasRegion region = MinecraftVisualTcpClient.getEntityAtlasRegion(client, textureId, sprite);
            Camera camera = client.gameRenderer.getMainCamera();
            if (camera == null || !camera.isInitialized()) {
                meshesSkipped++;
                return;
            }
            Vec3 cameraPosition = camera.position();
            int color = minecraftArgbToRgba(tintedColor);
            MeshCaptureBuffer output = MESH_SCRATCH.get();
            output.clear();
            Map<String, Boolean> pathVisibility = new HashMap<>();
            boolean[] capped = {false};
            root.visit(poseStack, (entry, path, cubeIndex, cube) -> {
                if (capped[0]) return;
                Boolean visible = pathVisibility.get(path);
                if (visible == null) {
                    visible = isModelPathVisible(root, path);
                    pathVisibility.put(path, visible);
                }
                if (!visible) return;
                Matrix4f matrix = entry.pose();
                for (ModelPart.Polygon polygon : cube.polygons) {
                    ModelPart.Vertex[] vertices = polygon.vertices();
                    if (vertices == null || vertices.length < 3) continue;
                    long required = (long) (vertices.length - 2) * 3L;
                    if (output.vertexCount + required > MAX_ENTITY_MESH_VERTICES) {
                        capped[0] = true;
                        break;
                    }
                    var normal = polygon.normal();
                    float normalX = normal.x(), normalY = normal.y(), normalZ = normal.z();
                    int flags = materialMode == MATERIAL_TRANSLUCENT && isEmissive(renderType)
                            ? ((normalY > 0.5f ? 0 : normalY < -0.5f ? 1 : Math.abs(normalX) > Math.abs(normalZ) ? 3 : 2) << 4) | 0xFFFFFF00
                            : MinecraftVisualTcpClient.entityVertexFlags(client, packedLight, materialMode, normalX, normalY, normalZ);
                    if (isNoCullRenderType(renderType)) flags |= MinecraftVisualTcpClient.ENTITY_VERTEX_FLAG_DISABLE_BACKFACE_CULL;
                    for (int triangle = 1; triangle + 1 < vertices.length; triangle++) {
                        appendVertex(output, vertices[0], matrix, cameraPosition, region, color, packedLight, flags);
                        appendVertex(output, vertices[triangle], matrix, cameraPosition, region, color, packedLight, flags);
                        appendVertex(output, vertices[triangle + 1], matrix, cameraPosition, region, color, packedLight, flags);
                    }
                }
            });
            if (output.vertexCount < 3) {
                meshesSkipped++;
                return;
            }
            long fingerprint = output.fingerprint();
            final long packetGeneration = worldGeneration;
            synchronized (LOCK) {
                TimedPacket previousPacket = CURRENT.get(meshKey);
                Long previousFingerprint = LAST_FINGERPRINT.get(meshKey);
                if (previousPacket != null && previousFingerprint != null && previousFingerprint.longValue() == fingerprint &&
                        now - previousPacket.timeMs < UNCHANGED_MESH_REFRESH_MS) {
                    // Skip packet allocation as well as transport for an unchanged mesh. The last
                    // copy is refreshed after 500ms, before the native 1500ms expiry.
                    RETRY_AFTER_MS.remove(meshKey);
                    meshesSkipped++;
                    return;
                }
            }
            byte[] packet = buildMeshPacket(meshKey, materialMode, output, packetGeneration);
            if (packet == null) {
                meshesSkipped++;
                return;
            }
            synchronized (LOCK) {
                if (packetGeneration != worldGeneration) {
                    meshesSkipped++;
                    return; // do not reinsert a snapshot from the world that was just unloaded
                }
                RETRY_AFTER_MS.remove(meshKey);
                CURRENT.remove(meshKey); // refresh insertion order; evict least-recently-updated layers first.
                CURRENT.put(meshKey, new TimedPacket(packet, now));
                LAST_FINGERPRINT.put(meshKey, fingerprint);
                PENDING.remove(meshKey);
                PENDING.put(meshKey, packet);
                trimEntityCachesLocked();
            }
            meshesCaptured++;
            if (LOGGED.add("entity-model:" + context.type + ":" + modelIdentity.getClass().getName())) {
                RlMcBridgeClient.LOGGER.info("RLMC entity visuals: capturing {} model layer '{}' ({}) via RLME shared memory; first mesh vertices={}, material={}, kind={}.",
                        context.type, modelIdentity.getClass().getSimpleName(), textureKey, output.vertexCount, materialMode,
                        context.kind == BLOCK_ENTITY_KIND ? "block-entity" : "entity");
            }
        } catch (Throwable error) {
            captureErrors++;
            synchronized (LOCK) { RETRY_AFTER_MS.put(meshKey, System.currentTimeMillis() + CAPTURE_ERROR_RETRY_MS); }
            String key = "entity-capture-error:" + modelIdentity.getClass().getName() + ":" + error.getClass().getName();
            if (LOGGED.add(key)) RlMcBridgeClient.LOGGER.warn("RLMC entity visuals: model layer capture skipped for {} ({}).", context.type, error.toString());
        }
    }

    private static boolean isModelPathVisible(ModelPart root, String path) {
        if (root == null || !root.visible) return false;
        ModelPart current = root;
        if (path == null || path.isEmpty() || path.equals("/")) return !current.skipDraw;
        String[] parts = path.split("/");
        int nonEmptyParts = 0;
        for (String part : parts) if (!part.isEmpty()) nonEmptyParts++;
        int seen = 0;
        for (String part : parts) {
            if (part.isEmpty()) continue;
            try {
                current = current.getChild(part);
            } catch (Throwable ignored) {
                // Some custom models provide implementation-specific path labels. Preserve their
                // geometry rather than accidentally dropping it when the label is not navigable.
                return true;
            }
            seen++;
            if (!current.visible) return false;
            if (seen == nonEmptyParts && current.skipDraw) return false;
        }
        return true;
    }

    private static void appendVertex(MeshCaptureBuffer output, ModelPart.Vertex vertex, Matrix4f matrix, Vec3 cameraPosition,
                                     MinecraftVisualTcpClient.EntityAtlasRegion region, int color, int packedLight, int flags) {
        float x = vertex.x() * MODEL_COORDINATE_TO_BLOCK;
        float y = vertex.y() * MODEL_COORDINATE_TO_BLOCK;
        float z = vertex.z() * MODEL_COORDINATE_TO_BLOCK;
        Vector3f transformed = POSITION_SCRATCH.get().set(x, y, z);
        matrix.transformPosition(transformed);
        double mcX = transformed.x + cameraPosition.x;
        double mcY = transformed.y + cameraPosition.y;
        double mcZ = transformed.z + cameraPosition.z;
        float rlX = (float) ((mcX - 0.5) * RL_UNITS_PER_BLOCK);
        float rlY = (float) ((mcZ - 0.5) * RL_UNITS_PER_BLOCK);
        float rlZ = (float) ((mcY - MinecraftVisualTcpClient.ARENA_GROUND_Y) * RL_UNITS_PER_BLOCK + ENTITY_VERTICAL_LIFT_RL_UNITS);
        float u = mapUv(region.x(), region.width(), vertex.u(), region.atlasSize());
        float v = mapUv(region.y(), region.height(), vertex.v(), region.atlasSize());
        output.append(rlX, rlY, rlZ, u, v, color, packedLight, flags);
    }

    private static float mapUv(int start, int size, float local, int atlasSize) {
        float clamped = Math.max(0.0f, Math.min(1.0f, local));
        return (start + 0.5f + clamped * Math.max(0, size - 1)) / (float) atlasSize;
    }

    private static int minecraftArgbToRgba(int argb) {
        if (argb == 0) argb = 0xFFFFFFFF;
        int a = (argb >>> 24) & 0xFF;
        int r = (argb >>> 16) & 0xFF;
        int g = (argb >>> 8) & 0xFF;
        int b = argb & 0xFF;
        return r | (g << 8) | (b << 16) | (a << 24);
    }

    private static int materialMode(RenderType renderType) {
        String name = renderType.toString().toLowerCase(java.util.Locale.ROOT);
        if (name.contains("translucent") || name.contains("eyes") || name.contains("energy_swirl") || name.contains("beacon_beam"))
            return MATERIAL_TRANSLUCENT;
        if (name.contains("cutout") || name.contains("armor_entity_glint") || name.contains("entity_decal"))
            return MATERIAL_CUTOUT;
        return MATERIAL_OPAQUE;
    }

    private static boolean isEmissive(RenderType renderType) {
        String name = renderType.toString().toLowerCase(java.util.Locale.ROOT);
        return name.contains("eyes") || name.contains("emissive");
    }

    /** Preserve Minecraft layers such as entityCutoutNoCull/entityTranslucentNoCull. */
    private static boolean isNoCullRenderType(RenderType renderType) {
        if (renderType == null) return false;
        String name = renderType.toString().toLowerCase(java.util.Locale.ROOT);
        return name.contains("nocull") || name.contains("no_cull") || name.contains("no-cull");
    }

    private static Identifier textureForRenderType(RenderType renderType) {
        Optional<Identifier> cached = TEXTURE_BY_RENDER_TYPE.get(renderType);
        if (cached != null) return cached.orElse(null);
        Identifier found = textureIdentifierFromRenderSetup(renderType);
        // A missing texture can be a skin whose download has not completed yet. Do not cache misses.
        if (found != null) TEXTURE_BY_RENDER_TYPE.put(renderType, Optional.of(found));
        return found;
    }

    /**
     * Reads only the RenderSetup texture bindings. A generic deep scan of RenderType can find
     * shader/pipeline identifiers before the real texture ID; that makes mobs resolve the wrong
     * resource, fail atlas extraction, and disappear while baked items still work via their sprite.
     * The lookup is structural (typed fields), not dependent on obfuscated field names.
     */
    private static Identifier textureIdentifierFromRenderSetup(RenderType renderType) {
        if (renderType == null) return null;
        Object setup = null;
        for (Class<?> current = renderType.getClass(); current != null && current != Object.class && setup == null;
             current = current.getSuperclass()) {
            for (Field field : current.getDeclaredFields()) {
                if (Modifier.isStatic(field.getModifiers()) || !RenderSetup.class.isAssignableFrom(field.getType())) continue;
                try {
                    if (!field.canAccess(renderType)) field.setAccessible(true);
                    setup = field.get(renderType);
                    if (setup != null) break;
                } catch (Throwable ignored) { }
            }
        }
        if (setup == null) return null;
        Map<?, ?> textures = null;
        for (Class<?> current = setup.getClass(); current != null && current != Object.class && textures == null;
             current = current.getSuperclass()) {
            for (Field field : current.getDeclaredFields()) {
                if (Modifier.isStatic(field.getModifiers()) || !Map.class.isAssignableFrom(field.getType())) continue;
                try {
                    if (!field.canAccess(setup)) field.setAccessible(true);
                    Object candidate = field.get(setup);
                    if (candidate instanceof Map<?, ?> map) { textures = map; break; }
                } catch (Throwable ignored) { }
            }
        }
        if (textures == null || textures.isEmpty()) return null;
        // Prefer the conventional base/entity texture binding. For multi-texture layers, preserve
        // insertion order after Sampler0, then fall back to any other texture binding.
        List<Map.Entry<?, ?>> entries = new ArrayList<>(textures.entrySet());
        entries.sort((left, right) -> {
            int lp = "sampler0".equalsIgnoreCase(String.valueOf(left.getKey())) ? 0 : 1;
            int rp = "sampler0".equalsIgnoreCase(String.valueOf(right.getKey())) ? 0 : 1;
            return Integer.compare(lp, rp);
        });
        for (Map.Entry<?, ?> entry : entries) {
            Object binding = entry.getValue();
            if (binding == null) continue;
            // RenderSetup.TextureBinding stores its Identifier in a direct typed field.
            for (Class<?> current = binding.getClass(); current != null && current != Object.class; current = current.getSuperclass()) {
                for (Field field : current.getDeclaredFields()) {
                    if (Modifier.isStatic(field.getModifiers()) || !Identifier.class.isAssignableFrom(field.getType())) continue;
                    try {
                        if (!field.canAccess(binding)) field.setAccessible(true);
                        Object value = field.get(binding);
                        if (value instanceof Identifier id && !id.getPath().isBlank() && !id.getPath().equals("missingno")) return id;
                    } catch (Throwable ignored) { }
                }
            }
            Identifier found = findTextureIdentifier(binding, 1, new IdentityHashMap<>());
            if (found != null) return found;
        }
        return null;
    }

    private static Identifier findTextureIdentifier(Object value, int depth, IdentityHashMap<Object, Boolean> seen) {
        if (value == null || depth > 5 || seen.size() > 128 || seen.put(value, Boolean.TRUE) != null) return null;
        if (value instanceof Identifier id) {
            String path = id.getPath();
            return (!path.isBlank() && !path.equals("missingno")) ? id : null;
        }
        if (value instanceof Optional<?> optional) return optional.isPresent() ? findTextureIdentifier(optional.get(), depth + 1, seen) : null;
        if (value instanceof Supplier<?> supplier) {
            try { return findTextureIdentifier(supplier.get(), depth + 1, seen); }
            catch (Throwable ignored) { return null; }
        }
        // Minecraft 1.21.11 moved RenderType textures into RenderSetup's Map<String,
        // TextureBinding>. The former traversal ignored java.util.Map, which made ordinary
        // ModelPart mobs fail with "entity render layer has no texture identifier" while baked
        // item/block models kept working because they arrive with a TextureAtlasSprite.
        if (value instanceof Map<?, ?> map) {
            int visited = 0;
            for (Map.Entry<?, ?> entry : map.entrySet()) {
                if (visited++ >= 32) break;
                Identifier found = findTextureIdentifier(entry.getValue(), depth + 1, seen);
                if (found != null) return found;
                found = findTextureIdentifier(entry.getKey(), depth + 1, seen);
                if (found != null) return found;
            }
            return null;
        }
        if (value instanceof Iterable<?> iterable) {
            int visited = 0;
            for (Object item : iterable) {
                if (visited++ >= 32) break;
                Identifier found = findTextureIdentifier(item, depth + 1, seen);
                if (found != null) return found;
            }
            return null;
        }
        Class<?> type = value.getClass();
        if (type.isArray() && !type.getComponentType().isPrimitive()) {
            int length = java.lang.reflect.Array.getLength(value);
            for (int i = 0; i < Math.min(length, 32); i++) {
                Identifier found = findTextureIdentifier(java.lang.reflect.Array.get(value, i), depth + 1, seen);
                if (found != null) return found;
            }
            return null;
        }
        if (type.getName().startsWith("java.")) return null;
        for (Class<?> current = type; current != null && current != Object.class; current = current.getSuperclass()) {
            for (Field field : current.getDeclaredFields()) {
                if (Modifier.isStatic(field.getModifiers()) || field.getType().isPrimitive()) continue;
                Class<?> ft = field.getType();
                if (!(Identifier.class.isAssignableFrom(ft) || Optional.class.isAssignableFrom(ft) ||
                        Supplier.class.isAssignableFrom(ft) || ft.getName().startsWith("net.minecraft."))) continue;
                try {
                    if (!field.canAccess(value)) field.setAccessible(true);
                    Identifier found = findTextureIdentifier(field.get(value), depth + 1, seen);
                    if (found != null) return found;
                } catch (Throwable ignored) { }
            }
        }
        return null;
    }

    private static byte[] buildMeshPacket(MeshKey key, int materialMode, MeshCaptureBuffer vertices, long generation) {
        if (vertices.vertexCount < 3 || vertices.vertexCount > MAX_ENTITY_MESH_VERTICES || vertices.vertexCount % 3 != 0) return null;
        return buildPacket(MESH_UPSERT, key.instanceX, key.instanceY, key.instanceZ, key.layerKey,
                vertices.vertexCount, materialMode, key.kind, vertices.copyPayload(), generation);
    }

    private static final class MeshCaptureBuffer {
        private final byte[] payload = new byte[MAX_ENTITY_MESH_VERTICES * 32];
        private final ByteBuffer buffer = ByteBuffer.wrap(payload).order(ByteOrder.LITTLE_ENDIAN);
        private int vertexCount;
        private long fingerprint;

        void clear() {
            buffer.clear();
            vertexCount = 0;
            fingerprint = 0xcbf29ce484222325L;
        }

        void append(float x, float y, float z, float u, float v, int color, int light, int flags) {
            buffer.putFloat(x).putFloat(y).putFloat(z).putFloat(u).putFloat(v)
                    .putInt(color).putInt(light).putInt(flags);
            vertexCount++;
            // Quantize world positions to 0.25 RL units so camera-relative float noise does not
            // force shared-memory updates. Mesh/light/UV changes still alter the fingerprint.
            mix(Math.round(x * 4.0f)); mix(Math.round(y * 4.0f)); mix(Math.round(z * 4.0f));
            mix(Float.floatToIntBits(u)); mix(Float.floatToIntBits(v));
            mix(color); mix(light); mix(flags);
        }

        private void mix(int value) {
            fingerprint ^= Integer.toUnsignedLong(value);
            fingerprint *= 0x100000001b3L;
        }

        long fingerprint() { return fingerprint ^ (Integer.toUnsignedLong(vertexCount) << 32) ^ vertexCount; }

        byte[] copyPayload() {
            return Arrays.copyOf(payload, vertexCount * 32);
        }
    }

    private static byte[] buildControl(short type, long generation) {
        return buildPacket(type, 0, 0, 0, 0, 0, 0, 0, new byte[0], generation);
    }

    private static byte[] buildPacket(short type, int x, int y, int z, int layerKey, int vertices,
                                      int materialMode, int kind, byte[] payload, long generation) {
        ByteBuffer packet = ByteBuffer.allocate(HEADER_BYTES + payload.length).order(ByteOrder.LITTLE_ENDIAN);
        packet.putInt(MAGIC).putShort(VERSION).putShort(type).putInt(HEADER_BYTES).putInt(payload.length)
                .putLong(SEQUENCE.incrementAndGet()).putLong(generation)
                .putInt(x).putInt(y).putInt(z).putInt(layerKey).putInt(vertices)
                .putInt(materialMode).putInt(kind).putInt(0).put(payload);
        return packet.array();
    }

    private static void pruneExpiredMeshes(long now) {
        synchronized (LOCK) {
            var iterator = CURRENT.entrySet().iterator();
            while (iterator.hasNext()) {
                Map.Entry<MeshKey, TimedPacket> entry = iterator.next();
                if (now - entry.getValue().timeMs > MESH_EXPIRY_MS) {
                    MeshKey key = entry.getKey();
                    PENDING.remove(key);
                    PENDING.put(key, buildPacket(MESH_REMOVE, key.instanceX, key.instanceY, key.instanceZ,
                            key.layerKey, 0, MATERIAL_OPAQUE, key.kind, new byte[0], worldGeneration));
                    LAST_CAPTURE_MS.remove(key);
                    LAST_FINGERPRINT.remove(key);
                    RETRY_AFTER_MS.remove(key);
                    iterator.remove();
                    if (key.kind == ENTITY_KIND) LAST_SEEN_ENTITY_MS.remove(key.instanceX);
                    entitiesRemovedByPresence++;
                }
            }
        }
    }

    private static void runSharedMemory() {
        boolean openFailureLogged = false;
        boolean publishFailureLogged = false;
        long lastConsumerSession = 0L;
        long lastHeartbeat = 0L;
        try (SharedMemoryPacketPublisher mailbox = new SharedMemoryPacketPublisher(
                SHARED_MEMORY_NAME, MAGIC, MAX_PACKET_BYTES)) {
            while (!Thread.currentThread().isInterrupted()) {
                try {
                    if (!mailbox.isOpen()) mailbox.openOrCreate();
                    if (!mailbox.hasConsumer()) {
                        Thread.sleep(5L);
                        continue;
                    }
                    long consumerSession = mailbox.consumerSession();
                    if (consumerSession == 0L) { Thread.sleep(2L); continue; }
                    if (consumerSession != lastConsumerSession) {
                        List<byte[]> bootstrap = new ArrayList<>();
                        synchronized (LOCK) {
                            bootstrap.add(buildControl(WORLD_RESET, worldGeneration));
                            long now = System.currentTimeMillis();
                            CURRENT.entrySet().removeIf(entry -> now - entry.getValue().timeMs > MESH_EXPIRY_MS);
                            for (TimedPacket value : CURRENT.values()) bootstrap.add(value.packet);
                            CONTROL.clear();
                            PENDING.clear();
                        }
                        boolean complete = true;
                        for (byte[] packet : bootstrap) {
                            if (Thread.currentThread().isInterrupted() || !mailbox.publish(packet, 5000L)) {
                                complete = false;
                                break;
                            }
                        }
                        if (!complete) {
                            lastConsumerSession = 0L;
                            if (!publishFailureLogged) {
                                RlMcBridgeClient.LOGGER.warn("RLME v1 shared-memory consumer changed or timed out during snapshot; full snapshot will replay.");
                                publishFailureLogged = true;
                            }
                            Thread.sleep(10L);
                            continue;
                        }
                        lastConsumerSession = consumerSession;
                        lastHeartbeat = System.currentTimeMillis();
                        openFailureLogged = false;
                        publishFailureLogged = false;
                        RlMcBridgeClient.LOGGER.info("RLME v1 shared memory {} attached; magic=0x{} transportVersion=1; replayed {} entity/block-entity mesh entries.",
                                SHARED_MEMORY_NAME, Integer.toHexString(MAGIC), Math.max(0, bootstrap.size() - 1));
                    }
                    byte[] packet = pollNext();
                    long now = System.currentTimeMillis();
                    if (packet == null && now - lastHeartbeat >= 250L)
                        packet = buildControl(HEARTBEAT, worldGeneration);
                    if (packet != null) {
                        if (mailbox.publish(packet, 5000L)) {
                            lastHeartbeat = now;
                            publishFailureLogged = false;
                        } else {
                            lastConsumerSession = 0L;
                            if (!publishFailureLogged) {
                                RlMcBridgeClient.LOGGER.warn("RLME v1 shared-memory publish stalled; forcing a full entity snapshot on recovery.");
                                publishFailureLogged = true;
                            }
                        }
                    } else {
                        Thread.sleep(2L);
                    }
                } catch (InterruptedException interrupted) {
                    Thread.currentThread().interrupt();
                    return;
                } catch (IOException error) {
                    if (!openFailureLogged) {
                        RlMcBridgeClient.LOGGER.warn("RLME v1 shared-memory mapping unavailable ({}); coalescing meshes until recovery.", error.getMessage());
                        openFailureLogged = true;
                    }
                    sleepQuietly(500L);
                } catch (Throwable error) {
                    if (!publishFailureLogged) {
                        RlMcBridgeClient.LOGGER.warn("RLME v1 shared-memory publisher failed; retrying with a full snapshot.", error);
                        publishFailureLogged = true;
                    }
                    lastConsumerSession = 0L;
                    sleepQuietly(500L);
                }
            }
        } catch (Throwable error) {
            RlMcBridgeClient.LOGGER.error("RLME v1 shared-memory publisher stopped unexpectedly.", error);
        }
    }

    private static byte[] pollNext() {
        byte[] control = CONTROL.poll();
        if (control != null) return control;
        synchronized (LOCK) {
            control = CONTROL.poll();
            if (control != null) return control;
            if (PENDING.isEmpty()) return null;
            Map.Entry<MeshKey, byte[]> first = PENDING.entrySet().iterator().next();
            byte[] value = first.getValue();
            PENDING.remove(first.getKey());
            return value;
        }
    }

    private static void sleepQuietly(long millis) {
        try { Thread.sleep(millis); }
        catch (InterruptedException interrupted) { Thread.currentThread().interrupt(); }
    }

    private record MeshKey(int kind, int instanceX, int instanceY, int instanceZ, int layerKey) {}
    private record TimedPacket(byte[] packet, long timeMs) {}
    private record CaptureContext(int kind, int instanceX, int instanceY, int instanceZ,
                                  double worldX, double worldY, double worldZ, String type) {}
}
