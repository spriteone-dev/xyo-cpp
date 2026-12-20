"""Pre-1.13 numeric block IDs (best effort, enough for old worlds).

The conversion is intentionally lossy: only the block's visual identity is
preserved.  Flattened names from 1.13+ are preferred when available.
"""

from __future__ import annotations

COLORS = (
    "white", "orange", "magenta", "light_blue", "yellow", "lime", "pink",
    "gray", "light_gray", "cyan", "purple", "blue", "brown", "green", "red",
    "black",
)

# Values from the classic 1.12 block registry.  Unknown entries become air.
_BASE = {
    0: "air", 1: "stone", 2: "grass_block", 3: "dirt", 4: "cobblestone",
    5: "oak_planks", 6: "oak_sapling", 7: "bedrock", 8: "water", 9: "water",
    10: "lava", 11: "lava", 12: "sand", 13: "gravel", 14: "gold_ore",
    15: "iron_ore", 16: "coal_ore", 17: "oak_log", 18: "oak_leaves",
    19: "sponge", 20: "glass", 21: "lapis_ore", 22: "lapis_block",
    23: "dispenser", 24: "sandstone", 25: "note_block", 26: "bed",
    27: "powered_rail", 28: "detector_rail", 29: "sticky_piston",
    30: "cobweb", 31: "short_grass", 32: "dead_bush", 33: "piston",
    34: "piston_head", 35: "white_wool", 36: "moving_piston", 37: "dandelion",
    38: "poppy", 39: "brown_mushroom", 40: "red_mushroom", 41: "gold_block",
    42: "iron_block", 43: "stone_slab", 44: "stone_slab", 45: "bricks",
    46: "tnt", 47: "bookshelf", 48: "mossy_cobblestone", 49: "obsidian",
    50: "torch", 51: "fire", 52: "spawner", 53: "oak_stairs", 54: "chest",
    55: "redstone_wire", 56: "diamond_ore", 57: "diamond_block",
    58: "crafting_table", 59: "wheat", 60: "farmland", 61: "furnace",
    62: "furnace", 63: "sign", 64: "oak_door", 65: "ladder", 66: "rail",
    67: "cobblestone_stairs", 68: "wall_sign", 69: "lever",
    70: "stone_pressure_plate", 71: "iron_door", 72: "oak_pressure_plate",
    73: "redstone_ore", 74: "redstone_ore", 75: "redstone_torch",
    76: "redstone_torch", 77: "stone_button", 78: "snow", 79: "ice",
    80: "snow_block", 81: "cactus", 82: "clay", 83: "sugar_cane",
    84: "jukebox", 85: "oak_fence", 86: "pumpkin", 87: "netherrack",
    88: "soul_sand", 89: "glowstone", 90: "nether_portal",
    91: "jack_o_lantern", 92: "cake", 93: "repeater", 94: "repeater",
    95: "white_stained_glass", 96: "oak_trapdoor", 97: "stone",
    98: "stone_bricks", 99: "brown_mushroom_block", 100: "red_mushroom_block",
    101: "iron_bars", 102: "glass_pane", 103: "melon", 104: "pumpkin_stem",
    105: "melon_stem", 106: "vine", 107: "oak_fence_gate",
    108: "brick_stairs", 109: "stone_brick_stairs", 110: "mycelium",
    111: "lily_pad", 112: "nether_bricks", 113: "nether_brick_fence",
    114: "nether_brick_stairs", 115: "nether_wart", 116: "enchanting_table",
    117: "brewing_stand", 118: "cauldron", 119: "nether_portal",
    120: "end_portal_frame", 121: "end_stone", 122: "dragon_egg",
    123: "redstone_lamp", 124: "redstone_lamp", 125: "oak_planks",
    126: "oak_slab", 127: "cocoa", 128: "sandstone_stairs",
    129: "emerald_ore", 130: "ender_chest", 131: "tripwire_hook",
    132: "tripwire", 133: "emerald_block", 134: "spruce_stairs",
    135: "birch_stairs", 136: "jungle_stairs", 137: "command_block",
    138: "beacon", 139: "cobblestone_wall", 140: "flower_pot",
    141: "carrots", 142: "potatoes", 143: "oak_button", 144: "skeleton_skull",
    145: "anvil", 146: "trapped_chest", 147: "light_weighted_pressure_plate",
    148: "heavy_weighted_pressure_plate", 149: "repeater", 150: "repeater",
    151: "daylight_detector", 152: "redstone_block", 153: "quartz_ore",
    154: "hopper", 155: "quartz_block", 156: "quartz_stairs",
    157: "activator_rail", 158: "dropper", 159: "terracotta",
    160: "white_stained_glass_pane", 161: "acacia_leaves", 162: "acacia_log",
    163: "acacia_stairs", 164: "dark_oak_stairs", 165: "slime_block",
    166: "barrier", 167: "iron_trapdoor", 168: "prismarine", 169: "sea_lantern",
    170: "hay_block", 171: "white_carpet", 172: "terracotta", 173: "coal_block",
    174: "packed_ice", 175: "short_grass", 176: "white_banner",
    177: "white_wall_banner", 178: "daylight_detector", 179: "red_sandstone",
    180: "red_sandstone_stairs", 181: "red_sandstone_slab",
    182: "red_sandstone_slab", 183: "spruce_fence_gate", 184: "birch_fence_gate",
    185: "jungle_fence_gate", 186: "dark_oak_fence_gate",
    187: "acacia_fence_gate", 188: "spruce_fence", 189: "birch_fence",
    190: "jungle_fence", 191: "dark_oak_fence", 192: "acacia_fence",
    193: "spruce_door", 194: "birch_door", 195: "jungle_door",
    196: "acacia_door", 197: "dark_oak_door", 198: "end_rod",
    199: "chorus_plant", 200: "chorus_flower", 201: "purpur_block",
    202: "purpur_pillar", 203: "purpur_stairs", 204: "purpur_slab",
    205: "purpur_slab", 206: "end_stone_bricks", 207: "beetroots",
    208: "dirt_path", 209: "end_gateway", 210: "repeating_command_block",
    211: "chain_command_block", 212: "frosted_ice", 213: "magma_block",
    214: "nether_wart_block", 215: "red_nether_bricks", 216: "bone_block",
    217: "structure_void", 218: "observer",
}
for _i in range(16):
    _BASE[219 + _i] = COLORS[_i] + "_shulker_box"
    _BASE[235 + _i] = COLORS[_i] + "_glazed_terracotta"
    _BASE[251 + _i] = COLORS[_i] + "_concrete"
    _BASE[252 + _i] = COLORS[_i] + "_concrete_powder"

_WOODS = ("oak", "spruce", "birch", "jungle", "acacia", "dark_oak")
_WOOL_COLORS = COLORS


def legacy_block_name(block_id: int, meta: int = 0) -> str:
    """Return a flattened-style block name for a pre-1.13 (id, data) pair."""
    block_id &= 0xFFFF
    meta &= 0xF
    if block_id not in _BASE:
        return "air"

    if block_id == 1:  # stone variants
        return ("stone", "granite", "polished_granite", "diorite",
                "polished_diorite", "andesite", "polished_andesite")[min(meta, 6)]
    if block_id == 3:
        return ("dirt", "coarse_dirt", "podzol")[min(meta, 2)]
    if block_id == 5:
        return _WOODS[min(meta, 5)] + "_planks"
    if block_id == 12:
        return "red_sand" if meta & 1 else "sand"
    if block_id == 17:
        return _WOODS[min(meta & 3, 3)] + "_log"
    if block_id == 18:
        return _WOODS[min(meta & 3, 3)] + "_leaves"
    if block_id == 24:
        return ("sandstone", "chiseled_sandstone", "cut_sandstone")[min(meta, 2)]
    if block_id == 31:
        return "fern" if meta == 2 else "short_grass"
    if block_id == 35:
        return COLORS[meta] + "_wool"
    if block_id == 38:
        return ("poppy", "blue_orchid", "allium", "azure_bluet", "red_tulip",
                "orange_tulip", "white_tulip", "pink_tulip", "oxeye_daisy")[min(meta, 8)]
    if block_id in (43, 44):
        if meta == 0:
            return "smooth_stone_slab" if block_id == 43 else "stone_slab"
        return ("stone_slab", "sandstone_slab", "petrified_oak_slab",
                "cobblestone_slab", "brick_slab", "stone_brick_slab",
                "nether_brick_slab", "quartz_slab")[min(meta, 7)]
    if block_id == 95:
        return COLORS[meta] + "_stained_glass"
    if block_id == 97:
        return ("stone", "cobblestone", "stone_bricks")[min(meta, 2)]
    if block_id == 98:
        return ("stone_bricks", "mossy_stone_bricks", "cracked_stone_bricks",
                "chiseled_stone_bricks")[min(meta, 3)]
    if block_id == 125:
        return _WOODS[min(meta & 7, 5)] + "_planks"
    if block_id == 126:
        return _WOODS[min(meta & 7, 5)] + "_slab"
    if block_id == 139:
        return "cobblestone_wall"
    if block_id == 159:
        return COLORS[meta] + "_terracotta"
    if block_id == 160:
        return COLORS[meta] + "_stained_glass_pane"
    if block_id == 161:
        return ("acacia_leaves", "dark_oak_leaves")[min(meta & 1, 1)]
    if block_id == 162:
        return ("acacia_log", "dark_oak_log")[min(meta & 1, 1)]
    if block_id == 168:
        return ("prismarine", "prismarine_bricks", "dark_prismarine")[min(meta, 2)]
    if block_id == 171:
        return COLORS[meta] + "_carpet"
    if block_id == 175:
        # tall plants: only the full-block-ish ones would render poorly
        return "short_grass"
    if block_id == 179:
        return ("red_sandstone", "chiseled_red_sandstone", "cut_red_sandstone")[min(meta, 2)]
    if block_id == 181:
        return "red_sandstone"
    if block_id == 182:
        return "red_sandstone_slab"
    if block_id in (176, 177):
        return COLORS[meta] + ("_banner" if block_id == 176 else "_wall_banner")
    if block_id == 171:  # unreachable, kept for clarity
        return COLORS[meta] + "_carpet"
    return _BASE[block_id]


__all__ = ["legacy_block_name", "COLORS"]
