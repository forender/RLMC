package dev.rlmc.bridge;

import com.mojang.blaze3d.buffers.GpuBuffer;
import com.mojang.blaze3d.pipeline.RenderTarget;
import com.mojang.blaze3d.systems.CommandEncoder;
import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.blaze3d.textures.GpuTexture;
import com.mojang.blaze3d.textures.TextureFormat;

import java.nio.ByteBuffer;
import java.util.concurrent.ArrayBlockingQueue;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.ThreadFactory;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicLong;

/** Captures ONLY first-person hand and HUD, alpha-composited into one 1920x1080 image. */
public final class FrameCapture {
    public static final int WIDTH = 1920;
    public static final int HEIGHT = 1080;
    public static final int LAYER_HAND_SOURCE = 0; // input capture target: world target is cleared before hand rendering
    public static final int LAYER_HUD_SOURCE = 2;  // input capture target: GUI renderer target
    private static final int SOURCE_LAYER_COUNT = 3; // retains Minecraft target slot IDs; transport has one layer
    private static final int OUTPUT_LAYER_COUNT = 1;
    private static final int LAYER_BYTES = Math.multiplyExact(Math.multiplyExact(WIDTH, HEIGHT), 4);
    private static final long CAPTURE_INTERVAL_NS = 1_000_000_000L / 60L;
    private static final int CAPTURE_BUFFER_COUNT = 3;
    private static final ArrayBlockingQueue<CaptureBuffer> FREE_BUFFERS = new ArrayBlockingQueue<>(CAPTURE_BUFFER_COUNT);
    private static final AtomicBoolean BUFFER_POOL_INITIALIZING = new AtomicBoolean(false);
    private static final AtomicLong CAPTURE_SEQUENCE = new AtomicLong();
    private static final ExecutorService PIXEL_PROCESSORS = Executors.newFixedThreadPool(3, new ThreadFactory() {
        private final AtomicInteger threadNo = new AtomicInteger();
        @Override public Thread newThread(Runnable task) {
            Thread thread = new Thread(task, "RL-MC-PixelProcessor-" + threadNo.incrementAndGet());
            thread.setDaemon(true);
            thread.setPriority(Thread.NORM_PRIORITY - 1);
            return thread;
        }
    });
    private static final AtomicBoolean[] ALPHA_LOGGED = {
        new AtomicBoolean(false), new AtomicBoolean(false), new AtomicBoolean(false)
    };
    private static volatile boolean firstFrameLogged;
    private static long lastCaptureNs;
    private static volatile long currentRenderTimestampMs;
    private static volatile FrameTicket currentTicket;

    private FrameCapture() {}

    /** Timestamp describes image production only; it is never used to delay or synchronize camera pose. */
    public static void markRenderTimestamp() {
        currentRenderTimestampMs = System.currentTimeMillis();
    }

    public static long currentRenderTimestampMs() {
        long timestamp = currentRenderTimestampMs;
        return timestamp > 0L ? timestamp : System.currentTimeMillis();
    }

    /** Starts a bounded latest-frame capture; no world-depth image is read or transmitted. */
    public static void beginRenderFrame() {
        currentTicket = null;
        if (!FrameSharedMemoryPublisher.hasConsumer() || !OverlayRenderCapture.isFrameActive()) return;
        long now = System.nanoTime();
        if (now - lastCaptureNs < CAPTURE_INTERVAL_NS) return;
        ensureBufferPoolInitialized();
        CaptureBuffer buffer = FREE_BUFFERS.poll();
        if (buffer == null) return; // drop rather than queue stale images
        try {
            buffer.ensureReadbackBuffers();
        } catch (Throwable error) {
            releaseBuffer(buffer);
            RlMcBridgeClient.LOGGER.warn("Could not prepare reusable HUD+HAND GPU readback buffers", error);
            return;
        }
        lastCaptureNs = now;
        currentTicket = new FrameTicket(CAPTURE_SEQUENCE.incrementAndGet(), currentRenderTimestampMs(), buffer);
    }

    private static void ensureBufferPoolInitialized() {
        if (!BUFFER_POOL_INITIALIZING.compareAndSet(false, true)) return;
        Thread initializer = new Thread(() -> {
            try {
                for (int i = 0; i < CAPTURE_BUFFER_COUNT; i++) FREE_BUFFERS.put(new CaptureBuffer());
                long bytesPerFrame = LAYER_BYTES * 3L; // one output plus independent hand/HUD scratch images
                RlMcBridgeClient.LOGGER.info(
                    "RLMC HUD+HAND frame pool initialized: {} reusable buffers, about {} MiB reserved; capture is 1920x1080 at up to 60 FPS.",
                    CAPTURE_BUFFER_COUNT, Math.round((long) CAPTURE_BUFFER_COUNT * bytesPerFrame / (1024.0 * 1024.0)));
            } catch (InterruptedException interrupted) {
                Thread.currentThread().interrupt();
            } catch (Throwable error) {
                RlMcBridgeClient.LOGGER.error("Could not initialize RLMC HUD+HAND frame buffers", error);
            }
        }, "RL-MC-FrameBufferPoolInit");
        initializer.setDaemon(true);
        initializer.start();
    }

    static void releaseBuffer(CaptureBuffer buffer) {
        if (buffer == null) return;
        if (!FREE_BUFFERS.offer(buffer))
            RlMcBridgeClient.LOGGER.error("RLMC HUD+HAND frame-buffer pool overflow; dropping a buffer rather than corrupting a frame.");
    }

    static final class CaptureBuffer {
        /** Shared-memory payload contains exactly one image: HUD composited over first-person hand. */
        final byte[][] layers = new byte[OUTPUT_LAYER_COUNT][LAYER_BYTES];
        final byte[] handScratch = new byte[LAYER_BYTES];
        final byte[] hudScratch = new byte[LAYER_BYTES];
        private GpuBuffer handReadback;
        private GpuBuffer hudReadback;

        void ensureReadbackBuffers() {
            if (handReadback == null) {
                handReadback = RenderSystem.getDevice().createBuffer(() -> "RLMC HAND readback", 9, (long) LAYER_BYTES);
            }
            if (hudReadback == null) {
                hudReadback = RenderSystem.getDevice().createBuffer(() -> "RLMC HUD readback", 9, (long) LAYER_BYTES);
            }
        }

        GpuBuffer readbackFor(int sourceLayer) {
            return sourceLayer == LAYER_HAND_SOURCE ? handReadback : sourceLayer == LAYER_HUD_SOURCE ? hudReadback : null;
        }

        byte[] sourcePixelsFor(int sourceLayer) {
            return sourceLayer == LAYER_HAND_SOURCE ? handScratch : sourceLayer == LAYER_HUD_SOURCE ? hudScratch : null;
        }
    }

    public static void onRenderedFrame() {
        FrameTicket ticket = currentTicket;
        currentTicket = null;
        if (ticket == null) return;
        Batch batch = new Batch(2, ticket);
        captureLayer(LAYER_HAND_SOURCE, OverlayRenderCapture.getWorldTarget(), batch);
        captureLayer(LAYER_HUD_SOURCE, OverlayRenderCapture.getHudTarget(), batch);
    }

    private static void captureLayer(int sourceLayer, RenderTarget target, Batch batch) {
        AtomicBoolean completed = new AtomicBoolean(false);
        Runnable finishOnce = () -> {
            if (completed.compareAndSet(false, true)) finishLayer(batch);
        };
        try {
            if (target == null || target.width <= 0 || target.height <= 0)
                throw new IllegalStateException("RLMC source target is absent for capture slot " + sourceLayer);
            GpuTexture texture = target.getColorTexture();
            if (texture == null || texture.getFormat() != TextureFormat.RGBA8)
                throw new IllegalStateException("RLMC source target must be RGBA8 for capture slot " + sourceLayer);
            int sourceWidth = target.width;
            int sourceHeight = target.height;
            long sourceBytesLong = (long) sourceWidth * sourceHeight * 4L;
            if (sourceBytesLong <= 0L || sourceBytesLong > Integer.MAX_VALUE || sourceBytesLong > LAYER_BYTES)
                throw new IllegalStateException("RLMC source target dimensions exceed the 1920x1080 readback capacity");
            int sourceBytes = (int) sourceBytesLong;
            GpuBuffer readback = batch.ticket.buffer.readbackFor(sourceLayer);
            byte[] destination = batch.ticket.buffer.sourcePixelsFor(sourceLayer);
            if (readback == null || destination == null)
                throw new IllegalStateException("RLMC input capture slot is not hand/HUD: " + sourceLayer);
            CommandEncoder copyEncoder = RenderSystem.getDevice().createCommandEncoder();
            CommandEncoder mapEncoder = RenderSystem.getDevice().createCommandEncoder();
            copyEncoder.copyTextureToBuffer(texture, readback, 0L, () -> {
                byte[] raw = null;
                try (GpuBuffer.MappedView mapped = mapEncoder.mapBuffer(readback, true, false)) {
                    ByteBuffer data = mapped.data().duplicate();
                    data.position(0);
                    data.limit(sourceBytes);
                    if (sourceWidth == WIDTH && sourceHeight == HEIGHT) data.get(destination, 0, sourceBytes);
                    else { raw = new byte[sourceBytes]; data.get(raw, 0, sourceBytes); }
                } catch (Throwable error) {
                    batch.failed = true;
                    warnLayer(sourceLayer, error);
                    finishOnce.run();
                    return;
                }
                final byte[] copiedRaw = raw;
                try {
                    PIXEL_PROCESSORS.execute(() -> {
                        try {
                            if (copiedRaw == null)
                                RgbaFrameConverter.convertGlRgbaReadbackToTopDownInPlace(destination, WIDTH, HEIGHT);
                            else
                                RgbaFrameConverter.downsampleGlRgbaReadbackToTopDown(
                                    ByteBuffer.wrap(copiedRaw), sourceWidth, sourceHeight, WIDTH, HEIGHT, destination);
                            logAlphaDiagnosticsOnce(sourceLayer, destination);
                        } catch (Throwable error) {
                            batch.failed = true;
                            warnLayer(sourceLayer, error);
                        } finally {
                            finishOnce.run();
                        }
                    });
                } catch (Throwable rejected) {
                    batch.failed = true;
                    warnLayer(sourceLayer, rejected);
                    finishOnce.run();
                }
            }, 0);
        } catch (Throwable error) {
            batch.failed = true;
            warnLayer(sourceLayer, error);
            finishOnce.run();
        }
    }

    private static void finishLayer(Batch batch) {
        if (batch.remaining.decrementAndGet() != 0) return;
        boolean transferred = false;
        try {
            if (!batch.failed) {
                compositeHudOverHand(batch.buffer.hudScratch, batch.buffer.handScratch, batch.buffer.layers[0]);
                FrameSharedMemoryPublisher.publish(batch.ticket.sequence, batch.ticket.captureTimeMs, batch.buffer);
                transferred = true;
                if (!firstFrameLogged) {
                    firstFrameLogged = true;
                    RlMcBridgeClient.LOGGER.info("RLMC published single HUD+HAND image {}x{} at up to 60 FPS; world and depth images are not transmitted.", WIDTH, HEIGHT);
                }
            }
        } finally {
            if (!transferred) releaseBuffer(batch.buffer);
        }
    }

    /** Straight-alpha over compositing; image bytes are already converted to top-down RGBA order. */
    static void compositeHudOverHand(byte[] hud, byte[] hand, byte[] output) {
        if (hud == null || hand == null || output == null || hud.length != hand.length || hud.length != output.length || (hud.length & 3) != 0)
            throw new IllegalArgumentException("HUD, hand and output buffers must have equal RGBA lengths");
        for (int i = 0; i < hud.length; i += 4) {
            int haByte = hud[i + 3] & 0xFF;
            int baByte = hand[i + 3] & 0xFF;
            float ha = haByte / 255.0f;
            float ba = baByte / 255.0f;
            float outA = ha + ba * (1.0f - ha);
            if (outA <= 0.0f) {
                output[i] = output[i + 1] = output[i + 2] = output[i + 3] = 0;
                continue;
            }
            float handWeight = ba * (1.0f - ha);
            output[i] = (byte) Math.round(((hud[i] & 0xFF) * ha + (hand[i] & 0xFF) * handWeight) / outA);
            output[i + 1] = (byte) Math.round(((hud[i + 1] & 0xFF) * ha + (hand[i + 1] & 0xFF) * handWeight) / outA);
            output[i + 2] = (byte) Math.round(((hud[i + 2] & 0xFF) * ha + (hand[i + 2] & 0xFF) * handWeight) / outA);
            output[i + 3] = (byte) Math.round(outA * 255.0f);
        }
    }

    private static void logAlphaDiagnosticsOnce(int sourceLayer, byte[] rgba) {
        if (sourceLayer < 0 || sourceLayer >= SOURCE_LAYER_COUNT || !ALPHA_LOGGED[sourceLayer].compareAndSet(false, true)) return;
        long transparent = 0, opaque = 0, partial = 0;
        for (int i = 3; i < rgba.length; i += 4) {
            int alpha = rgba[i] & 0xFF;
            if (alpha == 0) transparent++; else if (alpha == 255) opaque++; else partial++;
        }
        RlMcBridgeClient.LOGGER.info("RLMC source alpha diagnostics slot {} (HUD+HAND composition input): transparent={}, partial={}, opaque={}",
            sourceLayer, transparent, partial, opaque);
    }

    private static void warnLayer(int sourceLayer, Throwable error) {
        RlMcBridgeClient.LOGGER.warn("Could not read/process RLMC HUD+HAND capture source slot {}", sourceLayer, error);
    }

    private static final class FrameTicket {
        private final long sequence;
        private final long captureTimeMs;
        private final CaptureBuffer buffer;
        private FrameTicket(long sequence, long captureTimeMs, CaptureBuffer buffer) {
            this.sequence = sequence;
            this.captureTimeMs = captureTimeMs;
            this.buffer = buffer;
        }
    }

    private static final class Batch {
        private final CaptureBuffer buffer;
        private final FrameTicket ticket;
        private final AtomicInteger remaining;
        private volatile boolean failed;
        private Batch(int readbackCount, FrameTicket ticket) {
            this.remaining = new AtomicInteger(readbackCount);
            this.ticket = ticket;
            this.buffer = ticket.buffer;
        }
    }
}
