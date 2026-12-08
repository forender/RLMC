package dev.rlmc.bridge.mixin;

import dev.rlmc.bridge.ArenaBoundary;
import dev.rlmc.bridge.RlMcBlocks;
import net.minecraft.core.BlockPos;
import net.minecraft.core.Direction;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.world.entity.projectile.throwableitemprojectile.ThrownEnderpearl;
import net.minecraft.world.entity.projectile.ProjectileUtil;
import net.minecraft.world.phys.BlockHitResult;
import net.minecraft.world.phys.HitResult;
import net.minecraft.world.phys.Vec3;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

/** Routes an Ender Pearl crossing one of the virtual diagonal arena walls through vanilla onHit. */
@Mixin(ThrownEnderpearl.class)
public abstract class ThrownEnderpearlBoundaryMixin {
    @Inject(method = "tick", at = @At("HEAD"), cancellable = true)
    private void rlmc$hitInvisibleDiagonalBoundary(CallbackInfo ci) {
        ThrownEnderpearl pearl = (ThrownEnderpearl) (Object) this;
        if (!(pearl.level() instanceof ServerLevel)) return;
        Vec3 from = pearl.position();
        Vec3 movement = pearl.getDeltaMovement();
        if (!Double.isFinite(movement.x) || !Double.isFinite(movement.y) || !Double.isFinite(movement.z) ||
                movement.lengthSqr() < 1.0e-10) return;

        // The custom invisible-bedrock block uses the normal full-cube collision shape.
        // Still run the same swept block test vanilla uses before the normal tick path. This
        // makes fast pearls and server-side ticks use an explicit, authoritative block hit.
        HitResult sweptHit = ProjectileUtil.getHitResultOnMoveVector(pearl, candidate -> false);
        if (sweptHit instanceof BlockHitResult blockHit && blockHit.getType() == HitResult.Type.BLOCK &&
                pearl.level().getBlockState(blockHit.getBlockPos()).is(RlMcBlocks.INVISIBLE_BEDROCK)) {
            pearl.setPos(blockHit.getLocation().x, blockHit.getLocation().y, blockHit.getLocation().z);
            ((ProjectileHitInvoker) (Object) pearl).rlmc$invokeOnHit(blockHit);
            ci.cancel();
            return;
        }

        // Diagonal sections of the arena are virtual and have no physical block to raycast.
        if (movement.horizontalDistanceSqr() < 1.0e-10) return;
        Vec3 hit = ArenaBoundary.findPearlBoundaryImpact(from, from.add(movement));
        if (hit == null) return;

        pearl.setPos(hit.x, hit.y, hit.z);
        ((ProjectileHitInvoker) (Object) pearl).rlmc$invokeOnHit(
                new BlockHitResult(hit, Direction.UP, BlockPos.containing(hit), false));
        ci.cancel();
    }
}
