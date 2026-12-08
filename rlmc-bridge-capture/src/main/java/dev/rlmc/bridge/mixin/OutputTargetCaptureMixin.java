package dev.rlmc.bridge.mixin;

import com.mojang.blaze3d.pipeline.RenderTarget;
import dev.rlmc.bridge.OverlayRenderCapture;
import net.minecraft.client.renderer.rendertype.OutputTarget;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(OutputTarget.class)
public abstract class OutputTargetCaptureMixin {
    @Inject(method = "getRenderTarget", at = @At("HEAD"), cancellable = true)
    private void rlmc$routeMainTargetToCurrentLayer(CallbackInfoReturnable<RenderTarget> cir) {
        if ((Object) this == OutputTarget.MAIN_TARGET) {
            RenderTarget target = OverlayRenderCapture.getActiveTarget();
            if (target != null) cir.setReturnValue(target);
        }
    }
}
