package dev.rlmc.bridge;

import net.minecraft.network.RegistryFriendlyByteBuf;
import net.minecraft.network.codec.StreamCodec;
import net.minecraft.network.protocol.common.custom.CustomPacketPayload;
import net.minecraft.resources.Identifier;

/** Authoritative Rocket League car state relayed by the Minecraft server to every RLMC peer. */
public record RlmcCarStatePayload(long sequence, String owner, float hp, boolean steveMode)
        implements CustomPacketPayload {
    public static final Type<RlmcCarStatePayload> TYPE = new Type<>(
            Identifier.fromNamespaceAndPath("rlmc_bridge_capture", "car_state"));

    public static final StreamCodec<RegistryFriendlyByteBuf, RlmcCarStatePayload> CODEC = StreamCodec.of(
            (buf, payload) -> {
                buf.writeVarLong(payload.sequence);
                buf.writeUtf(payload.owner, 64);
                buf.writeFloat(payload.hp);
                buf.writeBoolean(payload.steveMode);
            },
            buf -> new RlmcCarStatePayload(buf.readVarLong(), buf.readUtf(64), buf.readFloat(), buf.readBoolean()));

    public RlmcCarStatePayload {
        if (sequence < 0 || owner == null || owner.isBlank() || owner.length() > 64 ||
                !Float.isFinite(hp) || hp < 0.0f || hp > 20.0f) {
            throw new IllegalArgumentException("Invalid RLMC car state payload");
        }
    }

    @Override
    public Type<? extends CustomPacketPayload> type() { return TYPE; }
}
