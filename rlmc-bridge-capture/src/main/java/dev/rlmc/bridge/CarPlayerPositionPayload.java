package dev.rlmc.bridge;

import net.minecraft.network.RegistryFriendlyByteBuf;
import net.minecraft.network.codec.StreamCodec;
import net.minecraft.network.protocol.common.custom.CustomPacketPayload;
import net.minecraft.resources.Identifier;

/** Client request to place only the sending player at the car-player staging pose. */
public record CarPlayerPositionPayload() implements CustomPacketPayload {
    public static final Type<CarPlayerPositionPayload> TYPE = new Type<>(Identifier.fromNamespaceAndPath("rlmc_bridge_capture", "car_player_position"));
    public static final StreamCodec<RegistryFriendlyByteBuf, CarPlayerPositionPayload> CODEC = StreamCodec.of(
            (buf, payload) -> { }, buf -> new CarPlayerPositionPayload());
    @Override public Type<? extends CustomPacketPayload> type() { return TYPE; }
}
