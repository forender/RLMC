package dev.rlmc.bridge.mixin;

import dev.rlmc.bridge.PlacedBlockTracker;
import dev.rlmc.bridge.MiningDiagnostics;
import net.minecraft.client.Minecraft;
import net.minecraft.core.Direction;
import net.minecraft.client.multiplayer.MultiPlayerGameMode;
import net.minecraft.client.player.LocalPlayer;
import net.minecraft.core.BlockPos;
import net.minecraft.world.InteractionHand;
import net.minecraft.world.InteractionResult;
import net.minecraft.world.phys.BlockHitResult;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(MultiPlayerGameMode.class)
public abstract class MultiPlayerGameModeMixin {
    @Unique private boolean rlmc$wasDestroyingBeforeStop;

    @Inject(method = "startDestroyBlock", at = @At("HEAD"))
    private void rlmc$beforeStartDestroyBlock(BlockPos pos, Direction direction, CallbackInfoReturnable<Boolean> cir) {
        MiningDiagnostics.onGameModeEvent("MultiPlayerGameMode.startDestroyBlock.HEAD",
                Minecraft.getInstance(), pos, "direction=" + direction);
    }

    @Inject(method = "startDestroyBlock", at = @At("RETURN"))
    private void rlmc$afterStartDestroyBlock(BlockPos pos, Direction direction, CallbackInfoReturnable<Boolean> cir) {
        MiningDiagnostics.onGameModeEvent("MultiPlayerGameMode.startDestroyBlock.RETURN",
                Minecraft.getInstance(), pos, "direction=" + direction + " result=" + cir.getReturnValueZ());
    }

    @Inject(method = "continueDestroyBlock", at = @At("RETURN"))
    private void rlmc$afterContinueDestroyBlock(BlockPos pos, Direction direction, CallbackInfoReturnable<Boolean> cir) {
        MiningDiagnostics.onContinueDestroyBlock(Minecraft.getInstance(), pos, cir.getReturnValueZ());
    }

    @Inject(method = "stopDestroyBlock", at = @At("HEAD"))
    private void rlmc$beforeStopDestroyBlock(CallbackInfo ci) {
        Minecraft client = Minecraft.getInstance();
        rlmc$wasDestroyingBeforeStop = client.gameMode != null && client.gameMode.isDestroying();
        if (rlmc$wasDestroyingBeforeStop) {
            MiningDiagnostics.onGameModeEvent("MultiPlayerGameMode.stopDestroyBlock.HEAD",
                    client, null, "cancelRequested");
        }
    }

    @Inject(method = "stopDestroyBlock", at = @At("TAIL"))
    private void rlmc$afterStopDestroyBlock(CallbackInfo ci) {
        Minecraft client = Minecraft.getInstance();
        if (rlmc$wasDestroyingBeforeStop || (client.gameMode != null && client.gameMode.isDestroying())) {
            MiningDiagnostics.onGameModeEvent("MultiPlayerGameMode.stopDestroyBlock.TAIL",
                    client, null, "cancelCompleted");
        }
        rlmc$wasDestroyingBeforeStop = false;
    }
    @Inject(method = "useItemOn", at = @At("HEAD"))
    private void rlmc$beforeUseItemOn(LocalPlayer player, InteractionHand hand, BlockHitResult hitResult,
                                      CallbackInfoReturnable<InteractionResult> cir) {
        PlacedBlockTracker.beginPlacement(player, hand, hitResult);
    }

    @Inject(method = "useItemOn", at = @At("RETURN"))
    private void rlmc$afterUseItemOn(LocalPlayer player, InteractionHand hand, BlockHitResult hitResult,
                                     CallbackInfoReturnable<InteractionResult> cir) {
        PlacedBlockTracker.finishPlacement(player, cir.getReturnValue());
    }

    @Inject(method = "destroyBlock", at = @At("RETURN"))
    private void rlmc$afterDestroyBlock(BlockPos pos, CallbackInfoReturnable<Boolean> cir) {
        MiningDiagnostics.onGameModeEvent("MultiPlayerGameMode.destroyBlock.RETURN",
                Minecraft.getInstance(), pos, "result=" + cir.getReturnValueZ());
        if (cir.getReturnValueZ()) {
            LocalPlayer player = net.minecraft.client.Minecraft.getInstance().player;
            PlacedBlockTracker.afterBreak(player, pos);
        }
    }
}
