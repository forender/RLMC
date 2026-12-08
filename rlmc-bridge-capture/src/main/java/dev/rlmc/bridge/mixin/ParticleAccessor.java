package dev.rlmc.bridge.mixin;

import net.minecraft.client.particle.Particle;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Accessor;
import org.spongepowered.asm.mixin.gen.Invoker;

/** Stable read-only view of vanilla particle position interpolation and light coordinates. */
@Mixin(Particle.class)
public interface ParticleAccessor {
    @Accessor("xo") double rlmc$getOldX();
    @Accessor("yo") double rlmc$getOldY();
    @Accessor("zo") double rlmc$getOldZ();
    @Accessor("x") double rlmc$getX();
    @Accessor("y") double rlmc$getY();
    @Accessor("z") double rlmc$getZ();

    @Invoker("getLightColor")
    int rlmc$getLightColor(float tickProgress);
}
