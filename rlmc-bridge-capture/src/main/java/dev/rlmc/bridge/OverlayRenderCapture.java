package dev.rlmc.bridge;

import com.mojang.blaze3d.pipeline.RenderTarget;
import com.mojang.blaze3d.pipeline.TextureTarget;
import com.mojang.blaze3d.systems.RenderSystem;
import net.minecraft.client.Minecraft;

/**
 * Owns temporary targets for capturing first-person hand and HUD. The world target is cleared
 * immediately before hand rendering, so the shared output contains no Minecraft world image.
 */
public final class OverlayRenderCapture {
    private static TextureTarget worldTarget;
    private static TextureTarget hudTarget;
    private static volatile boolean frameActive;
    private static volatile boolean worldPassActive;
    private static boolean firstLog;

    private OverlayRenderCapture() {}

    public static void beginFrame() {
        worldPassActive = false;
        Minecraft mc = Minecraft.getInstance();
        // When the user Alt+Tabs to Minecraft, stop redirecting the main framebuffer.
        // This shows the normal live Minecraft scene (sky, blocks and GUI) in its own window.
        // RL is no longer the foreground app during this preview, so holding the last overlay
        // frame is harmless; capture resumes automatically when Minecraft goes to the background.
        if (mc.isWindowActive()) {
            frameActive = false;
            return;
        }
        frameActive = FrameSharedMemoryPublisher.hasConsumer();
        if (!frameActive) return;

        try {
            RenderTarget main = mc.getMainRenderTarget();
            int width = FrameCapture.WIDTH;
            int height = FrameCapture.HEIGHT;

            worldTarget = ensureTarget(worldTarget, "RLMC world/entities + hand", width, height);
            hudTarget = ensureTarget(hudTarget, "RLMC HUD", width, height);
            clearTarget(worldTarget);
            clearTarget(hudTarget);

            FrameCapture.beginRenderFrame();
            if (!firstLog) {
                firstLog = true;
                RlMcBridgeClient.LOGGER.info(
                    "RLMC overlay: created temporary HAND and HUD targets {}x{} (game framebuffer {}x{}); WORLD/DEPTH are not transmitted",
                    width, height, main.width, main.height
                );
            }
        } catch (Throwable error) {
            frameActive = false;
            worldPassActive = false;
            RlMcBridgeClient.LOGGER.warn("Could not prepare RLMC off-screen render targets", error);
        }
    }

    private static TextureTarget ensureTarget(TextureTarget target, String label, int width, int height) {
        if (target == null) return new TextureTarget(label, width, height, true);
        if (target.width != width || target.height != height) target.resize(width, height);
        return target;
    }

    private static void clearTarget(RenderTarget target) {
        if (target == null || target.getColorTexture() == null || target.getDepthTexture() == null) return;
        RenderSystem.getDevice().createCommandEncoder().clearColorAndDepthTextures(
            target.getColorTexture(), 0x00000000, target.getDepthTexture(), 1.0
        );
    }

    public static void beginWorldPass() {
        worldPassActive = frameActive && worldTarget != null;
    }

    public static void endWorldPass() {
        worldPassActive = false;
    }

    /** Remove all already-rendered world color/depth; subsequent draws into this target are the hand only. */
    public static void clearWorldTargetForHand() {
        if (frameActive && worldPassActive && worldTarget != null) clearTarget(worldTarget);
    }

    public static void endFrame() {
        worldPassActive = false;
        frameActive = false;
    }

    public static boolean isFrameActive() {
        return frameActive && worldTarget != null && hudTarget != null;
    }

    public static boolean isWorldPassActive() {
        return isFrameActive() && worldPassActive;
    }

    /** Route vanilla's main render target into the current overlay world pass. */
    public static RenderTarget getActiveTarget() {
        return isWorldPassActive() ? worldTarget : null;
    }

    public static RenderTarget getWorldTarget() {
        return worldTarget;
    }

    public static RenderTarget getHudTarget() {
        return hudTarget;
    }


}
