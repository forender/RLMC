package dev.rlmc.bridge.mixin;

import dev.rlmc.bridge.EntityVisualTcpClient;
import net.minecraft.client.renderer.state.CameraRenderState;
import net.minecraft.client.renderer.SubmitNodeCollector;
import net.minecraft.client.renderer.entity.EntityRenderDispatcher;
import net.minecraft.client.renderer.entity.state.EntityRenderState;
import net.minecraft.world.entity.Entity;
import com.mojang.blaze3d.vertex.PoseStack;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(EntityRenderDispatcher.class)
public abstract class EntityRenderDispatcherCaptureMixin {
    @Inject(method = "extractEntity", at = @At("RETURN"), require = 1)
    private <E extends Entity> void rlmc$rememberEntityState(E entity, float tickProgress,
                                                              CallbackInfoReturnable<EntityRenderState> cir) {
        EntityRenderState state = cir.getReturnValue();
        if (entity != null && state != null) EntityVisualTcpClient.associateEntityState(state, entity);
    }

    @Inject(method = "submit", at = @At("HEAD"), require = 1)
    private void rlmc$beginEntityCapture(EntityRenderState state, CameraRenderState cameraState,
                                         double x, double y, double z, PoseStack poseStack,
                                         SubmitNodeCollector collector, CallbackInfo ci) {
        EntityVisualTcpClient.beginEntityCapture(state);
    }

    @Inject(method = "submit", at = @At("RETURN"), require = 1)
    private void rlmc$endEntityCapture(EntityRenderState state, CameraRenderState cameraState,
                                       double x, double y, double z, PoseStack poseStack,
                                       SubmitNodeCollector collector, CallbackInfo ci) {
        EntityVisualTcpClient.endRenderCapture();
    }
}
