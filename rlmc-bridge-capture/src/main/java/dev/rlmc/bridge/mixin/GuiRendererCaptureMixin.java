package dev.rlmc.bridge.mixin;

import com.mojang.blaze3d.pipeline.RenderTarget;
import dev.rlmc.bridge.OverlayRenderCapture;
import net.minecraft.client.gui.render.GuiRenderer;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.ModifyVariable;

@Mixin(GuiRenderer.class)
public abstract class GuiRendererCaptureMixin {
    @ModifyVariable(
        method = "executeDrawRange(Ljava/util/function/Supplier;Lcom/mojang/blaze3d/pipeline/RenderTarget;Lcom/mojang/blaze3d/buffers/GpuBufferSlice;Lcom/mojang/blaze3d/buffers/GpuBufferSlice;Lcom/mojang/blaze3d/buffers/GpuBuffer;Lcom/mojang/blaze3d/vertex/VertexFormat$IndexType;II)V",
        at = @At("HEAD"),
        argsOnly = true,
        index = 2
    )
    private RenderTarget rlmc$redirectHudToSeparateTarget(RenderTarget framebuffer) {
        return OverlayRenderCapture.isFrameActive() ? OverlayRenderCapture.getHudTarget() : framebuffer;
    }
}
