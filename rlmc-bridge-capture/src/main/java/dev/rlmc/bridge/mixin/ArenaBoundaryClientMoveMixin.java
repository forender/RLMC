package dev.rlmc.bridge.mixin;

import dev.rlmc.bridge.ArenaBoundary;
import net.minecraft.client.player.LocalPlayer;
import net.minecraft.world.entity.Entity;
import net.minecraft.world.phys.Vec3;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.ModifyVariable;

/** Applies the same arena boundary to local-player prediction to prevent server-correction tugging. */
@Mixin(Entity.class)
public abstract class ArenaBoundaryClientMoveMixin {
    @ModifyVariable(
            method = "move(Lnet/minecraft/world/entity/MoverType;Lnet/minecraft/world/phys/Vec3;)V",
            at = @At("HEAD"),
            argsOnly = true,
            ordinal = 0
    )
    private Vec3 rlmc$constrainLocalPlayerPrediction(Vec3 movement) {
        Entity entity = (Entity) (Object) this;
        if (!(entity instanceof LocalPlayer)) return movement;
        return ArenaBoundary.constrainLocalPlayerMovement(entity, movement);
    }
}
