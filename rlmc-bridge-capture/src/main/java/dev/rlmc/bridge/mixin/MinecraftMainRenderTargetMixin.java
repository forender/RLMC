package dev.rlmc.bridge.mixin;

import com.mojang.blaze3d.pipeline.RenderTarget;
import dev.rlmc.bridge.OverlayRenderCapture;
import net.minecraft.client.Minecraft;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

/**
 * In 1.21.11 LevelRenderer's frame graph imports Minecraft.getMainRenderTarget()
 * directly, rather than relying exclusively on OutputTarget.MAIN_TARGET.
 */
@Mixin(Minecraft.class)
public abstract class MinecraftMainRenderTargetMixin {
    @Inject(method = "getMainRenderTarget()Lcom/mojang/blaze3d/pipeline/RenderTarget;", at = @At("HEAD"), cancellable = true)
    private void rlmc$redirectMainTargetDuringCapture(CallbackInfoReturnable<RenderTarget> cir) {
        RenderTarget target = OverlayRenderCapture.getActiveTarget();
        if (target != null) cir.setReturnValue(target);
    }
}
