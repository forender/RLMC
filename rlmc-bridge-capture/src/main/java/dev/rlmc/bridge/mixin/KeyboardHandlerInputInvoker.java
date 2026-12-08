package dev.rlmc.bridge.mixin;

import net.minecraft.client.KeyboardHandler;
import net.minecraft.client.input.CharacterEvent;
import net.minecraft.client.input.KeyEvent;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Invoker;

/**
 * Injects remote keyboard/character events through Minecraft's normal KeyboardHandler callbacks.
 * This keeps chat editing, keybinds, modifiers, repeat and Unicode handling in the vanilla path.
 */
@Mixin(KeyboardHandler.class)
public interface KeyboardHandlerInputInvoker {
    @Invoker("keyPress")
    void rlmc$invokeKeyPress(long windowPointer, int action, KeyEvent event);

    @Invoker("charTyped")
    void rlmc$invokeCharTyped(long windowPointer, CharacterEvent event);
}
