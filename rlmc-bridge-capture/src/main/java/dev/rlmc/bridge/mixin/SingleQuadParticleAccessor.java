package dev.rlmc.bridge.mixin;

import net.minecraft.client.particle.SingleQuadParticle;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Accessor;
import org.spongepowered.asm.mixin.gen.Invoker;

/** Read-only render properties for vanilla billboard particles. */
@Mixin(SingleQuadParticle.class)
public interface SingleQuadParticleAccessor {
    @Accessor("rCol") float rlmc$getRed();
    @Accessor("gCol") float rlmc$getGreen();
    @Accessor("bCol") float rlmc$getBlue();
    @Accessor("alpha") float rlmc$getAlpha();
    @Accessor("roll") float rlmc$getRoll();
    @Accessor("oRoll") float rlmc$getOldRoll();
    @Accessor("sprite") TextureAtlasSprite rlmc$getSprite();
    @Invoker("getU0") float rlmc$getU0();
    @Invoker("getU1") float rlmc$getU1();
    @Invoker("getV0") float rlmc$getV0();
    @Invoker("getV1") float rlmc$getV1();

    @Invoker("getLayer")
    SingleQuadParticle.Layer rlmc$getLayer();
}
