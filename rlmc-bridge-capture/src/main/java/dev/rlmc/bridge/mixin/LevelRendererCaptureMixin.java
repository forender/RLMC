package dev.rlmc.bridge.mixin;

import dev.rlmc.bridge.OverlayRenderCapture;
import net.minecraft.client.renderer.LevelRenderer;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.ModifyVariable;

@Mixin(LevelRenderer.class)
public abstract class LevelRendererCaptureMixin {
    // The user's vanilla cloud setting is respected; RLMC does not override CloudStatus.
    // Only the skybox argument is disabled for the transparent WORLD render target.
    @ModifyVariable(method = "renderLevel", at = @At("HEAD"), argsOnly = true, ordinal = 1)
    private boolean rlmc$disableSkyInCapturedWorld(boolean renderSky) {
        return OverlayRenderCapture.isWorldPassActive() ? false : renderSky;
    }
}
