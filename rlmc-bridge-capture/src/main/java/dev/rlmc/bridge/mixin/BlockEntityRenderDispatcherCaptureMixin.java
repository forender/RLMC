package dev.rlmc.bridge.mixin;

import dev.rlmc.bridge.EntityVisualTcpClient;
import net.minecraft.client.renderer.state.CameraRenderState;
import net.minecraft.client.renderer.SubmitNodeCollector;
import net.minecraft.client.renderer.blockentity.BlockEntityRenderDispatcher;
import net.minecraft.client.renderer.blockentity.state.BlockEntityRenderState;
import com.mojang.blaze3d.vertex.PoseStack;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(BlockEntityRenderDispatcher.class)
public abstract class BlockEntityRenderDispatcherCaptureMixin {
    @Inject(method = "submit", at = @At("HEAD"), require = 1)
    private void rlmc$beginBlockEntityCapture(BlockEntityRenderState state, PoseStack poseStack,
                                              SubmitNodeCollector collector, CameraRenderState cameraState,
                                              CallbackInfo ci) {
        EntityVisualTcpClient.beginBlockEntityCapture(state);
    }

    @Inject(method = "submit", at = @At("RETURN"), require = 1)
    private void rlmc$endBlockEntityCapture(BlockEntityRenderState state, PoseStack poseStack,
                                            SubmitNodeCollector collector, CameraRenderState cameraState,
                                            CallbackInfo ci) {
        EntityVisualTcpClient.endRenderCapture();
    }
}
