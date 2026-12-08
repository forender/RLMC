package dev.rlmc.bridge.mixin;

import dev.rlmc.bridge.BridgeTcpClient;
import dev.rlmc.bridge.MiningDiagnostics;
import net.minecraft.client.Minecraft;
import net.minecraft.network.protocol.game.ClientboundRespawnPacket;
import net.minecraft.network.protocol.game.ClientboundSetHealthPacket;
import net.minecraft.client.multiplayer.ClientPacketListener;
import net.minecraft.network.protocol.game.ClientboundExplodePacket;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

/** Sends authoritative Minecraft explosion events across the existing RLMC localhost bridge. */
@Mixin(ClientPacketListener.class)
public abstract class ClientPacketListenerExplosionMixin {
    @Inject(method = "handleExplosion", at = @At("HEAD"))
    private void rlmc$forwardExplosionToRocketLeague(ClientboundExplodePacket packet, CallbackInfo ci) {
        if (packet == null) return;
        var center = packet.center();
        BridgeTcpClient.queueExplosion(center.x, center.y, center.z, packet.radius());
    }

    @Inject(method = "handleRespawn", at = @At("TAIL"))
    private void rlmc$traceRespawnApplied(ClientboundRespawnPacket packet, CallbackInfo ci) {
        MiningDiagnostics.onRespawnPacketApplied(Minecraft.getInstance());
    }

    @Inject(method = "handleSetHealth", at = @At("TAIL"))
    private void rlmc$traceHealthApplied(ClientboundSetHealthPacket packet, CallbackInfo ci) {
        MiningDiagnostics.onHealthPacketApplied(Minecraft.getInstance());
    }
}
