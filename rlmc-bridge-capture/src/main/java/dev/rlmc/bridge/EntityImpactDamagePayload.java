package dev.rlmc.bridge;

import net.minecraft.network.RegistryFriendlyByteBuf;
import net.minecraft.network.codec.StreamCodec;
import net.minecraft.network.protocol.common.custom.CustomPacketPayload;
import net.minecraft.resources.Identifier;

/** Serverbound request to damage one living entity after an RL car contact.
 * The server derives HP damage from the bounded impact speed and validates the target. */
public record EntityImpactDamagePayload(int entityId, float impactSpeedRLUnitsPerSecond) implements CustomPacketPayload {
    public static final Type<EntityImpactDamagePayload> TYPE = new Type<>(
            Identifier.fromNamespaceAndPath("rlmc_bridge_capture", "rl_car_mob_impact"));

    public static final StreamCodec<RegistryFriendlyByteBuf, EntityImpactDamagePayload> CODEC = StreamCodec.of(
            (buf, payload) -> {
                buf.writeInt(payload.entityId);
                buf.writeFloat(payload.impactSpeedRLUnitsPerSecond);
            },
            buf -> new EntityImpactDamagePayload(buf.readInt(), buf.readFloat()));

    @Override
    public Type<? extends CustomPacketPayload> type() {
        return TYPE;
    }
}
