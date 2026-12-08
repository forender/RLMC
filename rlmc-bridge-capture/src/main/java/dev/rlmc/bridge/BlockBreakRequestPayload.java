package dev.rlmc.bridge;

import net.minecraft.network.RegistryFriendlyByteBuf;
import net.minecraft.network.codec.StreamCodec;
import net.minecraft.network.protocol.common.custom.CustomPacketPayload;
import net.minecraft.resources.Identifier;

/**
 * Serverbound request for an RL car impact to break one block in the shared arena.
 * The expected state ID prevents delayed collision-cache packets from breaking a replacement block.
 */
public record BlockBreakRequestPayload(int x, int y, int z, int expectedStateId) implements CustomPacketPayload {
    public static final Type<BlockBreakRequestPayload> TYPE = new Type<>(
            Identifier.fromNamespaceAndPath("rlmc_bridge_capture", "rl_car_break_block"));

    public static final StreamCodec<RegistryFriendlyByteBuf, BlockBreakRequestPayload> CODEC = StreamCodec.of(
            (buf, payload) -> {
                buf.writeInt(payload.x);
                buf.writeInt(payload.y);
                buf.writeInt(payload.z);
                buf.writeInt(payload.expectedStateId);
            },
            buf -> new BlockBreakRequestPayload(buf.readInt(), buf.readInt(), buf.readInt(), buf.readInt()));

    @Override
    public Type<? extends CustomPacketPayload> type() {
        return TYPE;
    }
}
