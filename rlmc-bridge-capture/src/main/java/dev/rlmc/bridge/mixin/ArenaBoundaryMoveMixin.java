package dev.rlmc.bridge.mixin;

import dev.rlmc.bridge.ArenaBoundary;
import net.minecraft.world.entity.Entity;
import net.minecraft.world.phys.Vec3;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.ModifyVariable;

/** Applies the invisible continuous polygon before vanilla collision resolution on the server. */
@Mixin(Entity.class)
public abstract class ArenaBoundaryMoveMixin {
    @ModifyVariable(
            method = "move(Lnet/minecraft/world/entity/MoverType;Lnet/minecraft/world/phys/Vec3;)V",
            at = @At("HEAD"),
            argsOnly = true,
            ordinal = 0
    )
    private Vec3 rlmc$constrainArenaMovement(Vec3 movement) {
        return ArenaBoundary.constrainServerPlayerMovement((Entity) (Object) this, movement);
    }
}
