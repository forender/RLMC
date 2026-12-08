package dev.rlmc.bridge.mixin;

import dev.rlmc.bridge.BridgeTcpClient;
import net.minecraft.client.Minecraft;
import net.minecraft.client.MouseHandler;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.Redirect;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

/**
 * Injects relative mouse deltas from the background Windows collector into vanilla MouseHandler.
 * The normal Minecraft turnPlayer path is preserved, so Minecraft's sensitivity, inverted-Y,
 * and smooth-camera settings are still used while Rocket League owns Windows focus.
 */
@Mixin(MouseHandler.class)
public abstract class MouseHandlerMixin {
    @Shadow private double accumulatedDX;
    @Shadow private double accumulatedDY;
    @Shadow private boolean mouseGrabbed;

    @Unique private boolean rlmc$restoreMouseGrabbed;
    @Unique private boolean rlmc$previousMouseGrabbed;

    @Inject(method = "handleAccumulatedMovement", at = @At("HEAD"))
    private void rlmc$addBackgroundMouseDeltas(CallbackInfo ci) {
        if (!BridgeTcpClient.isExternalInputMode()) {
            rlmc$restoreMouseGrabbed = false;
            return;
        }

        Minecraft client = Minecraft.getInstance();
        // GUI deltas are drained on START_CLIENT_TICK so cursor movement and click coordinates
        // remain deterministic even while this window is not focused. This hook handles look only.
        if (client.screen != null) {
            rlmc$restoreMouseGrabbed = false;
            return;
        }
        BridgeTcpClient.MouseDelta delta = BridgeTcpClient.consumeExternalMouseDelta(true);
        if (delta.dx() == 0.0 && delta.dy() == 0.0) {
            rlmc$restoreMouseGrabbed = false;
            return;
        }

        accumulatedDX += delta.dx();
        accumulatedDY += delta.dy();

        // handleAccumulatedMovement normally ignores the look input while the Minecraft
        // window is unfocused. The redirect below bypasses only that focus guard in Steve mode.
        // Temporarily make the usual mouse-grab guard pass for this one invocation.
        rlmc$previousMouseGrabbed = mouseGrabbed;
        rlmc$restoreMouseGrabbed = !mouseGrabbed;
        if (rlmc$restoreMouseGrabbed) {
            mouseGrabbed = true;
        }
    }

    @Redirect(
            method = "handleAccumulatedMovement",
            at = @At(
                    value = "INVOKE",
                    target = "Lnet/minecraft/client/Minecraft;isWindowActive()Z"
            )
    )
    private boolean rlmc$allowBackgroundMouseLook(Minecraft client) {
        // This does not steal focus from Rocket League. It only lets vanilla apply mouse deltas
        // that our input bridge injected while the Minecraft window is inactive.
        return BridgeTcpClient.isExternalInputMode() || client.isWindowActive();
    }

    @Inject(method = "handleAccumulatedMovement", at = @At("RETURN"))
    private void rlmc$restoreBackgroundMouseState(CallbackInfo ci) {
        if (rlmc$restoreMouseGrabbed) {
            mouseGrabbed = rlmc$previousMouseGrabbed;
            rlmc$restoreMouseGrabbed = false;
        }
    }
}
