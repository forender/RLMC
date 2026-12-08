package dev.rlmc.bridge;

import net.fabricmc.fabric.api.client.event.lifecycle.v1.ClientTickEvents;
import net.minecraft.client.Minecraft;
import com.mojang.blaze3d.vertex.VertexConsumer;
import net.minecraft.client.Camera;
import net.minecraft.client.particle.Particle;
import net.minecraft.client.particle.ParticleGroup;
import net.minecraft.client.particle.HugeExplosionParticle;
import net.minecraft.client.particle.ParticleRenderType;
import net.minecraft.client.particle.SingleQuadParticle;
import net.minecraft.client.renderer.ItemBlockRenderTypes;
import net.minecraft.client.renderer.GameRenderer;
import net.minecraft.client.renderer.block.model.BakedQuad;
import net.minecraft.client.renderer.block.model.BlockModelPart;
import net.minecraft.client.renderer.block.model.BlockStateModel;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.client.renderer.texture.TextureAtlas;
import net.minecraft.data.AtlasIds;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import com.mojang.blaze3d.platform.NativeImage;
import com.google.gson.JsonArray;
import com.google.gson.JsonElement;
import com.google.gson.JsonObject;
import com.google.gson.JsonParser;
import dev.rlmc.bridge.mixin.SpriteContentsAccessor;
import dev.rlmc.bridge.mixin.ParticleAccessor;
import dev.rlmc.bridge.mixin.ParticleEngineAccessor;
import dev.rlmc.bridge.mixin.SingleQuadParticleAccessor;
import org.joml.Quaternionf;
import org.joml.Vector3f;
import net.minecraft.core.BlockPos;
import net.minecraft.core.Direction;
import net.minecraft.tags.FluidTags;
import net.minecraft.resources.Identifier;
import net.minecraft.util.RandomSource;
import net.minecraft.util.Mth;
import net.minecraft.world.attribute.EnvironmentAttributes;
import net.minecraft.world.effect.MobEffects;
import net.minecraft.world.level.Level;
import net.minecraft.world.level.LightLayer;
import net.minecraft.world.level.material.FluidState;
import net.minecraft.world.level.block.Block;
import net.minecraft.world.level.block.Blocks;
import net.minecraft.world.level.block.RenderShape;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.chunk.status.ChunkStatus;
import net.minecraft.world.level.chunk.LevelChunk;
import net.minecraft.world.level.chunk.LevelChunkSection;
import net.minecraft.world.phys.Vec3;

import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.lang.reflect.Modifier;
import java.util.IdentityHashMap;
import java.util.Iterator;
import java.util.Optional;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.HashSet;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.TreeMap;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.ConcurrentLinkedQueue;
import java.util.concurrent.atomic.AtomicLong;

/**
 * Minecraft -> Rocket League visual mesh bridge. Compiles baked BlockStateModels into per-section/per-render-layer
 * triangle meshes once. RLMV v7 attaches triangle-to-block ownership and destroy-speed metadata to those same vertices;
 * the ReShade receiver forwards the cached triangles to the local RL physics bridge using the renderer's
 * identical world transform and +10 RL-unit lift. No independent collision-geometry extraction/export.
 */
/** Legacy type/file name retained for existing mixin call sites; transport is RLMV named shared memory, not TCP. */
public final class MinecraftVisualTcpClient {
    private static final String SHARED_MEMORY_NAME = "Local\\RLMC_PacketMailbox_RLMV_v1";
    private static final int MAGIC = 0x564D4C52; // little-endian bytes RLMV
    private static final short VERSION = 7;
    private static final short SECTION_UPSERT = 1;
    private static final short SECTION_REMOVE = 2;
    private static final short HEARTBEAT = 3;
    private static final short ATLAS_REGISTER = 4;
    private static final short ATLAS_UPDATE = 5;
    private static final short WORLD_RESET = 6;
    private static final short PARTICLE_FRAME = 7;
    private static final int HEADER_BYTES = 96;
    private static final int MAX_PACKET_BYTES = HEADER_BYTES + 17 * 1024 * 1024;
    private static final int COLLISION_METADATA_VERSION = 3;
    private static final int COLLISION_TRIANGLE_METADATA_BYTES = 28;
    // Reserved IDs are outside Minecraft's ordinary BlockState ID range. They tag liquid-volume
    // metadata attached to the existing rendered fluid triangles without adding a second mesh path.
    private static final int WATER_FLUID_COLLISION_STATE_ID = 0xFFFFFFFD;
    private static final int LAVA_FLUID_COLLISION_STATE_ID = 0xFFFFFFFC;
    private static final long HEARTBEAT_INTERVAL_MS = 250L;
    /** Vertex flag bit 7 marks render types which must remain double-sided. */
    public static final int ENTITY_VERTEX_FLAG_DISABLE_BACKFACE_CULL = 0x80;

    private static final int MAX_SECTION_VERTICES = 262144;
    private static final int MAX_PARTICLE_FRAME_VERTICES = 1536;
    private static final int MAX_TEXTURE_DIMENSION = 2048;
    private static final int MAX_ATLAS_BYTES = 16 * 1024 * 1024;
    private static final int ATLAS_SIZE = 2048;
    private static final String ATLAS_RESOURCE_ID = "rlmc:block_atlas";
    private static final float RL_UNITS_PER_BLOCK = 120.0f;
    /** Common world datum is the arena boundary block coordinate (0, -63, 0), not its top face.
     * Camera pose and all section meshes use this same origin so placing a block at X/Z=0
     * cannot alter the vertical reference. */
    public static final int ARENA_GROUND_Y = -63;
    // Fast updates come from LevelChunk.setBlockState events. Full scan remains a 1 s safety audit.
    private static final int SECTION_POLL_TICKS = 20;
    private static final int MAX_DIRTY_SECTIONS_PER_TICK = 32;
    // Arena has a roughly +/-33 x +/-50 block footprint. Include a one-chunk margin, but never
    // request/generate chunks: getChunk(..., false) only returns already loaded client chunks.
    private static final int ARENA_MIN_CHUNK_X = -3;
    private static final int ARENA_MAX_CHUNK_X = 3;
    private static final int ARENA_MIN_CHUNK_Z = -4;
    private static final int ARENA_MAX_CHUNK_Z = 4;
    private static final int SECTION_BELOW_GROUND = 8;
    private static final int SECTION_ABOVE_GROUND = 64;
    private static final int MAX_SCANNED_SECTIONS = 512;

    private static final AtomicLong SEQUENCE = new AtomicLong(0L);
    private static final ConcurrentLinkedQueue<byte[]> OUTBOUND = new ConcurrentLinkedQueue<>();
    private static final ConcurrentLinkedQueue<SectionKey> DIRTY_SECTION_QUEUE = new ConcurrentLinkedQueue<>();
    private static final Set<SectionKey> DIRTY_SECTION_SET = ConcurrentHashMap.newKeySet();
    // LightEngine propagation may finish several client ticks after setBlockState. Recheck adjacent
    // sections at short delays so neighbouring chunks receive the final lightmap values.
    private static final TreeMap<Integer, Set<SectionKey>> DELAYED_LIGHT_DIRTY = new TreeMap<>();
    // Coalesce not-yet-sent section changes to the newest mesh per section/material key.
    private static final LinkedHashMap<MeshKey, byte[]> PENDING_SECTION_PACKETS = new LinkedHashMap<>();
    // Dynamic billboard geometry is coalesced to the newest rendered frame per texture resource.
    private static final LinkedHashMap<ParticleStreamKey, byte[]> PENDING_PARTICLE_PACKETS = new LinkedHashMap<>();
    private static final Map<ParticleStreamKey, byte[]> CURRENT_PARTICLE_PACKETS = new LinkedHashMap<>();
    // Atlas patches are coalesced per atlas+sprite key. Animated fire/smoke replace only their own small
    // rectangle, avoiding a full 16 MiB atlas readback/upload every animation tick.
    private static final LinkedHashMap<String, byte[]> PENDING_ATLAS_PATCH_PACKETS = new LinkedHashMap<>();
    // New atlas assets (especially mob/dragon textures) must not wait behind continuously animated sprites.
    private static final LinkedHashMap<String, byte[]> PENDING_ATLAS_RESOURCE_PACKETS = new LinkedHashMap<>();
    // Fair service slots after control packets and section removals: section, section, particle x3, animation.
    private static final int[] OUTBOUND_FAIR_SCHEDULE = {0, 0, 1, 1, 1, 2};
    private static int outboundScheduleCursor;
    private static int consecutiveAtlasResourcePackets;
    private static final int MAX_CONSECUTIVE_ATLAS_RESOURCE_PACKETS = 4;
    // Tracks GPU-atlas sprites by atlas+sprite key whose baked quads stay static while their texture frames animate.
    // In Minecraft 1.21.11 animation playback moved to GPU shaders, so we must advance the
    // copied shared atlas ourselves for every packed animated block/item/particle sprite.
    private static final Map<String, ParticleSpriteAnimation> PARTICLE_SPRITE_ANIMATIONS = new HashMap<>();
    private static final Object STATE_LOCK = new Object();
    private static final byte[] SHARED_ATLAS_RGBA = new byte[MAX_ATLAS_BYTES];
    private static final Map<String, SpriteData> ATLAS_SPRITES = new LinkedHashMap<>();
    private static final Map<SectionKey, Long> SECTION_HASHES = new HashMap<>();
    private static final Map<SectionKey, Set<Integer>> SECTION_MODES = new HashMap<>();
    private static final Map<MeshKey, byte[]> CURRENT_SECTION_PACKETS = new LinkedHashMap<>();
    private static int atlasPackX = 1;
    private static int atlasPackY = 1;
    private static int atlasRowHeight;
    private static boolean atlasRegistrationQueued;
    private static volatile boolean started;
    private static volatile long worldGeneration = 1L;
    private static int clientTick;
    private static volatile boolean forceFullScan = true;
    private static Object lastLevel;
    private static String lastDimension = "";
    private static boolean wasInWorld;
    private static final Set<String> LOGGED_SECTIONS = new HashSet<>();
    private static long lastLightSignature = Long.MIN_VALUE;
    private static long lastParticleDiagnosticMs;

    private MinecraftVisualTcpClient() {}

    public static synchronized void start() {
        if (started) return;
        started = true;
        Thread worker = new Thread(MinecraftVisualTcpClient::runSharedMemory, "RLMC-Minecraft-Visual-SHM");
        worker.setDaemon(true);
        worker.start();
    }

    /** Polls only already-loaded chunk sections in/near the arena; changed sections alone are sent. */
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
            ensureAtlasRegistered();
        }
        if (!client.level.dimension().equals(Level.OVERWORLD)) {
            // The hybrid arena exists in the Overworld only. Other dimensions remain untouched.
            clearSectionStateAndPublishRemovals();
            return;
        }
        try {
            clientTick++;
            processDueLightDirties();
            // The full scan is only a safety audit; block events and delayed light rechecks update
            // changed sections on the next client tick instead of waiting for this one-second pass.
            if (forceFullScan || clientTick % SECTION_POLL_TICKS == 0) {
                scanArenaSections(client);
                forceFullScan = false;
                DIRTY_SECTION_QUEUE.clear();
                DIRTY_SECTION_SET.clear();
            } else {
                processDirtySections(client);
            }
        } catch (Throwable error) {
            RlMcBridgeClient.LOGGER.error("RLMC Visual shared memory v7: section update failed; dirty queue/full audit will retry", error);
        }
    }

    private static void resetWorld(String dimension) {
        synchronized (STATE_LOCK) {
            worldGeneration++;
            SECTION_HASHES.clear();
            SECTION_FAILED_HASHES.clear();
            SECTION_MODES.clear();
            CURRENT_SECTION_PACKETS.clear();
            CURRENT_PARTICLE_PACKETS.clear();
            OUTBOUND.clear();
            PENDING_SECTION_PACKETS.clear();
            PENDING_PARTICLE_PACKETS.clear();
            PENDING_ATLAS_PATCH_PACKETS.clear();
            PENDING_ATLAS_RESOURCE_PACKETS.clear();
            outboundScheduleCursor = 0;
            consecutiveAtlasResourcePackets = 0;
            DIRTY_SECTION_QUEUE.clear();
            DIRTY_SECTION_SET.clear();
            DELAYED_LIGHT_DIRTY.clear();
            clientTick = 0;
            forceFullScan = true;
            OUTBOUND.add(buildControlPacket(WORLD_RESET, worldGeneration));
            atlasRegistrationQueued = false;
            enqueueAtlasRegisterLocked();
        }
        lastLightSignature = Long.MIN_VALUE;
        RlMcBridgeClient.LOGGER.info("RLMC Visual shared memory v7: world generation reset to {} ({})", worldGeneration, dimension);
    }

    private static void ensureAtlasRegistered() {
        synchronized (STATE_LOCK) {
            if (!atlasRegistrationQueued) enqueueAtlasRegisterLocked();
        }
    }

    private static void enqueueAtlasRegisterLocked() {
        byte[] resourceName = ATLAS_RESOURCE_ID.getBytes(StandardCharsets.UTF_8);
        ByteBuffer payload = ByteBuffer.allocate(SHARED_ATLAS_RGBA.length + resourceName.length).order(ByteOrder.LITTLE_ENDIAN);
        payload.put(SHARED_ATLAS_RGBA).put(resourceName);
        byte[] packet = buildPacket(ATLAS_REGISTER, 0, 0, 0, 0, 0, resourceName.length, ATLAS_SIZE, ATLAS_SIZE,
                0, 0, ATLAS_SIZE, ATLAS_SIZE, 0, payload.array(), worldGeneration);
        OUTBOUND.add(packet);
        atlasRegistrationQueued = true;
    }

    /**
     * Exports live vanilla billboard particles as world-space geometry instead of capturing the
     * Minecraft world framebuffer. ReShade projects these quads with the current camera and uses
     * the same Rocket League + opaque Minecraft depth surface as the terrain meshes.
     */
    public static void captureParticleFrame(Minecraft client, float frameTickProgress) {
        if (client == null || client.level == null || client.player == null) {
            logParticleCaptureSkipped("no-world-or-player");
            clearParticleFramesIfNeeded();
            return;
        }
        if (!client.level.dimension().equals(Level.OVERWORLD)) {
            logParticleCaptureSkipped("dimension-is-not-overworld");
            clearParticleFramesIfNeeded();
            return;
        }
        Camera camera = client.gameRenderer.getMainCamera();
        if (camera == null || !camera.isInitialized()) {
            logParticleCaptureSkipped("camera-not-initialized");
            clearParticleFramesIfNeeded();
            return;
        }
        final float tickProgress = Mth.clamp(frameTickProgress, 0.0f, 1.0f);
        final double minX = -64.0, maxX = 64.0, minZ = -64.0, maxZ = 64.0;
        final double minY = ARENA_GROUND_Y - 8.0, maxY = ARENA_GROUND_Y + SECTION_ABOVE_GROUND + 32.0;
        final Map<ParticleStreamKey, List<VertexData>> byResource = new LinkedHashMap<>();
        final long gameTime = client.level.getGameTime();
        // TextureAtlasSprite frame animation is driven by Minecraft's GPU sprite-animation pass
        // in 1.21.11. The copied RLMV atlas is not part of that pass, so independently advance all
        // already-packed animated sprites (not just sprites currently used by a particle). This is
        // what animates fire_0/fire_1 on the baked world mesh even when no fire particle exists.
        updateLoadedAnimatedAtlasSprites(client, gameTime, tickProgress);
        int totalVertices = 0;
        int particleGroupsSeen = 0;
        int activeParticleCount = 0;
        int quadParticleCount = 0;
        int nonQuadParticleCount = 0;
        int culledOutsideArena = 0;
        int culledInvisible = 0;
        int culledBadUv = 0;
        int missingSpriteData = 0;
        int spritePackingFailures = 0;
        int particleExportExceptions = 0;
        // Packed light values are limited to 16x16 combinations per material class. Cache the
        // same vanilla-compatible RGB lightmap used by terrain, avoiding repeated world probes
        // for hundreds of particles that share the same light levels in this frame.
        int[] particleLightCache = new int[512];
        Arrays.fill(particleLightCache, Integer.MIN_VALUE);
        // Reuse per-frame scratch instead of allocating six vectors/arrays per live particle.
        Quaternionf rotation = new Quaternionf();
        Vector3f[] corners = {
            new Vector3f(-1.0f, -1.0f, 0.0f), new Vector3f(-1.0f, 1.0f, 0.0f),
            new Vector3f(1.0f, 1.0f, 0.0f), new Vector3f(1.0f, -1.0f, 0.0f)
        };
        float[] uCorners = new float[4];
        float[] vCorners = new float[4];
        int[] triangleOrder = { 0, 1, 2, 0, 2, 3 };
        Map<String, SpriteData> packedSpritesThisFrame = new HashMap<>();
        Set<String> animatedSpritesUpdatedThisFrame = new HashSet<>();
        ParticleEngineAccessor engine;
        try {
            engine = (ParticleEngineAccessor) (Object) client.particleEngine;
        } catch (Throwable mixinUnavailable) {
            if (LOGGED_SECTIONS.add("particle-engine-accessor"))
                RlMcBridgeClient.LOGGER.error("RLMC Visual shared memory v7: particle-engine accessor unavailable; particles are disabled until the correct Fabric JAR is loaded.", mixinUnavailable);
            clearParticleFramesIfNeeded();
            return;
        }

        // Gather candidates before filling the bounded packet. Vanilla TNT's large explosion
        // quad is a HugeExplosionParticle billboard, while HugeExplosionSeedParticle / its
        // ExplosionEmitterParticle alias is itself NoRenderParticle and only spawns that quad.
        // Stopping at the first 256 quads in ParticleGroup map order let small smoke billboards
        // consume the entire frame before the visible blast quad was visited.
        List<SingleQuadParticle> particleCandidates = new ArrayList<>();
        int largeExplosionCandidates = 0;
        int largeExplosionEmitted = 0;
        int omittedByFrameCap = 0;
        for (ParticleGroup<?> group : engine.rlmc$getParticleGroups().values()) {
            if (group == null) continue;
            particleGroupsSeen++;
            for (Particle base : group.getAll()) {
                if (base == null) continue;
                activeParticleCount++;
                if (!(base instanceof SingleQuadParticle candidate)) {
                    nonQuadParticleCount++;
                    if (LOGGED_SECTIONS.add("particle-non-quad:" + base.getClass().getName())) {
                        RlMcBridgeClient.LOGGER.debug(
                                "RLMC Visual particles: ignoring non-billboard particle implementation {}",
                                base.getClass().getName());
                    }
                    continue;
                }
                quadParticleCount++;
                particleCandidates.add(candidate);
                if (candidate instanceof HugeExplosionParticle) largeExplosionCandidates++;
            }
        }
        // Keep the limit bounded, but when it would be reached guarantee that large TNT blast
        // billboards are selected before smoke/sparks, then use actual quad size as the fallback
        // priority for every other particle type. Normal frames do not pay the sorting cost.
        if ((long) particleCandidates.size() * 6L > MAX_PARTICLE_FRAME_VERTICES) {
            particleCandidates.sort((left, right) -> {
                boolean leftExplosion = left instanceof HugeExplosionParticle;
                boolean rightExplosion = right instanceof HugeExplosionParticle;
                if (leftExplosion != rightExplosion) return leftExplosion ? -1 : 1;
                float leftSize = left.getQuadSize(tickProgress);
                float rightSize = right.getQuadSize(tickProgress);
                if (!Float.isFinite(leftSize)) leftSize = 0.0f;
                if (!Float.isFinite(rightSize)) rightSize = 0.0f;
                return Float.compare(rightSize, leftSize);
            });
        }
        for (int candidateIndex = 0; candidateIndex < particleCandidates.size(); candidateIndex++) {
            SingleQuadParticle particle = particleCandidates.get(candidateIndex);
            Particle base = particle;
            if (totalVertices + 6 > MAX_PARTICLE_FRAME_VERTICES) {
                omittedByFrameCap = particleCandidates.size() - candidateIndex;
                break;
            }
            try {
                SingleQuadParticleAccessor quadAccessor = (SingleQuadParticleAccessor) particle;
                ParticleAccessor particleAccessor = (ParticleAccessor) particle;
                TextureAtlasSprite sprite = quadAccessor.rlmc$getSprite();
                if (sprite == null) { missingSpriteData++; continue; }
                SingleQuadParticle.Layer layer = quadAccessor.rlmc$getLayer();
                if (layer == null) { missingSpriteData++; continue; }
                Identifier atlasLocation = layer.textureAtlasLocation();
                if (atlasLocation == null) { missingSpriteData++; continue; }

                // Repack the resolved sprite into our shared atlas regardless of the source
                // atlas. Restricting this to vanilla PARTICLES/BLOCKS/ITEMS silently dropped
                // valid custom/mod particle atlases even though SpriteContents exposes pixels.
                // Particle textures always rely on sampled alpha, including nominally opaque
                // render layers. Route all particle sprites through the existing shared atlas
                // and blend pipeline so smoke's transparent silhouette is preserved.
                final int materialMode = 2;
                final String resourceId = ATLAS_RESOURCE_ID;
                final ParticleStreamKey streamKey = new ParticleStreamKey(resourceId, materialMode);
                Identifier spriteId = sprite.contents().name();
                String spriteCacheKey = atlasSpriteKey(sprite);
                SpriteData packed = packedSpritesThisFrame.get(spriteCacheKey);
                if (packed == null) {
                    try {
                        packed = getOrPackAtlasSprite(client, sprite);
                    } catch (Throwable packingError) {
                        spritePackingFailures++;
                        if (LOGGED_SECTIONS.add("particle-sprite-pack:" + sprite.atlasLocation() + ":" + spriteId)) {
                            RlMcBridgeClient.LOGGER.warn(
                                    "RLMC Visual particles: could not pack sprite {} from atlas {} ({})",
                                    spriteId, sprite.atlasLocation(), packingError.toString());
                        }
                        continue;
                    }
                    if (packed == null) { spritePackingFailures++; continue; }
                    packedSpritesThisFrame.put(spriteCacheKey, packed);
                }
                if (sprite.contents().isAnimated() && animatedSpritesUpdatedThisFrame.add(spriteCacheKey)) {
                    updateAnimatedParticleSprite(client, sprite, packed, gameTime, tickProgress);
                }
                final float u0 = quadAccessor.rlmc$getU0();
                final float u1 = quadAccessor.rlmc$getU1();
                final float v0 = quadAccessor.rlmc$getV0();
                final float v1 = quadAccessor.rlmc$getV1();
                if (u1 == u0 || v1 == v0) { culledBadUv++; continue; }

                double px = Mth.lerp(tickProgress, particleAccessor.rlmc$getOldX(), particleAccessor.rlmc$getX());
                double py = Mth.lerp(tickProgress, particleAccessor.rlmc$getOldY(), particleAccessor.rlmc$getY());
                double pz = Mth.lerp(tickProgress, particleAccessor.rlmc$getOldZ(), particleAccessor.rlmc$getZ());
                if (!Double.isFinite(px) || !Double.isFinite(py) || !Double.isFinite(pz) ||
                        px < minX || px > maxX || pz < minZ || pz > maxZ || py < minY || py > maxY) {
                    culledOutsideArena++;
                    continue;
                }
                // Do not distance-cull against Minecraft's camera here. RLMC may render with
                // Rocket League's independently moving camera, so that point can temporarily
                // differ from the Minecraft POV and make every otherwise-valid particle vanish.
                // The arena bounds above and the fixed 256-quad frame cap keep the export bounded.
                // Use the exact quad size returned by vanilla; the old atlas implementation
                // sampled full sprites and therefore made terrain-particle patches look scaled wrong.
                float size = particle.getQuadSize(tickProgress);
                float alpha = clamp01(quadAccessor.rlmc$getAlpha());
                if (!Float.isFinite(size) || size <= 0.0001f || alpha <= 0.001f) {
                    culledInvisible++;
                    continue;
                }

                rotation.identity();
                particle.getFacingCameraMode().setRotation(rotation, camera, tickProgress);
                float roll = Mth.lerp(tickProgress, quadAccessor.rlmc$getOldRoll(), quadAccessor.rlmc$getRoll());
                if (Float.isFinite(roll) && roll != 0.0f) rotation.rotateZ(roll);

                corners[0].set(-1.0f, -1.0f, 0.0f);
                corners[1].set(-1.0f,  1.0f, 0.0f);
                corners[2].set( 1.0f,  1.0f, 0.0f);
                corners[3].set( 1.0f, -1.0f, 0.0f);
                for (Vector3f corner : corners) rotation.transform(corner).mul(size);
                int color = packParticleColor(quadAccessor.rlmc$getRed(), quadAccessor.rlmc$getGreen(),
                        quadAccessor.rlmc$getBlue(), alpha);
                int light = particleAccessor.rlmc$getLightColor(tickProgress);
                int skyLevel = (light >>> 20) & 0xF;
                int blockLevel = (light >>> 4) & 0xF;
                int lightCacheIndex = (materialMode == 2 ? 256 : 0) | (skyLevel << 4) | blockLevel;
                int lightmapRgb = particleLightCache[lightCacheIndex];
                if (lightmapRgb == Integer.MIN_VALUE) {
                    lightmapRgb = packMinecraftLightmapRgb(client, skyLevel, blockLevel, materialMode);
                    particleLightCache[lightCacheIndex] = lightmapRgb;
                }
                // Flag bit 0 marks vanilla particle color as a direct numeric multiplier,
                // not an SRGB-encoded block tint. The high three bytes carry the same
                // Minecraft-compatible RGB lightmap contract used by baked terrain vertices.
                int vertexFlags = 1 | (lightmapRgb & 0xFFFFFF00);
                // Minecraft's source axes (X,Y,Z) map to Rocket League (X,Z,Y). Coordinates
                // are absolute world coordinates in RL units relative to the shared barrier
                // datum; C++ applies the same (-0.5,-0.5, -groundY) origin as terrain meshes.
                uCorners[0] = u0; uCorners[1] = u0; uCorners[2] = u1; uCorners[3] = u1;
                vCorners[0] = v1; vCorners[1] = v0; vCorners[2] = v0; vCorners[3] = v1;
                // The per-particle UV methods can return a sub-rectangle (TerrainParticle
                // samples a random block texture patch). Normalize against the source sprite
                // and preserve that crop when mapping every atlas type into our shared atlas.
                float srcDu = sprite.getU1() - sprite.getU0();
                float srcDv = sprite.getV1() - sprite.getV0();
                if (srcDu == 0.0f || srcDv == 0.0f) { culledBadUv++; continue; }
                for (int i = 0; i < 4; i++) {
                    float localU = clamp01((uCorners[i] - sprite.getU0()) / srcDu);
                    float localV = clamp01((vCorners[i] - sprite.getV0()) / srcDv);
                    uCorners[i] = (packed.x + 0.5f + localU * Math.max(0, packed.width - 1)) / (float) ATLAS_SIZE;
                    vCorners[i] = (packed.y + 0.5f + localV * Math.max(0, packed.height - 1)) / (float) ATLAS_SIZE;
                }
                List<VertexData> vertices = byResource.computeIfAbsent(streamKey, ignored -> new ArrayList<>());
                for (int cornerIndex : triangleOrder) {
                    Vector3f corner = corners[cornerIndex];
                    vertices.add(new VertexData(
                            (float) ((px + corner.x) * RL_UNITS_PER_BLOCK),
                            (float) ((pz + corner.z) * RL_UNITS_PER_BLOCK),
                            (float) ((py + corner.y) * RL_UNITS_PER_BLOCK),
                            uCorners[cornerIndex], vCorners[cornerIndex], color, light, vertexFlags));
                }
                totalVertices += 6;
                if (particle instanceof HugeExplosionParticle) largeExplosionEmitted++;
            } catch (Throwable particleError) {
                particleExportExceptions++;
                if (LOGGED_SECTIONS.add("particle-export:" + base.getClass().getName())) {
                    RlMcBridgeClient.LOGGER.warn("RLMC Visual shared memory v7: skipped unsupported particle implementation {} ({})",
                            base.getClass().getName(), particleError.toString());
                }
            }
        }

        synchronized (STATE_LOCK) {
            Set<ParticleStreamKey> nowActive = new HashSet<>();
            for (Map.Entry<ParticleStreamKey, List<VertexData>> entry : byResource.entrySet()) {
                List<VertexData> vertices = entry.getValue();
                if (vertices.isEmpty()) continue;
                ParticleStreamKey streamKey = entry.getKey();
                byte[] packet = buildParticleFramePacket(streamKey.atlasResourceId, streamKey.materialMode, vertices);
                if (packet != null) {
                    CURRENT_PARTICLE_PACKETS.put(streamKey, packet);
                    queueLatestParticlePacketLocked(streamKey, packet);
                    nowActive.add(streamKey);
                }
            }
            // Clear the single blended particle stream once when it becomes empty.
            for (ParticleStreamKey oldStream : new ArrayList<>(CURRENT_PARTICLE_PACKETS.keySet())) {
                if (nowActive.contains(oldStream)) continue;
                byte[] oldPacket = CURRENT_PARTICLE_PACKETS.get(oldStream);
                if (oldPacket == null || isEmptyParticlePacket(oldPacket)) continue;
                byte[] clear = buildParticleFramePacket(oldStream.atlasResourceId, oldStream.materialMode, List.of());
                CURRENT_PARTICLE_PACKETS.put(oldStream, clear);
                queueLatestParticlePacketLocked(oldStream, clear);
            }
        }

        if (shouldLogParticleDiagnostic()) {
            int nonEmptyStreams = 0;
            int currentParticleVertices = 0;
            int pendingParticlePackets;
            int pendingSectionPackets;
            int pendingAtlasResourcePackets;
            int pendingAnimatedAtlasPackets;
            int packedSpriteCount;
            synchronized (STATE_LOCK) {
                for (byte[] packet : CURRENT_PARTICLE_PACKETS.values()) {
                    if (packet == null || isEmptyParticlePacket(packet)) continue;
                    nonEmptyStreams++;
                    currentParticleVertices += readIntLE(packet, 52);
                }
                pendingParticlePackets = PENDING_PARTICLE_PACKETS.size();
                pendingSectionPackets = PENDING_SECTION_PACKETS.size();
                pendingAtlasResourcePackets = PENDING_ATLAS_RESOURCE_PACKETS.size();
                pendingAnimatedAtlasPackets = PENDING_ATLAS_PATCH_PACKETS.size();
                packedSpriteCount = ATLAS_SPRITES.size();
            }
            RlMcBridgeClient.LOGGER.info(
                    "RLMC Visual particle capture: groups={} active={} quad={} nonQuad={} emittedVertices={} currentStreams={} currentVertices={} culledArena={} culledAlphaOrSize={} badUv={} missingSpriteData={} spritePackingFailures={} exportErrors={} largeExplosionFound={} largeExplosionEmitted={} omittedByFrameCap={} pendingPackets={} pendingSections={} pendingAtlasResources={} pendingAnimatedAtlas={} packedSprites={}",
                    particleGroupsSeen, activeParticleCount, quadParticleCount, nonQuadParticleCount,
                    totalVertices, nonEmptyStreams, currentParticleVertices, culledOutsideArena,
                    culledInvisible, culledBadUv, missingSpriteData, spritePackingFailures,
                    particleExportExceptions, largeExplosionCandidates, largeExplosionEmitted,
                    omittedByFrameCap, pendingParticlePackets, pendingSectionPackets, pendingAtlasResourcePackets,
                    pendingAnimatedAtlasPackets, packedSpriteCount);
        }
    }

    private static boolean shouldLogParticleDiagnostic() {
        long now = System.currentTimeMillis();
        if (now - lastParticleDiagnosticMs < 5000L) return false;
        lastParticleDiagnosticMs = now;
        return true;
    }

    private static void logParticleCaptureSkipped(String reason) {
        if (shouldLogParticleDiagnostic()) {
            RlMcBridgeClient.LOGGER.info("RLMC Visual particle capture: skipped={} (no particle frame produced)", reason);
        }
    }

    private static void clearParticleFramesIfNeeded() {
        synchronized (STATE_LOCK) {
            for (ParticleStreamKey stream : new ArrayList<>(CURRENT_PARTICLE_PACKETS.keySet())) {
                byte[] current = CURRENT_PARTICLE_PACKETS.get(stream);
                if (current == null || isEmptyParticlePacket(current)) continue;
                byte[] clear = buildParticleFramePacket(stream.atlasResourceId, stream.materialMode, List.of());
                CURRENT_PARTICLE_PACKETS.put(stream, clear);
                queueLatestParticlePacketLocked(stream, clear);
            }
        }
    }

    private static boolean isEmptyParticlePacket(byte[] packet) {
        return packet != null && packet.length >= HEADER_BYTES && readIntLE(packet, 52) == 0;
    }

    private static void queueLatestParticlePacketLocked(ParticleStreamKey stream, byte[] packet) {
        PENDING_PARTICLE_PACKETS.remove(stream);
        PENDING_PARTICLE_PACKETS.put(stream, packet);
    }

    private static byte[] buildParticleFramePacket(String atlasResourceId, int materialMode, List<VertexData> vertices) {
        if (vertices.size() > MAX_PARTICLE_FRAME_VERTICES || vertices.size() % 6 != 0 || materialMode < 0 || materialMode > 2) return null;
        byte[] name = atlasResourceId.getBytes(StandardCharsets.UTF_8);
        ByteBuffer payload = ByteBuffer.allocate(vertices.size() * 32 + name.length).order(ByteOrder.LITTLE_ENDIAN);
        for (VertexData vertex : vertices) {
            payload.putFloat(vertex.x).putFloat(vertex.y).putFloat(vertex.z).putFloat(vertex.u).putFloat(vertex.v)
                    .putInt(vertex.color).putInt(vertex.light).putInt(vertex.flags);
        }
        payload.put(name);
        return buildPacket(PARTICLE_FRAME, 0, 0, 0, ARENA_GROUND_Y, vertices.size(), name.length,
                0, 0, 0, 0, 0, 0, materialMode, payload.array(), worldGeneration);
    }

    private static int packParticleColor(float red, float green, float blue, float alpha) {
        int r = Math.round(clamp01(red) * 255.0f);
        int g = Math.round(clamp01(green) * 255.0f);
        int b = Math.round(clamp01(blue) * 255.0f);
        int a = Math.round(clamp01(alpha) * 255.0f);
        return r | (g << 8) | (b << 16) | (a << 24);
    }

    private static float clamp01(float value) {
        if (!Float.isFinite(value)) return 0.0f;
        return Math.max(0.0f, Math.min(1.0f, value));
    }

    private static void scanArenaSections(Minecraft client) {
        int groundY = ARENA_GROUND_Y;
        long lightSignature = currentLightSignature(client);
        boolean globalLightingChanged = lastLightSignature != Long.MIN_VALUE && lightSignature != lastLightSignature;
        lastLightSignature = lightSignature;
        int minSectionY = Math.floorDiv(groundY - SECTION_BELOW_GROUND, 16);
        int maxSectionY = Math.floorDiv(groundY + SECTION_ABOVE_GROUND, 16);
        int minWorldSectionY = client.level.getMinSectionY();
        Set<SectionKey> seen = new HashSet<>();
        int scanned = 0;

        ensureAtlasRegistered();
        for (int chunkX = ARENA_MIN_CHUNK_X; chunkX <= ARENA_MAX_CHUNK_X; chunkX++) {
            for (int chunkZ = ARENA_MIN_CHUNK_Z; chunkZ <= ARENA_MAX_CHUNK_Z; chunkZ++) {
                // load=false is important: visualization must never load or generate distant chunks.
                LevelChunk chunk = client.level.getChunkSource().getChunk(chunkX, chunkZ, ChunkStatus.FULL, false);
                if (chunk == null) continue;
                LevelChunkSection[] sections = chunk.getSections();
                for (int sectionY = minSectionY; sectionY <= maxSectionY; sectionY++) {
                    int sectionIndex = sectionY - minWorldSectionY;
                    if (sectionIndex < 0 || sectionIndex >= sections.length) continue;
                    LevelChunkSection section = sections[sectionIndex];
                    SectionKey key = new SectionKey(chunkX, sectionY, chunkZ);
                    seen.add(key);
                    if (++scanned > MAX_SCANNED_SECTIONS) {
                        RlMcBridgeClient.LOGGER.warn("RLMC Visual shared memory v7: arena scan section cap {} reached; remaining sections deferred", MAX_SCANNED_SECTIONS);
                        break;
                    }
                    long signature = sectionSignature(client, section, key, lightSignature);
                    Long oldSignature = SECTION_HASHES.get(key);
                    Long failedSignature = SECTION_FAILED_HASHES.get(key);
                    if ((oldSignature == null || oldSignature.longValue() != signature || globalLightingChanged)
                            && (failedSignature == null || failedSignature.longValue() != signature)) {
                        // The signature includes a one-block neighbor shell on all six section
                        // faces. Adjacent sections therefore become dirty from their own hash,
                        // without deleting each other's hashes and causing an endless rebuild loop.
                        rebuildSection(client, section, key, groundY);
                        SECTION_HASHES.put(key, signature);
                        SECTION_FAILED_HASHES.remove(key);
                    }
                }
                if (scanned > MAX_SCANNED_SECTIONS) break;
            }
            if (scanned > MAX_SCANNED_SECTIONS) break;
        }

        // Remove only section meshes that have become unloaded/out-of-scope; do not send a world dump.
        List<SectionKey> disappeared = new ArrayList<>();
        for (SectionKey key : SECTION_HASHES.keySet()) if (!seen.contains(key)) disappeared.add(key);
        for (SectionKey key : disappeared) {
            SECTION_HASHES.remove(key);
            SECTION_FAILED_HASHES.remove(key);
            removeSection(key);
        }
    }

    private static final Map<SectionKey, Long> SECTION_FAILED_HASHES = new HashMap<>();

    /** Called by the client-only LevelChunk mixin after an authoritative/local block-state change. */
    public static void onClientChunkBlockStateChanged(BlockPos pos, BlockState previous, BlockState next) {
        Minecraft minecraft = Minecraft.getInstance();
        if (!started || pos == null || minecraft.level == null ||
                !minecraft.level.dimension().equals(Level.OVERWORLD) ||
                (previous != null && previous.equals(next))) return;
        int chunkX = Math.floorDiv(pos.getX(), 16);
        int chunkZ = Math.floorDiv(pos.getZ(), 16);
        if (chunkX < ARENA_MIN_CHUNK_X || chunkX > ARENA_MAX_CHUNK_X ||
                chunkZ < ARENA_MIN_CHUNK_Z || chunkZ > ARENA_MAX_CHUNK_Z) return;

        int sectionY = Math.floorDiv(pos.getY(), 16);
        SectionKey center = new SectionKey(chunkX, sectionY, chunkZ);
        Set<SectionKey> neighborhood = new HashSet<>();
        // One section of radius covers torch/blocklight propagation through neighbouring chunks.
        // Dirty the shell immediately and repeat after the asynchronous LightEngine has propagated.
        for (int dy = -1; dy <= 1; dy++) for (int dz = -1; dz <= 1; dz++) for (int dx = -1; dx <= 1; dx++) {
            SectionKey key = new SectionKey(chunkX + dx, sectionY + dy, chunkZ + dz);
            if (key.chunkX >= ARENA_MIN_CHUNK_X && key.chunkX <= ARENA_MAX_CHUNK_X &&
                    key.chunkZ >= ARENA_MIN_CHUNK_Z && key.chunkZ <= ARENA_MAX_CHUNK_Z) {
                neighborhood.add(key);
                if (dx == 0 && dy == 0 && dz == 0) enqueueDirtySection(key);
                else enqueueDirtySection(key);
            }
        }
        // The lighting engine may publish block/sky-light values asynchronously after the
        // block-state mutation. Probe the same cross-section neighborhood at short intervals
        // until propagation settles; these are event-triggered checks, not a 1-second wait.
        for (int delay : new int[] { 1, 2, 4, 8, 12, 20 }) {
            scheduleLightRecheck(clientTick + delay, neighborhood);
        }
    }

    private static void scheduleLightRecheck(int dueTick, Set<SectionKey> sections) {
        synchronized (DELAYED_LIGHT_DIRTY) {
            DELAYED_LIGHT_DIRTY.computeIfAbsent(dueTick, ignored -> new HashSet<>()).addAll(sections);
        }
    }

    private static void processDueLightDirties() {
        synchronized (DELAYED_LIGHT_DIRTY) {
            while (!DELAYED_LIGHT_DIRTY.isEmpty()) {
                Map.Entry<Integer, Set<SectionKey>> first = DELAYED_LIGHT_DIRTY.firstEntry();
                if (first.getKey() > clientTick) break;
                for (SectionKey key : first.getValue()) enqueueDirtySection(key);
                DELAYED_LIGHT_DIRTY.pollFirstEntry();
            }
        }
    }

    private static void enqueueDirtySection(SectionKey key) {
        if (DIRTY_SECTION_SET.add(key)) DIRTY_SECTION_QUEUE.add(key);
    }

    private static void processDirtySections(Minecraft client) {
        if (DIRTY_SECTION_QUEUE.isEmpty()) return;
        int processed = 0;
        int groundY = ARENA_GROUND_Y;
        int minSectionY = Math.floorDiv(groundY - SECTION_BELOW_GROUND, 16);
        int maxSectionY = Math.floorDiv(groundY + SECTION_ABOVE_GROUND, 16);
        int minWorldSectionY = client.level.getMinSectionY();
        long lightSignature = currentLightSignature(client);
        while (processed < MAX_DIRTY_SECTIONS_PER_TICK) {
            SectionKey key = DIRTY_SECTION_QUEUE.poll();
            if (key == null) break;
            DIRTY_SECTION_SET.remove(key);
            processed++;

            if (key.chunkX < ARENA_MIN_CHUNK_X || key.chunkX > ARENA_MAX_CHUNK_X ||
                    key.chunkZ < ARENA_MIN_CHUNK_Z || key.chunkZ > ARENA_MAX_CHUNK_Z ||
                    key.sectionY < minSectionY || key.sectionY > maxSectionY) {
                removeTrackedSection(key);
                continue;
            }
            LevelChunk chunk = client.level.getChunkSource().getChunk(key.chunkX, key.chunkZ, ChunkStatus.FULL, false);
            if (chunk == null) {
                removeTrackedSection(key);
                continue;
            }
            LevelChunkSection[] sections = chunk.getSections();
            int index = key.sectionY - minWorldSectionY;
            if (index < 0 || index >= sections.length) {
                removeTrackedSection(key);
                continue;
            }
            LevelChunkSection section = sections[index];
            long signature = sectionSignature(client, section, key, lightSignature);
            Long previousSignature = SECTION_HASHES.get(key);
            if (previousSignature == null || previousSignature.longValue() != signature) {
                rebuildSection(client, section, key, groundY);
                SECTION_HASHES.put(key, signature);
                SECTION_FAILED_HASHES.remove(key);
            }
        }
    }

    private static void removeTrackedSection(SectionKey key) {
        boolean hadHash = SECTION_HASHES.remove(key) != null;
        SECTION_FAILED_HASHES.remove(key);
        if (hadHash || SECTION_MODES.containsKey(key)) removeSection(key);
    }

    private static long sectionSignature(Minecraft client, LevelChunkSection section, SectionKey key, long lightSignature) {
        if (section.hasOnlyAir()) return mix64(0x51A7E5L, lightSignature);
        long hash = 0xcbf29ce484222325L;
        int baseX = key.chunkX * 16;
        int baseY = key.sectionY * 16;
        int baseZ = key.chunkZ * 16;
        BlockPos.MutableBlockPos mutable = new BlockPos.MutableBlockPos();
        for (int y = 0; y < 16; y++) for (int z = 0; z < 16; z++) for (int x = 0; x < 16; x++) {
            BlockState state = section.getBlockState(x, y, z);
            int stateId = Block.getId(state);
            hash = (hash ^ stateId) * 0x100000001b3L;
            // Light can change in air adjacent to a torch even when no block-state changes occur.
            // Hash sky/block light for every voxel in a non-empty section, not only solid model cells.
            mutable.set(baseX + x, baseY + y, baseZ + z);
            int block = client.level.getBrightness(LightLayer.BLOCK, mutable);
            int sky = client.level.getBrightness(LightLayer.SKY, mutable);
            hash = (hash ^ (block | (sky << 4))) * 0x100000001b3L;
        }
        // Face visibility depends on the immediately adjacent block across section borders.
        // Hash both block states AND sky/block light on the full six-face shell. A boundary face
        // samples its neighbour's light value; hashing only neighbour state misses a torch update
        // in the adjacent chunk when the block states are unchanged.
        for (int i = 0; i < 16; i++) for (int j = 0; j < 16; j++) {
            mutable.set(baseX - 1, baseY + i, baseZ + j);
            hash = hashNeighborStateAndLight(client, mutable, hash);
            mutable.set(baseX + 16, baseY + i, baseZ + j);
            hash = hashNeighborStateAndLight(client, mutable, hash);
            mutable.set(baseX + i, baseY - 1, baseZ + j);
            hash = hashNeighborStateAndLight(client, mutable, hash);
            mutable.set(baseX + i, baseY + 16, baseZ + j);
            hash = hashNeighborStateAndLight(client, mutable, hash);
            mutable.set(baseX + i, baseY + j, baseZ - 1);
            hash = hashNeighborStateAndLight(client, mutable, hash);
            mutable.set(baseX + i, baseY + j, baseZ + 16);
            hash = hashNeighborStateAndLight(client, mutable, hash);
        }
        // LiquidBlockRenderer.calculateAverageHeight samples diagonal neighbours when it
        // computes water/lava corner heights. Hash the 1-voxel edge/corner shell as well as
        // the six faces above; otherwise changing a diagonal fluid column across a chunk
        // corner can leave this section's top surface stale until an unrelated rebuild.
        for (int y = -1; y <= 16; y++) for (int z = -1; z <= 16; z++) for (int x = -1; x <= 16; x++) {
            int outsideAxes = (x < 0 || x > 15 ? 1 : 0) +
                              (y < 0 || y > 15 ? 1 : 0) +
                              (z < 0 || z > 15 ? 1 : 0);
            if (outsideAxes < 2) continue; // Six face planes were hashed above.
            mutable.set(baseX + x, baseY + y, baseZ + z);
            hash = hashNeighborStateAndLight(client, mutable, hash);
        }
        return mix64(hash, lightSignature);
    }

    private static long hashNeighborStateAndLight(Minecraft client, BlockPos pos, long hash) {
        int stateId = Block.getId(client.level.getBlockState(pos));
        int block = client.level.getBrightness(LightLayer.BLOCK, pos);
        int sky = client.level.getBrightness(LightLayer.SKY, pos);
        long sample = (stateId & 0xFFFF_FFFFL) | ((long) (block & 0xF) << 32) | ((long) (sky & 0xF) << 36);
        return (hash ^ sample) * 0x100000001b3L;
    }

    private static long currentLightSignature(Minecraft client) {
        var camera = client.gameRenderer.getMainCamera();
        long value = Float.floatToIntBits(client.level.dimensionType().ambientLight());
        value = mix64(value, camera.attributeProbe().getValue(EnvironmentAttributes.SKY_LIGHT_COLOR, 1.0f));
        value = mix64(value, Float.floatToIntBits(camera.attributeProbe().getValue(EnvironmentAttributes.SKY_LIGHT_FACTOR, 1.0f)));
        value = mix64(value, Float.floatToIntBits(((Number) client.options.gamma().get()).floatValue()));
        value = mix64(value, Float.floatToIntBits(client.gameRenderer.getDarkenWorldAmount(1.0f)));
        return value;
    }

    private static long mix64(long a, long b) {
        long x = a ^ (b + 0x9e3779b97f4a7c15L + (a << 6) + (a >>> 2));
        x ^= x >>> 30; x *= 0xbf58476d1ce4e5b9L;
        x ^= x >>> 27; x *= 0x94d049bb133111ebL;
        return x ^ (x >>> 31);
    }

    private static void rebuildSection(Minecraft client, LevelChunkSection section, SectionKey key, int groundY) {
        if (Boolean.TRUE.equals(section.hasOnlyAir())) {
            removeSection(key);
            return;
        }
        Map<Integer, List<QuadRecord>> quadsByMode = new LinkedHashMap<>();
        List<FluidQuadRecord> fluidQuads = new ArrayList<>();
        FluidSprites fluidSprites = null;
        int baseX = key.chunkX * 16;
        int baseY = key.sectionY * 16;
        int baseZ = key.chunkZ * 16;
        BlockPos.MutableBlockPos mutable = new BlockPos.MutableBlockPos();
        for (int y = 0; y < 16; y++) for (int z = 0; z < 16; z++) for (int x = 0; x < 16; x++) {
            BlockState state = section.getBlockState(x, y, z);
            FluidState fluidState = state.getFluidState();
            boolean hasWaterOrLava = !fluidState.isEmpty() &&
                    (fluidState.is(FluidTags.WATER) || fluidState.is(FluidTags.LAVA));
            if (state.isAir() && !hasWaterOrLava) continue;
            int worldX = baseX + x, worldY = baseY + y, worldZ = baseZ + z;
            BlockPos pos = new BlockPos(worldX, worldY, worldZ);

            // Preserve the normal baked block mesh for waterlogged blocks and any modeled fluid
            // container. Pure water/lava states usually have INVISIBLE render shape but still
            // contribute their own vanilla tessellated fluid geometry below.
            if (!state.isAir() && state.getRenderShape() == RenderShape.MODEL) {
                int mode = materialMode(state);
                List<QuadRecord> quads = quadsByMode.computeIfAbsent(mode, ignored -> new ArrayList<>());
                BlockStateModel model = client.getBlockRenderer().getBlockModel(state);
                List<BlockModelPart> parts = model.collectParts(RandomSource.create(state.getSeed(pos)));
                boolean collisionEligible = isCollisionMeshBlock(client, state, pos);
                int blockStateId = Block.getId(state);
                try {
                    for (BlockModelPart part : parts) {
                        List<BakedQuad> unculled = part.getQuads(null);
                        collectSectionQuads(unculled, state, client, pos, collisionEligible, blockStateId, quads);
                        for (Direction direction : Direction.values()) {
                            BlockPos neighborPos = pos.relative(direction);
                            BlockState neighbor = client.level.getBlockState(neighborPos);
                            List<BakedQuad> faceQuads = part.getQuads(direction);
                            if (Block.shouldRenderFace(state, neighbor, direction))
                                collectSectionQuads(faceQuads, state, client, pos, collisionEligible, blockStateId, quads);
                        }
                    }
                } catch (Throwable modelError) {
                    String logKey = "model-error:" + Block.getId(state);
                    if (LOGGED_SECTIONS.add(logKey))
                        RlMcBridgeClient.LOGGER.warn("RLMV v7: unable to collect baked model for block state id={} in section; old mesh is retained until a later rebuild ({})", Block.getId(state), modelError.toString());
                }
            }

            if (hasWaterOrLava) {
                try {
                    if (fluidSprites == null) fluidSprites = loadFluidSprites(client);
                    if (fluidSprites != null) {
                        FluidVertexConsumer fluidConsumer = new FluidVertexConsumer();
                        // This is vanilla's actual liquid tessellator: it computes corner heights,
                        // flow direction, still/flow sprites, water tint, visible side faces and light.
                        client.getBlockRenderer().renderLiquid(pos, client.level, fluidConsumer, state, fluidState);
                        List<FluidCaptureVertex> captured = fluidConsumer.vertices;
                        boolean lava = fluidState.is(FluidTags.LAVA);
                        for (int i = 0; i + 3 < captured.size(); i += 4) {
                            TextureAtlasSprite sourceSprite = findFluidSprite(fluidSprites, captured, i, lava);
                            if (sourceSprite == null) continue;
                            fluidQuads.add(new FluidQuadRecord(new FluidCaptureVertex[] {
                                    captured.get(i), captured.get(i + 1), captured.get(i + 2), captured.get(i + 3)
                            }, sourceSprite, pos.getX(), pos.getY(), pos.getZ(),
                                    lava ? LAVA_FLUID_COLLISION_STATE_ID : WATER_FLUID_COLLISION_STATE_ID));
                        }
                    }
                } catch (Throwable fluidError) {
                    if (LOGGED_SECTIONS.add("fluid-error:" + key)) {
                        RlMcBridgeClient.LOGGER.warn("RLMC Visual shared memory v7: vanilla fluid tessellation failed for section {}; liquid mesh omitted until next rebuild ({})",
                                key, fluidError.toString());
                    }
                }
            }
        }

        Map<Integer, List<VertexData>> verticesByMode = new LinkedHashMap<>();
        Map<Integer, List<CollisionTriangleMeta>> collisionMetadataByMode = new LinkedHashMap<>();
        try {
            for (Map.Entry<Integer, List<QuadRecord>> entry : quadsByMode.entrySet()) {
                int mode = entry.getKey();
                List<VertexData> output = new ArrayList<>();
                List<CollisionTriangleMeta> collisionMetadata = new ArrayList<>();
                for (QuadRecord record : entry.getValue()) {
                    SpriteData sprite = getOrPackAtlasSprite(client, record.sprite);
                    if (sprite == null) continue;
                    BlockPos lightPos = record.direction != null ? record.pos.relative(record.direction) : record.pos;
                    int blockLight = client.level.getBrightness(LightLayer.BLOCK, lightPos);
                    int skyLight = client.level.getBrightness(LightLayer.SKY, lightPos);
                    int packedLight = ((skyLight & 0xF) << 20) | ((blockLight & 0xF) << 4);
                    int combinedBrightness = Math.max(0, Math.min(15, client.level.getMaxLocalRawBrightness(lightPos)));
                    int lightmapRgb = packMinecraftLightmapRgb(client, skyLight, blockLight, mode);
                    int faceShadeCode = faceShadeCode(record.direction, record.shade);
                    int vertexFlags = (combinedBrightness & 0xF) | ((faceShadeCode & 0x7) << 4) | lightmapRgb;
                    float[][] uv = new float[4][2];
                    for (int i = 0; i < 4; i++) {
                        float rawU = Float.intBitsToFloat((int) (record.packedUv[i] >>> 32));
                        float rawV = Float.intBitsToFloat((int) record.packedUv[i]);
                        float du = sprite.sprite.getU1() - sprite.sprite.getU0();
                        float dv = sprite.sprite.getV1() - sprite.sprite.getV0();
                        float localU = du != 0.0f ? (rawU - sprite.sprite.getU0()) / du : 0.0f;
                        float localV = dv != 0.0f ? (rawV - sprite.sprite.getV0()) / dv : 0.0f;
                        localU = clamp01(localU); localV = clamp01(localV);
                        uv[i][0] = (sprite.x + 0.5f + localU * Math.max(0, sprite.width - 1)) / (float) ATLAS_SIZE;
                        uv[i][1] = (sprite.y + 0.5f + localV * Math.max(0, sprite.height - 1)) / (float) ATLAS_SIZE;
                    }
                    int[] order = {0, 1, 2, 0, 2, 3};
                    int firstTriangleIndex = output.size() / 3;
                    for (int corner : order) {
                        var p = record.quad.position(corner);
                        float mcX = p.x();
                        float mcY = p.y();
                        float mcZ = p.z();
                        output.add(new VertexData(
                                (record.pos.getX() - baseX + mcX) * RL_UNITS_PER_BLOCK,
                                (record.pos.getZ() - baseZ + mcZ) * RL_UNITS_PER_BLOCK,
                                (record.pos.getY() - baseY + mcY) * RL_UNITS_PER_BLOCK,
                                uv[corner][0], uv[corner][1], record.tintRgba, packedLight, vertexFlags));
                    }
                    // Collision metadata is attached to the exact same emitted triangle list as
                    // RLMV visual geometry. It does not regenerate or re-triangulate the baked quad.
                    if (record.collisionEligible) {
                        BlockState collisionState = record.blockStateId >= 0
                                ? client.level.getBlockState(record.pos) : null;
                        float destroySpeed = collisionState != null
                                ? safeDestroySpeed(collisionState, client.level, record.pos) : -1.0f;
                        int materialFlags = 0;
                        if (collisionState != null && collisionState.is(Blocks.SLIME_BLOCK)) materialFlags |= 1;
                        if (collisionState != null && (collisionState.is(Blocks.FIRE) || collisionState.is(Blocks.SOUL_FIRE)))
                            materialFlags |= 2; // ReShade converts the rendered fire quads to a full-cell hazard volume.
                        collisionMetadata.add(new CollisionTriangleMeta(firstTriangleIndex,
                                record.pos.getX(), record.pos.getY(), record.pos.getZ(), record.blockStateId, destroySpeed, materialFlags));
                        collisionMetadata.add(new CollisionTriangleMeta(firstTriangleIndex + 1,
                                record.pos.getX(), record.pos.getY(), record.pos.getZ(), record.blockStateId, destroySpeed, materialFlags));
                    }
                    if (output.size() > MAX_SECTION_VERTICES) {
                        throw new IOException("section layer vertex limit exceeded: " + output.size());
                    }
                }
                if (output.size() >= 3) {
                    verticesByMode.put(mode, output);
                    if (!collisionMetadata.isEmpty()) collisionMetadataByMode.put(mode, collisionMetadata);
                }
            }

            // Water and lava join the existing translucent section layer, but their geometry comes
            // from LiquidBlockRenderer rather than a unit cube or a fake full block model.
            if (!fluidQuads.isEmpty()) {
                List<VertexData> fluidOutput = verticesByMode.computeIfAbsent(4, ignored -> new ArrayList<>());
                int[] fluidTriangleOrder = {0, 1, 2, 0, 2, 3};
                for (FluidQuadRecord fluidQuad : fluidQuads) {
                    SpriteData packed = getOrPackAtlasSprite(client, fluidQuad.sprite);
                    if (packed == null) continue;
                    float du = fluidQuad.sprite.getU1() - fluidQuad.sprite.getU0();
                    float dv = fluidQuad.sprite.getV1() - fluidQuad.sprite.getV0();
                    if (du == 0.0f || dv == 0.0f) continue;
                    float[] mappedU = new float[4];
                    float[] mappedV = new float[4];
                    int[] vertexFlags = new int[4];
                    for (int i = 0; i < 4; i++) {
                        FluidCaptureVertex v = fluidQuad.vertices[i];
                        float localU = clamp01((v.u - fluidQuad.sprite.getU0()) / du);
                        float localV = clamp01((v.v - fluidQuad.sprite.getV0()) / dv);
                        mappedU[i] = (packed.x + 0.5f + localU * Math.max(0, packed.width - 1)) / (float) ATLAS_SIZE;
                        mappedV[i] = (packed.y + 0.5f + localV * Math.max(0, packed.height - 1)) / (float) ATLAS_SIZE;
                        int skyLevel = (v.packedLight >>> 20) & 0xF;
                        int blockLevel = (v.packedLight >>> 4) & 0xF;
                        vertexFlags[i] = 1 | (packMinecraftLightmapRgb(client, skyLevel, blockLevel, 2) & 0xFFFFFF00);
                    }
                    int firstFluidTriangleIndex = fluidOutput.size() / 3;
                    for (int corner : fluidTriangleOrder) {
                        FluidCaptureVertex v = fluidQuad.vertices[corner];
                        // LiquidBlockRenderer emits section-local coordinates (x&15, y&15, z&15).
                        // Keep the same X,Z,Y axis transform and the same shared section origin as
                        // baked blocks and dynamic particles, so water/lava do not drift by a block.
                        fluidOutput.add(new VertexData(v.x * RL_UNITS_PER_BLOCK, v.z * RL_UNITS_PER_BLOCK,
                                v.y * RL_UNITS_PER_BLOCK, mappedU[corner], mappedV[corner], v.rgba,
                                v.packedLight, vertexFlags[corner]));
                    }
                    // The two metadata entries point at these exact six emitted vertices. RLCX
                    // treats their owner cell as a drag volume, never as a solid triangle collider.
                    List<CollisionTriangleMeta> fluidMetadata = collisionMetadataByMode.computeIfAbsent(
                            4, ignored -> new ArrayList<>());
                    fluidMetadata.add(new CollisionTriangleMeta(firstFluidTriangleIndex,
                            fluidQuad.blockX, fluidQuad.blockY, fluidQuad.blockZ, fluidQuad.collisionStateId, -1.0f, 0));
                    fluidMetadata.add(new CollisionTriangleMeta(firstFluidTriangleIndex + 1,
                            fluidQuad.blockX, fluidQuad.blockY, fluidQuad.blockZ, fluidQuad.collisionStateId, -1.0f, 0));
                    if (fluidOutput.size() > MAX_SECTION_VERTICES) {
                        throw new IOException("section translucent/fluid vertex limit exceeded: " + fluidOutput.size());
                    }
                }
                if (fluidOutput.size() < 3) verticesByMode.remove(4);
            }
        } catch (Throwable error) {
            if (LOGGED_SECTIONS.add("error:" + key)) {
                RlMcBridgeClient.LOGGER.warn("RLMC Visual shared memory v7: could not rebuild section {}; old mesh kept if available ({})", key, error.toString());
            }
            SECTION_FAILED_HASHES.put(key, sectionSignature(client, section, key, currentLightSignature(client)));
            return;
        }

        Set<Integer> newModes = new HashSet<>(verticesByMode.keySet());
        Set<Integer> oldModes = SECTION_MODES.getOrDefault(key, Set.of());
        for (int oldMode : oldModes) if (!newModes.contains(oldMode)) removeSectionMode(key, oldMode);
        for (Map.Entry<Integer, List<VertexData>> entry : verticesByMode.entrySet()) {
            byte[] packet = buildSectionPacket(key, groundY, entry.getKey(), entry.getValue(),
                    collisionMetadataByMode.getOrDefault(entry.getKey(), List.of()));
            if (packet != null) {
                MeshKey meshKey = new MeshKey(key, entry.getKey());
                synchronized (STATE_LOCK) {
                    CURRENT_SECTION_PACKETS.put(meshKey, packet);
                    queueLatestSectionPacketLocked(meshKey, packet);
                }
            }
        }
        SECTION_MODES.put(key, newModes);
        String logKey = "mesh:" + key;
        if (LOGGED_SECTIONS.add(logKey)) {
            RlMcBridgeClient.LOGGER.info("RLMC Visual section: chunk=({}, {}) sectionY={} materialLayers={} vertices={} sharedAtlas={}",
                    key.chunkX, key.chunkZ, key.sectionY, newModes, verticesByMode.values().stream().mapToInt(List::size).sum(), ATLAS_RESOURCE_ID);
        }
    }

    private static FluidSprites loadFluidSprites(Minecraft client) {
        TextureAtlas atlas;
        try {
            atlas = client.getAtlasManager().getAtlasOrThrow(AtlasIds.BLOCKS);
        } catch (Throwable error) {
            if (LOGGED_SECTIONS.add("fluid-block-atlas-unavailable"))
                RlMcBridgeClient.LOGGER.warn("RLMC Visual: block atlas unavailable; water/lava will be retried on the next section rebuild ({})", error.toString());
            return null;
        }
        TextureAtlasSprite waterStill = getFluidSprite(atlas, "block/water_still");
        TextureAtlasSprite waterFlow = getFluidSprite(atlas, "block/water_flow");
        TextureAtlasSprite waterOverlay = getFluidSprite(atlas, "block/water_overlay");
        TextureAtlasSprite lavaStill = getFluidSprite(atlas, "block/lava_still");
        TextureAtlasSprite lavaFlow = getFluidSprite(atlas, "block/lava_flow");
        if (waterStill == null || waterFlow == null || lavaStill == null || lavaFlow == null) {
            if (LOGGED_SECTIONS.add("fluid-sprites-incomplete"))
                RlMcBridgeClient.LOGGER.warn("RLMC Visual: water/lava atlas sprites are not all registered yet; fluid meshes will be retried after a section change.");
            return null;
        }
        return new FluidSprites(waterStill, waterFlow, waterOverlay, lavaStill, lavaFlow);
    }

    private static TextureAtlasSprite getFluidSprite(TextureAtlas atlas, String path) {
        Identifier id = Identifier.fromNamespaceAndPath("minecraft", path);
        TextureAtlasSprite sprite = atlas.getSprite(id);
        return sprite != null && id.equals(sprite.contents().name()) ? sprite : null;
    }

    private static TextureAtlasSprite findFluidSprite(FluidSprites sprites, List<FluidCaptureVertex> vertices,
                                                       int firstVertex, boolean lava) {
        TextureAtlasSprite[] candidates = lava
                ? new TextureAtlasSprite[]{sprites.lavaStill, sprites.lavaFlow}
                : new TextureAtlasSprite[]{sprites.waterStill, sprites.waterFlow, sprites.waterOverlay};
        final float epsilon = 0.000003f;
        TextureAtlasSprite best = null;
        float bestOutside = Float.POSITIVE_INFINITY;
        for (TextureAtlasSprite sprite : candidates) {
            if (sprite == null) continue;
            float outside = 0.0f;
            for (int i = firstVertex; i < firstVertex + 4; i++) {
                FluidCaptureVertex vertex = vertices.get(i);
                outside += Math.max(0.0f, sprite.getU0() - vertex.u - epsilon);
                outside += Math.max(0.0f, vertex.u - sprite.getU1() - epsilon);
                outside += Math.max(0.0f, sprite.getV0() - vertex.v - epsilon);
                outside += Math.max(0.0f, vertex.v - sprite.getV1() - epsilon);
            }
            if (outside < bestOutside) {
                bestOutside = outside;
                best = sprite;
                if (outside == 0.0f) break;
            }
        }
        return bestOutside <= epsilon * 8.0f ? best : null;
    }

    private static final class FluidVertexConsumer implements VertexConsumer {
        final List<FluidCaptureVertex> vertices = new ArrayList<>();
        private FluidCaptureVertex current;

        @Override
        public VertexConsumer addVertex(float x, float y, float z) {
            current = new FluidCaptureVertex(x, y, z);
            vertices.add(current);
            return this;
        }

        @Override
        public VertexConsumer setColor(int red, int green, int blue, int alpha) {
            if (current != null) current.rgba = (red & 0xFF) | ((green & 0xFF) << 8) |
                    ((blue & 0xFF) << 16) | ((alpha & 0xFF) << 24);
            return this;
        }

        @Override
        public VertexConsumer setColor(int argb) {
            return setColor((argb >>> 16) & 0xFF, (argb >>> 8) & 0xFF, argb & 0xFF, (argb >>> 24) & 0xFF);
        }

        @Override
        public VertexConsumer setUv(float u, float v) {
            if (current != null) { current.u = u; current.v = v; }
            return this;
        }

        @Override
        public VertexConsumer setUv1(int u, int v) { return this; }

        @Override
        public VertexConsumer setUv2(int u, int v) {
            if (current != null) current.packedLight = (u & 0xFFFF) | ((v & 0xFFFF) << 16);
            return this;
        }

        @Override
        public VertexConsumer setNormal(float x, float y, float z) { return this; }

        @Override
        public VertexConsumer setLineWidth(float width) { return this; }
    }

    /**
     * Tags every rendered baked block model whose vanilla collision shape is non-empty.
     * Do not use isSolidRender() or require a full-cube shape here: glass, leaves, slabs,
     * stairs, fences, walls and waterlogged solid blocks can all have real collision while
     * failing one of those render/full-block tests. Fluid-only states have no MODEL mesh and
     * therefore still stay on the separate fluid path.
     */
    private static boolean isCollisionMeshBlock(Minecraft client, BlockState state, BlockPos pos) {
        if (client == null || client.level == null || state == null || pos == null || state.isAir() ||
                state.getRenderShape() != RenderShape.MODEL) return false;
        // Fire blocks have no vanilla collision shape. Their existing baked cross-quad render mesh
        // carries a hazard flag so RL can apply a burn visual without making fire solid.
        if (state.is(Blocks.FIRE) || state.is(Blocks.SOUL_FIRE)) return true;
        try {
            return !state.getCollisionShape(client.level, pos).isEmpty();
        } catch (Throwable shapeError) {
            return false;
        }
    }

    private static void collectSectionQuads(List<BakedQuad> source, BlockState state, Minecraft client, BlockPos pos,
                                            boolean collisionEligible, int blockStateId, List<QuadRecord> quads) {
        for (BakedQuad quad : source) {
            TextureAtlasSprite sprite = quad.sprite();
            if (sprite == null) continue;
            int tint = 0xFFFFFF;
            if (quad.isTinted()) {
                int sampled = client.getBlockColors().getColor(state, client.level, pos, quad.tintIndex());
                if (sampled >= 0) tint = sampled;
            }
            int rgba = ((tint >>> 16) & 0xFF) | (tint & 0xFF00) | ((tint & 0xFF) << 16) | 0xFF000000;
            long[] packedUv = new long[4];
            for (int i = 0; i < 4; i++) packedUv[i] = quad.packedUV(i);
            quads.add(new QuadRecord(quad, sprite, packedUv, quad.direction(), quad.shade(), rgba, pos,
                    collisionEligible, blockStateId));
        }
    }

    private static void updateLoadedAnimatedAtlasSprites(Minecraft client, long gameTime, float tickProgress) {
        final List<SpriteData> sprites;
        synchronized (STATE_LOCK) {
            sprites = new ArrayList<>(ATLAS_SPRITES.values());
        }
        for (SpriteData packed : sprites) {
            TextureAtlasSprite sprite = packed.sprite;
            if (sprite == null || !sprite.contents().isAnimated()) continue;
            try {
                updateAnimatedParticleSprite(client, sprite, packed, gameTime, tickProgress);
            } catch (Throwable error) {
                String key = "animated-atlas-error:" + packed.cacheKey;
                if (LOGGED_SECTIONS.add(key)) {
                    RlMcBridgeClient.LOGGER.warn(
                            "RLMC Visual: failed to advance animated atlas sprite {}; keeping its last uploaded frame ({})",
                            packed.id, error.toString());
                }
            }
        }
    }

    private static void updateAnimatedParticleSprite(Minecraft client, TextureAtlasSprite sprite,
                                                     SpriteData packed, long gameTime, float tickProgress) throws IOException {
        Identifier id = sprite.contents().name();
        String cacheKey = atlasSpriteKey(sprite);
        ParticleSpriteAnimation animation;
        synchronized (STATE_LOCK) {
            animation = PARTICLE_SPRITE_ANIMATIONS.get(cacheKey);
        }
        if (animation == null) {
            ParticleSpriteAnimation loaded = loadParticleSpriteAnimation(client, sprite, packed, gameTime);
            synchronized (STATE_LOCK) {
                animation = PARTICLE_SPRITE_ANIMATIONS.get(cacheKey);
                if (animation == null) {
                    PARTICLE_SPRITE_ANIMATIONS.put(cacheKey, loaded);
                    animation = loaded;
                }
            }
        }
        byte[] nextPixels = animation.framePixels(gameTime, tickProgress);
        if (nextPixels == null) return;
        synchronized (STATE_LOCK) {
            if (Arrays.equals(packed.rgba, nextPixels)) return;
            packed.rgba = nextPixels;
            copySpriteWithOnePixelGutter(packed, SHARED_ATLAS_RGBA, ATLAS_SIZE, ATLAS_SIZE);
            if (!atlasRegistrationQueued) enqueueAtlasRegisterLocked();
            queueAtlasRegionUpdateLocked(packed);
            if (LOGGED_SECTIONS.add("animated-atlas-advanced:" + id)) {
                RlMcBridgeClient.LOGGER.info(
                        "RLMC Visual: animated atlas frame advanced id={} rect=({},{} {}x{}); partial ATLAS_UPDATE queued",
                        id, packed.x - 1, packed.y - 1, packed.width + 2, packed.height + 2);
            }
        }
    }

    private static ParticleSpriteAnimation loadParticleSpriteAnimation(Minecraft client, TextureAtlasSprite sprite,
                                                                       SpriteData packed, long gameTime) throws IOException {
        NativeImage image = ((SpriteContentsAccessor) (Object) sprite.contents()).rlmc$getOriginalImage();
        if (image == null || image.getWidth() < packed.width || image.getHeight() < packed.height) {
            throw new IOException("animated sprite has no usable original image: " + sprite.contents().name());
        }
        int columns = Math.max(1, image.getWidth() / packed.width);
        int rows = Math.max(1, image.getHeight() / packed.height);
        int frameCount = Math.max(1, columns * rows);
        int defaultFrameTime = 1;
        boolean interpolate = false;
        List<AnimationFrameData> frames = new ArrayList<>();
        // Atlas directory sources strip their source folder from sprite IDs (for example,
        // particles atlas IDs are often "flame" while the resource lives at
        // textures/particle/flame.png.mcmeta). Try the canonical atlas-relative path first,
        // then the direct ID path so custom/resource-pack sprites remain supported.
        String spritePath = sprite.contents().name().getPath();
        String atlasFolder = AtlasIds.PARTICLES.equals(sprite.atlasLocation()) ? "particle/"
                : AtlasIds.BLOCKS.equals(sprite.atlasLocation()) ? "block/"
                : AtlasIds.ITEMS.equals(sprite.atlasLocation()) ? "item/" : "";
        Identifier mcmetaId = Identifier.fromNamespaceAndPath(sprite.contents().name().getNamespace(),
                "textures/" + (atlasFolder.isEmpty() || spritePath.startsWith(atlasFolder) ? spritePath : atlasFolder + spritePath) + ".png.mcmeta");
        var metadataResource = client.getResourceManager().getResource(mcmetaId);
        if (metadataResource.isEmpty() && !mcmetaId.getPath().equals("textures/" + spritePath + ".png.mcmeta")) {
            Identifier directMetadataId = Identifier.fromNamespaceAndPath(sprite.contents().name().getNamespace(),
                    "textures/" + spritePath + ".png.mcmeta");
            metadataResource = client.getResourceManager().getResource(directMetadataId);
            if (metadataResource.isPresent()) mcmetaId = directMetadataId;
        }
        if (metadataResource.isPresent()) {
            try (InputStream in = metadataResource.get().open();
                 InputStreamReader reader = new InputStreamReader(in, StandardCharsets.UTF_8)) {
                JsonObject root = JsonParser.parseReader(reader).getAsJsonObject();
                JsonObject section = root.has("animation") && root.get("animation").isJsonObject()
                        ? root.getAsJsonObject("animation") : null;
                if (section != null) {
                    if (section.has("frametime") && section.get("frametime").isJsonPrimitive()) {
                        defaultFrameTime = Math.max(1, section.get("frametime").getAsInt());
                    }
                    interpolate = section.has("interpolate") && section.get("interpolate").getAsBoolean();
                    if (section.has("frames") && section.get("frames").isJsonArray()) {
                        JsonArray values = section.getAsJsonArray("frames");
                        for (JsonElement value : values) {
                            int frameIndex;
                            int duration = defaultFrameTime;
                            if (value.isJsonPrimitive() && value.getAsJsonPrimitive().isNumber()) {
                                frameIndex = value.getAsInt();
                            } else if (value.isJsonObject()) {
                                JsonObject info = value.getAsJsonObject();
                                if (!info.has("index")) continue;
                                frameIndex = info.get("index").getAsInt();
                                if (info.has("time")) duration = Math.max(1, info.get("time").getAsInt());
                            } else {
                                continue;
                            }
                            if (frameIndex >= 0 && frameIndex < frameCount)
                                frames.add(new AnimationFrameData(frameIndex, duration));
                        }
                    }
                }
            } catch (Exception error) {
                if (LOGGED_SECTIONS.add("particle-animation-metadata:" + mcmetaId))
                    RlMcBridgeClient.LOGGER.warn("RLMC Visual: could not parse particle animation metadata {}; using sequential frames.", mcmetaId, error);
            }
        }
        if (frames.isEmpty()) {
            for (int index = 0; index < frameCount; index++) frames.add(new AnimationFrameData(index, defaultFrameTime));
        }
        ParticleSpriteAnimation loaded = new ParticleSpriteAnimation(sprite.contents().name(), packed, image, columns, rows,
                frames, interpolate, 0L);
        if (LOGGED_SECTIONS.add("animated-atlas-loaded:" + sprite.contents().name())) {
            RlMcBridgeClient.LOGGER.info(
                    "RLMC Visual: animated atlas sprite enabled id={} source={}x{} frame={}x{} grid={}x{} frames={} interpolate={}",
                    sprite.contents().name(), image.getWidth(), image.getHeight(), packed.width, packed.height,
                    columns, rows, frames.size(), interpolate);
        }
        return loaded;
    }

    private static byte[] buildAtlasRegionUpdateLocked(SpriteData sprite) {
        int regionX = sprite.x - 1;
        int regionY = sprite.y - 1;
        int regionWidth = sprite.width + 2;
        int regionHeight = sprite.height + 2;
        byte[] region = extractAtlasRegion(SHARED_ATLAS_RGBA, ATLAS_SIZE, regionX, regionY, regionWidth, regionHeight);
        byte[] resourceName = ATLAS_RESOURCE_ID.getBytes(StandardCharsets.UTF_8);
        ByteBuffer payload = ByteBuffer.allocate(region.length + resourceName.length).order(ByteOrder.LITTLE_ENDIAN);
        payload.put(region).put(resourceName);
        return buildPacket(ATLAS_UPDATE, 0, 0, 0, 0, 0, resourceName.length, ATLAS_SIZE, ATLAS_SIZE,
                regionX, regionY, regionWidth, regionHeight, 0, payload.array(), worldGeneration);
    }

    /** Animated frame patches coalesce independently and are deliberately lower priority than new assets. */
    private static void queueAtlasRegionUpdateLocked(SpriteData sprite) {
        byte[] packet = buildAtlasRegionUpdateLocked(sprite);
        PENDING_ATLAS_PATCH_PACKETS.remove(sprite.cacheKey);
        PENDING_ATLAS_PATCH_PACKETS.put(sprite.cacheKey, packet);
    }

    /** Newly packed entity/particle/block textures get their own fair queue, so an entity mesh never waits
     * behind an endless stream of animated water/fire atlas updates. */
    private static void queueAtlasResourceUpdateLocked(SpriteData sprite) {
        byte[] packet = buildAtlasRegionUpdateLocked(sprite);
        PENDING_ATLAS_RESOURCE_PACKETS.remove(sprite.cacheKey);
        PENDING_ATLAS_RESOURCE_PACKETS.put(sprite.cacheKey, packet);
    }

    private static String atlasSpriteKey(TextureAtlasSprite sprite) {
        return sprite.atlasLocation().toString() + "|" + sprite.contents().name().toString();
    }

    /**
     * Returns a region in the existing RLMV shared atlas for an entity/block-entity texture.
     * Texture uploads travel through the acknowledged RLMV shared-memory mailbox; entity geometry is
     * sent on the independent RLME shared-memory mailbox. This intentionally avoids a second texture atlas
     * and keeps all new entity transport off shared memory.
     */
    public static EntityAtlasRegion getEntityAtlasRegion(Minecraft client, Identifier textureId,
                                                         TextureAtlasSprite sprite) throws IOException {
        SpriteData packed;
        if (sprite != null) {
            packed = getOrPackAtlasSprite(client, sprite);
        } else {
            if (textureId == null) throw new IOException("entity render layer has no texture identifier");
            packed = getOrPackEntityTexture(client, textureId);
        }
        return new EntityAtlasRegion(packed.x, packed.y, packed.width, packed.height, ATLAS_SIZE);
    }

    public static int entityVertexFlags(Minecraft client, int packedLight, int materialMode,
                                        float normalX, float normalY, float normalZ) {
        int skyLevel = (packedLight >>> 20) & 0xF;
        int blockLevel = (packedLight >>> 4) & 0xF;
        int shade;
        if (normalY > 0.5f) shade = 0;
        else if (normalY < -0.5f) shade = 1;
        else if (Math.abs(normalX) > Math.abs(normalZ)) shade = 3;
        else shade = 2;
        return ((shade & 0x7) << 4) | (packMinecraftLightmapRgb(client, skyLevel, blockLevel, materialMode) & 0xFFFFFF00);
    }

    private static SpriteData getOrPackEntityTexture(Minecraft client, Identifier textureId) throws IOException {
        String cacheKey = "entity-texture|" + textureId;
        synchronized (STATE_LOCK) {
            SpriteData existing = ATLAS_SPRITES.get(cacheKey);
            if (existing != null) return existing;
        }

        NativeImage image = null;
        boolean closeImage = false;
        try {
            // Dynamic player skins are not ResourceManager resources. First inspect the already
            // loaded TextureManager entry (DynamicTexture/HttpTexture may expose the decoded image).
            Object textureObject = null;
            try { textureObject = client.getTextureManager().getTexture(textureId); }
            catch (Throwable ignored) { /* the resource-manager fallback below handles normal assets */ }
            image = findNativeImage(textureObject, 0, new IdentityHashMap<>());

            if (image == null) {
                var resource = client.getResourceManager().getResource(textureId);
                if (resource.isEmpty()) {
                    // RenderType normally carries the complete textures/...png identifier. A few
                    // modded render types carry only the path tail, so try the conventional path.
                    String path = textureId.getPath();
                    if (!path.startsWith("textures/")) {
                        Identifier conventional = Identifier.fromNamespaceAndPath(textureId.getNamespace(), "textures/" + path + ".png");
                        resource = client.getResourceManager().getResource(conventional);
                    }
                }
                if (resource.isPresent()) {
                    try (InputStream input = resource.get().open()) {
                        image = NativeImage.read(input);
                        closeImage = true;
                    }
                }
            }
            if (image == null) throw new IOException("texture pixels are not available (dynamic skin may still be downloading): " + textureId);
            int width = image.getWidth(), height = image.getHeight();
            if (width <= 0 || height <= 0 || width > MAX_TEXTURE_DIMENSION || height > MAX_TEXTURE_DIMENSION ||
                    width + 2 > ATLAS_SIZE - 2 || height + 2 > ATLAS_SIZE - 2) {
                throw new IOException("entity texture dimensions are outside supported bounds: " + width + "x" + height);
            }
            SpriteData candidate = new SpriteData(textureId, null, cacheKey);
            candidate.width = width;
            candidate.height = height;
            candidate.rgba = new byte[Math.multiplyExact(Math.multiplyExact(width, height), 4)];
            for (int y = 0; y < height; y++) for (int x = 0; x < width; x++) {
                int argb = image.getPixel(x, y);
                int offset = (y * width + x) * 4;
                candidate.rgba[offset] = (byte) ((argb >>> 16) & 0xFF);
                candidate.rgba[offset + 1] = (byte) ((argb >>> 8) & 0xFF);
                candidate.rgba[offset + 2] = (byte) (argb & 0xFF);
                candidate.rgba[offset + 3] = (byte) ((argb >>> 24) & 0xFF);
            }
            synchronized (STATE_LOCK) {
                SpriteData existing = ATLAS_SPRITES.get(cacheKey);
                if (existing != null) return existing;
                if (!atlasRegistrationQueued) enqueueAtlasRegisterLocked();
                int packedWidth = candidate.width + 2;
                int packedHeight = candidate.height + 2;
                if (atlasPackX + packedWidth > ATLAS_SIZE) {
                    atlasPackX = 1;
                    atlasPackY += atlasRowHeight;
                    atlasRowHeight = 0;
                }
                if (atlasPackY + packedHeight > ATLAS_SIZE)
                    throw new IOException("shared atlas is full while packing entity texture " + textureId);
                candidate.x = atlasPackX + 1;
                candidate.y = atlasPackY + 1;
                copySpriteWithOnePixelGutter(candidate, SHARED_ATLAS_RGBA, ATLAS_SIZE, ATLAS_SIZE);
                atlasPackX += packedWidth;
                atlasRowHeight = Math.max(atlasRowHeight, packedHeight);
                ATLAS_SPRITES.put(cacheKey, candidate);
                queueAtlasResourceUpdateLocked(candidate);
                if (LOGGED_SECTIONS.add("entity-texture-packed:" + textureId)) {
                    RlMcBridgeClient.LOGGER.info("RLMC entity visuals: packed texture {} ({}x{}) into shared atlas at ({},{}).",
                            textureId, width, height, candidate.x, candidate.y);
                }
                return candidate;
            }
        } finally {
            if (closeImage && image != null) image.close();
        }
    }

    private static NativeImage findNativeImage(Object value, int depth, IdentityHashMap<Object, Boolean> seen) {
        if (value == null || depth > 4 || seen.size() > 96 || seen.put(value, Boolean.TRUE) != null) return null;
        if (value instanceof NativeImage image) return image;
        Class<?> type = value.getClass();
        // DynamicTexture exposes getPixels(); some skin texture implementations expose an image
        // through a differently named getter. Keep reflection bounded and cache the extracted pixels.
        for (Method method : type.getMethods()) {
            if (method.getParameterCount() != 0 || !NativeImage.class.isAssignableFrom(method.getReturnType())) continue;
            if (!method.getName().equals("getPixels") && !method.getName().equals("getImage") && !method.getName().equals("pixels")) continue;
            try {
                Object found = method.invoke(value);
                if (found instanceof NativeImage image) return image;
            } catch (Throwable ignored) { }
        }
        for (Class<?> current = type; current != null && current != Object.class; current = current.getSuperclass()) {
            for (Field field : current.getDeclaredFields()) {
                if (Modifier.isStatic(field.getModifiers()) || field.getType().isPrimitive()) continue;
                Class<?> fieldType = field.getType();
                if (!(NativeImage.class.isAssignableFrom(fieldType) || Optional.class.isAssignableFrom(fieldType) ||
                        fieldType.getName().startsWith("net.minecraft.") || fieldType.getName().startsWith("com.mojang.blaze3d."))) continue;
                try {
                    if (!field.canAccess(value)) field.setAccessible(true);
                    Object nested = field.get(value);
                    if (nested instanceof Optional<?> optional) nested = optional.orElse(null);
                    NativeImage found = findNativeImage(nested, depth + 1, seen);
                    if (found != null) return found;
                } catch (Throwable ignored) { }
            }
        }
        return null;
    }

    public record EntityAtlasRegion(int x, int y, int width, int height, int atlasSize) {}

    private static SpriteData getOrPackAtlasSprite(Minecraft client, TextureAtlasSprite sprite) throws IOException {
        Identifier id = sprite.contents().name();
        String cacheKey = atlasSpriteKey(sprite);
        synchronized (STATE_LOCK) {
            SpriteData existing = ATLAS_SPRITES.get(cacheKey);
            if (existing != null) return existing;
        }
        SpriteData candidate = new SpriteData(id, sprite, cacheKey);
        loadSpritePixels(client, candidate);
        synchronized (STATE_LOCK) {
            SpriteData existing = ATLAS_SPRITES.get(cacheKey);
            if (existing != null) return existing;
            if (!atlasRegistrationQueued) enqueueAtlasRegisterLocked();
            int packedWidth = candidate.width + 2;
            int packedHeight = candidate.height + 2;
            if (atlasPackX + packedWidth > ATLAS_SIZE) {
                atlasPackX = 1;
                atlasPackY += atlasRowHeight;
                atlasRowHeight = 0;
            }
            if (atlasPackY + packedHeight > ATLAS_SIZE) throw new IOException("shared atlas is full while packing " + id);
            candidate.x = atlasPackX + 1;
            candidate.y = atlasPackY + 1;
            copySpriteWithOnePixelGutter(candidate, SHARED_ATLAS_RGBA, ATLAS_SIZE, ATLAS_SIZE);
            atlasPackX += packedWidth;
            atlasRowHeight = Math.max(atlasRowHeight, packedHeight);
            ATLAS_SPRITES.put(cacheKey, candidate);
            queueAtlasResourceUpdateLocked(candidate);
            return candidate;
        }
    }

    private static byte[] buildSectionPacket(SectionKey key, int groundY, int mode, List<VertexData> vertices,
                                             List<CollisionTriangleMeta> collisionMetadata) {
        if (vertices.size() < 3 || vertices.size() > MAX_SECTION_VERTICES || vertices.size() % 3 != 0) return null;
        if (collisionMetadata.size() > vertices.size() / 3) return null;
        byte[] resourceName = ATLAS_RESOURCE_ID.getBytes(StandardCharsets.UTF_8);
        int metadataBytes = collisionMetadata.size() * COLLISION_TRIANGLE_METADATA_BYTES;
        ByteBuffer payload = ByteBuffer.allocate(vertices.size() * 32 + resourceName.length + metadataBytes).order(ByteOrder.LITTLE_ENDIAN);
        for (VertexData v : vertices) payload.putFloat(v.x).putFloat(v.y).putFloat(v.z).putFloat(v.u).putFloat(v.v)
                .putInt(v.color).putInt(v.light).putInt(v.flags);
        payload.put(resourceName);
        int previousTriangleIndex = -1;
        for (CollisionTriangleMeta meta : collisionMetadata) {
            if (meta.triangleIndex <= previousTriangleIndex || meta.triangleIndex >= vertices.size() / 3) return null;
            payload.putInt(meta.triangleIndex).putInt(meta.blockX).putInt(meta.blockY).putInt(meta.blockZ).putInt(meta.blockStateId).putFloat(meta.destroySpeed).putInt(meta.materialFlags);
            previousTriangleIndex = meta.triangleIndex;
        }
        return buildPacket(SECTION_UPSERT, key.chunkX, key.sectionY, key.chunkZ, groundY,
                vertices.size(), resourceName.length, 0, 0, 0, 0, 0, 0, mode, payload.array(), worldGeneration,
                SEQUENCE.incrementAndGet(), metadataBytes, metadataBytes > 0 ? COLLISION_METADATA_VERSION : 0);
    }

    private static void queueLatestSectionPacketLocked(MeshKey key, byte[] packet) {
        // Moving the key to the tail means rapid edits send the newest section state after other
        // pending sections, while never transmitting a backlog of obsolete giant mesh packets.
        PENDING_SECTION_PACKETS.remove(key);
        PENDING_SECTION_PACKETS.put(key, packet);
    }

    private static void removeSection(SectionKey key) {
        Set<Integer> modes = SECTION_MODES.remove(key);
        if (modes == null || modes.isEmpty()) return;
        for (int mode : modes) removeSectionMode(key, mode);
    }

    private static void removeSectionMode(SectionKey key, int mode) {
        MeshKey meshKey = new MeshKey(key, mode);
        byte[] packet = buildPacket(SECTION_REMOVE, key.chunkX, key.sectionY, key.chunkZ, 0,
                0, 0, 0, 0, 0, 0, 0, 0, mode, new byte[0], worldGeneration);
        synchronized (STATE_LOCK) {
            CURRENT_SECTION_PACKETS.remove(meshKey);
            queueLatestSectionPacketLocked(meshKey, packet);
        }
        Set<Integer> modes = SECTION_MODES.get(key);
        if (modes != null) modes.remove(mode);
    }

    private static void clearSectionStateAndPublishRemovals() {
        synchronized (STATE_LOCK) {
            if (CURRENT_SECTION_PACKETS.isEmpty()) return;
            for (MeshKey key : new ArrayList<>(CURRENT_SECTION_PACKETS.keySet())) {
                queueLatestSectionPacketLocked(key, buildPacket(SECTION_REMOVE, key.section.chunkX, key.section.sectionY, key.section.chunkZ, 0,
                        0, 0, 0, 0, 0, 0, 0, 0, key.mode, new byte[0], worldGeneration));
            }
            CURRENT_SECTION_PACKETS.clear();
            SECTION_MODES.clear();
            SECTION_HASHES.clear();
            SECTION_FAILED_HASHES.clear();
        }
    }

    private static byte[] buildControlPacket(short type, long generation) {
        return buildPacket(type, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, new byte[0], generation);
    }

    private static byte[] buildHeartbeatPacket(long generation) {
        return buildPacket(HEARTBEAT, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, new byte[0], generation, 0L);
    }

    private static byte[] buildPacket(short type, int sectionX, int sectionY, int sectionZ, int groundY,
                                      int vertexCount, int resourceNameBytes, int textureWidth, int textureHeight,
                                      int regionX, int regionY, int regionWidth, int regionHeight, int flags,
                                      byte[] payload, long generation) {
        return buildPacket(type, sectionX, sectionY, sectionZ, groundY, vertexCount, resourceNameBytes,
                textureWidth, textureHeight, regionX, regionY, regionWidth, regionHeight, flags, payload, generation,
                SEQUENCE.incrementAndGet());
    }

    private static byte[] buildPacket(short type, int sectionX, int sectionY, int sectionZ, int groundY,
                                      int vertexCount, int resourceNameBytes, int textureWidth, int textureHeight,
                                      int regionX, int regionY, int regionWidth, int regionHeight, int flags,
                                      byte[] payload, long generation, long sequence) {
        return buildPacket(type, sectionX, sectionY, sectionZ, groundY, vertexCount, resourceNameBytes,
                textureWidth, textureHeight, regionX, regionY, regionWidth, regionHeight, flags,
                payload, generation, sequence, 0, 0);
    }

    private static byte[] buildPacket(short type, int sectionX, int sectionY, int sectionZ, int groundY,
                                      int vertexCount, int resourceNameBytes, int textureWidth, int textureHeight,
                                      int regionX, int regionY, int regionWidth, int regionHeight, int flags,
                                      byte[] payload, long generation, long sequence,
                                      int collisionMetadataBytes, int collisionMetadataVersion) {
        if (payload.length > 17 * 1024 * 1024) throw new IllegalArgumentException("visual payload exceeds 17 MiB");
        if (collisionMetadataBytes < 0 || collisionMetadataBytes > payload.length ||
                (collisionMetadataBytes % COLLISION_TRIANGLE_METADATA_BYTES) != 0 ||
                (collisionMetadataBytes == 0 ? collisionMetadataVersion != 0 : collisionMetadataVersion != COLLISION_METADATA_VERSION))
            throw new IllegalArgumentException("invalid RLMV v7 collision metadata header");
        ByteBuffer packet = ByteBuffer.allocate(HEADER_BYTES + payload.length).order(ByteOrder.LITTLE_ENDIAN);
        packet.putInt(MAGIC).putShort(VERSION).putShort(type).putInt(HEADER_BYTES).putInt(payload.length)
                .putLong(sequence).putLong(generation)
                .putInt(sectionX).putInt(sectionY).putInt(sectionZ).putInt(groundY)
                .putFloat(RL_UNITS_PER_BLOCK).putInt(vertexCount).putInt(resourceNameBytes)
                .putInt(textureWidth).putInt(textureHeight).putInt(regionX).putInt(regionY)
                .putInt(regionWidth).putInt(regionHeight).putInt(flags)
                .putInt(collisionMetadataBytes).putInt(collisionMetadataVersion).put(payload);
        return packet.array();
    }

    private static byte[] extractAtlasRegion(byte[] atlas, int atlasWidth, int x, int y, int width, int height) {
        byte[] region = new byte[width * height * 4];
        for (int row = 0; row < height; row++) {
            System.arraycopy(atlas, ((y + row) * atlasWidth + x) * 4,
                    region, row * width * 4, width * 4);
        }
        return region;
    }

    private static void loadSpritePixels(Minecraft client, SpriteData sprite) throws IOException {
        // Read the exact SpriteContents image that Minecraft loaded after resource-pack
        // resolution. This preserves per-pixel alpha and avoids rebuilding the file path from
        // an atlas sprite ID (directory atlases commonly strip "particle/" from that ID).
        NativeImage image = ((SpriteContentsAccessor) (Object) sprite.sprite.contents()).rlmc$getOriginalImage();
        sprite.width = sprite.sprite.contents().width();
        sprite.height = sprite.sprite.contents().height();
        if (image == null || sprite.width <= 0 || sprite.height <= 0 ||
                sprite.width > MAX_TEXTURE_DIMENSION || sprite.height > MAX_TEXTURE_DIMENSION ||
                image.getWidth() < sprite.width || image.getHeight() < sprite.height) {
            throw new IOException("SpriteContents original image dimensions do not match sprite frame " + sprite.id);
        }
        sprite.rgba = new byte[sprite.width * sprite.height * 4];
        for (int y = 0; y < sprite.height; y++) for (int x = 0; x < sprite.width; x++) {
            int argb = image.getPixel(x, y);
            int offset = (y * sprite.width + x) * 4;
            sprite.rgba[offset] = (byte) ((argb >>> 16) & 0xFF);
            sprite.rgba[offset + 1] = (byte) ((argb >>> 8) & 0xFF);
            sprite.rgba[offset + 2] = (byte) (argb & 0xFF);
            sprite.rgba[offset + 3] = (byte) ((argb >>> 24) & 0xFF);
        }
    }

    private static void copySpriteWithOnePixelGutter(SpriteData sprite, byte[] atlas, int atlasWidth, int atlasHeight) {
        int x0 = sprite.x, y0 = sprite.y;
        for (int y = 0; y < sprite.height; y++) for (int x = 0; x < sprite.width; x++) {
            putPixel(atlas, atlasWidth, x0 + x, y0 + y, sprite.rgba, (y * sprite.width + x) * 4);
        }
        for (int y = 0; y < sprite.height; y++) {
            copyPixel(atlas, atlasWidth, x0, y0 + y, x0 - 1, y0 + y);
            copyPixel(atlas, atlasWidth, x0 + sprite.width - 1, y0 + y, x0 + sprite.width, y0 + y);
        }
        for (int x = -1; x <= sprite.width; x++) {
            int targetX = x0 + x;
            int sourceX = Math.max(x0, Math.min(x0 + sprite.width - 1, targetX));
            copyPixel(atlas, atlasWidth, sourceX, y0, targetX, y0 - 1);
            copyPixel(atlas, atlasWidth, sourceX, y0 + sprite.height - 1, targetX, y0 + sprite.height);
        }
    }

    private static void putPixel(byte[] target, int width, int x, int y, byte[] src, int srcOffset) {
        System.arraycopy(src, srcOffset, target, (y * width + x) * 4, 4);
    }
    private static void copyPixel(byte[] pixels, int width, int sx, int sy, int dx, int dy) {
        System.arraycopy(pixels, (sy * width + sx) * 4, pixels, (dy * width + dx) * 4, 4);
    }

    private static int materialMode(BlockState state) {
        String path = net.minecraft.core.registries.BuiltInRegistries.BLOCK.getKey(state.getBlock()).getPath();
        // Vanilla stained-glass textures are often fully opaque RGBA images; transparency is
        // supplied by the material pipeline, not by the PNG alpha. Do not classify them as opaque.
        if (path.endsWith("_stained_glass") || path.endsWith("_stained_glass_pane")) return 3;
        ChunkSectionLayer layer = ItemBlockRenderTypes.getChunkRenderType(state);
        if (layer == ChunkSectionLayer.TRANSLUCENT) return 2;
        if (layer == ChunkSectionLayer.CUTOUT || layer == ChunkSectionLayer.TRIPWIRE) return 1;
        return 0;
    }

    /**
     * Mirrors Minecraft 1.21.11's normal-world core/lightmap.fsh path for the supplied 0..15
     * light levels. It includes the block-light channel curve, camera-position sky color/factor,
     * ambient mix, darkness/night vision, darken-world, and configured gamma curve. End-flash
     * ambient overrides and the tiny random red torch flicker are intentionally not reproduced.
     * Minecraft's lightmap texture is an ordinary normalized RGBA target, not an sRGB texture.
     * For opaque/cutout meshes keep those shader-output UNORM values unchanged; the ReShade
     * terrain path multiplies them with the sRGB-decoded atlas texel in linear HDR space. The
     * blended material path intentionally retains Stage 6.2.2's previous sRGB-byte contract.
     */
    private static int packMinecraftLightmapRgb(Minecraft client, int skyLevel, int blockLevel, int materialMode) {
        float ambient = clamp01(client.level.dimensionType().ambientLight());
        var camera = client.gameRenderer.getMainCamera();
        int skyRgb = camera.attributeProbe().getValue(EnvironmentAttributes.SKY_LIGHT_COLOR, 1.0f);
        float skyFactor = Math.max(0.0f, camera.attributeProbe().getValue(EnvironmentAttributes.SKY_LIGHT_FACTOR, 1.0f));
        float blockFactor = 1.5f; // vanilla blockLightRedFlicker + 1.5; use stable value to avoid arbitrary flicker

        // Vanilla lightmap.fsh computes the curved 0..15 level first, without mixing ambient
        // into the level itself. AmbientColor is mixed into the block-light RGB below; sky light
        // is then added separately after SkyFactor is applied.
        float block = brightness(blockLevel) * blockFactor;
        float sky = brightness(skyLevel) * skyFactor;
        float r = block;
        float g = block * ((block * 0.6f + 0.4f) * 0.6f + 0.4f);
        float b = block * (block * block * 0.6f + 0.4f);
        r = lerp(r, 1.0f, ambient);
        g = lerp(g, 1.0f, ambient);
        b = lerp(b, 1.0f, ambient);
        r += ((skyRgb >>> 16) & 0xFF) / 255.0f * sky;
        g += ((skyRgb >>> 8) & 0xFF) / 255.0f * sky;
        b += (skyRgb & 0xFF) / 255.0f * sky;
        r = lerp(r, 0.75f, 0.04f);
        g = lerp(g, 0.75f, 0.04f);
        b = lerp(b, 0.75f, 0.04f);

        float darkenWorld = clamp01(client.gameRenderer.getDarkenWorldAmount(1.0f));
        if (ambient == 0.0f) {
            r = lerp(r, r * 0.7f, darkenWorld);
            g = lerp(g, g * 0.6f, darkenWorld);
            b = lerp(b, b * 0.6f, darkenWorld);
        }

        float darknessEffectScale = ((Number) client.options.darknessEffectScale().get()).floatValue();
        float darknessGamma = client.player.getEffectBlendFactor(MobEffects.DARKNESS, 1.0f) * darknessEffectScale;
        float darknessWave = (float) Math.cos((client.player.tickCount - 1.0f) * Math.PI * 0.025f);
        float darknessScale = Math.max(0.0f, darknessWave * (0.45f * darknessGamma)) * darknessEffectScale;
        float waterVision = client.player.getWaterVision();
        float nightVision = client.player.hasEffect(MobEffects.NIGHT_VISION)
                ? GameRenderer.getNightVisionScale(client.player, 1.0f)
                : (waterVision > 0.0f && client.player.hasEffect(MobEffects.CONDUIT_POWER) ? waterVision : 0.0f);
        if (nightVision > 0.0f) {
            float maxComponent = Math.max(r, Math.max(g, b));
            if (maxComponent > 1.0e-6f && maxComponent < 1.0f) {
                r = lerp(r, r / maxComponent, nightVision);
                g = lerp(g, g / maxComponent, nightVision);
                b = lerp(b, b / maxComponent, nightVision);
            }
        }
        if (ambient == 0.0f) {
            r -= darknessScale;
            g -= darknessScale;
            b -= darknessScale;
        }
        r = clamp01(r); g = clamp01(g); b = clamp01(b);

        float maxComponent = Math.max(r, Math.max(g, b));
        if (maxComponent > 1.0e-6f) {
            float maxInverted = 1.0f - maxComponent;
            float maxScaled = 1.0f - maxInverted * maxInverted * maxInverted * maxInverted;
            float scale = maxScaled / maxComponent;
            float nr = r * scale, ng = g * scale, nb = b * scale;
            float brightnessGamma = Math.max(0.0f, ((Number) client.options.gamma().get()).floatValue() - darknessGamma);
            r = lerp(r, nr, brightnessGamma);
            g = lerp(g, ng, brightnessGamma);
            b = lerp(b, nb, brightnessGamma);
        }
        r = clamp01(lerp(r, 0.75f, 0.04f));
        g = clamp01(lerp(g, 0.75f, 0.04f));
        b = clamp01(lerp(b, 0.75f, 0.04f));
        boolean legacyBlendedEncoding = materialMode >= 2;
        int r8 = legacyBlendedEncoding ? linearToSrgb8(r) : lightmapUnorm8(r);
        int g8 = legacyBlendedEncoding ? linearToSrgb8(g) : lightmapUnorm8(g);
        int b8 = legacyBlendedEncoding ? linearToSrgb8(b) : lightmapUnorm8(b);
        return (r8 << 8) | (g8 << 16) | (b8 << 24);
    }

    private static int lightmapUnorm8(float value) {
        return Math.max(0, Math.min(255, Math.round(clamp01(value) * 255.0f)));
    }

    private static float brightness(int level) {
        float value = Math.max(0, Math.min(15, level)) / 15.0f;
        return value / (4.0f - 3.0f * value);
    }

    private static float lerp(float from, float to, float amount) {
        return from + (to - from) * amount;
    }

    private static int linearToSrgb8(float linear) {
        linear = clamp01(linear);
        float srgb = linear <= 0.0031308f ? linear * 12.92f
                : 1.055f * (float) Math.pow(linear, 1.0 / 2.4) - 0.055f;
        return Math.max(0, Math.min(255, Math.round(srgb * 255.0f)));
    }

    private static float srgb8ToLinear(int value) {
        float srgb = (value & 0xFF) / 255.0f;
        return srgb <= 0.04045f ? srgb / 12.92f : (float) Math.pow((srgb + 0.055f) / 1.055f, 2.4);
    }


    private static int faceShadeCode(Direction direction, boolean shade) {
        if (!shade || direction == null || direction == Direction.UP) return 0;
        return switch (direction) {
            case DOWN -> 1;
            case NORTH, SOUTH -> 2;
            case EAST, WEST -> 3;
            case UP -> 0;
        };
    }

    private static void runSharedMemory() {
        boolean openFailureLogged = false;
        boolean publishFailureLogged = false;
        long lastConsumerSession = 0L;
        long lastHeartbeatMs = 0L;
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
                    if (consumerSession == 0L) {
                        Thread.sleep(2L);
                        continue;
                    }
                    if (consumerSession != lastConsumerSession) {
                        List<byte[]> bootstrap;
                        synchronized (STATE_LOCK) {
                            // A new ReShade consumer gets a clean generation plus a full atlas/mesh snapshot.
                            // The single-slot mailbox is acknowledged before the next packet can overwrite it.
                            bootstrap = new ArrayList<>(3 + CURRENT_SECTION_PACKETS.size() + CURRENT_PARTICLE_PACKETS.size());
                            bootstrap.add(buildControlPacket(WORLD_RESET, worldGeneration));
                            bootstrap.add(buildAtlasRegisterSnapshotLocked());
                            bootstrap.addAll(CURRENT_SECTION_PACKETS.values());
                            bootstrap.addAll(CURRENT_PARTICLE_PACKETS.values());
                            atlasRegistrationQueued = true;
                            OUTBOUND.clear();
                            PENDING_SECTION_PACKETS.clear();
                            PENDING_PARTICLE_PACKETS.clear();
                            PENDING_ATLAS_PATCH_PACKETS.clear();
                            PENDING_ATLAS_RESOURCE_PACKETS.clear();
                            outboundScheduleCursor = 0;
                            consecutiveAtlasResourcePackets = 0;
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
                                RlMcBridgeClient.LOGGER.warn("RLMV v7 shared-memory consumer changed or timed out during snapshot; full snapshot will replay.");
                                publishFailureLogged = true;
                            }
                            Thread.sleep(10L);
                            continue;
                        }
                        lastConsumerSession = consumerSession;
                        lastHeartbeatMs = System.currentTimeMillis();
                        openFailureLogged = false;
                        publishFailureLogged = false;
                        RlMcBridgeClient.LOGGER.info("RLMV v7 shared memory {} attached; magic=0x{} transportVersion=1; replayed {} packets including world reset, atlas and live section/particle state.",
                                SHARED_MEMORY_NAME, Integer.toHexString(MAGIC), bootstrap.size());
                    }

                    // Do not remove queued data unless a consumer is currently attached. publish()
                    // blocks until the receiver has copied and acknowledged each exact message.
                    byte[] message = pollNextOutbound();
                    long now = System.currentTimeMillis();
                    if (message == null && now - lastHeartbeatMs >= HEARTBEAT_INTERVAL_MS)
                        message = buildHeartbeatPacket(worldGeneration);
                    if (message != null) {
                        if (mailbox.publish(message, 5000L)) {
                            lastHeartbeatMs = now;
                            publishFailureLogged = false;
                        } else {
                            lastConsumerSession = 0L; // force a clean snapshot on the next live consumer loop
                            if (!publishFailureLogged) {
                                RlMcBridgeClient.LOGGER.warn("RLMV v7 shared-memory publish stalled; forcing a complete snapshot on recovery.");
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
                        RlMcBridgeClient.LOGGER.warn("RLMV v7 shared-memory mapping unavailable ({}); retrying without blocking the render thread.", error.getMessage());
                        openFailureLogged = true;
                    }
                    Thread.sleep(500L);
                } catch (Throwable error) {
                    if (!publishFailureLogged) {
                        RlMcBridgeClient.LOGGER.warn("RLMV v7 shared-memory publisher failed; it will retry with a full snapshot.", error);
                        publishFailureLogged = true;
                    }
                    lastConsumerSession = 0L;
                    Thread.sleep(500L);
                }
            }
        } catch (InterruptedException interrupted) {
            Thread.currentThread().interrupt();
        } catch (Throwable error) {
            RlMcBridgeClient.LOGGER.error("RLMV v7 shared-memory publisher stopped unexpectedly.", error);
        }
    }

    private static byte[] pollNextOutbound() {
        // World reset / atlas registration / explicit protocol controls always win.
        byte[] control = OUTBOUND.poll();
        if (control != null) return control;
        synchronized (STATE_LOCK) {
            control = OUTBOUND.poll();
            if (control != null) return control;

            // A disappeared block must vanish immediately even when particles and animated atlas
            // patches are busy. Removals are small and take priority over all coalesced upserts.
            byte[] removal = pollFirstSectionRemovalLocked();
            if (removal != null) {
                consecutiveAtlasResourcePackets = 0;
                return removal;
            }

            // Send a bounded burst of newly packed texture resources, then service another lane so
            // many different mob skins cannot starve terrain or particle updates indefinitely.
            if (!PENDING_ATLAS_RESOURCE_PACKETS.isEmpty() &&
                    consecutiveAtlasResourcePackets < MAX_CONSECUTIVE_ATLAS_RESOURCE_PACKETS) {
                consecutiveAtlasResourcePackets++;
                return pollFirstPacketLocked(PENDING_ATLAS_RESOURCE_PACKETS);
            }

            for (int attempt = 0; attempt < OUTBOUND_FAIR_SCHEDULE.length; attempt++) {
                int lane = OUTBOUND_FAIR_SCHEDULE[outboundScheduleCursor];
                outboundScheduleCursor = (outboundScheduleCursor + 1) % OUTBOUND_FAIR_SCHEDULE.length;
                byte[] packet = switch (lane) {
                    case 0 -> pollFirstPacketLocked(PENDING_SECTION_PACKETS);
                    case 1 -> pollFirstPacketLocked(PENDING_PARTICLE_PACKETS);
                    default -> pollFirstPacketLocked(PENDING_ATLAS_PATCH_PACKETS);
                };
                if (packet != null) {
                    consecutiveAtlasResourcePackets = 0;
                    return packet;
                }
            }

            // If the normal lanes are empty, finish draining new resources without waiting for a slot.
            if (!PENDING_ATLAS_RESOURCE_PACKETS.isEmpty()) {
                consecutiveAtlasResourcePackets = 1;
                return pollFirstPacketLocked(PENDING_ATLAS_RESOURCE_PACKETS);
            }
            return null;
        }
    }

    private static byte[] pollFirstSectionRemovalLocked() {
        Iterator<Map.Entry<MeshKey, byte[]>> iterator = PENDING_SECTION_PACKETS.entrySet().iterator();
        while (iterator.hasNext()) {
            Map.Entry<MeshKey, byte[]> entry = iterator.next();
            byte[] packet = entry.getValue();
            if (packet == null || packet.length < HEADER_BYTES ||
                    ByteBuffer.wrap(packet).order(ByteOrder.LITTLE_ENDIAN).getShort(6) != SECTION_REMOVE) continue;
            iterator.remove();
            return packet;
        }
        return null;
    }

    private static <K> byte[] pollFirstPacketLocked(LinkedHashMap<K, byte[]> queue) {
        Iterator<Map.Entry<K, byte[]>> iterator = queue.entrySet().iterator();
        if (!iterator.hasNext()) return null;
        Map.Entry<K, byte[]> entry = iterator.next();
        byte[] packet = entry.getValue();
        iterator.remove();
        return packet;
    }

    private static byte[] buildAtlasRegisterSnapshotLocked() {
        byte[] resourceName = ATLAS_RESOURCE_ID.getBytes(StandardCharsets.UTF_8);
        ByteBuffer payload = ByteBuffer.allocate(SHARED_ATLAS_RGBA.length + resourceName.length).order(ByteOrder.LITTLE_ENDIAN);
        payload.put(SHARED_ATLAS_RGBA).put(resourceName);
        return buildPacket(ATLAS_REGISTER, 0, 0, 0, 0, 0, resourceName.length, ATLAS_SIZE, ATLAS_SIZE,
                0, 0, ATLAS_SIZE, ATLAS_SIZE, 0, payload.array(), worldGeneration, SEQUENCE.incrementAndGet());
    }

    private static int readIntLE(byte[] data, int offset) {
        return ByteBuffer.wrap(data, offset, 4).order(ByteOrder.LITTLE_ENDIAN).getInt();
    }
    private static long readLongLE(byte[] data, int offset) {
        return ByteBuffer.wrap(data, offset, 8).order(ByteOrder.LITTLE_ENDIAN).getLong();
    }

    private record VertexData(float x, float y, float z, float u, float v, int color, int light, int flags) {}
    private record ParticleStreamKey(String atlasResourceId, int materialMode) {}
    private record AnimationFrameData(int frameIndex, int durationTicks) {}
    private static float safeDestroySpeed(BlockState state, Level level, BlockPos pos) {
        try {
            float value = state.getDestroySpeed(level, pos);
            return Float.isFinite(value) ? Math.max(-1.0f, Math.min(value, 1.0e6f)) : -1.0f;
        } catch (Throwable ignored) {
            return -1.0f; // Fail closed: never make a block destructible when hardness lookup fails.
        }
    }

    private record FluidSprites(TextureAtlasSprite waterStill, TextureAtlasSprite waterFlow,
                                TextureAtlasSprite waterOverlay, TextureAtlasSprite lavaStill,
                                TextureAtlasSprite lavaFlow) {}
    private record FluidQuadRecord(FluidCaptureVertex[] vertices, TextureAtlasSprite sprite,
                                   int blockX, int blockY, int blockZ, int collisionStateId) {}
    private static final class FluidCaptureVertex {
        final float x, y, z;
        float u, v;
        int rgba = 0xFFFFFFFF;
        int packedLight;
        FluidCaptureVertex(float x, float y, float z) { this.x = x; this.y = y; this.z = z; }
    }
    private record QuadRecord(BakedQuad quad, TextureAtlasSprite sprite, long[] packedUv,
                              Direction direction, boolean shade, int tintRgba, BlockPos pos,
                              boolean collisionEligible, int blockStateId) {}
    private record CollisionTriangleMeta(int triangleIndex, int blockX, int blockY, int blockZ, int blockStateId, float destroySpeed, int materialFlags) {}
    private record SectionKey(int chunkX, int sectionY, int chunkZ) {}
    private record MeshKey(SectionKey section, int mode) {}
    private static final class ParticleSpriteAnimation {
        final Identifier id;
        final SpriteData packed;
        final NativeImage image;
        final int columns;
        final int rows;
        final List<AnimationFrameData> frames;
        final boolean interpolate;
        final long startGameTime;
        long lastSignature = Long.MIN_VALUE;

        ParticleSpriteAnimation(Identifier id, SpriteData packed, NativeImage image, int columns, int rows,
                                List<AnimationFrameData> frames, boolean interpolate, long startGameTime) {
            this.id = id; this.packed = packed; this.image = image; this.columns = columns; this.rows = rows;
            this.frames = List.copyOf(frames); this.interpolate = interpolate; this.startGameTime = startGameTime;
        }

        byte[] framePixels(long gameTime, float tickProgress) {
            if (frames.isEmpty() || packed.width <= 0 || packed.height <= 0) return null;
            long elapsedWhole = Math.max(0L, gameTime - startGameTime);
            double elapsedTicks = elapsedWhole + Mth.clamp(tickProgress, 0.0f, 1.0f);
            long cycleTicks = 0L;
            for (AnimationFrameData frame : frames) cycleTicks += Math.max(1, frame.durationTicks);
            if (cycleTicks <= 0L) cycleTicks = 1L;
            double cyclePosition = elapsedTicks % cycleTicks;
            int frameEntry = 0;
            double within = cyclePosition;
            for (int i = 0; i < frames.size(); i++) {
                int duration = Math.max(1, frames.get(i).durationTicks);
                if (within < duration) { frameEntry = i; break; }
                within -= duration;
                frameEntry = (i + 1) % frames.size();
            }
            AnimationFrameData current = frames.get(frameEntry);
            AnimationFrameData next = frames.get((frameEntry + 1) % frames.size());
            int blendStep = interpolate ? Mth.clamp((int) Math.floor((within / Math.max(1, current.durationTicks)) * 16.0), 0, 15) : 0;
            long signature = (((long) frameEntry) << 5) | blendStep;
            if (signature == lastSignature) return null;
            lastSignature = signature;
            byte[] pixels = new byte[packed.width * packed.height * 4];
            float blend = interpolate ? blendStep / 16.0f : 0.0f;
            int x0 = (current.frameIndex % columns) * packed.width;
            int y0 = (current.frameIndex / columns) * packed.height;
            int x1 = (next.frameIndex % columns) * packed.width;
            int y1 = (next.frameIndex / columns) * packed.height;
            for (int y = 0; y < packed.height; y++) {
                for (int x = 0; x < packed.width; x++) {
                    int p0 = image.getPixel(x0 + x, y0 + y);
                    int p1 = interpolate ? image.getPixel(x1 + x, y1 + y) : p0;
                    int offset = (y * packed.width + x) * 4;
                    pixels[offset] = mixChannel(p0 >>> 16, p1 >>> 16, blend);
                    pixels[offset + 1] = mixChannel(p0 >>> 8, p1 >>> 8, blend);
                    pixels[offset + 2] = mixChannel(p0, p1, blend);
                    pixels[offset + 3] = mixChannel(p0 >>> 24, p1 >>> 24, blend);
                }
            }
            return pixels;
        }

        private static byte mixChannel(int a, int b, float blend) {
            int aa = a & 0xFF, bb = b & 0xFF;
            return (byte) Math.round(aa + (bb - aa) * blend);
        }
    }

    private static final class SpriteData {
        final Identifier id;
        final TextureAtlasSprite sprite;
        final String cacheKey;
        int width, height, x, y;
        byte[] rgba;
        SpriteData(Identifier id, TextureAtlasSprite sprite, String cacheKey) {
            this.id = id; this.sprite = sprite; this.cacheKey = cacheKey;
        }
    }
}
