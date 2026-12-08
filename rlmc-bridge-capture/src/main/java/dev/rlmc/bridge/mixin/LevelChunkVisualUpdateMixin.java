package dev.rlmc.bridge.mixin;

import dev.rlmc.bridge.MinecraftVisualTcpClient;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.core.BlockPos;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.chunk.LevelChunk;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

/** Queues incremental section rebuilds as soon as the client applies a block-state update. */
@Mixin(LevelChunk.class)
public abstract class LevelChunkVisualUpdateMixin {
    @Inject(method = "setBlockState", at = @At("RETURN"))
    private void rlmc$onSectionBlockStateChanged(BlockPos pos, BlockState state, int flags,
                                                 CallbackInfoReturnable<BlockState> cir) {
        // LevelChunk also exists on an integrated server; only client chunk updates should
        // dirty the visual stream, otherwise server/client writes can race or enqueue duplicates.
        if (!(((LevelChunk) (Object) this).getLevel() instanceof ClientLevel)) return;
        BlockState previous = cir.getReturnValue();
        if (previous == null || !previous.equals(state)) {
            MinecraftVisualTcpClient.onClientChunkBlockStateChanged(pos, previous, state);
        }
    }
}
