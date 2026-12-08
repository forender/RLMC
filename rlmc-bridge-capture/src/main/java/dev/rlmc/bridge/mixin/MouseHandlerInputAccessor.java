package dev.rlmc.bridge.mixin;

import net.minecraft.client.MouseHandler;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Accessor;

/** Exposes the state vanilla polls while continuously attacking/mining. */
@Mixin(MouseHandler.class)
public interface MouseHandlerInputAccessor {
    @Accessor("isLeftPressed") boolean rlmc$isLeftPressed();
    @Accessor("isRightPressed") boolean rlmc$isRightPressed();
    @Accessor("isMiddlePressed") boolean rlmc$isMiddlePressed();
    @Accessor("isLeftPressed") void rlmc$setLeftPressed(boolean pressed);
    @Accessor("isRightPressed") void rlmc$setRightPressed(boolean pressed);
    @Accessor("isMiddlePressed") void rlmc$setMiddlePressed(boolean pressed);
}
