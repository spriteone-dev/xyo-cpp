"""Block-name classification shared by the loader and the mesher."""

from __future__ import annotations

# Blocks that are invisible or purely technical, or small non-cube shapes.
# The mesher treats every non-renderable block as air.
_EXACT_IGNORED = {
    # air and technical
    "air", "cave_air", "void_air", "structure_void", "light", "barrier",
    "moving_piston", "piston_head", "end_portal", "end_gateway",
    "nether_portal", "bubble_column",
    # small vegetation and decorations
    "short_grass", "grass", "tall_grass", "tallgrass", "fern", "large_fern",
    "dead_bush", "dandelion", "poppy", "blue_orchid", "allium", "azure_bluet",
    "cornflower", "lily_of_the_valley", "wither_rose", "oxeye_daisy",
    "seagrass", "tall_seagrass", "kelp", "kelp_plant", "sugar_cane", "bamboo",
    "bamboo_sapling", "sweet_berry_bush", "cocoa", "lily_pad", "vine",
    "glow_lichen", "sculk_vein", "hanging_roots", "crimson_roots",
    "warped_roots", "nether_sprouts", "weeping_vines", "twisting_vines",
    "cave_vines", "cave_vines_plant", "brown_mushroom", "red_mushroom",
    "crimson_fungus", "warped_fungus", "pink_petals", "wildflowers",
    "leaf_litter", "dead_fire_coral", "dead_horn_coral", "dead_tube_coral",
    "dead_brain_coral", "dead_bubble_coral",
    # interactive / flat blocks
    "torch", "wall_torch", "soul_torch", "soul_wall_torch", "redstone_torch",
    "redstone_wall_torch", "unlit_redstone_torch", "unlit_redstone_wall_torch",
    "redstone_wire", "rail", "powered_rail", "detector_rail",
    "activator_rail", "lever", "tripwire", "tripwire_hook", "fire",
    "soul_fire", "campfire", "soul_campfire", "snow", "snow_layer",
    "ladder", "scaffolding", "chain", "lightning_rod", "end_rod",
    "lantern", "soul_lantern", "flower_pot", "brewing_stand", "cauldron",
    "comparator", "repeater", "unpowered_repeater", "powered_repeater",
    "unpowered_comparator", "powered_comparator", "string", "cobweb", "web",
    "bed", "cake", "candle", "name_tag", "nether_wart", "wheat",
    "carrots", "potatoes", "beetroots", "melon_stem", "pumpkin_stem",
    "attached_melon_stem", "attached_pumpkin_stem", "farmland",
    "wall_sign", "sign", "standing_banner", "wall_banner", "skull",
    "wall_skull", "head", "wall_head", "structure_block", "jigsaw",
    "command_block", "chain_command_block", "repeating_command_block",
    "debug_stick", "knowledge_book", "turtle_egg", "sniffer_egg",
    "dragon_egg", "frosted_ice", "dirt_path", "grass_path",
    "bush", "lilac", "peony", "rose_bush", "sunflower", "big_dripleaf",
    "small_dripleaf", "pointed_dripstone", "spore_blossom",
    "mangrove_propagule", "pale_hanging_moss", "closed_eyeblossom",
    "open_eyeblossom", "resin_clump", "cactus_flower", "dried_ghast",
    "short_dry_grass", "tall_dry_grass", "firefly_bush", "sulfur_spike",
}

_IGNORED_SUFFIXES = (
    "_sapling", "_button", "_pressure_plate", "_door", "_trapdoor", "_fence",
    "_fence_gate", "_gate", "_wall", "_wall_sign", "_sign", "_hanging_sign",
    "_banner", "_carpet", "_pane", "_bars", "_torch", "_rail", "_plant",
    "_grass", "_fern", "_bush", "_vine", "_vines", "_roots", "_sprouts",
    "_fungus", "_mushroom", "_wart", "_crop", "_crops", "_stem", "_bud",
    "_candle", "_candles", "_head", "_skull", "_pot", "_bed", "_frame",
    "_fan", "_coral_fan", "_wall_fan", "_cluster", "_ladder", "_lantern",
    "_campfire", "_rod", "_chain", "_scaffolding", "_egg", "_flower",
    "_tulip", "_petals", "_litter", "_portal", "_gateway",
)

# Things that end with an ignored suffix above but are actually full blocks.
_KEEP = {
    "grass_block", "dragon_egg", "stonecutter", "mushroom_stem",
    "crimson_stem", "warped_stem", "stripped_crimson_stem",
    "stripped_warped_stem", "chorus_plant", "chorus_flower",
    "sea_pickle", "glowstone", "redstone_lamp", "smooth_stone",
    "sea_lantern", "mangrove_roots", "muddy_mangrove_roots",
}


def normalize_block_name(name: str) -> str:
    """Return a namespace-free lower-case block name."""
    if not isinstance(name, str):
        name = "minecraft:air"
    name = name.strip().lower()
    if name.startswith("minecraft:"):
        name = name[len("minecraft:"):]
    # Legacy aliases from pre-1.13 data.
    aliases = {
        "flowing_water": "water",
        "flowing_lava": "lava",
        "tallgrass": "short_grass",
        "grass": "grass_block",
        "snow_layer": "snow",
        "end_stone": "end_stone",
        "red_nether_brick": "red_nether_bricks",
        "stonebrick": "stone_bricks",
        "nether_brick": "nether_bricks",
        "hardened_clay": "terracotta",
        "stained_hardened_clay": "terracotta",
        "log": "oak_log",
        "log2": "acacia_log",
        "leaves": "oak_leaves",
        "leaves2": "acacia_leaves",
    }
    return aliases.get(name, name)


def is_renderable(name: str) -> bool:
    """True if *name* should participate in the solid voxel surface."""
    name = normalize_block_name(name)
    if name in ("air", "cave_air", "void_air") or name.startswith("potted_"):
        return False
    if name in _KEEP:
        return True
    if name in _EXACT_IGNORED:
        return False
    return not name.endswith(_IGNORED_SUFFIXES)


# ---------------------------------------------------------------------------
# Model-mode filtering
# ---------------------------------------------------------------------------
# In texture/model mode we can render proper block models for almost every
# block, including plants, fences, doors, buttons, rails and so on.  Only keep
# blocks that have no useful static model (invisible technical blocks or
# block-entity-only renderers) out of the voxel volume.
_MODEL_EXCLUDED = {
    "air", "cave_air", "void_air", "structure_void", "light", "barrier",
    "moving_piston", "bubble_column", "end_gateway", "end_portal",
    # dynamically generated/no block model
    "fire", "soul_fire", "nether_portal", "bell", "conduit",
    "decorated_pot", "sign", "banner", "bed",
    # old aliases
    "wall_sign", "wall_banner", "skull", "wall_skull", "head", "wall_head",
}

# Entity-rendered blocks whose blockstate models are empty.  Most are simply
# not shown; chest-like blocks get a simplified built-in model in the model
# resolver instead.
_MODEL_EXCLUDED_SUFFIXES = (
    "_bed", "_sign", "_hanging_sign", "_banner", "_head", "_skull",
)


def is_model_renderable(name: str) -> bool:
    """True if a block should be included in texture/model mode."""
    name = normalize_block_name(name)
    if not name:
        return False
    if name in _MODEL_EXCLUDED:
        return False
    if name.endswith(_MODEL_EXCLUDED_SUFFIXES):
        return False
    # Old names such as standing_banner/wall_hanging_sign are covered above;
    # mob heads etc. are excluded by the suffix list.
    return True


def is_fluid(name: str) -> bool:
    name = normalize_block_name(name)
    return name in ("water", "lava")


def is_air_like(name: str) -> bool:
    return not is_renderable(name)
