package dev.rlmc.bridge;

import net.minecraft.network.RegistryFriendlyByteBuf;
import net.minecraft.network.codec.StreamCodec;
import net.minecraft.network.protocol.common.custom.CustomPacketPayload;
import net.minecraft.resources.Identifier;

/** Server-relayed role state for hiding and disabling the physics of a Steve player's RL car. */
public record RlmcSteveRolePayload(long sequence, String owner, boolean enabled) implements CustomPacketPayload {
    public static final Type<RlmcSteveRolePayload> TYPE = new Type<>(
            Identifier.fromNamespaceAndPath("rlmc_bridge_capture", "steve_role"));
    public static final StreamCodec<RegistryFriendlyByteBuf, RlmcSteveRolePayload> CODEC = StreamCodec.of(
            (buf, payload) -> {
                buf.writeVarLong(payload.sequence);
                buf.writeUtf(payload.owner, 64);
                buf.writeBoolean(payload.enabled);
            },
            buf -> new RlmcSteveRolePayload(buf.readVarLong(), buf.readUtf(64), buf.readBoolean()));

    public RlmcSteveRolePayload {
        if (sequence < 0 || owner == null || owner.isBlank() || owner.length() > 64)
            throw new IllegalArgumentException("Invalid RLMC Steve-role payload");
    }

    @Override public Type<? extends CustomPacketPayload> type() { return TYPE; }
}
