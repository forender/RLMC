package dev.rlmc.bridge.mixin;

import dev.rlmc.bridge.BridgeTcpClient;
import net.minecraft.client.Minecraft;
import net.minecraft.world.entity.Entity;
import net.minecraft.world.entity.player.Player;
// Minecraft 1.21.11 moved persistent arrow classes into the .projectile.arrow package.
import net.minecraft.world.entity.projectile.arrow.AbstractArrow;
import net.minecraft.world.entity.projectile.arrow.Arrow;
import net.minecraft.world.entity.projectile.arrow.SpectralArrow;
import net.minecraft.world.phys.Vec3;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;
import org.spongepowered.asm.mixin.gen.Accessor;

/** Bridges live Minecraft arrow trajectories to the Rocket League combat simulation. */
@Mixin(AbstractArrow.class)
public abstract class AbstractArrowCombatMixin {
    @Unique private Vec3 rlmc$positionBeforeTick = Vec3.ZERO;

    /** Minecraft 1.21.11 exposes a setter but no public getter for the private baseDamage field. */
    @Accessor("baseDamage")
    public abstract double rlmc$getBaseDamage();

    @Inject(method = "tick", at = @At("HEAD"))
    private void rlmc$captureArrowSegmentStart(CallbackInfo ci) {
        AbstractArrow arrow = (AbstractArrow) (Object) this;
        rlmc$positionBeforeTick = arrow.position();
    }

    @Inject(method = "tick", at = @At("TAIL"))
    private void rlmc$forwardArrowSegment(CallbackInfo ci) {
        AbstractArrow arrow = (AbstractArrow) (Object) this;
        // Only bow/crossbow arrow types; don't treat tridents or unrelated AbstractArrow subclasses
        // as arrows. All player-owned arrows are observed, including arrows from other MC players
        // replicated by the server, so a shared RL host can simulate multiplayer shots.
        if (!(arrow instanceof Arrow) && !(arrow instanceof SpectralArrow)) return;
        Entity owner = arrow.getOwner();
        if (!(owner instanceof Player) || arrow.level() == null) return;

        Vec3 end = arrow.position();
        Vec3 movement = end.subtract(rlmc$positionBeforeTick);
        if (!Double.isFinite(movement.x) || !Double.isFinite(movement.y) || !Double.isFinite(movement.z) ||
                movement.lengthSqr() < 1.0e-6) return;

        Minecraft client = Minecraft.getInstance();
        if (client == null || client.level == null || !client.level.isClientSide()) return;
        double baseDamage = rlmc$getBaseDamage();
        if (!Double.isFinite(baseDamage) || baseDamage <= 0.0) baseDamage = 2.0;
        BridgeTcpClient.queueArrowProjectile(
                rlmc$positionBeforeTick.x, rlmc$positionBeforeTick.y, rlmc$positionBeforeTick.z,
                end.x, end.y, end.z, (float) Math.max(0.1, Math.min(100.0, baseDamage)),
                owner.getId(), arrow.getId());
    }
}
