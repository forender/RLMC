package dev.rlmc.bridge;

import dev.rlmc.bridge.mixin.MouseHandlerInputAccessor;
import dev.rlmc.bridge.mixin.GameRendererFovInvoker;

import net.fabricmc.fabric.api.client.networking.v1.ClientPlayNetworking;
import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.screens.Screen;
import net.minecraft.client.gui.GuiGraphics;
import net.minecraft.util.Mth;
import net.minecraft.client.input.CharacterEvent;
import net.minecraft.client.input.KeyEvent;
import net.minecraft.client.input.MouseButtonEvent;
import net.minecraft.client.input.MouseButtonInfo;
import net.minecraft.client.KeyMapping;
import com.mojang.blaze3d.platform.InputConstants;
import net.minecraft.world.level.Level;
import dev.rlmc.bridge.mixin.KeyboardHandlerInputInvoker;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import java.util.Locale;
import java.util.HashMap;
import java.util.Map;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicLong;
import java.util.concurrent.atomic.AtomicReference;
import java.util.concurrent.ConcurrentLinkedQueue;
import java.util.concurrent.ConcurrentHashMap;

/** Localhost-only Rocket League <-> Minecraft pose/command bridge. */
public final class BridgeTcpClient {
    private static final String HOST = "127.0.0.1";
    private static final int PORT = 31416;
    private record PoseSnapshot(long sequence, String line) {}
    private static final AtomicReference<PoseSnapshot> LATEST_POSE = new AtomicReference<>();
    private static final AtomicLong NEXT_POSE_SEQUENCE = new AtomicLong(0L);
    // Minecraft explosion notifications share the established pose socket. A bounded queue
    // avoids dropping a burst of TNT chain reactions while keeping the socket writer single-owner.
    private static final ConcurrentLinkedQueue<String> OUTBOUND_EVENTS = new ConcurrentLinkedQueue<>();
    private static final AtomicInteger OUTBOUND_EVENT_COUNT = new AtomicInteger();
    private static final int MAX_OUTBOUND_EVENTS = 128;
    private static final Map<String, RlmcCarStatePayload> LATEST_SERVER_CAR_STATES = new ConcurrentHashMap<>();
    private static final Map<String, RlmcSteveRolePayload> LATEST_SERVER_STEVE_ROLES = new ConcurrentHashMap<>();

    // The native collector sends generic physical Windows keys (VK:scan) and mouse buttons.
    // It contains no game actions: this client resolves every physical key against actual
    // Minecraft InputConstants keys, and KeyMapping.set/click applies the user's current binds.
    // Future Steve interactions should be implemented as normal Minecraft key mappings/actions,
    // not added to the native collector.
    private static final AtomicReference<String> PHYSICAL_KEYS = new AtomicReference<>("");
    private static final AtomicInteger MOUSE_BUTTON_MASK = new AtomicInteger();
    private static boolean externalMouseMirrorActive; // client-thread only; never overrides normal focused Minecraft input.
    private static final AtomicInteger PENDING_MOUSE_DX = new AtomicInteger();
    private static final AtomicInteger PENDING_MOUSE_DY = new AtomicInteger();
    private static final AtomicInteger PENDING_WHEEL_Y = new AtomicInteger();
    private static final AtomicInteger PENDING_WHEEL_X = new AtomicInteger();
    private static final ConcurrentLinkedQueue<ExternalScreenEvent> SCREEN_EVENTS = new ConcurrentLinkedQueue<>();
    // Mouse button edges have their own queue so keyboard/text bursts cannot evict LMB/RMB events.
    // Both queues share sequence numbers and are merged in order on the Minecraft client thread.
    private static final ConcurrentLinkedQueue<ExternalScreenEvent> MOUSE_BUTTON_EVENTS = new ConcurrentLinkedQueue<>();
    private static final AtomicLong NEXT_SCREEN_EVENT_SEQUENCE = new AtomicLong();
    private static final AtomicInteger SCREEN_EVENT_COUNT = new AtomicInteger();
    private static final int MAX_SCREEN_EVENTS = 1024;
    private static volatile int previousMouseMask;
    // Owned exclusively by the Minecraft client thread. The map lets us release keys if the
    // native collector disconnects or is paused while a key is held down.
    private static final Map<String, KeyEvent> EXTERNAL_PRESSED_KEYS = new HashMap<>();

    private static volatile boolean started;
    private static Integer savedUserFov = null;
    private static int appliedMinecraftFov = -1;
    private static volatile boolean connected;
    private static volatile boolean externalInputMode;
    private static volatile long lastExternalInputMs;
    private static volatile boolean inputKeysApplied;
    private static volatile float lastSentEffectiveVerticalFov = Float.NaN;
    private static volatile double lastSentEffectiveFovAspect = -1.0;
    private static volatile long lastEffectiveFovSendMs;
    private static Screen lastTrackedScreen;
    private static boolean lastGuiStateSent;
    private static double virtualMouseX;
    private static double virtualMouseY;
    private static boolean virtualMouseInitialized;
    // Accessed only on the Minecraft client thread; used to suppress the opener key's own text.
    private static String dropCharacterFromKey = null;

    private BridgeTcpClient() {}

    public static boolean isConnected() {
        return connected;
    }

    public static boolean isExternalInputMode() {
        return externalInputMode;
    }

    public static int getExternalMouseButtonMask() {
        return MOUSE_BUTTON_MASK.get();
    }

    /**
     * Returns the authoritative held-LMB state for vanilla's continuous mining loop.
     * Minecraft may report no focused OS window while Rocket League owns input, so its
     * normal focus-gated `continueAttack` argument can be false even though the native
     * router is delivering a fresh physical LMB hold. This override is strictly scoped
     * to External Steve mode and becomes false on release, stale input, GUI, death or
     * loss of the Minecraft world/game mode.
     */
    public static boolean shouldContinueExternalMining(Minecraft client) {
        if (!externalInputMode || client == null || client.player == null || client.level == null ||
                client.gameMode == null || client.screen != null || !client.player.isAlive() ||
                isExternalInputStale()) {
            return false;
        }
        return (MOUSE_BUTTON_MASK.get() & 0x01) != 0;
    }

    public static long getExternalInputAgeMs() {
        long last = lastExternalInputMs;
        return last == 0L ? -1L : Math.max(0L, System.currentTimeMillis() - last);
    }

    /** Forward one server-authoritative Minecraft explosion to the local Rocket League plugin. */
    public static void queueExplosion(double x, double y, double z, float radius) {
        if (!connected || !Double.isFinite(x) || !Double.isFinite(y) || !Double.isFinite(z) ||
                !Float.isFinite(radius) || radius < 0.1f || radius > 32.0f ||
                Math.abs(x) > 30_000_000.0 || Math.abs(y) > 30_000_000.0 || Math.abs(z) > 30_000_000.0) return;
        String event = String.format(Locale.ROOT, "EXPLOSION %.6f %.6f %.6f %.3f\n", x, y, z, radius);
        queueOutboundEvent(event);
    }

    /** Forward a Minecraft player swing, with weapon damage and Knockback enchant level. */
    public static void queueSteveAttack(double x, double y, double z,
                                        double dx, double dy, double dz,
                                        float damage, int knockbackLevel, int entityId) {
        if (!connected || !Double.isFinite(x) || !Double.isFinite(y) || !Double.isFinite(z) ||
                !Double.isFinite(dx) || !Double.isFinite(dy) || !Double.isFinite(dz) ||
                !Float.isFinite(damage) || damage <= 0.0f || Math.abs(x) > 30_000_000.0 ||
                Math.abs(y) > 30_000_000.0 || Math.abs(z) > 30_000_000.0) return;
        String event = String.format(Locale.ROOT,
                "STEVE_ATTACK %.6f %.6f %.6f %.6f %.6f %.6f %.3f %d %d\n",
                x, y, z, dx, dy, dz, damage, Math.max(0, Math.min(10, knockbackLevel)), entityId);
        queueOutboundEvent(event);
    }

    /** Report an active 1.21.11 kinetic-spear thrust separately from a normal swing. */
    public static void queueSteveSpearAttack(double x, double y, double z,
                                             double dx, double dy, double dz,
                                             float damage, int knockbackLevel, int entityId,
                                             float kineticDamageMultiplier,
                                             float attackerForwardSpeedBlocksPerSecond) {
        if (!connected || !Double.isFinite(x) || !Double.isFinite(y) || !Double.isFinite(z) ||
                !Double.isFinite(dx) || !Double.isFinite(dy) || !Double.isFinite(dz) ||
                !Float.isFinite(damage) || damage <= 0.0f ||
                !Float.isFinite(kineticDamageMultiplier) || !Float.isFinite(attackerForwardSpeedBlocksPerSecond) ||
                Math.abs(x) > 30_000_000.0 || Math.abs(y) > 30_000_000.0 || Math.abs(z) > 30_000_000.0) return;
        String event = String.format(Locale.ROOT,
                "STEVE_SPEAR %.6f %.6f %.6f %.6f %.6f %.6f %.3f %d %d %.4f %.4f\n",
                x, y, z, dx, dy, dz, damage, Math.max(0, Math.min(10, knockbackLevel)), entityId,
                Math.max(0.0f, Math.min(16.0f, kineticDamageMultiplier)),
                Math.max(-100.0f, Math.min(100.0f, attackerForwardSpeedBlocksPerSecond)));
        queueOutboundEvent(event);
    }

    /**
     * Send one moving arrow segment. The Rocket League side intersects the segment against its
     * ball/car geometry, so Minecraft arrows can affect RL objects even though those objects are
     * not Minecraft entities. Segment samples come from loaded arrow entities across all players.
     */
    public static void queueArrowProjectile(double fromX, double fromY, double fromZ,
                                            double toX, double toY, double toZ,
                                            float damage, int shooterEntityId, int projectileEntityId) {
        if (!connected || !Double.isFinite(fromX) || !Double.isFinite(fromY) || !Double.isFinite(fromZ) ||
                !Double.isFinite(toX) || !Double.isFinite(toY) || !Double.isFinite(toZ) ||
                !Float.isFinite(damage) || damage <= 0.0f ||
                Math.abs(fromX) > 30_000_000.0 || Math.abs(fromY) > 30_000_000.0 || Math.abs(fromZ) > 30_000_000.0 ||
                Math.abs(toX) > 30_000_000.0 || Math.abs(toY) > 30_000_000.0 || Math.abs(toZ) > 30_000_000.0) return;
        String event = String.format(Locale.ROOT,
                "ARROW %.6f %.6f %.6f %.6f %.6f %.6f %.3f %d %d\n",
                fromX, fromY, fromZ, toX, toY, toZ, Math.max(0.1f, Math.min(100.0f, damage)),
                shooterEntityId, projectileEntityId);
        queueOutboundEvent(event);
    }

    private static void queueOutboundEvent(String event) {
        OUTBOUND_EVENTS.offer(event);
        int queued = OUTBOUND_EVENT_COUNT.incrementAndGet();
        while (queued > MAX_OUTBOUND_EVENTS) {
            if (OUTBOUND_EVENTS.poll() != null) queued = OUTBOUND_EVENT_COUNT.decrementAndGet();
            else break;
        }
    }

    private static void clearOutboundEvents() {
        OUTBOUND_EVENTS.clear();
        OUTBOUND_EVENT_COUNT.set(0);
    }

    public static synchronized void start() {
        if (started) return;
        started = true;
        Thread thread = new Thread(BridgeTcpClient::run, "RL-MC-Pose-TCP");
        thread.setDaemon(true);
        thread.start();
    }

    /** Process remote key events before vanilla consumes key mappings in this game tick. */
    public static void beginClientTick(Minecraft client) {
        if (client == null) return;
        applyExternalKeyState(client); // Mouse buttons only; keyboard presses use KeyboardHandler.
        processExternalScreenEvents(client);
        // Detect screens opened by injected key events before consuming this tick's pointer delta.
        // Otherwise END_CLIENT_TICK would reinitialize the cursor and discard the first movement.
        syncExternalGuiState(client);
        // GUI cursor deltas are consumed during screen rendering (frame cadence), not only on
        // the 20 Hz client tick. Button events still drain pending deltas immediately before clicks.
        if (!externalInputMode || isExternalInputStale()) releaseExternalKeyEvents(client);
        syncVanillaMouseHeldState(client);
        MiningDiagnostics.onClientTick(client);
    }

    /** End-of-tick GUI feedback, wheel delivery, and camera-pose capture. */
    public static void tick(Minecraft client) {
        if (client == null) return;
        // Sprint/FOV are not synthesized on the Rocket League side. Minecraft sends its actual
        // effective render FOV back from capturePose() after vanilla applies FOV effects.
        // Feedback after vanilla keybind handling tells the collector when T opened chat.
        syncExternalGuiState(client);
        processExternalWheel(client);
    }

    /** Called once at render tail. This is the only Minecraft-to-Rocket-League pose sampler. */
    public static void capturePose(Minecraft client, float partialTick) {
        if (client == null || client.player == null || client.level == null) {
            LATEST_POSE.set(null);
            return;
        }
        var player = client.player;
        var camera = client.gameRenderer.getMainCamera();
        var cameraPos = camera.position();
        double groundY = MinecraftVisualTcpClient.ARENA_GROUND_Y;
        // Position/yaw/pitch are transmitted as-is with no prediction/interpolation.
        // RL provides only the base FOV; the current effective FOV is sampled from vanilla's
        // actual GameRenderer calculation (sprint, effects and partial tick included) and sent back.
        if (connected && client.getWindow() != null) {
            try {
                float effectiveVerticalFov = ((GameRendererFovInvoker) (Object) client.gameRenderer)
                        .rlmc$invokeGetFov(camera, partialTick, true);
                int width = client.getWindow().getWidth();
                int height = client.getWindow().getHeight();
                if (Double.isFinite(effectiveVerticalFov) && effectiveVerticalFov >= 20.0 && effectiveVerticalFov <= 150.0 && width > 0 && height > 0) {
                    double aspect = (double) width / (double) height;
                    long now = System.currentTimeMillis();
                    boolean changed = !Float.isFinite(lastSentEffectiveVerticalFov) ||
                            Math.abs(effectiveVerticalFov - lastSentEffectiveVerticalFov) >= 0.05 ||
                            Math.abs(aspect - lastSentEffectiveFovAspect) >= 0.001;
                    boolean heartbeatDue = now - lastEffectiveFovSendMs >= 250L;
                    if (changed || heartbeatDue) {
                        queueOutboundEvent(String.format(Locale.ROOT, "MC_FOV_V %.4f %.6f\n", effectiveVerticalFov, aspect));
                        lastSentEffectiveVerticalFov = (float) effectiveVerticalFov;
                        lastSentEffectiveFovAspect = aspect;
                        lastEffectiveFovSendMs = now;
                    }
                }
            } catch (Throwable error) {
                // A missing invoker/mapping should be visible in diagnostics; keep pose transport alive.
                if (lastEffectiveFovSendMs == 0L) {
                    lastEffectiveFovSendMs = System.currentTimeMillis();
                    RlMcBridgeClient.LOGGER.error("Could not sample Minecraft's effective render FOV; pose transport remains active.", error);
                }
            }
        }
        String line = String.format(Locale.ROOT,
                "POSE %.6f %.6f %.6f %.6f %.5f %.5f %.5f\n",
                cameraPos.x, player.getY(), cameraPos.z, cameraPos.y, groundY,
                camera.yRot(), camera.xRot());
        PoseSnapshot previous = LATEST_POSE.get();
        if (previous == null || !previous.line().equals(line)) {
            long nextSequence = NEXT_POSE_SEQUENCE.incrementAndGet();
            // Sequence and payload are one immutable atomic snapshot: the socket writer cannot
            // pair an old string with a new sequence and accidentally skip a camera movement.
            LATEST_POSE.set(new PoseSnapshot(nextSequence, line));
        }
    }

    /** A batch of relative mouse movement passed into Minecraft's own MouseHandler. */
    public record MouseDelta(double dx, double dy) {}

    /**
     * Drain raw deltas for MouseHandlerMixin. Minecraft applies these through its normal
     * turnPlayer path, preserving the player's current sensitivity, invert-Y and smooth-camera options.
     */
    public static MouseDelta consumeExternalMouseDelta(boolean allowLook) {
        if (!externalInputMode || !allowLook || isExternalInputStale()) {
            PENDING_MOUSE_DX.set(0);
            PENDING_MOUSE_DY.set(0);
            return new MouseDelta(0.0, 0.0);
        }
        int dx = PENDING_MOUSE_DX.getAndSet(0);
        int dy = PENDING_MOUSE_DY.getAndSet(0);
        return new MouseDelta(dx, dy);
    }

    /** Called by the native collector thread; only copies primitive data and never touches Minecraft objects. */
    public static void acceptExternalInput(String keyTokens, int mouseButtons, int dx, int dy) {
        PHYSICAL_KEYS.set(keyTokens == null ? "" : keyTokens);
        int newMouseMask = mouseButtons & 0x1f;
        int previousMask = MOUSE_BUTTON_MASK.getAndSet(newMouseMask);
        if (previousMask != newMouseMask) {
            MiningDiagnostics.onPhysicalMouseMaskChanged(previousMask, newMouseMask);
        }
        int clampedDx = clampMouseDelta(dx);
        int clampedDy = clampMouseDelta(dy);
        PENDING_MOUSE_DX.addAndGet(clampedDx);
        PENDING_MOUSE_DY.addAndGet(clampedDy);
        lastExternalInputMs = System.currentTimeMillis();
    }

    /** GLFW-compatible action: 0 release, 1 press, 2 repeat. */
    public static void acceptExternalScreenKey(int vk, int scan, int action, int modifiers) {
        if (action < 0 || action > 2) return;
        queueScreenEvent(new ExternalScreenEvent(1, vk, scan, action, modifiers));
    }

    public static void acceptExternalChar(int codePoint, int modifiers, int sourceVk, int sourceScan) {
        if (codePoint >= 0x20 && codePoint != 0x7F && Character.isValidCodePoint(codePoint)) {
            // a=code point, b=source Windows VK, c=source scan code, d=modifiers
            queueScreenEvent(new ExternalScreenEvent(2, codePoint, sourceVk, sourceScan, modifiers));
        }
    }

    public static void acceptExternalMouseButton(int button, boolean down) {
        if (button >= 0 && button < 5 && externalInputMode) {
            MOUSE_BUTTON_EVENTS.offer(new ExternalScreenEvent(3, button, down ? 1 : 0, 0, 0));
        }
    }

    /** Preserve protocol ordering while releasing stale Minecraft key/mouse state after Ctrl+Shift+F8. */
    public static void acceptExternalRouterReset() {
        if (externalInputMode) {
            RlMcBridgeClient.LOGGER.info("[RLMC-MINING] router-reset received from native input transport; current physicalMask=0x{}",
                    Integer.toHexString(MOUSE_BUTTON_MASK.get()));
            MOUSE_BUTTON_EVENTS.offer(new ExternalScreenEvent(4, 0, 0, 0, 0));
        }
    }

    public static void acceptExternalWheel(int delta, boolean horizontal) {
        if (!externalInputMode || delta == 0) return;
        if (horizontal) PENDING_WHEEL_X.addAndGet(Math.max(-2400, Math.min(2400, delta)));
        else PENDING_WHEEL_Y.addAndGet(Math.max(-2400, Math.min(2400, delta)));
    }

    private static void queueScreenEvent(ExternalScreenEvent event) {
        if (!externalInputMode) return;
        if (SCREEN_EVENT_COUNT.incrementAndGet() > MAX_SCREEN_EVENTS) {
            SCREEN_EVENT_COUNT.decrementAndGet();
            return;
        }
        SCREEN_EVENTS.offer(event);
    }

    /** Called on Minecraft's render thread when the mouse moves while a screen/chat is open. */
    public static void updateExternalCursor(Minecraft client, double dx, double dy) {
        if (client == null || client.screen == null || !externalInputMode) return;
        ensureVirtualMouse(client);
        double scaleX = (double) client.getWindow().getGuiScaledWidth() / FrameCapture.WIDTH;
        double scaleY = (double) client.getWindow().getGuiScaledHeight() / FrameCapture.HEIGHT;
        double scaledDx = dx * scaleX;
        double scaledDy = dy * scaleY;
        virtualMouseX = clamp(virtualMouseX + scaledDx, 0.0, Math.max(0.0, client.getWindow().getGuiScaledWidth() - 1.0));
        virtualMouseY = clamp(virtualMouseY + scaledDy, 0.0, Math.max(0.0, client.getWindow().getGuiScaledHeight() - 1.0));
        client.screen.mouseMoved(virtualMouseX, virtualMouseY);
        int buttons = MOUSE_BUTTON_MASK.get();
        for (int button = 0; button < 5; button++) {
            if ((buttons & (1 << button)) != 0) {
                MouseButtonEvent dragEvent = new MouseButtonEvent(
                        virtualMouseX, virtualMouseY, new MouseButtonInfo(button, 0));
                client.screen.mouseDragged(dragEvent, scaledDx, scaledDy);
            }
        }
    }

    /** Process GUI mouse motion independently of GLFW focus, using the virtual cursor coordinates. */
    public static void processExternalScreenMouseForRender(Minecraft client) {
        // Do not discard player-look deltas when no GUI is open: MouseHandlerMixin consumes
        // them through vanilla's turnPlayer path. A stale stream is ignored by normal expiry.
        if (client == null || !externalInputMode || isExternalInputStale() || client.screen == null) return;
        int dx = PENDING_MOUSE_DX.getAndSet(0);
        int dy = PENDING_MOUSE_DY.getAndSet(0);
        if (dx != 0 || dy != 0) {
            updateExternalCursor(client, dx, dy);
        }
    }

    public static boolean shouldUseVirtualCursor(Minecraft client) {
        return client != null && externalInputMode && client.screen != null
                && !client.isWindowActive() && !isExternalInputStale() && virtualMouseInitialized;
    }

    public static int virtualCursorX() { return (int) Math.round(virtualMouseX); }
    public static int virtualCursorY() { return (int) Math.round(virtualMouseY); }

    /** Render an unmistakable software cursor because the OS cursor belongs to Rocket League. */
    public static void renderVirtualCursor(GuiGraphics graphics) {
        int x = virtualCursorX();
        int y = virtualCursorY();
        // 14-row arrow, black outline and white interior. Simple filled rectangles avoid
        // coupling the cursor to the current Minecraft font or texture atlas.
        int[] widths = {1,2,3,4,5,6,7,8,9,8,7,6,5,4};
        int[] offsets = {0,0,0,0,0,0,0,0,0,1,2,3,4,5};
        for (int row = 0; row < widths.length; row++) {
            graphics.fill(x + offsets[row], y + row, x + offsets[row] + widths[row], y + row + 1, 0xFF101010);
        }
        for (int row = 1; row < 8; row++) {
            graphics.fill(x + 1, y + row, x + row + 1, y + row + 1, 0xFFF8F8F8);
        }
        for (int row = 9; row < 13; row++) {
            int left = offsets[row] + 1;
            int right = offsets[row] + widths[row] - 1;
            if (right > left) graphics.fill(x + left, y + row, x + right, y + row + 1, 0xFFF8F8F8);
        }
    }

    private static void syncExternalGuiState(Minecraft client) {
        Screen screen = client == null ? null : client.screen;
        if (screen != lastTrackedScreen) {
            if (screen != null) {
                virtualMouseInitialized = false;
                ensureVirtualMouse(client);
                screen.mouseMoved(virtualMouseX, virtualMouseY);
            }
            lastTrackedScreen = screen;
        }
        boolean open = externalInputMode && screen != null;
        if (open != lastGuiStateSent) {
            InputTcpServer.setGuiOpen(open);
            lastGuiStateSent = open;
        }
    }

    private static void ensureVirtualMouse(Minecraft client) {
        if (client == null || virtualMouseInitialized) return;
        virtualMouseX = Math.max(0, client.getWindow().getGuiScaledWidth() / 2.0);
        virtualMouseY = Math.max(0, client.getWindow().getGuiScaledHeight() / 2.0);
        virtualMouseInitialized = true;
    }

    /**
     * Minecraft's in-world mining loop also polls MouseHandler's private pressed flags. A
     * KeyMapping edge alone starts one swing but does not keep destroy-progress active while the
     * operating-system focus belongs to Rocket League. Mirror the collector's held state each tick.
     */
    private static void syncVanillaMouseHeldState(Minecraft client) {
        if (client == null || client.mouseHandler == null) return;
        MouseHandlerInputAccessor mouse = (MouseHandlerInputAccessor) (Object) client.mouseHandler;
        if (!externalInputMode) {
            // F6 disables the router: release only a state that this bridge previously owned.
            // Do not write false every tick during ordinary focused Minecraft play, or vanilla
            // cannot preserve physical held buttons between its native mouse callbacks.
            if (externalMouseMirrorActive) {
                mouse.rlmc$setLeftPressed(false);
                mouse.rlmc$setRightPressed(false);
                mouse.rlmc$setMiddlePressed(false);
                externalMouseMirrorActive = false;
            }
            return;
        }
        externalMouseMirrorActive = true;
        int mask = !isExternalInputStale() && client.screen == null
                ? (MOUSE_BUTTON_MASK.get() & 0x07) : 0;
        mouse.rlmc$setLeftPressed((mask & 0x01) != 0);
        mouse.rlmc$setRightPressed((mask & 0x02) != 0);
        mouse.rlmc$setMiddlePressed((mask & 0x04) != 0);
    }

    private static void processExternalScreenEvents(Minecraft client) {
        if (client == null) return;
        if (!externalInputMode || isExternalInputStale()) {
            SCREEN_EVENTS.clear();
            MOUSE_BUTTON_EVENTS.clear();
            SCREEN_EVENT_COUNT.set(0);
            releaseExternalKeyEvents(client);
            return;
        }

        KeyboardHandlerInputInvoker keyboard = (KeyboardHandlerInputInvoker) client.keyboardHandler;
        long windowPointer = client.getWindow().handle();
        ExternalScreenEvent event;
        // A stale or accumulated event burst must never monopolize a client frame. The input
        // transport is 120 Hz and normal operation stays far below this budget. Mouse button
        // edges are stored separately, then merged with key/text events by sequence so typing
        // cannot starve or drop LMB/RMB while preserving event order for screens.
        int processedEvents = 0;
        while (processedEvents < 128) {
            ExternalScreenEvent screenHead = SCREEN_EVENTS.peek();
            ExternalScreenEvent mouseHead = MOUSE_BUTTON_EVENTS.peek();
            if (screenHead == null && mouseHead == null) break;
            boolean fromMouseQueue = mouseHead != null &&
                    (screenHead == null || mouseHead.sequence() < screenHead.sequence());
            event = fromMouseQueue ? MOUSE_BUTTON_EVENTS.poll() : SCREEN_EVENTS.poll();
            if (event == null) continue;
            processedEvents++;
            if (!fromMouseQueue) SCREEN_EVENT_COUNT.decrementAndGet();
            switch (event.type) {
                case 1 -> {
                    int glfwKey = windowsVkToGlfw(event.a);
                    if (glfwKey < 0) continue;
                    KeyEvent keyEvent = new KeyEvent(glfwKey, event.b, event.d);
                    String keyId = event.a + ":" + event.b;
                    if (dropCharacterFromKey != null && !dropCharacterFromKey.equals(keyId))
                        dropCharacterFromKey = null;
                    Screen before = client.screen;
                    // Use exactly the same path as GLFW so Minecraft key binds, ChatScreen,
                    // Enter, Escape, Backspace and modifier handling remain vanilla-owned.
                    keyboard.rlmc$invokeKeyPress(windowPointer, event.c, keyEvent);
                    if (event.c == 1 && before == null && client.screen != null)
                        dropCharacterFromKey = keyId;
                    if (event.c == 0) EXTERNAL_PRESSED_KEYS.remove(keyId);
                    else EXTERNAL_PRESSED_KEYS.put(keyId, keyEvent);
                }
                case 2 -> {
                    String sourceKeyId = event.b + ":" + event.c;
                    if (sourceKeyId.equals(dropCharacterFromKey)) {
                        dropCharacterFromKey = null;
                        continue;
                    }
                    // Text is queued independent of the native GUI-open roundtrip; when the
                    // user types quickly after T, the GUI state packet may still be in flight.
                    // Vanilla safely ignores character input when no screen is open.
                    keyboard.rlmc$invokeCharTyped(windowPointer, new CharacterEvent(event.a, event.d));
                }
                case 4 -> {
                    resetExternalInputStateForRouterToggle(client);
                    MiningDiagnostics.onRouterResetApplied(client);
                }
                case 3 -> {
                    Screen screen = client.screen;
                    if (screen == null) {
                        // A quick click can be fully pressed/released between two 120 Hz INPUT
                        // samples. The held-state mask alone then never observes the down edge, and
                        // KeyMapping.set() does not increment clickCount. Preserve every ordered
                        // MBUTTON edge: click() queues the vanilla one-shot action, while set() keeps
                        // hold-to-use items (including spear charge) consistent with the physical state.
                        int button = event.a;
                        InputConstants.Key key = InputConstants.Type.MOUSE.getOrCreate(button);
                        if (event.b != 0) {
                            KeyMapping.click(key);
                            KeyMapping.set(key, true);
                        } else {
                            KeyMapping.set(key, false);
                        }
                        if (button == 0) MiningDiagnostics.onMouseButtonEvent(client, event.b != 0, "in-world");
                        continue;
                    }
                    if (!virtualMouseInitialized) ensureVirtualMouse(client);
                    // A movement packet can arrive after START_CLIENT_TICK has already drained
                    // mouse deltas, while its button event is already queued. Drain once more
                    // before clicking so the click uses the new cursor position, not last tick's.
                    if (!isExternalInputStale()) {
                        int dx = PENDING_MOUSE_DX.getAndSet(0);
                        int dy = PENDING_MOUSE_DY.getAndSet(0);
                        if (dx != 0 || dy != 0) {
                            updateExternalCursor(client, dx, dy);
                        }
                    }
                    int button = event.a;
                    MouseButtonEvent mouseEvent = new MouseButtonEvent(
                            virtualMouseX, virtualMouseY, new MouseButtonInfo(button, 0));
                    if (event.b != 0) screen.mouseClicked(mouseEvent, false);
                    else screen.mouseReleased(mouseEvent);
                    if (button == 0) MiningDiagnostics.onMouseButtonEvent(client, event.b != 0, "screen");
                }
                default -> { }
            }
        }
    }

    /**
     * A Ctrl+Shift+F8 pause may straddle an LMB down/up edge. Release only state owned by the
     * external router, retain the current screen/cursor and let following ordered events establish
     * the fresh state. Do not clear MOUSE_BUTTON_MASK: the latest INPUT heartbeat is authoritative.
     */
    private static void resetExternalInputStateForRouterToggle(Minecraft client) {
        if (client == null) return;
        releaseExternalKeyEvents(client);
        releaseInjectedKeys(client);
        PENDING_MOUSE_DX.set(0);
        PENDING_MOUSE_DY.set(0);
        PENDING_WHEEL_X.set(0);
        PENDING_WHEEL_Y.set(0);
        if (client.mouseHandler != null) {
            MouseHandlerInputAccessor mouse = (MouseHandlerInputAccessor) (Object) client.mouseHandler;
            mouse.rlmc$setLeftPressed(false);
            mouse.rlmc$setRightPressed(false);
            mouse.rlmc$setMiddlePressed(false);
        }
        externalMouseMirrorActive = externalInputMode;
        lastExternalInputMs = System.currentTimeMillis();
        dropCharacterFromKey = null;
        RlMcBridgeClient.LOGGER.info(
                "Input Router toggle reset: released stale synthetic key/mouse states; next physical button edge is armed.");
    }

    /** Release every synthetic key through vanilla if the input helper loses its connection. */
    private static void releaseExternalKeyEvents(Minecraft client) {
        if (client == null || EXTERNAL_PRESSED_KEYS.isEmpty()) return;
        KeyboardHandlerInputInvoker keyboard = (KeyboardHandlerInputInvoker) client.keyboardHandler;
        long windowPointer = client.getWindow().handle();
        for (KeyEvent event : EXTERNAL_PRESSED_KEYS.values()) {
            keyboard.rlmc$invokeKeyPress(windowPointer, 0, event);
        }
        EXTERNAL_PRESSED_KEYS.clear();
    }

    private static void processExternalWheel(Minecraft client) {
        if (client == null || !externalInputMode || isExternalInputStale()) {
            PENDING_WHEEL_X.set(0);
            PENDING_WHEEL_Y.set(0);
            return;
        }
        int rawY = PENDING_WHEEL_Y.getAndSet(0);
        int rawX = PENDING_WHEEL_X.getAndSet(0);
        Screen screen = client.screen;
        if (screen != null) {
            ensureVirtualMouse(client);
            double horizontal = rawX / 120.0;
            double vertical = rawY / 120.0;
            if (horizontal != 0.0 || vertical != 0.0) screen.mouseScrolled(virtualMouseX, virtualMouseY, horizontal, vertical);
        } else if (client.player != null) {
            int steps = rawY / 120;
            int remainder = rawY - steps * 120;
            if (remainder != 0) PENDING_WHEEL_Y.addAndGet(remainder);
            if (steps != 0) {
                var inventory = client.player.getInventory();
                inventory.setSelectedSlot(Math.floorMod(inventory.getSelectedSlot() - steps, 9));
            }
        }
    }

    private static double clamp(double value, double min, double max) {
        return Math.max(min, Math.min(max, value));
    }

    private record ExternalScreenEvent(long sequence, int type, int a, int b, int c, int d) {
        private ExternalScreenEvent(int type, int a, int b, int c, int d) {
            this(NEXT_SCREEN_EVENT_SEQUENCE.incrementAndGet(), type, a, b, c, d);
        }
    }

    public static void clearExternalInput(Minecraft client) {
        PHYSICAL_KEYS.set("");
        MOUSE_BUTTON_MASK.set(0);
        PENDING_MOUSE_DX.set(0);
        PENDING_MOUSE_DY.set(0);
        PENDING_WHEEL_X.set(0);
        PENDING_WHEEL_Y.set(0);
        SCREEN_EVENTS.clear();
        MOUSE_BUTTON_EVENTS.clear();
        SCREEN_EVENT_COUNT.set(0);
        releaseExternalKeyEvents(client);
        lastGuiStateSent = false;
        lastTrackedScreen = null;
        virtualMouseInitialized = false;
        dropCharacterFromKey = null;
        InputTcpServer.setGuiOpen(false);
        lastExternalInputMs = 0L;
        releaseInjectedKeys(client);
    }

    private static int clampMouseDelta(int delta) {
        return Math.max(-2000, Math.min(2000, delta));
    }

    private static boolean isExternalInputStale() {
        long last = lastExternalInputMs;
        return last == 0L || System.currentTimeMillis() - last > 250L;
    }

    private static void applyExternalKeyState(Minecraft client) {
        if (client == null || client.options == null) return;

        if (!externalInputMode || client.player == null || isExternalInputStale()) {
            if (inputKeysApplied) releaseInjectedKeys(client);
            return;
        }

        // Reconcile all five mouse KeyMappings each client tick while the external router owns
        // input. Edge-only mirroring can permanently lose LMB when Ctrl+Shift+F8 toggles between
        // the physical DOWN and UP edges; after ROUTER_RESET previousMouseMask is deliberately
        // zeroed, so the latest physical mask must be re-applied even without a new button edge.
        int mouseMask = client.screen == null ? MOUSE_BUTTON_MASK.get() & 0x1f : 0;
        for (int button = 0; button < 5; button++) {
            int bit = 1 << button;
            KeyMapping.set(InputConstants.Type.MOUSE.getOrCreate(button), (mouseMask & bit) != 0);
        }
        previousMouseMask = mouseMask;
        inputKeysApplied = true;
    }

    private static void releaseInjectedKeys(Minecraft client) {
        int held = previousMouseMask;
        for (int button = 0; button < 5; button++) {
            if ((held & (1 << button)) != 0)
                KeyMapping.set(InputConstants.Type.MOUSE.getOrCreate(button), false);
        }
        previousMouseMask = 0;
        inputKeysApplied = false;
    }

    /** Converts common Windows virtual-key codes to GLFW key symbols used by Minecraft key bindings. */
    private static int windowsVkToGlfw(int vk) {
        if ((vk >= 0x30 && vk <= 0x39) || (vk >= 0x41 && vk <= 0x5a)) return vk;
        if (vk >= 0x70 && vk <= 0x87) return 290 + (vk - 0x70); // F1..F24
        if (vk >= 0x60 && vk <= 0x69) return 320 + (vk - 0x60); // keypad 0..9
        return switch (vk) {
            case 0x08 -> 259; // Backspace
            case 0x09 -> 258; // Tab
            case 0x0d -> 257; // Enter
            case 0x10, 0xa0 -> 340; // Left Shift
            case 0xa1 -> 344; // Right Shift
            case 0x11, 0xa2 -> 341; // Left Control
            case 0xa3 -> 345; // Right Control
            case 0x12, 0xa4 -> 342; // Left Alt
            case 0xa5 -> 346; // Right Alt
            case 0x13 -> 284; // Pause
            case 0x14 -> 280; // Caps Lock
            case 0x1b -> 256; // Escape
            case 0x20 -> 32;  // Space
            case 0x21 -> 266; // Page Up
            case 0x22 -> 267; // Page Down
            case 0x23 -> 269; // End
            case 0x24 -> 268; // Home
            case 0x25 -> 263; // Left
            case 0x26 -> 265; // Up
            case 0x27 -> 262; // Right
            case 0x28 -> 264; // Down
            case 0x2c -> 283; // Print Screen
            case 0x2d -> 260; // Insert
            case 0x2e -> 261; // Delete
            case 0x5b -> 343; // Left Super
            case 0x5c -> 347; // Right Super
            case 0x5d -> 348; // Menu
            case 0x6a -> 332; // Keypad multiply
            case 0x6b -> 334; // Keypad add
            case 0x6d -> 333; // Keypad subtract
            case 0x6e -> 330; // Keypad decimal
            case 0x6f -> 331; // Keypad divide
            case 0x90 -> 282; // Num Lock
            case 0x91 -> 281; // Scroll Lock
            case 0xba -> 59;  // Semicolon
            case 0xbb -> 61;  // Equal
            case 0xbc -> 44;  // Comma
            case 0xbd -> 45;  // Minus
            case 0xbe -> 46;  // Period
            case 0xbf -> 47;  // Slash
            case 0xc0 -> 96;  // Grave accent
            case 0xdb -> 91;  // Left bracket
            case 0xdc -> 92;  // Backslash
            case 0xdd -> 93;  // Right bracket
            case 0xde -> 39;  // Apostrophe
            case 0xe2 -> 161; // Non-US hash / world key
            default -> -1;
        };
    }

    private static void run() {
        long lastWaitingLogMs = 0L;
        while (!Thread.currentThread().isInterrupted()) {
            try (Socket socket = new Socket()) {
                socket.setTcpNoDelay(true);
                socket.connect(new InetSocketAddress(HOST, PORT), 500);
                socket.setSoTimeout(1);
                lastWaitingLogMs = 0L;
                clearOutboundEvents(); // never replay an explosion from before a reconnect
                connected = true;
                for (RlmcCarStatePayload state : LATEST_SERVER_CAR_STATES.values()) acceptServerCarState(state);
                for (RlmcSteveRolePayload role : LATEST_SERVER_STEVE_ROLES.values()) acceptServerSteveRole(role);
                lastSentEffectiveVerticalFov = Float.NaN;
                lastSentEffectiveFovAspect = -1.0;
                lastEffectiveFovSendMs = 0L;
                RlMcBridgeClient.LOGGER.info("Connected to Rocket League bridge at {}:{}", HOST, PORT);

                try (InputStream in = socket.getInputStream(); OutputStream out = socket.getOutputStream()) {
                    out.write("HELLO MC 1\n".getBytes(StandardCharsets.US_ASCII));
                    out.flush();

                    byte[] readBuffer = new byte[1024];
                    StringBuilder lineBuffer = new StringBuilder();
                    long lastPoseSentSequence = -1L;

                    while (!Thread.currentThread().isInterrupted() && !socket.isClosed()) {
                        PoseSnapshot pose = LATEST_POSE.get();
                        if (pose != null && pose.sequence() != lastPoseSentSequence) {
                            out.write(pose.line().getBytes(StandardCharsets.US_ASCII));
                            out.flush();
                            lastPoseSentSequence = pose.sequence();
                        }
                        String outboundEvent;
                        while ((outboundEvent = OUTBOUND_EVENTS.poll()) != null) {
                            OUTBOUND_EVENT_COUNT.decrementAndGet();
                            out.write(outboundEvent.getBytes(StandardCharsets.US_ASCII));
                        }
                        out.flush();

                        int available = in.available();
                        while (available > 0) {
                            int count = in.read(readBuffer, 0, Math.min(available, readBuffer.length));
                            if (count < 0) throw new IOException("Rocket League bridge disconnected");
                            for (int i = 0; i < count; i++) {
                                char c = (char) (readBuffer[i] & 0xff);
                                if (c == '\n') {
                                    handleCommand(lineBuffer.toString().trim());
                                    lineBuffer.setLength(0);
                                } else if (c != '\r' && lineBuffer.length() < 128) {
                                    lineBuffer.append(c);
                                }
                            }
                            available = in.available();
                        }
                        Thread.sleep(2L);
                    }
                }
            } catch (IOException error) {
                connected = false;
                long now = System.currentTimeMillis();
                if (lastWaitingLogMs == 0L) {
                    RlMcBridgeClient.LOGGER.info(
                            "Waiting for local Rocket League plugin on {}:{} ({}); further retries are quiet until a connection succeeds.",
                            HOST, PORT, error.getMessage());
                    lastWaitingLogMs = now == 0L ? 1L : now;
                }
            } catch (InterruptedException interrupted) {
                Thread.currentThread().interrupt();
                connected = false;
                return;
            } finally {
                connected = false;
                lastSentEffectiveVerticalFov = Float.NaN;
                lastSentEffectiveFovAspect = -1.0;
                lastEffectiveFovSendMs = 0L;
                clearOutboundEvents();
                boolean inputModeWasEnabled = externalInputMode;
                externalInputMode = false;
                InputTcpServer.setMode(false);
                Minecraft client = Minecraft.getInstance();
                client.execute(() -> {
                    if (inputModeWasEnabled) MiningDiagnostics.onExternalInputModeChanged(
                            client, false, "pose-tcp-disconnect");
                    restoreRocketLeagueFov(client);
                    clearExternalInput(client);
                });
            }

            try {
                Thread.sleep(500L);
            } catch (InterruptedException interrupted) {
                Thread.currentThread().interrupt();
                return;
            }
        }
    }

    /** Clear server-session caches and release local RL overrides if the Minecraft connection ends. */
    public static void clearServerStateCache() {
        if (connected) {
            for (RlmcSteveRolePayload role : LATEST_SERVER_STEVE_ROLES.values()) {
                queueOutboundEvent("STEVE_ROLE " + (role.sequence() + 1) + " 0 " + encodeHex(role.owner()) + "\n");
            }
        }
        LATEST_SERVER_STEVE_ROLES.clear();
        LATEST_SERVER_CAR_STATES.clear();
    }

    public static void acceptServerSteveRole(RlmcSteveRolePayload payload) {
        if (payload == null) return;
        // Keep disabled tombstones too: if the local RL plugin reconnects after an OFF
        // event, it must receive the release and clear any stale in-memory role override.
        LATEST_SERVER_STEVE_ROLES.put(payload.owner(), payload);
        if (!connected) return;
        String event = "STEVE_ROLE " + payload.sequence() + " " + (payload.enabled() ? "1" : "0") +
                " " + encodeHex(payload.owner()) + "\n";
        queueOutboundEvent(event);
    }

    /** Forward a server-broadcast authoritative state to this machine's local Rocket League plugin. */
    public static void acceptServerCarState(RlmcCarStatePayload payload) {
        if (payload == null) return;
        LATEST_SERVER_CAR_STATES.put(payload.owner(), payload);
        if (!connected) return;
        String event = "CAR_STATE " + payload.sequence() + " " +
                String.format(Locale.ROOT, "%.3f", payload.hp()) + " " + (payload.steveMode() ? "1" : "0") +
                " " + encodeHex(payload.owner()) + "\n";
        queueOutboundEvent(event);
    }

    private static String encodeHex(String value) {
        byte[] bytes = value.getBytes(StandardCharsets.UTF_8);
        StringBuilder result = new StringBuilder(bytes.length * 2);
        for (byte b : bytes) result.append(String.format(Locale.ROOT, "%02x", b & 0xff));
        return result.toString();
    }

    private static String decodeHex(String value) {
        if (value == null || (value.length() & 1) != 0 || value.length() > 256) throw new IllegalArgumentException("bad hex");
        byte[] bytes = new byte[value.length() / 2];
        for (int i = 0; i < bytes.length; i++) {
            int hi = Character.digit(value.charAt(i * 2), 16);
            int lo = Character.digit(value.charAt(i * 2 + 1), 16);
            if (hi < 0 || lo < 0) throw new IllegalArgumentException("bad hex");
            bytes[i] = (byte) ((hi << 4) | lo);
        }
        return new String(bytes, StandardCharsets.UTF_8);
    }

    private static void handleCommand(String command) {
        if (command.regionMatches(true, 0, "STEVE_ROLE ", 0, 11)) {
            String[] parts = command.trim().split("\\s+");
            if (parts.length != 4) return;
            try {
                long sequence = Long.parseLong(parts[1]);
                boolean enabled = "1".equals(parts[2]);
                String owner = decodeHex(parts[3]);
                if (sequence < 0 || owner.isBlank() || owner.length() > 64) return;
                Minecraft client = Minecraft.getInstance();
                client.execute(() -> {
                    if (client.player != null && client.getConnection() != null)
                        ClientPlayNetworking.send(new RlmcSteveRolePayload(sequence, owner, enabled));
                });
            } catch (RuntimeException ignored) {
                RlMcBridgeClient.LOGGER.warn("Ignoring malformed Steve-role command from Rocket League.");
            }
            return;
        }
        if (command.regionMatches(true, 0, "CAR_STATE ", 0, 10)) {
            String[] parts = command.trim().split("\\s+");
            if (parts.length != 5) return;
            try {
                long sequence = Long.parseLong(parts[1]);
                float hp = Float.parseFloat(parts[2]);
                boolean steveMode = "1".equals(parts[3]);
                String owner = decodeHex(parts[4]);
                if (sequence < 0 || !Float.isFinite(hp) || hp < 0.0f || hp > 20.0f || owner.isBlank() || owner.length() > 64) return;
                Minecraft client = Minecraft.getInstance();
                client.execute(() -> {
                    if (client.player != null && client.getConnection() != null) {
                        ClientPlayNetworking.send(new RlmcCarStatePayload(sequence, owner, hp, steveMode));
                    }
                });
            } catch (RuntimeException ignored) {
                RlMcBridgeClient.LOGGER.warn("Ignoring malformed authoritative car-state command from Rocket League.");
            }
            return;
        }
        if (command.regionMatches(true, 0, "KICKOFF_LOCK ", 0, 13)) {
            String[] parts = command.trim().split("\\s+");
            if (parts.length != 4) {
                RlMcBridgeClient.LOGGER.warn("Ignoring malformed kickoff lock command: {}", command);
                return;
            }
            try {
                double x = Double.parseDouble(parts[1]);
                double z = Double.parseDouble(parts[2]);
                int ticks = Integer.parseInt(parts[3]);
                if (!Double.isFinite(x) || !Double.isFinite(z) || x < -64.0 || x > 64.0 || z < -64.0 || z > 64.0 || ticks < 1 || ticks > 120) {
                    RlMcBridgeClient.LOGGER.warn("Ignoring out-of-range kickoff lock command: {}", command);
                    return;
                }
                Minecraft client = Minecraft.getInstance();
                client.execute(() -> {
                    if (client.player == null || client.level == null || client.getConnection() == null) return;
                    ArenaBoundary.startLocalKickoffLock(ticks);
                    ClientPlayNetworking.send(new KickoffLockPayload(x, z, ticks));
                    RlMcBridgeClient.LOGGER.info("RL kickoff freeze requested: gate=({},{}) lock={} ticks; server will teleport this player and enforce the lock.", x, z, ticks);
                });
            } catch (NumberFormatException error) {
                RlMcBridgeClient.LOGGER.warn("Ignoring malformed kickoff lock coordinates: {}", command);
            }
            return;
        }
        if (command.regionMatches(true, 0, "RL_FOV_H ", 0, 9)) {
            final float horizontalFov;
            try {
                horizontalFov = Float.parseFloat(command.substring(9).trim());
            } catch (NumberFormatException ignored) {
                RlMcBridgeClient.LOGGER.warn("Ignoring invalid Rocket League FOV command: {}", command);
                return;
            }
            if (!Float.isFinite(horizontalFov) || horizontalFov < 30.0f || horizontalFov > 150.0f) {
                RlMcBridgeClient.LOGGER.warn("Ignoring out-of-range Rocket League horizontal FOV: {}", horizontalFov);
                return;
            }
            Minecraft client = Minecraft.getInstance();
            client.execute(() -> applyRocketLeagueFov(client, horizontalFov));
            return;
        }

        if ("CENTER".equalsIgnoreCase(command)) {
            Minecraft client = Minecraft.getInstance();
            client.execute(() -> {
                if (client.player == null || client.level == null || client.getConnection() == null) {
                    RlMcBridgeClient.LOGGER.warn("Received CENTER from Rocket League, but no Minecraft world is active.");
                    return;
                }
                ClientPlayNetworking.send(CenterRequestPayload.INSTANCE);
                RlMcBridgeClient.LOGGER.info("Sent authoritative CENTER request to the Minecraft server.");
            });
            return;
        }

        if ("INPUT_MODE ON".equalsIgnoreCase(command)) {
            Minecraft client = Minecraft.getInstance();
            client.execute(() -> {
                externalInputMode = true;
                // Keep the first key/wheel event from being discarded before the first 120 Hz heartbeat arrives.
                lastExternalInputMs = System.currentTimeMillis();
                PHYSICAL_KEYS.set("");
                MOUSE_BUTTON_MASK.set(0);
                PENDING_MOUSE_DX.set(0);
                PENDING_MOUSE_DY.set(0);
                PENDING_WHEEL_X.set(0);
                PENDING_WHEEL_Y.set(0);
                SCREEN_EVENTS.clear();
                MOUSE_BUTTON_EVENTS.clear();
                SCREEN_EVENT_COUNT.set(0);
                lastGuiStateSent = false;
                lastTrackedScreen = null;
                virtualMouseInitialized = false;
                dropCharacterFromKey = null;
                InputTcpServer.setMode(true);
                MiningDiagnostics.onExternalInputModeChanged(client, true, "INPUT_MODE ON command");
                RlMcBridgeClient.LOGGER.info("External Steve input mode enabled; native input is mapped through the user's Minecraft key bindings.");
            });
            return;
        }

        if ("INPUT_MODE OFF".equalsIgnoreCase(command)) {
            Minecraft client = Minecraft.getInstance();
            client.execute(() -> {
                externalInputMode = false;
                InputTcpServer.setMode(false);
                InputTcpServer.setGuiOpen(false);
                MiningDiagnostics.onExternalInputModeChanged(client, false, "INPUT_MODE OFF command");
                clearExternalInput(client);
                RlMcBridgeClient.LOGGER.info("External Steve input mode disabled; Minecraft bindings released and native forwarding paused.");
            });
        }
    }

    /** Convert Rocket League's horizontal FOV to Minecraft's vertical FOV using the actual framebuffer aspect. */
    private static void applyRocketLeagueFov(Minecraft client, float horizontalFovDegrees) {
        if (client == null || client.options == null) return;
        int width = client.getWindow() == null ? 1920 : client.getWindow().getWidth();
        int height = client.getWindow() == null ? 1080 : client.getWindow().getHeight();
        if (width <= 0 || height <= 0) { width = 1920; height = 1080; }
        double aspect = (double) width / (double) height;
        double halfHorizontal = Math.toRadians(horizontalFovDegrees * 0.5);
        double halfVertical = Math.atan(Math.tan(halfHorizontal) / aspect);
        int targetFov = Math.max(30, Math.min(110, (int) Math.round(Math.toDegrees(2.0 * halfVertical))));

        if (savedUserFov == null) {
            savedUserFov = client.options.fov().get();
        }
        if (client.options.fov().get() != targetFov) client.options.fov().set(targetFov);
        if (appliedMinecraftFov != targetFov) {
            appliedMinecraftFov = targetFov;
            RlMcBridgeClient.LOGGER.info(
                "Rocket League base FOV sync: horizontal={} deg -> Minecraft base vertical={} deg (aspect={}x{}); vanilla FOV effects remain enabled and effective FOV is sent back to Rocket League.",
                horizontalFovDegrees, targetFov, width, height);
        }
    }

    private static void restoreRocketLeagueFov(Minecraft client) {
        if (client == null || client.options == null || savedUserFov == null) return;
        Integer restoreFov = savedUserFov;
        savedUserFov = null;
        appliedMinecraftFov = -1;
        if (client.options.fov().get() != restoreFov) client.options.fov().set(restoreFov);
        RlMcBridgeClient.LOGGER.info("Rocket League FOV sync disconnected; restored Minecraft's previous base FOV. Vanilla FOV-effects settings were never modified.");
    }
}
