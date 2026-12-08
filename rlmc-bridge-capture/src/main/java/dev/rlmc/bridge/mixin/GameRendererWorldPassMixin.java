package dev.rlmc.bridge.mixin;

import dev.rlmc.bridge.OverlayRenderCapture;
import net.minecraft.client.DeltaTracker;
import net.minecraft.client.renderer.GameRenderer;
import net.minecraft.client.renderer.LevelRenderer;
import net.minecraft.client.renderer.feature.FeatureRenderDispatcher;
import org.joml.Matrix4f;
import org.joml.Vector4f;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.ModifyArg;
import org.spongepowered.asm.mixin.injection.Redirect;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(GameRenderer.class)
public abstract class GameRendererWorldPassMixin {
    @Shadow @Final private FeatureRenderDispatcher featureRenderDispatcher;
    @Shadow private void renderItemInHand(float deltaPartialTick, boolean isSleeping, Matrix4f modelViewMatrix) {}

    @Inject(method = "renderLevel(Lnet/minecraft/client/DeltaTracker;)V", at = @At("HEAD"))
    private void rlmc$beginWorldTargetRedirect(DeltaTracker deltaTracker, CallbackInfo ci) {
        OverlayRenderCapture.beginWorldPass();
    }

    @Inject(method = "renderLevel(Lnet/minecraft/client/DeltaTracker;)V", at = @At("RETURN"))
    private void rlmc$endWorldTargetRedirect(DeltaTracker deltaTracker, CallbackInfo ci) {
        OverlayRenderCapture.endWorldPass();
    }

    /** The world render graph clears with fog RGB and alpha 0. Force all four channels to zero. */
    @ModifyArg(
        method = "renderLevel(Lnet/minecraft/client/DeltaTracker;)V",
        at = @At(
            value = "INVOKE",
            target = "Lnet/minecraft/client/renderer/LevelRenderer;renderLevel(Lcom/mojang/blaze3d/resource/GraphicsResourceAllocator;Lnet/minecraft/client/DeltaTracker;ZLnet/minecraft/client/Camera;Lorg/joml/Matrix4f;Lorg/joml/Matrix4f;Lorg/joml/Matrix4f;Lcom/mojang/blaze3d/buffers/GpuBufferSlice;Lorg/joml/Vector4f;Z)V"
        ),
        index = 8
    )
    private Vector4f rlmc$clearCapturedFogColor(Vector4f fogColor) {
        return OverlayRenderCapture.isWorldPassActive() ? new Vector4f(0.0F, 0.0F, 0.0F, 0.0F) : fogColor;
    }


    @Inject(
        method = "renderLevel(Lnet/minecraft/client/DeltaTracker;)V",
        at = @At(
            value = "INVOKE",
            target = "Lnet/minecraft/client/renderer/LevelRenderer;renderLevel(Lcom/mojang/blaze3d/resource/GraphicsResourceAllocator;Lnet/minecraft/client/DeltaTracker;ZLnet/minecraft/client/Camera;Lorg/joml/Matrix4f;Lorg/joml/Matrix4f;Lorg/joml/Matrix4f;Lcom/mojang/blaze3d/buffers/GpuBufferSlice;Lorg/joml/Vector4f;Z)V",
            shift = At.Shift.AFTER
        )
    )
    private void rlmc$flushWorldFeaturesBeforeHand(DeltaTracker deltaTracker, CallbackInfo ci) {
        if (OverlayRenderCapture.isWorldPassActive()) {
            // Flush all world/entity features while they can still be removed with world color.
            this.featureRenderDispatcher.renderAllFeatures();
        }
    }

    /** Clear the world target immediately before hand rendering so only the hand survives capture. */
    @Redirect(
        method = "renderLevel(Lnet/minecraft/client/DeltaTracker;)V",
        at = @At(
            value = "INVOKE",
            target = "Lnet/minecraft/client/renderer/GameRenderer;renderItemInHand(FZLorg/joml/Matrix4f;)V"
        )
    )
    private void rlmc$captureHandIntoWorld(GameRenderer instance, float deltaPartialTick, boolean isSleeping, Matrix4f modelViewMatrix) {
        if (OverlayRenderCapture.isWorldPassActive()) {
            OverlayRenderCapture.clearWorldTargetForHand();
            this.renderItemInHand(deltaPartialTick, isSleeping, modelViewMatrix);
        } else {
            this.renderItemInHand(deltaPartialTick, isSleeping, modelViewMatrix);
            this.featureRenderDispatcher.renderAllFeatures();
        }
    }
}
