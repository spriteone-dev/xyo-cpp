"""Test helpers: a tiny NBT writer and synthetic Java Edition worlds.

The generated worlds are valid Anvil region data (1.18+ by default) with a
small 3x3 chunk terrain, a pond, trees and a little stone-brick tower.
"""

from __future__ import annotations

import gzip
import math
import os
import struct
import zlib

# ---------------------------------------------------------------------------
# NBT writer
# ---------------------------------------------------------------------------

TAG_END = 0
TAG_BYTE = 1
TAG_SHORT = 2
TAG_INT = 3
TAG_LONG = 4
TAG_FLOAT = 5
TAG_DOUBLE = 6
TAG_BYTE_ARRAY = 7
TAG_STRING = 8
TAG_LIST = 9
TAG_COMPOUND = 10
TAG_INT_ARRAY = 11
TAG_LONG_ARRAY = 12


class TagByte(int):
    pass


class TagShort(int):
    pass


class TagInt(int):
    pass


class TagLong(int):
    pass


class TagFloat(float):
    pass


class TagDouble(float):
    pass


class TagByteArray:
    def __init__(self, data):
        self.data = bytes(data)


class TagIntArray:
    def __init__(self, values):
        self.values = list(values)


class TagLongArray:
    def __init__(self, values):
        self.values = list(values)


class TagList:
    def __init__(self, element_type, values):
        self.element_type = element_type
        self.values = list(values)


class _Name(str):
    pass


def _u16(text):
    raw = text.encode("utf-8")
    return struct.pack(">H", len(raw)) + raw


def _payload(tag, value):
    if tag == TAG_BYTE:
        return struct.pack(">b", int(value))
    if tag == TAG_SHORT:
        return struct.pack(">h", int(value))
    if tag == TAG_INT:
        return struct.pack(">i", int(value))
    if tag == TAG_LONG:
        return struct.pack(">q", int(value))
    if tag == TAG_FLOAT:
        return struct.pack(">f", float(value))
    if tag == TAG_DOUBLE:
        return struct.pack(">d", float(value))
    if tag == TAG_BYTE_ARRAY:
        return struct.pack(">i", len(value.data)) + value.data
    if tag == TAG_STRING:
        return _u16(str(value))
    if tag == TAG_LIST:
        element = value.element_type
        out = struct.pack(">Bi", element, len(value.values))
        for item in value.values:
            out += _payload(element, item)
        return out
    if tag == TAG_COMPOUND:
        out = b""
        for name, (child_tag, child_value) in value.items():
            out += struct.pack(">B", child_tag) + _u16(name) + _payload(child_tag, child_value)
        return out + b"\x00"
    if tag == TAG_INT_ARRAY:
        return struct.pack(">i", len(value.values)) + struct.pack(">%di" % len(value.values), *value.values)
    if tag == TAG_LONG_ARRAY:
        return struct.pack(">i", len(value.values)) + struct.pack(">%dq" % len(value.values), *value.values)
    raise ValueError("unknown tag %d" % tag)


def encode_nbt_compound(fields):
    # A root compound is prefixed by its tag id and an empty name.
    return bytes([TAG_COMPOUND, 0, 0]) + _payload(TAG_COMPOUND, fields)


def compound(*children):
    """Build an ordered compound from ``(name, tag, value)`` triples."""
    result = {}
    for name, tag, value in children:
        result[name] = (tag, value)
    return result


# ---------------------------------------------------------------------------
# Chunk / region generation
# ---------------------------------------------------------------------------

def pack_indices(indices, bits):
    """Pack palette indices LSB-first, allowing entries to span longs."""
    mask = (1 << bits) - 1
    total = len(indices) * bits
    nlongs = (total + 63) // 64
    longs = [0] * nlongs
    for i, value in enumerate(indices):
        value &= mask
        bit = i * bits
        li = bit >> 6
        offset = bit & 63
        longs[li] |= (value << offset) & ((1 << 64) - 1)
        if offset + bits > 64:
            longs[li + 1] |= value >> (64 - offset)
    signed = [v - (1 << 64) if v >= (1 << 63) else v for v in longs]
    return signed


def build_chunk_modern(cx, cz, fill, data_version=3465):
    sections = []
    for sy in range(-4, 20):
        names = []
        properties = []
        index_of = {}

        def inner(value):
            props = {}
            if isinstance(value, tuple) and len(value) >= 2:
                name, props = value[0], value[1] or {}
            else:
                name = value
            if name is None:
                name = "minecraft:air"
            name = name if name.startswith("minecraft:") else "minecraft:" + name
            props = {str(k): str(v) for k, v in sorted((props or {}).items())}
            key = (name, tuple(props.items()))
            got = index_of.get(key)
            if got is None:
                got = len(names)
                index_of[key] = got
                names.append(name)
                properties.append(props)
            return got

        indices = []
        for ly in range(16):
            y = sy * 16 + ly
            for lz in range(16):
                z = cz * 16 + lz
                for lx in range(16):
                    x = cx * 16 + lx
                    indices.append(inner(fill(x, y, z)))
        if all(names[i] == "minecraft:air" for i in indices):
            continue
        palette_entries = []
        for name, props in zip(names, properties):
            if props:
                prop_tag = compound(*[(key, TAG_STRING, value) for key, value in sorted(props.items())])
                palette_entries.append(compound(
                    ("Name", TAG_STRING, name),
                    ("Properties", TAG_COMPOUND, prop_tag)))
            else:
                palette_entries.append(compound(("Name", TAG_STRING, name)))
        palette = TagList(TAG_COMPOUND, palette_entries)
        block_states = compound(("palette", TAG_LIST, palette))
        if len(names) > 1:
            bits = max(4, (len(names) - 1).bit_length())
            block_states["data"] = (TAG_LONG_ARRAY, TagLongArray(pack_indices(indices, bits)))
        sections.append(compound(
            ("Y", TAG_BYTE, TagByte(sy)),
            ("block_states", TAG_COMPOUND, block_states),
        ))
    section_list = TagList(TAG_COMPOUND, sections)
    return compound(
        ("DataVersion", TAG_INT, TagInt(data_version)),
        ("xPos", TAG_INT, TagInt(cx)),
        ("yPos", TAG_INT, TagInt(-4)),
        ("zPos", TAG_INT, TagInt(cz)),
        ("Status", TAG_STRING, "minecraft:full"),
        ("sections", TAG_LIST, section_list),
    )


def build_chunk_legacy_palette(cx, cz, fill, data_version=2586):
    """1.13-1.17 style chunk (Data wrapper + Palette/BlockStates)."""
    sections = []
    for sy in range(0, 16):
        names = []
        index_of = {}

        def inner(name):
            if name is None:
                name = "minecraft:air"
            if not name.startswith("minecraft:"):
                name = "minecraft:" + name
            got = index_of.get(name)
            if got is None:
                got = len(names)
                index_of[name] = got
                names.append(name)
            return got

        indices = []
        for ly in range(16):
            y = sy * 16 + ly
            for lz in range(16):
                z = cz * 16 + lz
                for lx in range(16):
                    x = cx * 16 + lx
                    indices.append(inner(fill(x, y, z)))
        if all(names[i] == "minecraft:air" for i in indices):
            continue
        palette = TagList(TAG_COMPOUND, [compound(("Name", TAG_STRING, name)) for name in names])
        fields = [
            ("Y", TAG_BYTE, TagByte(sy)),
            ("Palette", TAG_LIST, palette),
        ]
        if len(names) > 1:
            bits = max(4, (len(names) - 1).bit_length())
            fields.append(("BlockStates", TAG_LONG_ARRAY, TagLongArray(pack_indices(indices, bits))))
        sections.append(compound(*fields))
    data = compound(
        ("DataVersion", TAG_INT, TagInt(data_version)),
        ("xPos", TAG_INT, TagInt(cx)),
        ("yPos", TAG_INT, TagInt(0)),
        ("zPos", TAG_INT, TagInt(cz)),
        ("Status", TAG_STRING, "full"),
        ("Sections", TAG_LIST, TagList(TAG_COMPOUND, sections)),
    )
    return compound(("DataVersion", TAG_INT, TagInt(data_version)), ("Data", TAG_COMPOUND, data))


def build_chunk_legacy_blocks(cx, cz, fill, data_version=1343):
    """Pre-1.13 style chunk with Blocks/Data byte arrays."""
    id_by_name = {
        "minecraft:air": 0, "minecraft:stone": 1, "minecraft:grass_block": 2,
        "minecraft:dirt": 3, "minecraft:cobblestone": 4, "minecraft:oak_planks": 5,
        "minecraft:bedrock": 7, "minecraft:water": 9, "minecraft:sand": 12,
        "minecraft:gravel": 13, "minecraft:oak_log": 17, "minecraft:oak_leaves": 18,
        "minecraft:glass": 20, "minecraft:gold_block": 41, "minecraft:iron_block": 42,
        "minecraft:bricks": 45, "minecraft:stone_bricks": 98, "minecraft:stone_bricks": 98,
    }
    sections = []
    for sy in range(0, 16):
        blocks = bytearray(4096)
        data = bytearray(2048)
        nonzero = False
        for ly in range(16):
            y = sy * 16 + ly
            for lz in range(16):
                z = cz * 16 + lz
                for lx in range(16):
                    x = cx * 16 + lx
                    name = fill(x, y, z) or "minecraft:air"
                    if not name.startswith("minecraft:"):
                        name = "minecraft:" + name
                    block_id = id_by_name.get(name, 0)
                    meta = 0
                    if name == "minecraft:oak_planks":
                        meta = 0
                    if block_id:
                        idx = lx + lz * 16 + ly * 256
                        blocks[idx] = block_id & 0xFF
                        if meta:
                            data[idx >> 1] |= (meta & 0xF) << (4 * (idx & 1))
                        nonzero = True
        if not nonzero:
            continue
        sections.append(compound(
            ("Y", TAG_BYTE, TagByte(sy)),
            ("Blocks", TAG_BYTE_ARRAY, TagByteArray(blocks)),
            ("Data", TAG_BYTE_ARRAY, TagByteArray(data)),
        ))
    data = compound(
        ("DataVersion", TAG_INT, TagInt(data_version)),
        ("xPos", TAG_INT, TagInt(cx)),
        ("yPos", TAG_INT, TagInt(0)),
        ("zPos", TAG_INT, TagInt(cz)),
        ("Status", TAG_STRING, "full"),
        ("Sections", TAG_LIST, TagList(TAG_COMPOUND, sections)),
    )
    return compound(("DataVersion", TAG_INT, TagInt(data_version)), ("Level", TAG_COMPOUND, data))


def write_region(path, chunks, compression=2):
    """Write ``{(cx, cz): root_compound}`` to a region file."""
    regions = {}
    for (cx, cz), root in chunks.items():
        rx, rz = cx // 32, cz // 32
        regions.setdefault((rx, rz), {})[(cx % 32, cz % 32)] = root
    os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
    for (rx, rz), entries in regions.items():
        filename = os.path.join(os.path.dirname(path), "r.%d.%d.mca" % (rx, rz))
        header = bytearray(8192)
        body = bytearray()
        next_sector = 2
        for (lx, lz), root in sorted(entries.items()):
            nbt = encode_nbt_compound(root)
            payload = zlib.compress(nbt) if compression == 2 else nbt
            record = struct.pack(">I", len(payload) + 1) + bytes([compression]) + payload
            sectors = (len(record) + 4095) // 4096
            if sectors > 255:
                raise ValueError("chunk too large for one region entry")
            header[(lz * 32 + lx) * 4:(lz * 32 + lx) * 4 + 4] = ((next_sector << 8) | sectors).to_bytes(4, "big")
            padded = record + b"\x00" * (sectors * 4096 - len(record))
            body += padded
            next_sector += sectors
        with open(filename, "wb") as handle:
            handle.write(header)
            handle.write(body)


def write_level_dat(path, name="mc2sb3 Test World", spawn=(24, 72, 24)):
    data = compound(
        ("DataVersion", TAG_INT, TagInt(3465)),
        ("LevelName", TAG_STRING, name),
        ("SpawnX", TAG_INT, TagInt(spawn[0])),
        ("SpawnY", TAG_INT, TagInt(spawn[1])),
        ("SpawnZ", TAG_INT, TagInt(spawn[2])),
    )
    root = compound(("Data", TAG_COMPOUND, data))
    raw = gzip.compress(encode_nbt_compound(root))
    os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
    with open(path, "wb") as handle:
        handle.write(raw)


# ---------------------------------------------------------------------------
# A deterministic little landscape
# ---------------------------------------------------------------------------

def _noise(x, z):
    return (math.sin(x * 0.37 + z * 0.19) + math.sin(z * 0.41 - x * 0.13) * 0.6
            + math.sin((x + z) * 0.11) * 0.8)


def test_world_fill(x, z, tree_cells, tower):
    """Return a function ``fill(x,y,z)`` for the synthetic world.

    ``x`` and ``z`` are kept for backwards compatibility; the actual terrain
    height is computed per column inside the returned function.
    """
    tx0, tz0, tx1, tz1, ty0, ty1 = tower

    def fill(bx, by, bz):
        # hill in the middle, lower outer ring with water
        h = 63 + int(round(7 * math.exp(-((bx - 24) ** 2 + (bz - 24) ** 2) / 260.0)
                           + 1.6 * _noise(bx, bz)))
        h = max(58, min(77, h))
        if tx0 <= bx <= tx1 and tz0 <= bz <= tz1 and ty0 <= by <= ty1:
            # little tower: stone brick walls, gold roof, glass windows
            if by == ty1:
                return "minecraft:gold_block"
            if bx == tx0 or bx == tx1 or bz == tz0 or bz == tz1:
                if by in (ty0 + 2, ty0 + 3) and ((bx - tx0) in (2, 3) or (bz - tz0) in (2, 3)):
                    # small windows
                    if (bx + bz) % 2 == 0:
                        return "minecraft:glass"
                return "minecraft:stone_bricks"
            return None
        if by < h - 3:
            return "minecraft:stone"
        if by < h:
            return "minecraft:dirt"
        if by == h:
            if h <= 63:
                return "minecraft:sand"
            return "minecraft:grass_block"
        if h < 64 and 64 >= by > h:
            return "minecraft:water"
        key = (bx, by, bz)
        got = tree_cells.get(key)
        if got:
            return got
        return None

    return fill


def make_test_world(path, version="modern", name="mc2sb3 Test World", spawn=(24, 75, 24)):
    """Create a 3x3 chunk test world in *path*.

    ``version`` is one of ``"modern"`` (1.18+), ``"palette"`` (1.13-1.17) or
    ``"legacy"`` (pre-1.13).
    """
    os.makedirs(path, exist_ok=True)
    # trees on the hill (trunks and leaf canopies)
    tree_cells = {}
    for (tx, tz) in ((17, 20), (29, 27), (21, 31), (33, 15)):
        # find nominal ground height using the same formula as fill(); use
        # a couple of blocks around the trunk so the leaves attach sensibly
        # (the exact ground height is computed by probing later).
        pass
    # We need the ground height h for tree placement, so compute the same
    # height function here.
    def ground(x, z):
        h = 63 + int(round(7 * math.exp(-((x - 24) ** 2 + (z - 24) ** 2) / 260.0)
                           + 1.6 * _noise(x, z)))
        return max(58, min(77, h))

    for (tx, tz) in ((17, 20), (29, 27), (21, 31), (33, 15)):
        base = ground(tx, tz)
        for y in range(base + 1, base + 5):
            tree_cells[(tx, y, tz)] = "minecraft:oak_log"
        for dx in range(-2, 3):
            for dz in range(-2, 3):
                for y in range(base + 4, base + 7):
                    if abs(dx) == 2 and abs(dz) == 2 and y != base + 4:
                        continue
                    if abs(dx) == 2 or abs(dz) == 2:
                        if y == base + 6:
                            continue
                    if dx == 0 and dz == 0 and y <= base + 5:
                        continue
                    tree_cells.setdefault((tx + dx, y, tz + dz), "minecraft:oak_leaves")
    tower = (31, 16, 35, 20, 64, 69)
    fill = test_world_fill(24, 24, tree_cells, tower)

    build = {
        "modern": build_chunk_modern,
        "palette": build_chunk_legacy_palette,
        "legacy": build_chunk_legacy_blocks,
    }[version]
    chunks = {}
    for cx in range(0, 3):
        for cz in range(0, 3):
            chunks[(cx, cz)] = build(cx, cz, fill)
    region_dir = os.path.join(path, "region")
    os.makedirs(region_dir, exist_ok=True)
    write_region(os.path.join(region_dir, "r.0.0.mca"), chunks)
    write_level_dat(os.path.join(path, "level.dat"), name, spawn)
    return path


if __name__ == "__main__":
    import sys
    target = sys.argv[1] if len(sys.argv) > 1 else "/tmp/mc2sb3-test-world"
    make_test_world(target)
    print(target)


def make_model_showcase_world(path):
    """Small synthetic diorama used by examples/model_showcase.sb3."""
    base = 70
    blocks = {}
    floor = {(x, base, z) for x in range(16) for z in range(15)}

    def set_block(x, y, z, name, **props):
        blocks[(x, y, z)] = (name, props)

    # Back row: full-cube models with clearly different textures.
    for x, name, props in [
        (4, "minecraft:gold_block", {}),
        (6, "minecraft:grass_block", {"snowy": "false"}),
        (8, "minecraft:oak_leaves", {"persistent": "false", "distance": "1"}),
        (10, "minecraft:glass", {}),
        (12, "minecraft:diamond_block", {}),
    ]:
        set_block(x, base + 1, 5, name, **props)

    # Front row: non-full block models.
    for x, name, props in [
        (3, "minecraft:oak_stairs", {"facing": "east", "half": "bottom",
                                     "shape": "straight", "waterlogged": "false"}),
        (5, "minecraft:oak_slab", {"type": "bottom", "waterlogged": "false"}),
        (7, "minecraft:oak_fence", {"east": "true", "west": "true",
                                    "north": "false", "south": "false",
                                    "waterlogged": "false"}),
        (9, "minecraft:cobblestone_wall", {"up": "true", "east": "low",
                                           "north": "tall", "south": "none",
                                           "west": "none", "waterlogged": "false"}),
        (11, "minecraft:oak_trapdoor", {"facing": "north", "half": "bottom",
                                        "open": "true", "powered": "false",
                                        "waterlogged": "false"}),
        (13, "minecraft:oak_door", {"facing": "north", "half": "lower",
                                    "hinge": "left", "open": "false",
                                    "powered": "false"}),
    ]:
        set_block(x, base + 1, 10, name, **props)
        if name == "minecraft:oak_door":
            set_block(x, base + 2, 10, name, facing="north", half="upper",
                      hinge="left", open="false", powered="false")

    def fill(x, y, z):
        if (x, y, z) in blocks:
            return blocks[(x, y, z)]
        if (x, y, z) in floor:
            return "minecraft:stone_bricks"
        return "minecraft:air"

    chunks = {(0, 0): build_chunk_modern(0, 0, fill)}
    write_region(os.path.join(path, "region", "r.0.0.mca"), chunks)
    write_level_dat(os.path.join(path, "level.dat"), "Model Showcase", (8, 72, 10))
