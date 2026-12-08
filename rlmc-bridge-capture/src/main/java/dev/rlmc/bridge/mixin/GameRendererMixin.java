package dev.rlmc.bridge.mixin;

import dev.rlmc.bridge.BridgeTcpClient;
import dev.rlmc.bridge.FrameCapture;
import dev.rlmc.bridge.OverlayRenderCapture;
import dev.rlmc.bridge.MinecraftVisualTcpClient;
import net.minecraft.client.DeltaTracker;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.GameRenderer;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(GameRenderer.class)
public abstract class GameRendererMixin {
    @Inject(method = "render", at = @At("HEAD"))
    private void rlmc$beginOffscreenFrame(DeltaTracker deltaTracker, boolean renderLevel, CallbackInfo ci) {
        FrameCapture.markRenderTimestamp();
        OverlayRenderCapture.beginFrame();
    }

    @Inject(method = "render", at = @At("TAIL"))
    private void rlmc$afterCompleteFrame(DeltaTracker deltaTracker, boolean renderLevel, CallbackInfo ci) {
        try {
            Minecraft client = Minecraft.getInstance();
            BridgeTcpClient.capturePose(client, deltaTracker.getGameTimeDeltaPartialTick(true));
            MinecraftVisualTcpClient.captureParticleFrame(client, deltaTracker.getGameTimeDeltaPartialTick(true));
            FrameCapture.onRenderedFrame();
        } finally {
            OverlayRenderCapture.endFrame();
        }
    }
}
