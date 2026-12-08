package dev.rlmc.bridge.mixin;

import dev.rlmc.bridge.BridgeTcpClient;
import net.minecraft.client.Minecraft;
import net.minecraft.core.registries.Registries;
import net.minecraft.core.component.DataComponents;
import net.minecraft.world.phys.Vec3;
import net.minecraft.world.InteractionHand;
import net.minecraft.world.entity.LivingEntity;
import net.minecraft.world.entity.EquipmentSlot;
import net.minecraft.world.item.component.ItemAttributeModifiers;
import net.minecraft.world.entity.ai.attributes.Attributes;
import net.minecraft.world.entity.player.Player;
import net.minecraft.world.item.ItemStack;
import net.minecraft.world.item.enchantment.EnchantmentHelper;
import net.minecraft.world.item.enchantment.Enchantments;

import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

/**
 * Observes main-hand swings visible to this Minecraft client, including replicated remote-player
 * swings. It reports an attack ray only; the Rocket League authority chooses the struck car/ball.
 */
@Mixin(LivingEntity.class)
public abstract class LivingEntitySwingCombatMixin {
    @Unique private long rlmc$lastCombatAttackNanos;
    @Unique private int rlmc$lastKineticSpearTick = Integer.MIN_VALUE;
    @Inject(method = "swing(Lnet/minecraft/world/InteractionHand;Z)V", at = @At("HEAD"))
    private void rlmc$forwardSteveMelee(InteractionHand hand, boolean fromServer, CallbackInfo ci) {
        if (hand != InteractionHand.MAIN_HAND) return;
        if (!((Object) this instanceof Player player)) return;
        Minecraft client = Minecraft.getInstance();
        if (client == null || client.level == null || client.player == null) return;
        long now = System.nanoTime();
        // Some attack animations are invoked once for the local player and again on replicated
        // updates. A per-player 200 ms guard prevents a single strike from applying multiple times,
        // while keeping normal Minecraft attack-speed cadence and other players independent.
        if (rlmc$lastCombatAttackNanos != 0L && now - rlmc$lastCombatAttackNanos < 200_000_000L) return;
        rlmc$lastCombatAttackNanos = now;

        ItemStack held = player.getMainHandItem();
        double damage = rlmc$mainHandAttackDamage(player, held);
        int knockback = 0;
        int sharpness = 0;
        try {
            var enchantments = client.level.registryAccess().lookupOrThrow(Registries.ENCHANTMENT);
            knockback = EnchantmentHelper.getItemEnchantmentLevel(enchantments.getOrThrow(Enchantments.KNOCKBACK), held);
            sharpness = EnchantmentHelper.getItemEnchantmentLevel(enchantments.getOrThrow(Enchantments.SHARPNESS), held);
        } catch (RuntimeException ignored) {
            // Enchantment registry lookup is unavailable during early world startup; the swing is
            // still reported with the item's normal attack damage and no enchantment bonus.
        }
        if (sharpness > 0) damage += 0.5 + 0.5 * sharpness;
        var eye = player.getEyePosition(1.0F);
        var look = player.getViewVector(1.0F);
        BridgeTcpClient.queueSteveAttack(eye.x, eye.y, eye.z,
                look.x, look.y, look.z, (float) damage, knockback, player.getId());
    }
    /**
     * Spears in 1.21.11 use the KINETIC_WEAPON component and hold-to-charge input path rather
     * than LivingEntity.swing(). Sample the active ray at 10 Hz; the RL side accepts one hit per
     * target contact and applies the spear's lost-contact cooldown. Replicated player entities
     * are included so other Minecraft players can hit RL targets in multiplayer too; the RL side
     * applies physics only on the authoritative host.
     */
    @Inject(method = "tick", at = @At("TAIL"))
    private void rlmc$forwardKineticSpearUse(CallbackInfo ci) {
        if (!((Object) this instanceof Player player)) return;
        Minecraft client = Minecraft.getInstance();
        if (client == null || client.player == null || client.level == null) return;
        if (!player.isUsingItem() || player.getUsedItemHand() != InteractionHand.MAIN_HAND) return;
        ItemStack held = player.getUseItem();
        if (held == null || held.isEmpty() || held.get(DataComponents.KINETIC_WEAPON) == null) return;
        int tick = player.tickCount;
        if (rlmc$lastKineticSpearTick != Integer.MIN_VALUE && tick - rlmc$lastKineticSpearTick < 2) return;
        rlmc$lastKineticSpearTick = tick;

        double damage = rlmc$mainHandAttackDamage(player, held);
        int knockback = 0;
        int sharpness = 0;
        try {
            var enchantments = client.level.registryAccess().lookupOrThrow(Registries.ENCHANTMENT);
            knockback = EnchantmentHelper.getItemEnchantmentLevel(enchantments.getOrThrow(Enchantments.KNOCKBACK), held);
            sharpness = EnchantmentHelper.getItemEnchantmentLevel(enchantments.getOrThrow(Enchantments.SHARPNESS), held);
        } catch (RuntimeException ignored) {
            // Keep kinetic spear support available while registries initialise or reload.
        }
        if (sharpness > 0) damage += 0.5 + 0.5 * sharpness;

        // 1.21.11's KINETIC_WEAPON stores the actual per-item multiplier. Send it with
        // Steve's forward speed; the RL side subtracts the struck target's projected velocity
        // and applies floor(relativeSpeed * damageMultiplier), matching vanilla's kinetic formula.
        var kineticWeapon = held.get(DataComponents.KINETIC_WEAPON);
        Vec3 look = player.getViewVector(1.0F);
        Vec3 velocity = player.getDeltaMovement();
        double forwardBlocksPerSecond = velocity.dot(look) * 20.0;
        var eye = player.getEyePosition(1.0F);
        BridgeTcpClient.queueSteveSpearAttack(eye.x, eye.y, eye.z,
                look.x, look.y, look.z, (float) damage, knockback, player.getId(),
                kineticWeapon.damageMultiplier(), (float) forwardBlocksPerSecond);
    }

    /**
     * Compute the effective main-hand attack-damage attribute using the actual 1.21.11 item
     * component. ItemAttributeModifiers.compute handles slot filtering and operation ordering and
     * also includes the item's default component, unlike manually adding only custom modifiers.
     */
    @Unique
    private static double rlmc$mainHandAttackDamage(Player player, ItemStack held) {
        double base = player.getAttributeBaseValue(Attributes.ATTACK_DAMAGE);
        if (!Double.isFinite(base) || base <= 0.0) base = 1.0;
        ItemAttributeModifiers modifiers = held == null || held.isEmpty()
                ? null : held.get(DataComponents.ATTRIBUTE_MODIFIERS);
        if (modifiers != null) {
            double computed = modifiers.compute(Attributes.ATTACK_DAMAGE, base, EquipmentSlot.MAINHAND);
            if (Double.isFinite(computed) && computed > 0.0)
                return Math.max(0.1, Math.min(100.0, computed));
        }
        return Math.max(0.1, Math.min(100.0, base));
    }

}
