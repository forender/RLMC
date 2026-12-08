package dev.rlmc.bridge;

import net.minecraft.network.RegistryFriendlyByteBuf;
import net.minecraft.network.codec.StreamCodec;
import net.minecraft.network.protocol.common.custom.CustomPacketPayload;
import net.minecraft.resources.Identifier;

/** Serverbound request from the local Minecraft client to teleport the player to arena origin. */
public record CenterRequestPayload() implements CustomPacketPayload {
    public static final CenterRequestPayload INSTANCE = new CenterRequestPayload();

    public static final Type<CenterRequestPayload> TYPE = new Type<>(
            Identifier.fromNamespaceAndPath("rlmc_bridge_capture", "center_request"));

    public static final StreamCodec<RegistryFriendlyByteBuf, CenterRequestPayload> CODEC =
            StreamCodec.unit(INSTANCE);

    @Override
    public Type<? extends CustomPacketPayload> type() {
        return TYPE;
    }
}
