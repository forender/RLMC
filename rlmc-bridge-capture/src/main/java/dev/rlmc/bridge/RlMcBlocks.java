package dev.rlmc.bridge;

import net.minecraft.core.Registry;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.core.registries.Registries;
import net.minecraft.resources.Identifier;
import net.minecraft.resources.ResourceKey;
import net.minecraft.world.level.block.SoundType;
import net.minecraft.world.item.CreativeModeTabs;
import net.fabricmc.fabric.api.itemgroup.v1.ItemGroupEvents;
import net.minecraft.world.item.BlockItem;
import net.minecraft.world.item.Item;
import net.minecraft.world.level.block.Block;
import net.minecraft.world.level.block.state.BlockBehaviour;

/** Shared custom block used by the arena datapack for invisible, full-cube, unbreakable walls. */
public final class RlMcBlocks {
    public static final ResourceKey<Block> INVISIBLE_BEDROCK_KEY = ResourceKey.create(
            Registries.BLOCK, Identifier.fromNamespaceAndPath(RlMcBridge.MOD_ID, "invisible_bedrock"));

    public static final Block INVISIBLE_BEDROCK = Registry.register(
            BuiltInRegistries.BLOCK, INVISIBLE_BEDROCK_KEY,
            new Block(BlockBehaviour.Properties.of()
                    .setId(INVISIBLE_BEDROCK_KEY)
                    .strength(-1.0F, 3600000.0F)
                    .sound(SoundType.STONE)));

    public static final ResourceKey<Item> INVISIBLE_BEDROCK_ITEM_KEY = ResourceKey.create(
            Registries.ITEM, Identifier.fromNamespaceAndPath(RlMcBridge.MOD_ID, "invisible_bedrock"));

    public static final Item INVISIBLE_BEDROCK_ITEM = Registry.register(
            BuiltInRegistries.ITEM, INVISIBLE_BEDROCK_ITEM_KEY,
            new BlockItem(INVISIBLE_BEDROCK, new Item.Properties().setId(INVISIBLE_BEDROCK_ITEM_KEY)));

    private RlMcBlocks() {}

    /** Forces registration during common/server initialization. */
    public static void initialize() {
        ItemGroupEvents.modifyEntriesEvent(CreativeModeTabs.FUNCTIONAL_BLOCKS)
                .register(entries -> entries.accept(INVISIBLE_BEDROCK_ITEM));
    }
}
