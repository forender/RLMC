package dev.rlmc.bridge.mixin;

import dev.rlmc.bridge.EntityVisualTcpClient;
import net.minecraft.client.Minecraft;
import net.minecraft.client.model.Model;
import net.minecraft.client.model.geom.ModelPart;
import net.minecraft.client.renderer.ItemBlockRenderTypes;
import net.minecraft.client.renderer.rendertype.RenderType;
import net.minecraft.client.renderer.SubmitNodeStorage;
import net.minecraft.client.renderer.block.MovingBlockRenderState;
import net.minecraft.client.renderer.block.model.BlockStateModel;
import net.minecraft.client.renderer.feature.ModelFeatureRenderer;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import net.minecraft.client.renderer.block.model.BakedQuad;
import net.minecraft.world.item.ItemDisplayContext;
import net.minecraft.client.renderer.item.ItemStackRenderState;
import net.minecraft.world.level.block.state.BlockState;
import com.mojang.blaze3d.vertex.PoseStack;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

import java.util.List;

@Mixin(SubmitNodeStorage.class)
public abstract class EntitySubmitNodeStorageCaptureMixin {
    @Inject(method = "submitModel", at = @At("HEAD"), require = 1)
    private void rlmc$captureModel(Model<?> model, Object renderState, PoseStack poseStack,
                                   RenderType renderType, int packedLight, int packedOverlay,
                                   int tintedColor, TextureAtlasSprite sprite, int outlineColor,
                                   ModelFeatureRenderer.CrumblingOverlay crumblingOverlay, CallbackInfo ci) {
        EntityVisualTcpClient.captureSubmittedModel(Minecraft.getInstance(), model, renderState,
                poseStack, renderType, packedLight, tintedColor, sprite);
    }

    @Inject(method = "submitModelPart", at = @At("HEAD"), require = 1)
    private void rlmc$captureModelPart(ModelPart modelPart, PoseStack poseStack, RenderType renderType,
                                       int packedLight, int packedOverlay, TextureAtlasSprite sprite,
                                       boolean sheeted, boolean hasFoil, int tintedColor,
                                       ModelFeatureRenderer.CrumblingOverlay crumblingOverlay,
                                       int outlineColor, CallbackInfo ci) {
        EntityVisualTcpClient.captureSubmittedModelPart(Minecraft.getInstance(), modelPart, poseStack,
                renderType, packedLight, tintedColor, sprite);
    }

    @Inject(method = "submitItem", at = @At("HEAD"), require = 1)
    private void rlmc$captureItem(PoseStack poseStack, ItemDisplayContext displayContext, int packedLight,
                                  int packedOverlay, int outlineColor, int[] tintLayers, List<BakedQuad> quads,
                                  RenderType renderType, ItemStackRenderState.FoilType foilType, CallbackInfo ci) {
        EntityVisualTcpClient.captureSubmittedItem(Minecraft.getInstance(), poseStack, displayContext,
                packedLight, tintLayers, quads, renderType);
    }

    @Inject(method = "submitBlock", at = @At("HEAD"), require = 1)
    private void rlmc$captureBlock(PoseStack poseStack, BlockState state, int packedLight,
                                   int packedOverlay, int outlineColor, CallbackInfo ci) {
        EntityVisualTcpClient.captureSubmittedBlock(Minecraft.getInstance(), poseStack, state, packedLight);
    }

    @Inject(method = "submitBlockModel", at = @At("HEAD"), require = 1)
    private void rlmc$captureBlockModel(PoseStack poseStack, RenderType renderType, BlockStateModel model,
                                        float r, float g, float b, int packedLight, int packedOverlay,
                                        int outlineColor, CallbackInfo ci) {
        EntityVisualTcpClient.captureSubmittedBlockModel(Minecraft.getInstance(), poseStack, renderType,
                model, r, g, b, packedLight);
    }

    @Inject(method = "submitMovingBlock", at = @At("HEAD"), require = 1)
    private void rlmc$captureMovingBlock(PoseStack poseStack, MovingBlockRenderState state, CallbackInfo ci) {
        EntityVisualTcpClient.captureSubmittedMovingBlock(Minecraft.getInstance(), poseStack, state);
    }
}
