package dev.rlmc.bridge;

import net.minecraft.network.RegistryFriendlyByteBuf;
import net.minecraft.network.codec.StreamCodec;
import net.minecraft.network.protocol.common.custom.CustomPacketPayload;
import net.minecraft.resources.Identifier;

/** Server-authoritative kickoff gate placement/lock for the RLMC-linked Minecraft player only. */
public record KickoffLockPayload(double x, double z, int durationTicks) implements CustomPacketPayload {
    public static final Type<KickoffLockPayload> TYPE = new Type<>(
            Identifier.fromNamespaceAndPath("rlmc_bridge_capture", "kickoff_lock"));

    public static final StreamCodec<RegistryFriendlyByteBuf, KickoffLockPayload> CODEC = StreamCodec.of(
            (buf, payload) -> {
                buf.writeDouble(payload.x);
                buf.writeDouble(payload.z);
                buf.writeVarInt(payload.durationTicks);
            },
            buf -> new KickoffLockPayload(buf.readDouble(), buf.readDouble(), buf.readVarInt()));

    @Override
    public Type<? extends CustomPacketPayload> type() { return TYPE; }
}
