package dev.rlmc.bridge.mixin;

import dev.rlmc.bridge.MiningDiagnostics;
import dev.rlmc.bridge.BridgeTcpClient;
import net.minecraft.client.Minecraft;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.ModifyVariable;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

/** Observes the vanilla attack/mining decision points while Rocket League owns Steve's input. */
@Mixin(Minecraft.class)
public abstract class MinecraftMiningMixin {
    @Inject(method = "startAttack", at = @At("HEAD"))
    private void rlmc$beforeStartAttack(CallbackInfoReturnable<Boolean> cir) {
        MiningDiagnostics.onMinecraftAttackStart((Minecraft) (Object) this, "HEAD", null);
    }

    @Inject(method = "startAttack", at = @At("RETURN"))
    private void rlmc$afterStartAttack(CallbackInfoReturnable<Boolean> cir) {
        MiningDiagnostics.onMinecraftAttackStart((Minecraft) (Object) this, "RETURN", cir.getReturnValueZ());
    }

    /**
     * Keep vanilla's continuous mining loop in sync with the physical LMB supplied by
     * Input Router. The game window is intentionally not focused while Rocket League
     * owns the controls; after respawn vanilla can therefore pass false here despite
     * a valid external mouse hold, immediately cancelling the just-started block break.
     */
    @ModifyVariable(method = "continueAttack", at = @At("HEAD"), argsOnly = true, ordinal = 0)
    private boolean rlmc$useExternalMiningHold(boolean vanillaBreaking) {
        Minecraft client = (Minecraft) (Object) this;
        if (!BridgeTcpClient.isExternalInputMode()) return vanillaBreaking;
        boolean externalBreaking = BridgeTcpClient.shouldContinueExternalMining(client);
        MiningDiagnostics.onMinecraftMiningInputOverride(client, vanillaBreaking, externalBreaking);
        return externalBreaking;
    }

    @Inject(method = "continueAttack", at = @At("TAIL"))
    private void rlmc$afterContinueAttack(boolean breaking, CallbackInfo ci) {
        MiningDiagnostics.onMinecraftContinueAttack((Minecraft) (Object) this, breaking);
    }
}
