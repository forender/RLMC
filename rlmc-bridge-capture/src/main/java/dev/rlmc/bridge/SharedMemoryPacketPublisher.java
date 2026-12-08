package dev.rlmc.bridge;

import com.sun.jna.Pointer;
import com.sun.jna.platform.win32.Kernel32;
import com.sun.jna.platform.win32.WinBase;
import com.sun.jna.platform.win32.WinNT;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.VarHandle;
import java.util.Locale;
import java.util.concurrent.ThreadLocalRandom;

/**
 * One-message, acknowledged named-shared-memory mailbox. Application packets keep their original
 * protocol headers (including protocol magic/version); this class owns only the transport envelope.
 * The producer never overwrites a message until the Windows consumer has copied and acknowledged it.
 */
public final class SharedMemoryPacketPublisher implements AutoCloseable {
    public static final int TRANSPORT_VERSION = 1;
    public static final int HEADER_BYTES = 64;
    public static final int SLOT_HEADER_BYTES = 8;
    public static final int PAYLOAD_OFFSET = HEADER_BYTES + SLOT_HEADER_BYTES;
    public static final long CONSUMER_TIMEOUT_MS = 2000L;

    private static final VarHandle LONG_VIEW = MethodHandles.byteBufferViewVarHandle(long[].class, ByteOrder.LITTLE_ENDIAN);

    private final String mappingName;
    private final int protocolMagic;
    private final int capacityBytes;
    private final long magicVersion;
    private final int mappingBytes;
    private WinNT.HANDLE mappingHandle;
    private Pointer view;
    private long producerEpoch;
    private long observedConsumerSession;

    public SharedMemoryPacketPublisher(String mappingName, int protocolMagic, int capacityBytes) {
        if (mappingName == null || mappingName.isBlank()) throw new IllegalArgumentException("mappingName is required");
        if (capacityBytes <= 0) throw new IllegalArgumentException("capacityBytes must be positive");
        this.mappingName = mappingName;
        this.protocolMagic = protocolMagic;
        this.capacityBytes = capacityBytes;
        this.magicVersion = ((long) TRANSPORT_VERSION << 32) | (protocolMagic & 0xFFFF_FFFFL);
        long bytes = (long) PAYLOAD_OFFSET + capacityBytes;
        if (bytes > Integer.MAX_VALUE) throw new IllegalArgumentException("shared-memory mapping exceeds JNA size range");
        this.mappingBytes = (int) bytes;
    }

    public synchronized boolean openOrCreate() throws IOException {
        if (view != null) return true;
        if (!System.getProperty("os.name", "").toLowerCase(Locale.ROOT).contains("win"))
            throw new IOException("named shared memory transport requires Windows");
        if (com.sun.jna.Native.POINTER_SIZE != 8) throw new IOException("shared memory transport requires 64-bit Java");

        WinNT.HANDLE handle = Kernel32.INSTANCE.CreateFileMapping(
                WinBase.INVALID_HANDLE_VALUE, null, WinNT.PAGE_READWRITE, 0, mappingBytes, mappingName);
        if (handle == null || handle.getPointer() == null || Pointer.nativeValue(handle.getPointer()) == 0L)
            throw new IOException("CreateFileMapping failed; Win32 error=" + Kernel32.INSTANCE.GetLastError());
        Pointer mapped = Kernel32.INSTANCE.MapViewOfFile(handle, WinNT.FILE_MAP_ALL_ACCESS, 0, 0, mappingBytes);
        if (mapped == null || Pointer.nativeValue(mapped) == 0L) {
            int error = Kernel32.INSTANCE.GetLastError();
            Kernel32.INSTANCE.CloseHandle(handle);
            throw new IOException("MapViewOfFile failed; Win32 error=" + error);
        }
        mappingHandle = handle;
        view = mapped;
        initializeMapping();
        return true;
    }

    public boolean isOpen() { return view != null; }

    public synchronized boolean hasConsumer() {
        Pointer memory = view;
        if (memory == null || atomicRead(memory) != magicVersion) return false;
        long session = atomicRead(memory.share(56));
        long heartbeat = atomicRead(memory.share(48));
        long now = System.currentTimeMillis();
        return session != 0L && heartbeat != 0L && now >= heartbeat && now - heartbeat < CONSUMER_TIMEOUT_MS;
    }

    public synchronized long consumerSession() {
        return hasConsumer() ? atomicRead(view.share(56)) : 0L;
    }

    /** Returns true only after the consumer has safely copied and acknowledged this packet. */
    public synchronized boolean publish(byte[] packet, long timeoutMs) throws InterruptedException {
        Pointer memory = view;
        if (memory == null || packet == null || packet.length == 0 || packet.length > capacityBytes ||
                atomicRead(memory) != magicVersion || producerEpoch == 0L) return false;
        final long startedNs = System.nanoTime();
        final long epoch = producerEpoch;
        long session = 0L;
        while (!timedOut(startedNs, timeoutMs)) {
            atomicWrite(memory.share(40), System.currentTimeMillis());
            session = consumerSession();
            if (session != 0L) break;
            Thread.sleep(1L);
        }
        if (session == 0L) return false;

        long sequence;
        while (!timedOut(startedNs, timeoutMs)) {
            if (atomicRead(memory) != magicVersion || atomicRead(memory.share(16)) != epoch || consumerSession() != session)
                return false;
            atomicWrite(memory.share(40), System.currentTimeMillis());
            long produced = atomicRead(memory.share(24));
            long consumed = atomicRead(memory.share(32));
            if (consumed >= produced) {
                sequence = produced + 1L;
                memory.setInt(HEADER_BYTES, packet.length);
                memory.setInt(HEADER_BYTES + 4L, 0);
                memory.write(PAYLOAD_OFFSET, packet, 0, packet.length);
                VarHandle.fullFence();
                if (atomicRead(memory) != magicVersion || atomicRead(memory.share(16)) != epoch || consumerSession() != session)
                    return false;
                atomicWrite(memory.share(24), sequence);
                while (!timedOut(startedNs, timeoutMs)) {
                    atomicWrite(memory.share(40), System.currentTimeMillis());
                    if (atomicRead(memory) != magicVersion || atomicRead(memory.share(16)) != epoch || consumerSession() != session)
                        return false;
                    if (atomicRead(memory.share(32)) >= sequence) return true;
                    Thread.sleep(1L);
                }
                return false;
            }
            Thread.sleep(1L);
        }
        return false;
    }

    private void initializeMapping() {
        Pointer memory = view;
        atomicWrite(memory, 0L); // invalid until all metadata has been committed
        memory.setInt(8, HEADER_BYTES);
        memory.setInt(12, capacityBytes);
        producerEpoch = makeToken();
        atomicWrite(memory.share(16), producerEpoch);
        atomicWrite(memory.share(24), 0L);
        atomicWrite(memory.share(32), 0L);
        atomicWrite(memory.share(40), System.currentTimeMillis());
        atomicWrite(memory.share(48), 0L);
        atomicWrite(memory.share(56), 0L);
        memory.setInt(HEADER_BYTES, 0);
        memory.setInt(HEADER_BYTES + 4L, 0);
        VarHandle.fullFence();
        atomicWrite(memory, magicVersion); // low DWORD is exactly the original protocol magic
        observedConsumerSession = 0L;
    }

    private static boolean timedOut(long startedNs, long timeoutMs) {
        return System.nanoTime() - startedNs >= timeoutMs * 1_000_000L;
    }

    private static long makeToken() {
        long token = (System.currentTimeMillis() << 21) ^ System.nanoTime() ^
                (ProcessHandle.current().pid() << 32) ^ ThreadLocalRandom.current().nextLong();
        return token == 0L ? 1L : token;
    }

    private static long atomicRead(Pointer address) {
        ByteBuffer word = address.getByteBuffer(0, Long.BYTES);
        return (long) LONG_VIEW.getVolatile(word, 0);
    }

    private static void atomicWrite(Pointer address, long value) {
        ByteBuffer word = address.getByteBuffer(0, Long.BYTES);
        LONG_VIEW.setVolatile(word, 0, value);
    }

    @Override public synchronized void close() {
        Pointer memory = view;
        view = null;
        if (memory != null) Kernel32.INSTANCE.UnmapViewOfFile(memory);
        WinNT.HANDLE handle = mappingHandle;
        mappingHandle = null;
        if (handle != null) Kernel32.INSTANCE.CloseHandle(handle);
        producerEpoch = 0L;
        observedConsumerSession = 0L;
    }
}
