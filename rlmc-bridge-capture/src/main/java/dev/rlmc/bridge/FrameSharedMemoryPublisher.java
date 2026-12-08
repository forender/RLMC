package dev.rlmc.bridge;

import com.sun.jna.Native;
import com.sun.jna.Pointer;
import com.sun.jna.platform.win32.Kernel32;
import com.sun.jna.platform.win32.WinBase;
import com.sun.jna.platform.win32.WinNT;

import java.io.IOException;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.VarHandle;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.concurrent.locks.LockSupport;
import java.util.concurrent.ThreadLocalRandom;
import java.util.concurrent.atomic.AtomicReference;

/**
 * Publishes one alpha-composited Minecraft HUD+first-person-hand image into a named,
 * pagefile-backed Windows mapping. World-color and world-depth images are not transported.
 * No image backing file is created and the image payload does not use TCP. The mapping is a
 * three-slot latest-frame ring. Each 64-byte-aligned slot starts with an atomically accessed 64-bit
 * seqlock stamp: odd means writing, even nonzero means committed. Readers must re-check the
 * stamp and producer epoch after copying the whole payload.
 *
 * The mapping name is intentionally versioned. Both the Fabric mod and ReShade add-on must be
 * updated together. The name lives in the current Windows logon session (Local namespace).
 */
public final class FrameSharedMemoryPublisher {
    public static final int LAYER_COUNT = 1;
    public static final String MAPPING_NAME = "Local\\RLMC_FrameBuffer_RLM7_v1";
    public static final String READY_EVENT_NAME = "Local\\RLMC_FrameBuffer_RLM7_v1_Ready";
    private static final int MAGIC = 0x374D4C52; // little-endian bytes "RLM7"
    private static final int VERSION = 1;
    private static final long MAGIC_VERSION = ((long) VERSION << 32) | (MAGIC & 0xFFFF_FFFFL);
    private static final int HEADER_BYTES = 64;
    /** Aligned native 64-bit access to the shared mapping; no JNA lookup of C intrinsics. */
    private static final VarHandle LONG_VIEW = MethodHandles.byteBufferViewVarHandle(long[].class, ByteOrder.LITTLE_ENDIAN);
    private static final int SLOT_HEADER_BYTES = 64;
    private static final int SLOT_COUNT = 3;
    private static final int LAYER_BYTES = Math.multiplyExact(Math.multiplyExact(FrameCapture.WIDTH, FrameCapture.HEIGHT), 4);
    private static final int PAYLOAD_BYTES = Math.multiplyExact(LAYER_BYTES, LAYER_COUNT);
    private static final int SLOT_BYTES = Math.addExact(SLOT_HEADER_BYTES, PAYLOAD_BYTES);
    private static final long MAPPING_BYTES = HEADER_BYTES + (long) SLOT_COUNT * SLOT_BYTES;

    private static final AtomicReference<FramePacket> LATEST = new AtomicReference<>();
    private static long lastAcceptedSequence;
    private static volatile boolean ready;
    private static volatile boolean started;
    private static volatile Pointer sharedView;
    private static volatile Thread publisherThread;

    private FrameSharedMemoryPublisher() {}

    public static boolean isReady() { return ready; }

    /** True only while the ReShade reader has refreshed its shared-memory heartbeat recently. */
    public static synchronized boolean hasConsumer() {
        Pointer view = sharedView;
        if (!ready || view == null) return false;
        // Synchronization also prevents the retry/cleanup path from unmapping this view mid-read.
        long heartbeat = atomicRead(view.share(40));
        long now = System.currentTimeMillis();
        return heartbeat > 0L && now >= heartbeat && (now - heartbeat) < 2000L;
    }

    /** Takes ownership of one composited HUD+HAND image buffer; it is returned after IPC copy. */
    public static synchronized void publish(long sequence, long captureTimeMs, FrameCapture.CaptureBuffer buffer) {
        if (buffer == null) return;
        boolean valid = true;
        for (byte[] layer : buffer.layers) if (layer == null || layer.length != LAYER_BYTES) valid = false;
        if (!ready || !valid || sequence <= lastAcceptedSequence) {
            FrameCapture.releaseBuffer(buffer);
            return;
        }
        lastAcceptedSequence = sequence;
        FramePacket replacement = new FramePacket(sequence, captureTimeMs, buffer);
        FramePacket replaced = LATEST.getAndSet(replacement);
        if (replaced != null) FrameCapture.releaseBuffer(replaced.buffer);
        // Unpark wakes the publisher immediately; unlike Sleep(1), it does not depend on the
        // Windows timer-resolution floor and the JVM retains one wake-up permit if it is not parked.
        LockSupport.unpark(publisherThread);
    }

    public static synchronized void start() {
        if (started) return;
        started = true;
        Thread worker = new Thread(FrameSharedMemoryPublisher::run, "RL-MC-Frame-SharedMemory");
        worker.setDaemon(true);
        publisherThread = worker;
        worker.start();
    }

    private static void run() {
        if (!System.getProperty("os.name", "").toLowerCase(java.util.Locale.ROOT).contains("win")) {
            RlMcBridgeClient.LOGGER.error("RLMC shared-frame transport requires Windows named shared memory; image capture remains disabled on this OS.");
            return;
        }
        if (Native.POINTER_SIZE != 8) {
            RlMcBridgeClient.LOGGER.error("RLMC shared-frame transport requires a 64-bit Java runtime.");
            return;
        }

        long lastErrorLogNs = 0L;
        while (!Thread.currentThread().isInterrupted()) {
            SharedMapping mapping = null;
            try {
                mapping = openOrCreateMapping();
                initializeMapping(mapping.view);
                synchronized (FrameSharedMemoryPublisher.class) {
                    sharedView = mapping.view;
                    ready = true;
                }
                RlMcBridgeClient.LOGGER.info(
                    "RLMC named shared-memory HUD+HAND image ready: {}; {}x{} single RGBA image; {} MiB/frame; {} MiB shared region. No world/depth images, camera delay, TCP image stream, or disk file.",
                    MAPPING_NAME, FrameCapture.WIDTH, FrameCapture.HEIGHT, LAYER_COUNT,
                    round2(PAYLOAD_BYTES / (1024.0 * 1024.0)), round2(MAPPING_BYTES / (1024.0 * 1024.0)));
                publishLoop(mapping.view, mapping.readyEvent);
            } catch (InterruptedException interrupted) {
                Thread.currentThread().interrupt();
                return;
            } catch (Throwable error) {
                synchronized (FrameSharedMemoryPublisher.class) {
                    ready = false;
                    sharedView = null;
                }
                long now = System.nanoTime();
                if (now - lastErrorLogNs > 10_000_000_000L) {
                    RlMcBridgeClient.LOGGER.warn(
                        "RLMC could not create/map named shared-memory object {}; image capture will retry. Ensure the ReShade add-on and this mod use the same RLM7 HUD+HAND build.",
                        MAPPING_NAME, error);
                    lastErrorLogNs = now;
                }
            } finally {
                synchronized (FrameSharedMemoryPublisher.class) {
                    ready = false;
                    sharedView = null;
                }
                if (mapping != null) mapping.close();
            }
            try {
                Thread.sleep(1000L);
            } catch (InterruptedException interrupted) {
                Thread.currentThread().interrupt();
                return;
            }
        }
    }

    private static SharedMapping openOrCreateMapping() throws IOException {
        if (MAPPING_BYTES > Integer.MAX_VALUE) throw new IOException("RLM7 mapping exceeds JNA MapViewOfFile size range");
        WinNT.HANDLE handle = Kernel32.INSTANCE.CreateFileMapping(
            WinBase.INVALID_HANDLE_VALUE, null, WinNT.PAGE_READWRITE,
            (int) (MAPPING_BYTES >>> 32), (int) MAPPING_BYTES, MAPPING_NAME);
        if (handle == null || handle.getPointer() == null || Pointer.nativeValue(handle.getPointer()) == 0L) {
            throw new IOException("CreateFileMapping failed; Win32 error=" + Kernel32.INSTANCE.GetLastError());
        }
        Pointer view = Kernel32.INSTANCE.MapViewOfFile(handle, WinNT.FILE_MAP_ALL_ACCESS, 0, 0, (int) MAPPING_BYTES);
        if (view == null || Pointer.nativeValue(view) == 0L) {
            int error = Kernel32.INSTANCE.GetLastError();
            Kernel32.INSTANCE.CloseHandle(handle);
            throw new IOException("MapViewOfFile failed; Win32 error=" + error);
        }
        WinNT.HANDLE readyEvent = Kernel32.INSTANCE.CreateEvent(null, false, false, READY_EVENT_NAME);
        return new SharedMapping(handle, view, readyEvent);
    }

    private static void initializeMapping(Pointer memory) {
        // Invalidate the published header before changing dimensions/epoch/slot stamps.
        atomicWrite(memory, 0L);
        memory.setInt(8, FrameCapture.WIDTH);
        memory.setInt(12, FrameCapture.HEIGHT);
        memory.setInt(16, LAYER_COUNT);
        memory.setInt(20, LAYER_BYTES);
        memory.setInt(24, PAYLOAD_BYTES);
        memory.setInt(28, SLOT_COUNT);
        memory.setInt(48, 0); // reserved; camera/image synchronization and delayed presentation are disabled
        atomicWrite(memory.share(56), 0L); // reserved; no displayed-frame timestamp feedback to camera
        atomicWrite(memory.share(40), 0L); // consumer heartbeat, Unix epoch milliseconds
        long epoch = (System.currentTimeMillis() << 20)
            ^ System.nanoTime()
            ^ (ProcessHandle.current().pid() << 32)
            ^ ThreadLocalRandom.current().nextLong();
        if (epoch == 0L) epoch = 1L;
        atomicWrite(memory.share(32), epoch);
        for (int slot = 0; slot < SLOT_COUNT; slot++) {
            atomicWrite(memory.share(slotOffset(slot)), 0L);
            atomicWrite(memory.share(slotOffset(slot) + 8L), 0L); // reserved capture timestamp (Unix ms)
        }
        // Ensure ordinary JNA memory writes complete before publishing the ready marker.
        VarHandle.fullFence();
        atomicWrite(memory, MAGIC_VERSION);
    }

    private static void publishLoop(Pointer memory, WinNT.HANDLE readyEvent) throws InterruptedException {
        long lastPublished = 0L;
        long rateWindowStartNs = System.nanoTime();
        int framesInWindow = 0;
        while (!Thread.currentThread().isInterrupted()) {
            FramePacket packet = LATEST.getAndSet(null); // atomically claim a completed buffer; newer frames replace queued stale ones
            if (packet == null) {
                LockSupport.parkNanos(10_000_000L); // 10 ms fallback; publish() unparks immediately
                if (Thread.currentThread().isInterrupted()) throw new InterruptedException();
                continue;
            }
            try {
                if (packet.sequence <= lastPublished) continue;
                int slot = (int) (packet.sequence % SLOT_COUNT);
                int slotBase = slotOffset(slot);
                long writingStamp = packet.sequence * 2L + 1L;
                long committedStamp = packet.sequence * 2L + 2L;
                atomicWrite(memory.share(slotBase), writingStamp);
                VarHandle.fullFence();
                atomicWrite(memory.share(slotBase + 8L), packet.captureTimeMs);
                // Slot-header bytes 16..63 are reserved. Camera and image timing are deliberately independent.
                memory.setFloat(slotBase + 16L, 0.0f);
                memory.setFloat(slotBase + 20L, 0.0f);
                memory.setFloat(slotBase + 24L, 0.0f);
                int payloadOffset = slotBase + SLOT_HEADER_BYTES;
                for (int layer = 0; layer < LAYER_COUNT; layer++) {
                    memory.write(payloadOffset + (long) layer * LAYER_BYTES,
                        packet.buffer.layers[layer], 0, LAYER_BYTES);
                }
                VarHandle.fullFence();
                atomicWrite(memory.share(slotBase), committedStamp);
                if (readyEvent != null && Pointer.nativeValue(readyEvent.getPointer()) != 0L) {
                    Kernel32.INSTANCE.SetEvent(readyEvent);
                }
                lastPublished = packet.sequence;
                framesInWindow++;

                long now = System.nanoTime();
                long elapsed = now - rateWindowStartNs;
                if (elapsed >= 5_000_000_000L) {
                    double fps = Math.round(framesInWindow * 1_000_000_000.0 / elapsed * 10.0) / 10.0;
                    RlMcBridgeClient.LOGGER.debug("RLMC shared-memory publish rate: {} frames/s; latest-frame ring is {} slots; buffer reuse enabled.", fps, SLOT_COUNT);
                    framesInWindow = 0;
                    rateWindowStartNs = now;
                }
            } finally {
                FrameCapture.releaseBuffer(packet.buffer);
            }
        }
    }

    /**
     * JNA cannot call InterlockedExchange64/InterlockedCompareExchange64 by name: on Windows
     * these are compiler intrinsics, not reliably exported Kernel32 procedures. Use Java 21's
     * atomic VarHandle access modes over a direct ByteBuffer backed by this exact native address.
     * All protocol offsets are 8-byte aligned, and Windows x64 guarantees aligned 64-bit loads
     * and stores are atomic. C++ consumers continue to use the MSVC Interlocked intrinsics.
     */
    private static long atomicRead(Pointer address) {
        ByteBuffer word = address.getByteBuffer(0, Long.BYTES);
        return (long) LONG_VIEW.getVolatile(word, 0);
    }

    private static void atomicWrite(Pointer address, long value) {
        ByteBuffer word = address.getByteBuffer(0, Long.BYTES);
        LONG_VIEW.setVolatile(word, 0, value);
    }

    private static int slotOffset(int slot) { return HEADER_BYTES + slot * SLOT_BYTES; }
    private static double round2(double value) { return Math.round(value * 100.0) / 100.0; }

    private static final class SharedMapping implements AutoCloseable {
        private final WinNT.HANDLE handle;
        private final Pointer view;
        private final WinNT.HANDLE readyEvent;
        private SharedMapping(WinNT.HANDLE handle, Pointer view, WinNT.HANDLE readyEvent) {
            this.handle = handle; this.view = view; this.readyEvent = readyEvent;
        }
        @Override public void close() {
            if (view != null) Kernel32.INSTANCE.UnmapViewOfFile(view);
            if (readyEvent != null && readyEvent.getPointer() != null && Pointer.nativeValue(readyEvent.getPointer()) != 0L) Kernel32.INSTANCE.CloseHandle(readyEvent);
            if (handle != null) Kernel32.INSTANCE.CloseHandle(handle);
        }
    }

    private static final class FramePacket {
        private final long sequence;
        private final long captureTimeMs;
        private final FrameCapture.CaptureBuffer buffer;
        private FramePacket(long sequence, long captureTimeMs, FrameCapture.CaptureBuffer buffer) {
            this.sequence = sequence;
            this.captureTimeMs = captureTimeMs;
            this.buffer = buffer;
        }
    }
}
