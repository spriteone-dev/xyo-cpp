"""Block colours for the Scratch renderer.

Colours are deliberately approximate: a 3D viewer only needs one representative
colour per block.  A Java resource pack can be supplied to derive the colours
from the real textures (average colour of each texture).
"""

from __future__ import annotations

import os
import struct
import zipfile
import zlib

from .blocks import normalize_block_name

RGB = tuple  # (r, g, b)


def _hex(value: int):
    return ((value >> 16) & 0xFF, (value >> 8) & 0xFF, value & 0xFF)


def _dim_hex(value: int, factor: float):
    return tuple(int(c * factor) for c in _hex(value))


COLOR_HEX = {
    "white": 0xF9FFFE, "orange": 0xF9801D, "magenta": 0xC74EBD,
    "light_blue": 0x3AB3DA, "yellow": 0xFED83D, "lime": 0x80C71F,
    "pink": 0xF38BAA, "gray": 0x474F52, "light_gray": 0x9D9D97,
    "cyan": 0x169C9C, "purple": 0x8932B8, "blue": 0x3C44AA,
    "brown": 0x835432, "green": 0x5E7C16, "red": 0xB02E26,
    "black": 0x1D1D21,
}

# wood -> (planks, log top, log side, leaves)
WOOD_COLORS = {
    "oak": (0xB8945F, 0xB8945F, 0x6B5133, 0x4A7A2A),
    "spruce": (0x735733, 0x7A5C32, 0x3B2A15, 0x3C5A2A),
    "birch": (0xC8B77A, 0xC8B77A, 0xD7D3C8, 0x5E8A3A),
    "jungle": (0xA6754B, 0xA6754B, 0x5D4A24, 0x3E7A1E),
    "acacia": (0xB05B33, 0xA85A32, 0x676157, 0x5A7A2A),
    "dark_oak": (0x4A3319, 0x4A3319, 0x3E2C1A, 0x2E5A1E),
    "mangrove": (0x773932, 0x6A4A3A, 0x4A3025, 0x4A7A2A),
    "cherry": (0xE8B7B7, 0xD7A0A8, 0x3A2330, 0xF0A0C0),
    "bamboo": (0xC9A857, 0xD8C36A, 0x7A9A42, 0x6A9A3A),
    "crimson": (0x65313B, 0x7A3A45, 0x5A2A35, 0x8A2A3A),
    "warped": (0x2A6A68, 0x3A8A88, 0x2A5A5A, 0x2A8A7A),
    "pale_oak": (0xE0E0D8, 0xC8C0B0, 0x6A6A62, 0x6A7A6A),
}

# block name (namespace-free) -> (top, side) as hex numbers
BLOCK_HEX = {
    "grass_block": (0x7FB238, 0x6A9A3A),
    "dirt": (0x866043, 0x866043),
    "coarse_dirt": (0x77563A, 0x77563A),
    "podzol": (0x4A5A1A, 0x5A3B1E),
    "rooted_dirt": (0x906A50, 0x8A6048),
    "mud": (0x3C3440, 0x3C3440),
    "clay": (0x9EA4B4, 0x9EA4B4),
    "gravel": (0x857F7B, 0x857F7B),
    "sand": (0xDBD3A0, 0xDBD3A0),
    "red_sand": (0xB35A1E, 0xB65E22),
    "suspicious_sand": (0xD8CC98, 0xD8CC98),
    "suspicious_gravel": (0x857F7B, 0x857F7B),
    "stone": (0x7F7F7F, 0x7F7F7F),
    "smooth_stone": (0x9A9A9A, 0x9A9A9A),
    "granite": (0x996B5A, 0x996B5A),
    "polished_granite": (0x9A6B5A, 0x9A6B5A),
    "diorite": (0xBDBCBC, 0xBDBCBC),
    "polished_diorite": (0xC5C4C4, 0xC5C4C4),
    "andesite": (0x898989, 0x898989),
    "polished_andesite": (0x848484, 0x848484),
    "cobblestone": (0x7A7A7A, 0x767676),
    "mossy_cobblestone": (0x6A7A5A, 0x667656),
    "stone_bricks": (0x7A7A7A, 0x777777),
    "mossy_stone_bricks": (0x6A7A5A, 0x677756),
    "cracked_stone_bricks": (0x757575, 0x757575),
    "chiseled_stone_bricks": (0x7A7A7A, 0x7A7A7A),
    "infested_stone": (0x7F7F7F, 0x7F7F7F),
    "bedrock": (0x555555, 0x505050),
    "ancient_debris": (0x6A5A5A, 0x5A4A4A),
    "bee_nest": (0xC09A3A, 0xB48A2E),
    "mushroom_stem": (0xC8C0B8, 0xB8B0A8),
    "red_mushroom_block": (0xC0302A, 0xB02C26),
    "brown_mushroom_block": (0x8A6A4A, 0x826244),
    "spawner": (0x24323C, 0x1E2A33),
    "potent_sulfur": (0xD8C23A, 0xCCB430),
    "cinnabar": (0xB53A2A, 0xA83224),
    "sulfur": (0xD8C23A, 0xCBB532),
    "sulfur_spike": (0xD8C23A, 0xCBB532),
    "deepslate": (0x4A4A50, 0x45454A),
    "cobbled_deepslate": (0x4A4A50, 0x48484D),
    "polished_deepslate": (0x4A4A50, 0x48484D),
    "deepslate_bricks": (0x46464A, 0x444448),
    "deepslate_tiles": (0x3A3D42, 0x383B40),
    "chiseled_deepslate": (0x3A3D42, 0x3A3D42),
    "tuff": (0x6A6A5A, 0x68685A),
    "polished_tuff": (0x6E6E60, 0x6E6E60),
    "tuff_bricks": (0x666658, 0x666658),
    "calcite": (0xDCDCDC, 0xDCDCDC),
    "dripstone_block": (0x8A6A5A, 0x8A6A5A),
    "pointed_dripstone": (0x8A6A5A, 0x8A6A5A),
    "water": (0x3F76E4, 0x3A6CD8),
    "lava": (0xD45A12, 0xC8520E),
    "ice": (0x8FB4FF, 0x8FB4FF),
    "packed_ice": (0x8FB4FF, 0x8FB4FF),
    "blue_ice": (0x74A8FF, 0x74A8FF),
    "frosted_ice": (0x9FC0FF, 0x9FC0FF),
    "snow_block": (0xF0F0F0, 0xECECEC),
    "powder_snow": (0xF2F8FF, 0xF2F8FF),
    "glass": (0xD8EEF8, 0xD0E8F4),
    "tinted_glass": (0x383438, 0x383438),
    "glass_pane": (0xD8EEF8, 0xD0E8F4),
    "glowstone": (0xCDA85A, 0xC8A050),
    "sea_lantern": (0xBFE0D0, 0xB8D8C8),
    "redstone_lamp": (0x8A5A2A, 0x855626),
    "obsidian": (0x1B1428, 0x1A1326),
    "crying_obsidian": (0x2A1A4A, 0x281848),
    "netherrack": (0x6B2C2C, 0x682929),
    "nether_bricks": (0x2D1720, 0x2B151E),
    "red_nether_bricks": (0x450A0A, 0x440909),
    "soul_sand": (0x513E33, 0x4E3B30),
    "soul_soil": (0x4E3B2E, 0x4B382C),
    "basalt": (0x50505A, 0x4D4D58),
    "smooth_basalt": (0x4A4A54, 0x4A4A54),
    "polished_basalt": (0x50505A, 0x4D4D58),
    "blackstone": (0x2D2A2D, 0x2B282B),
    "gilded_blackstone": (0x6A4A2A, 0x654626),
    "polished_blackstone": (0x353035, 0x332E33),
    "polished_blackstone_bricks": (0x302C30, 0x2E2A2E),
    "chiseled_polished_blackstone": (0x353035, 0x353035),
    "cracked_polished_blackstone_bricks": (0x302C30, 0x302C30),
    "end_stone": (0xDDE0A8, 0xD8DBA2),
    "end_stone_bricks": (0xD8DBA0, 0xD5D89E),
    "purpur_block": (0xA97BA9, 0xA678A6),
    "purpur_pillar": (0xA97BA9, 0xA678A6),
    "prismarine": (0x5F9A8A, 0x5C9686),
    "prismarine_bricks": (0x64A497, 0x62A092),
    "dark_prismarine": (0x355D4E, 0x335A4B),
    "magma_block": (0x8A3A1A, 0x863716),
    "shroomlight": (0xE0A050, 0xDC9C4E),
    "bone_block": (0xD8D0B8, 0xD4CCB4),
    "amethyst_block": (0x8A6AC8, 0x8666C4),
    "budding_amethyst": (0x9A7AD8, 0x9676D4),
    "copper_block": (0xC06A4A, 0xBC6646),
    "exposed_copper": (0xA87A5A, 0xA47656),
    "weathered_copper": (0x6A9A7A, 0x669676),
    "oxidized_copper": (0x4A9A8A, 0x469686),
    "cut_copper": (0xC06A4A, 0xBC6646),
    "exposed_cut_copper": (0xA87A5A, 0xA47656),
    "weathered_cut_copper": (0x6A9A7A, 0x669676),
    "oxidized_cut_copper": (0x4A9A8A, 0x469686),
    "iron_block": (0xD8D8D8, 0xD4D4D4),
    "gold_block": (0xF8D84A, 0xF4D446),
    "diamond_block": (0x6AE0E0, 0x66DCDC),
    "emerald_block": (0x30D060, 0x2ECC5C),
    "lapis_block": (0x2A4AB0, 0x2848AC),
    "redstone_block": (0xC02A1A, 0xBC2818),
    "coal_block": (0x1A1A1A, 0x181818),
    "netherite_block": (0x40404A, 0x3D3D46),
    "raw_iron_block": (0xB88A6A, 0xB48666),
    "raw_gold_block": (0xE0B84A, 0xDCB446),
    "raw_copper_block": (0xC06A4A, 0xBC6646),
    "quartz_block": (0xEBE6DD, 0xE8E2D9),
    "smooth_quartz": (0xEBE6DD, 0xE8E2D9),
    "quartz_bricks": (0xEBE6DD, 0xE8E2D9),
    "quartz_pillar": (0xEBE6DD, 0xE8E2D9),
    "chiseled_quartz_block": (0xEBE6DD, 0xE8E2D9),
    "bricks": (0x96594A, 0x925548),
    "mud_bricks": (0x8A6A5A, 0x866656),
    "sandstone": (0xD8CC98, 0xD2C68E),
    "cut_sandstone": (0xD8CC98, 0xD2C68E),
    "chiseled_sandstone": (0xD8CC98, 0xD2C68E),
    "smooth_sandstone": (0xD8CC98, 0xD2C68E),
    "red_sandstone": (0xB35A1E, 0xAD561A),
    "cut_red_sandstone": (0xB35A1E, 0xAD561A),
    "chiseled_red_sandstone": (0xB35A1E, 0xAD561A),
    "smooth_red_sandstone": (0xB35A1E, 0xAD561A),
    "bookshelf": (0xB8945F, 0x9A7A4A),
    "crafting_table": (0xB08050, 0xA87848),
    "furnace": (0x7A7A7A, 0x727272),
    "blast_furnace": (0x6A6A6A, 0x646464),
    "smoker": (0x7A6A5A, 0x746454),
    "chest": (0xA8783A, 0xA47436),
    "trapped_chest": (0xA8783A, 0xA47436),
    "ender_chest": (0x1A2A3A, 0x182838),
    "barrel": (0x9A7A4A, 0x956F45),
    "hay_block": (0xC8B13A, 0xBFA832),
    "melon": (0x8AB13A, 0x84AA36),
    "pumpkin": (0xC07A1E, 0xB8741A),
    "carved_pumpkin": (0xC07A1E, 0xB8741A),
    "jack_o_lantern": (0xC07A1E, 0xB8741A),
    "target": (0xE0C0A0, 0xDCB89A),
    "dried_kelp_block": (0x3A4A2A, 0x384628),
    "sponge": (0xC8C83A, 0xC4C436),
    "wet_sponge": (0x8A9A3A, 0x869636),
    "slime_block": (0x70C070, 0x6CBC6C),
    "honey_block": (0xE0A030, 0xDC9C2C),
    "honeycomb_block": (0xD98A1E, 0xD5861A),
    "tnt": (0xB0302A, 0xB0302A),
    "snow": (0xF0F0F0, 0xECECEC),
    "sculk": (0x0E2A30, 0x0C262C),
    "sculk_catalyst": (0x14383E, 0x12343A),
    "sculk_shrieker": (0x102A30, 0x0E262C),
    "moss_block": (0x5A7A2A, 0x567626),
    "moss_carpet": (0x5A7A2A, 0x567626),
    "azalea": (0x5A7A2A, 0x567626),
    "flowering_azalea": (0x6A8A3A, 0x668636),
    "azalea_leaves": (0x5A7A3A, 0x567636),
    "flowering_azalea_leaves": (0x6A8A4A, 0x668646),
    "mangrove_roots": (0x5A4030, 0x563C2C),
    "muddy_mangrove_roots": (0x4A3A2A, 0x463626),
    "ochre_froglight": (0xE8D8A0, 0xE4D49C),
    "verdant_froglight": (0xC8E8C0, 0xC4E4BC),
    "pearlescent_froglight": (0xE8D0E8, 0xE4CCE4),
    "decorated_pot": (0x8A5A3A, 0x865636),
    "suspicious_sand_0": (0xD8CC98, 0xD8CC98),
    "creaking_heart": (0x5A4030, 0x564030),
    "resin_block": (0xD87A1E, 0xD4761A),
    "resin_bricks": (0xC86A1E, 0xC4661A),
    "packed_mud": (0x8A6A50, 0x86664C),
    "heavy_core": (0x3A3A3A, 0x363636),
    "trial_spawner": (0x3A3A4A, 0x383846),
    "vault": (0x4A4A5A, 0x484856),
    "crafter": (0x8A6A50, 0x86664C),
    "copper_grate": (0xC06A4A, 0xBC6646),
    "exposed_copper_grate": (0xA87A5A, 0xA47656),
    "weathered_copper_grate": (0x6A9A7A, 0x669676),
    "oxidized_copper_grate": (0x4A9A8A, 0x469686),
    "copper_bulb": (0xC06A4A, 0xBC6646),
    "exposed_copper_bulb": (0xA87A5A, 0xA47656),
    "weathered_copper_bulb": (0x6A9A7A, 0x669676),
    "oxidized_copper_bulb": (0x4A9A8A, 0x469686),
    "chiseled_copper": (0xC06A4A, 0xBC6646),
    "exposed_chiseled_copper": (0xA87A5A, 0xA47656),
    "weathered_chiseled_copper": (0x6A9A7A, 0x669676),
    "oxidized_chiseled_copper": (0x4A9A8A, 0x469686),
    "copper_door": (0xC06A4A, 0xBC6646),
    "copper_trapdoor": (0xC06A4A, 0xBC6646),
    "copper_bars": (0xC06A4A, 0xBC6646),
    "copper_chain": (0xC06A4A, 0xBC6646),
    "copper_lantern": (0xC06A4A, 0xBC6646),
    "crafter_0": (0x8A6A50, 0x86664C),
    "sniffer_egg": (0xE0C0A0, 0xDCB89A),
    "turtle_egg": (0xE0E0C0, 0xDCDCB8),
    "frogspawn": (0x7A6A4A, 0x7A6A4A),
    "ochre_froglight_0": (0xE8D8A0, 0xE8D8A0),
    "furnace_0": (0x7A7A7A, 0x7A7A7A),
    "farmland": (0x6A4A2A, 0x664626),
    "dirt_path": (0xC8B46A, 0xB89A5A),
    "mycelium": (0x6F626F, 0x6A5D6A),
    "podzol_0": (0x4A5A1A, 0x5A3B1E),
    "nylium": (0x7A2A2A, 0x6A2A2A),
    "crimson_nylium": (0x8A2A2A, 0x742424),
    "warped_nylium": (0x2A7A6A, 0x246A5C),
    "warped_wart_block": (0x1A6A6A, 0x186464),
    "nether_wart_block": (0x8A1A1A, 0x861818),
    "shroomlight_0": (0xE0A050, 0xDC9C4E),
    "powder_snow_0": (0xF2F8FF, 0xF2F8FF),
    "bubble_column": (0x3F76E4, 0x3A6CD8),
    "water_0": (0x3F76E4, 0x3A6CD8),
    "lava_0": (0xD45A12, 0xC8520E),
}

# --- resource pack (optional) ------------------------------------------------

def decode_png(data: bytes):
    """Decode a non-interlaced PNG into ``(width, height, [(r,g,b,a), ...])``.

    Raises ValueError for unsupported variants; callers fall back to the
    built-in colour table.
    """
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("not a PNG")
    pos = 8
    width = height = bit_depth = color_type = interlace = None
    palette = None
    trns = None
    idat = bytearray()
    while pos + 8 <= len(data):
        length = struct.unpack_from(">I", data, pos)[0]
        ctype = data[pos + 4:pos + 8]
        chunk = data[pos + 8:pos + 8 + length]
        pos += 12 + length
        if ctype == b"IHDR":
            width, height, bit_depth, color_type, _comp, _filt, interlace = struct.unpack(">IIBBBBB", chunk)
        elif ctype == b"PLTE":
            palette = [tuple(chunk[i:i + 3]) for i in range(0, len(chunk) - 2, 3)]
        elif ctype == b"tRNS":
            trns = bytes(chunk)
        elif ctype == b"IDAT":
            idat.extend(chunk)
        elif ctype == b"IEND":
            break
    if width is None or height is None:
        raise ValueError("missing IHDR")
    if interlace != 0:
        raise ValueError("interlaced PNG is unsupported")
    channels = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}.get(color_type)
    if channels is None:
        raise ValueError("unsupported PNG colour type")
    if bit_depth not in (1, 2, 4, 8, 16):
        raise ValueError("unsupported PNG bit depth")
    if bit_depth < 8 and color_type not in (0, 3):
        raise ValueError("unsupported low-bit-depth PNG")
    raw = zlib.decompress(bytes(idat))
    if bit_depth == 8:
        bpp = channels
        row_bytes = width * channels
    elif bit_depth == 16:
        bpp = channels * 2
        row_bytes = width * channels * 2
    else:
        bpp = 1
        row_bytes = (width * channels * bit_depth + 7) // 8
    expected = (row_bytes + 1) * height
    if len(raw) < expected:
        raise ValueError("truncated PNG data")
    rows = []
    prev = bytearray(row_bytes)
    off = 0
    for _y in range(height):
        ftype = raw[off]
        off += 1
        row = bytearray(raw[off:off + row_bytes])
        off += row_bytes
        if ftype == 1:
            for i in range(bpp, row_bytes):
                row[i] = (row[i] + row[i - bpp]) & 0xFF
        elif ftype == 2:
            for i in range(row_bytes):
                row[i] = (row[i] + prev[i]) & 0xFF
        elif ftype == 3:
            for i in range(row_bytes):
                left = row[i - bpp] if i >= bpp else 0
                row[i] = (row[i] + ((left + prev[i]) >> 1)) & 0xFF
        elif ftype == 4:
            for i in range(row_bytes):
                a = row[i - bpp] if i >= bpp else 0
                b = prev[i]
                c = prev[i - bpp] if i >= bpp else 0
                p = a + b - c
                pa = abs(p - a)
                pb = abs(p - b)
                pc = abs(p - c)
                if pa <= pb and pa <= pc:
                    pr = a
                elif pb <= pc:
                    pr = b
                else:
                    pr = c
                row[i] = (row[i] + pr) & 0xFF
        elif ftype != 0:
            raise ValueError("bad PNG filter")
        rows.append(row)
        prev = row

    pixels = []
    for row in rows:
        if bit_depth == 8:
            for x in range(width):
                base = x * channels
                if color_type == 0:
                    g = row[base]
                    pixels.append((g, g, g, 255))
                elif color_type == 2:
                    pixels.append((row[base], row[base + 1], row[base + 2], 255))
                elif color_type == 3:
                    index = row[base]
                    r, g, b = palette[index] if palette and index < len(palette) else (0, 0, 0)
                    a = trns[index] if trns and index < len(trns) else 255
                    pixels.append((r, g, b, a))
                elif color_type == 4:
                    g = row[base]
                    pixels.append((g, g, g, row[base + 1]))
                else:
                    pixels.append((row[base], row[base + 1], row[base + 2], row[base + 3]))
        elif bit_depth == 16:
            stride = channels * 2
            for x in range(width):
                base = x * stride
                if color_type == 0:
                    g = row[base]
                    pixels.append((g, g, g, 255))
                elif color_type == 2:
                    pixels.append((row[base], row[base + 2], row[base + 4], 255))
                elif color_type == 4:
                    g = row[base]
                    pixels.append((g, g, g, row[base + 2]))
                else:
                    pixels.append((row[base], row[base + 2], row[base + 4], row[base + 6]))
        else:
            mask = (1 << bit_depth) - 1
            for x in range(width):
                bit_start = x * bit_depth
                byte_index = bit_start >> 3
                shift = 8 - bit_depth - (bit_start & 7)
                sample = (row[byte_index] >> shift) & mask
                if color_type == 3:
                    r, g, b = palette[sample] if palette and sample < len(palette) else (0, 0, 0)
                    a = trns[sample] if trns and sample < len(trns) else 255
                    pixels.append((r, g, b, a))
                else:
                    value = sample * 255 // mask
                    pixels.append((value, value, value, 255))
    return width, height, pixels


class ResourcePack:
    """A Java resource pack (zip or directory), used for average texture colours."""

    def __init__(self, path: str):
        self.path = path
        self._zip = None
        self._index = None
        self._cache = {}
        if os.path.isdir(path):
            self.kind = "dir"
        elif zipfile.is_zipfile(path):
            self.kind = "zip"
            self._zip = zipfile.ZipFile(path)
            self._index = {}
            for name in self._zip.namelist():
                if name.endswith(".png"):
                    self._index[name] = name
        else:
            raise ValueError("resource pack は zip またはディレクトリを指定してください: %s" % path)

    def _read_texture(self, texture_name: str):
        candidates = (
            "assets/minecraft/textures/block/%s.png" % texture_name,
            "assets/minecraft/textures/blocks/%s.png" % texture_name,
        )
        if self.kind == "zip":
            for cand in candidates:
                if cand in self._index:
                    try:
                        return self._zip.read(cand)
                    except KeyError:
                        return None
            return None
        for cand in candidates:
            full = os.path.join(self.path, cand)
            if os.path.isfile(full):
                try:
                    with open(full, "rb") as handle:
                        return handle.read()
                except OSError:
                    return None
        return None

    def average(self, texture_name: str):
        if texture_name in self._cache:
            return self._cache[texture_name]
        result = None
        raw = self._read_texture(texture_name)
        if raw is not None:
            try:
                width, height, pixels = decode_png(raw)
                # Animated textures: use the first square frame.
                frame_h = width if (height > width and height % width == 0) else height
                limit = min(len(pixels), width * frame_h)
                sr = sg = sb = sa = 0
                for r, g, b, a in pixels[:limit]:
                    if a:
                        sr += r * a
                        sg += g * a
                        sb += b * a
                        sa += a
                if sa:
                    result = (round(sr / sa), round(sg / sa), round(sb / sa))
            except Exception:
                result = None
        self._cache[texture_name] = result
        return result


_SHAPE_SUFFIXES = (
    "_stairs", "_slab", "_wall", "_fence", "_fence_gate", "_door",
    "_trapdoor", "_button", "_pressure_plate", "_sign", "_wall_sign",
    "_hanging_sign", "_banner", "_carpet", "_pane", "_bars", "_s_button",
    "_gate", "_post", "_pillar",
)
_PREFIXES = ("waxed_", "polished_", "chiseled_", "cut_", "smooth_", "cracked_", "mossy_", "infested_")


def _strip_shape(name: str):
    for suffix in _SHAPE_SUFFIXES:
        if name.endswith(suffix) and len(name) > len(suffix):
            return name[:-len(suffix)]
    return None


def _color_word(name: str):
    for color in COLOR_HEX:
        if name.startswith(color + "_"):
            return color
    return None


class BlockColors:
    """Resolve (top, side) RGB for block names, optionally from a resource pack."""

    def __init__(self, pack: ResourcePack | None = None):
        self.pack = pack
        self._cache = {}
        self.unknown = set()
        self._fallback_used = set()

    # ---- fallback table ----
    def _table(self, name: str):
        if name == "air":
            return ((0, 0, 0), (0, 0, 0))
        if name in BLOCK_HEX:
            top, side = BLOCK_HEX[name]
            return _hex(top), _hex(side)
        # Coloured families
        color = _color_word(name)
        if color:
            rgb = _hex(COLOR_HEX[color])
            if name.endswith(("_wool", "_carpet")):
                return (rgb, tuple(int(c * 0.93) for c in rgb))
            if name.endswith(("_concrete", "_concrete_powder")):
                return (rgb, tuple(int(c * 0.94) for c in rgb))
            if name.endswith(("_terracotta", "_glazed_terracotta")):
                muted = tuple(int(c * 0.80 + 20) for c in rgb)
                return (muted, tuple(int(c * 0.93) for c in muted))
            if name.endswith(("_stained_glass", "_stained_glass_pane")):
                return (rgb, tuple(int(c * 0.92) for c in rgb))
            if name.endswith("_shulker_box"):
                return (tuple(int(c * 0.85) for c in rgb), tuple(int(c * 0.8) for c in rgb))
        # Wood family
        wood = None
        for candidate in WOOD_COLORS:
            if name == candidate or name.startswith(candidate + "_"):
                wood = candidate
                break
        if wood:
            planks, log_top, log_side, leaves = WOOD_COLORS[wood]
            if "stripped" in name:
                return (log_top, log_top)
            if any(name.endswith(s) for s in ("_planks", "_slab", "_stairs", "_fence", "_fence_gate", "_door", "_trapdoor", "_pressure_plate", "_button")):
                return (_hex(planks), _dim_hex(planks, 0.93))
            if any(name.endswith(s) for s in ("_log", "_wood", "_stem", "_hyphae")):
                return (_hex(log_top), _hex(log_side))
            if name.endswith("_leaves"):
                return (_hex(leaves), _dim_hex(leaves, 0.9))
            if wood == "bamboo" and name in ("bamboo_block", "bamboo_mosaic"):
                return (_hex(planks), _hex(log_top))
        # Ores (including the deepslate/nether host variants)
        if name.endswith("_ore"):
            ore_colors = {
                "coal": (0x2A2A2A, 0x6A6A6A), "iron": (0xC8A080, 0x7A6F62),
                "copper": (0xC06A4A, 0x7A6F62), "gold": (0xF8D84A, 0x8A7C6F),
                "redstone": (0xC02A1A, 0x8A6F6F), "emerald": (0x30D060, 0x7FA77F),
                "lapis": (0x2A4AB0, 0x6F7FA7), "diamond": (0x4AD8E0, 0x7FA7A7),
                "quartz": (0xEBE6DD, 0x6B5A4A),
            }
            ore_name = name
            host = None
            if name.startswith("deepslate_"):
                ore_name = name[len("deepslate_"):]
                host = 0x4A4A50
            elif name.startswith("nether_"):
                ore_name = name[len("nether_"):]
                host = 0x6B2C2C
            key = ore_name[:-len("_ore")]
            if key in ore_colors:
                ore, base = ore_colors[key]
                return (_hex(ore), _hex(host if host is not None else base))
            if host is not None:
                return (_hex(0x8A8A8A), _hex(host))
            return (_hex(0x8A8A8A), _hex(0x7A7A7A))
        # De-suffix stairs/slabs and prefixes
        base = _strip_shape(name)
        if base:
            for candidate in (base, base + "s", base + "_block"):
                found = self._lookup_table_only(candidate)
                if found:
                    return found
            if base in WOOD_COLORS:
                planks = WOOD_COLORS[base][0]
                return (_hex(planks), _dim_hex(planks, 0.93))
        if name.startswith("waxed_"):
            return self._lookup_table_only(name[len("waxed_"):]) or self._fallback(name)
        for prefix in _PREFIXES:
            if name.startswith(prefix):
                found = self._lookup_table_only(name[len(prefix):])
                if found:
                    return found
        return self._fallback(name)

    def _lookup_table_only(self, name: str):
        """Lookup without the unknown-fallback (avoids infinite recursion)."""
        if name in BLOCK_HEX:
            return self._table(name)
        if _color_word(name):
            return self._table(name)
        for wood in WOOD_COLORS:
            if name == wood or name.startswith(wood + "_"):
                return self._table(name)
        if name.endswith("_ore"):
            return self._table(name)
        return None

    def _fallback(self, name: str):
        # A stable, slightly tinted grey for unknown blocks.
        self._fallback_used.add(name)
        import hashlib
        digest = hashlib.md5(name.encode("utf-8")).digest()
        base = (0x86, 0x8A, 0x90)
        tinted = tuple(max(20, min(235, c + (digest[i] % 41) - 20)) for i, c in enumerate(base))
        return (tinted, tuple(int(c * 0.92) for c in tinted))

    # ---- resource pack path ----
    @staticmethod
    def _texture_bases(name: str):
        bases = [name]
        base = _strip_shape(name)
        if base and base not in bases:
            bases.append(base)
            if base in WOOD_COLORS:
                bases.append(base + "_planks")
        if name.startswith("waxed_"):
            bases.append(name[len("waxed_"):])
        for prefix in _PREFIXES:
            if name.startswith(prefix):
                rest = name[len(prefix):]
                bases.append(rest)
                stripped = _strip_shape(rest)
                if stripped and stripped not in bases:
                    bases.append(stripped)
        # wood slabs/stairs: oak_slab -> oak_planks textures do not exist;
        # the stripped base ("oak") is handled by the name probes below.
        return bases

    def _pack_lookup(self, name: str, top: bool):
        if self.pack is None:
            return None
        for base in self._texture_bases(name):
            if top:
                candidates = (base + "_top", base, base + "_still", base + "_front", base + "_side", base + "_end")
            else:
                candidates = (base + "_side", base, base + "_still", base + "_front", base + "_top", base + "_end")
            for cand in candidates:
                rgb = self.pack.average(cand)
                if rgb is not None:
                    return rgb
        return None

    def colors(self, raw_name: str):
        name = normalize_block_name(raw_name)
        cached = self._cache.get(name)
        if cached is not None:
            return cached
        top = self._pack_lookup(name, True)
        side = self._pack_lookup(name, False)
        if top is None or side is None:
            table_top, table_side = self._table(name)
            if top is None:
                top = table_top
            if side is None:
                side = table_side
        # Resource packs return floats; the Scratch side wants ints.
        top = (int(round(top[0])), int(round(top[1])), int(round(top[2])))
        side = (int(round(side[0])), int(round(side[1])), int(round(side[2])))
        result = (top, side)
        self._cache[name] = result
        if name in self._fallback_used:
            self.unknown.add(name)
        return result


def rgb_to_int(rgb):
    return (int(rgb[0]) << 16) | (int(rgb[1]) << 8) | int(rgb[2])


def shade_rgb(rgb, factor: float):
    return tuple(max(0, min(255, int(round(c * factor)))) for c in rgb)


# Multiplier per normal code: 0:+x, 1:-x, 2:+y, 3:-y, 4:+z, 5:-z
FACE_SHADE = (0.82, 0.82, 1.0, 0.55, 0.66, 0.66)
NORMAL_SHADE = FACE_SHADE
TOP_NORMAL = 2


def face_colors(base_colors, shade=True):
    """Return six RGB tuples for the block, indexed by normal code."""
    top, side = base_colors
    normals = ((side, 0), (side, 1), (top, 2), (side, 3), (side, 4), (side, 5))
    out = []
    for rgb, code in normals:
        factor = FACE_SHADE[code] if shade else 1.0
        out.append(tuple(max(0, min(255, int(round(c * factor)))) for c in rgb))
    return out


__all__ = [
    "BlockColors", "ResourcePack", "decode_png", "COLOR_HEX", "WOOD_COLORS",
    "FACE_SHADE", "face_colors", "rgb_to_int",
]
