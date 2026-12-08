package dev.rlmc.bridge.mixin;

import net.minecraft.client.Camera;
import net.minecraft.client.renderer.GameRenderer;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Invoker;

/** Invokes the exact vanilla FOV calculation used to build Minecraft's projection matrix. */
@Mixin(GameRenderer.class)
public interface GameRendererFovInvoker {
    @Invoker("getFov")
    float rlmc$invokeGetFov(Camera camera, float partialTick, boolean useFovSetting);
}
