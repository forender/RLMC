package dev.rlmc.bridge.mixin;

import dev.rlmc.bridge.BridgeTcpClient;
import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.GuiGraphics;
import net.minecraft.client.gui.screens.ChatScreen;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.ModifyVariable;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

/** Makes chat hover/link/history rendering use the unfocused virtual cursor. */
@Mixin(ChatScreen.class)
public abstract class ChatScreenVirtualCursorMixin {
    @ModifyVariable(method = "render(Lnet/minecraft/client/gui/GuiGraphics;IIF)V", at = @At("HEAD"), argsOnly = true, index = 2)
    private int rlmc$virtualMouseX(int original) {
        Minecraft client = Minecraft.getInstance();
        return BridgeTcpClient.shouldUseVirtualCursor(client) ? BridgeTcpClient.virtualCursorX() : original;
    }

    @ModifyVariable(method = "render(Lnet/minecraft/client/gui/GuiGraphics;IIF)V", at = @At("HEAD"), argsOnly = true, index = 3)
    private int rlmc$virtualMouseY(int original) {
        Minecraft client = Minecraft.getInstance();
        return BridgeTcpClient.shouldUseVirtualCursor(client) ? BridgeTcpClient.virtualCursorY() : original;
    }

    @Inject(method = "render(Lnet/minecraft/client/gui/GuiGraphics;IIF)V", at = @At("TAIL"))
    private void rlmc$drawVirtualCursor(GuiGraphics graphics, int mouseX, int mouseY, float partialTick, CallbackInfo ci) {
        Minecraft client = Minecraft.getInstance();
        if (BridgeTcpClient.shouldUseVirtualCursor(client)) BridgeTcpClient.renderVirtualCursor(graphics);
    }
}
