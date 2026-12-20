"""Minecraft Java Edition Anvil (.mca) region reader.

Supports the modern 1.18+ ``block_states`` format, the 1.13-1.17 paletted
``BlockStates`` format, and the pre-1.13 ``Blocks``/``Data`` format.
"""

from __future__ import annotations

import array
import math
import os
import re
import struct
import sys
import zlib

from .blocks import is_model_renderable, is_renderable, normalize_block_name
from .legacy_blocks import legacy_block_name
from .nbt import NBTError, decompress, parse

SECTOR = 4096
MASK64 = (1 << 64) - 1
COMPACT_BITS_VERSION = 2529  # 20w17a / 1.16 snapshots introduced spanning entries


class RegionError(Exception):
    pass


class NoChunksError(Exception):
    pass


def _warn(warnings, message):
    if warnings is not None:
        warnings.append(message)


class BlockPalette:
    """Maps renderable block states to compact ids (0 = air).

    A state is a normalized block name plus the block-state properties from
    the chunk palette (for example ``{"facing": "north", "half": "bottom"}``).
    Older worlds often have no properties, so those states share the empty
    property set.  ``names[id]`` and ``properties[id]`` always describe the
    same state id.
    """

    def __init__(self, model_mode: bool = False):
        self.names = ["air"]
        self.properties = [{}]
        self.ids = {"air": 0}
        self._state_ids = {("air", ()): 0}
        self.model_mode = bool(model_mode)

    def id_for(self, name: str, properties=None) -> int:
        name = normalize_block_name(name)
        if self.model_mode:
            if not is_model_renderable(name):
                return 0
        elif not is_renderable(name):
            return 0
        props = {}
        if isinstance(properties, dict):
            for key, value in properties.items():
                if isinstance(key, str) and isinstance(value, (str, int, float, bool)):
                    props[key] = str(value)
        key = (name, tuple(sorted(props.items())))
        found = self._state_ids.get(key)
        if found is not None:
            return found
        new_id = len(self.names)
        self.names.append(name)
        self.properties.append(props)
        self._state_ids[key] = new_id
        # Keep the name-only map pointing at the first state for compatibility.
        self.ids.setdefault(name, new_id)
        return new_id


def parse_region_filename(path: str):
    match = re.fullmatch(r"r\.(-?\d+)\.(-?\d+)\.mca", os.path.basename(path))
    if not match:
        return None
    return int(match.group(1)), int(match.group(2))


def list_region_files(region_dir: str):
    try:
        names = os.listdir(region_dir)
    except OSError as exc:
        raise NoChunksError("region ディレクトリを読めません: %s" % exc)
    files = []
    for name in names:
        if name.startswith("r.") and name.endswith(".mca"):
            coords = parse_region_filename(name)
            if coords is not None:
                files.append((coords[0], coords[1], os.path.join(region_dir, name)))
    files.sort()
    return files


def region_chunk_bounds(region_x: int, region_z: int):
    return (region_x * 32, region_z * 32, region_x * 32 + 31, region_z * 32 + 31)


def iter_region_headers(path: str):
    """Yield ``(local_x, local_z, offset_sectors, timestamp)`` for present chunks."""
    region_coords = parse_region_filename(path)
    if region_coords is None:
        raise RegionError("region ファイル名が不正です: %s" % path)
    try:
        with open(path, "rb") as handle:
            header = handle.read(8 * 1024)
    except OSError as exc:
        raise RegionError("region を開けません: %s" % exc)
    if len(header) < 8 * 1024:
        return
    for i in range(1024):
        location = int.from_bytes(header[i * 4:i * 4 + 4], "big")
        offset = location >> 8
        sectors = location & 0xFF
        if offset == 0 or sectors == 0:
            continue
        yield i % 32, i // 32, offset, int.from_bytes(header[4096 + i * 4:4096 + i * 4 + 4], "big")


def iter_region_chunks(path: str, wanted=None, warnings=None):
    """Yield ``(chunk_x, chunk_z, root_nbt)`` for one region file.

    ``wanted`` optionally limits work to a set of global ``(cx, cz)`` pairs.
    """
    region_coords = parse_region_filename(path)
    if region_coords is None:
        raise RegionError("region ファイル名が不正です: %s" % path)
    region_x, region_z = region_coords
    with open(path, "rb") as handle:
        header = handle.read(8 * 1024)
        if len(header) < 8 * 1024:
            _warn(warnings, "%s: ヘッダが短いためスキップ" % path)
            return
        size = os.fstat(handle.fileno()).st_size
        for i in range(1024):
            location = int.from_bytes(header[i * 4:i * 4 + 4], "big")
            offset = location >> 8
            sectors = location & 0xFF
            if offset == 0 or sectors == 0:
                continue
            local_x = i % 32
            local_z = i // 32
            cx = region_x * 32 + local_x
            cz = region_z * 32 + local_z
            if wanted is not None and (cx, cz) not in wanted:
                continue
            pos = offset * SECTOR
            if pos + 5 > size:
                _warn(warnings, "%s: チャンク (%d,%d) がファイル外" % (path, cx, cz))
                continue
            handle.seek(pos)
            length_bytes = handle.read(4)
            length = int.from_bytes(length_bytes, "big")
            compression_byte = handle.read(1)
            if not compression_byte:
                _warn(warnings, "%s: チャンク (%d,%d) の圧縮種別が読めない" % (path, cx, cz))
                continue
            compression = compression_byte[0]
            payload = handle.read(max(0, length - 1))
            if compression & 0x80:
                external = os.path.join(os.path.dirname(path), "c.%d.%d.mcc" % (cx, cz))
                try:
                    with open(external, "rb") as ext:
                        payload = ext.read()
                except OSError:
                    _warn(warnings, "%s: 外部チャンク %s を読めない" % (path, external))
                    continue
                compression &= 0x7F
            try:
                data = decompress(payload, compression)
                root = parse(data)
            except (NBTError, zlib.error, OSError, EOFError) as exc:
                _warn(warnings, "%s: チャンク (%d,%d) の NBT を読めない: %s" % (path, cx, cz, exc))
                continue
            if not isinstance(root, dict):
                _warn(warnings, "%s: チャンク (%d,%d) のルートが compound ではない" % (path, cx, cz))
                continue
            yield cx, cz, root


def chunk_level(root):
    """Return the compound that contains xPos/zPos/sections."""
    if not isinstance(root, dict):
        return {}
    for key in ("Data", "Level"):
        value = root.get(key)
        if isinstance(value, dict) and any(k in value for k in ("xPos", "zPos", "Sections", "sections")):
            return value
    return root


def _palette_entries(palette):
    """Return ``[(normalized_name, properties_dict), ...]`` for a section palette."""
    entries = []
    for entry in palette or []:
        if isinstance(entry, dict):
            name = normalize_block_name(entry.get("Name", "minecraft:air"))
            props = entry.get("Properties") or {}
            if not isinstance(props, dict):
                props = {}
            clean = {str(k): str(v) for k, v in props.items()
                     if isinstance(k, str) and isinstance(v, (str, int, float, bool))}
            entries.append((name, clean))
        elif isinstance(entry, str):
            entries.append((normalize_block_name(entry), {}))
        else:
            entries.append(("air", {}))
    if not entries:
        entries = [("air", {})]
    return entries


def _nibble(data, index):
    if index < 0:
        return 0
    byte_index = index >> 1
    if byte_index >= len(data):
        return 0
    value = data[byte_index]
    return (value >> (4 * (index & 1))) & 0xF


def _decode_compact(longs, bits, count=4096):
    mask = (1 << bits) - 1
    out = [0] * count
    bit = 0
    long_count = len(longs)
    for i in range(count):
        li = bit >> 6
        offset = bit & 63
        if li >= long_count:
            out[i] = 0
        else:
            value = (longs[li] & MASK64) >> offset
            if offset + bits > 64 and li + 1 < long_count:
                value |= (longs[li + 1] & MASK64) << (64 - offset)
            out[i] = value & mask
        bit += bits
    return out


def _decode_non_compact(longs, bits, count=4096):
    mask = (1 << bits) - 1
    per_long = 64 // bits
    out = [0] * count
    long_count = len(longs)
    for i in range(count):
        li = i // per_long
        if li < long_count:
            out[i] = ((longs[li] & MASK64) >> ((i % per_long) * bits)) & mask
    return out


def _palette_ids(entries, world: BlockPalette):
    return [world.id_for(name, props) for name, props in entries]


def _section_ids(section, world: BlockPalette, data_version: int, warnings=None):
    """Decode one section into 4096 global block ids (y,z,x order)."""
    try:
        y = int(section.get("Y", 0))
    except (TypeError, ValueError):
        y = 0

    # 1.18+
    if "block_states" in section:
        block_states = section.get("block_states")
        if not isinstance(block_states, dict):
            return y, None
        entries = _palette_entries(block_states.get("palette"))
        palette = _palette_ids(entries, world)
        if len(palette) == 1:
            value = palette[0]
            if value == 0:
                return y, None
            return y, array.array("H", [value]) * 4096
        bits = max(4, (len(palette) - 1).bit_length())
        longs = block_states.get("data") or []
        if not longs:
            value = palette[0]
            if value == 0:
                return y, None
            return y, array.array("H", [value]) * 4096
        indices = _decode_compact(longs, bits)
        ids = array.array("H", (palette[i] if i < len(palette) else 0 for i in indices))
        if not any(ids):
            return y, None
        return y, ids

    # 1.13 - 1.17
    if "Palette" in section:
        entries = _palette_entries(section.get("Palette"))
        palette = _palette_ids(entries, world)
        if len(palette) == 1:
            value = palette[0]
            if value == 0:
                return y, None
            return y, array.array("H", [value]) * 4096
        bits = max(4, (len(palette) - 1).bit_length())
        longs = section.get("BlockStates") or []
        if not longs:
            value = palette[0]
            if value == 0:
                return y, None
            return y, array.array("H", [value]) * 4096
        if data_version >= COMPACT_BITS_VERSION:
            indices = _decode_compact(longs, bits)
        else:
            indices = _decode_non_compact(longs, bits)
        ids = array.array("H", (palette[i] if i < len(palette) else 0 for i in indices))
        if not any(ids):
            return y, None
        return y, ids

    # pre-1.13
    blocks = section.get("Blocks")
    if blocks is not None:
        if len(blocks) < 4096:
            blocks = bytes(blocks) + bytes(4096 - len(blocks))
        add = section.get("Add")
        data = section.get("Data")
        cache = {}
        ids = array.array("H", [0]) * 4096
        any_nonzero = False
        for i in range(4096):
            raw = blocks[i]
            if add:
                raw |= _nibble(add, i) << 8
            meta = _nibble(data, i) if data else 0
            key = (raw, meta)
            value = cache.get(key)
            if value is None:
                name = legacy_block_name(raw, meta)
                value = world.id_for(name)
                cache[key] = value
            if value:
                ids[i] = value
                any_nonzero = True
        if not any_nonzero:
            return y, None
        return y, ids
    return y, None


def decode_chunk(root, world: BlockPalette, warnings=None):
    """Return ``(data_version, {sectionY: array(4096)})`` for a chunk."""
    level = chunk_level(root)
    try:
        data_version = int(level.get("DataVersion", root.get("DataVersion", 1343)))
    except (TypeError, ValueError):
        data_version = 1343
    sections = level.get("sections")
    if sections is None:
        sections = level.get("Sections", [])
    result = {}
    if not isinstance(sections, list):
        return data_version, result
    for section in sections:
        if not isinstance(section, dict):
            continue
        try:
            y, ids = _section_ids(section, world, data_version, warnings)
        except Exception as exc:  # keep the rest of the world usable
            _warn(warnings, "セクションのデコードに失敗: %s" % exc)
            continue
        if ids is not None:
            result[y] = ids
    return data_version, result


def chunk_coordinates(root, fallback):
    level = chunk_level(root)
    cx = level.get("xPos")
    cz = level.get("zPos")
    if cx is None or cz is None:
        return fallback
    try:
        return int(cx), int(cz)
    except (TypeError, ValueError):
        return fallback


def read_level_dat(path: str):
    """Read a level.dat and return spawn / player information."""
    info = {}
    try:
        with open(path, "rb") as handle:
            raw = handle.read()
        root = parse_gzip_data(raw)
    except Exception:
        return info
    data = root.get("Data", root) if isinstance(root, dict) else {}
    if not isinstance(data, dict):
        return info
    for key, out in (("SpawnX", "spawn_x"), ("SpawnY", "spawn_y"), ("SpawnZ", "spawn_z")):
        if isinstance(data.get(key), (int, float)):
            info[out] = int(data[key])
    # 1.21.9+ (world format 19133) stores the spawn as a compound:
    #   spawn: {pos:[x,y,z], yaw:..., pitch:..., dimension:"minecraft:overworld"}
    spawn = data.get("spawn")
    if isinstance(spawn, dict):
        pos = spawn.get("pos")
        if isinstance(pos, list) and len(pos) >= 3:
            try:
                info["spawn_x"] = int(round(float(pos[0])))
                info["spawn_y"] = int(round(float(pos[1])))
                info["spawn_z"] = int(round(float(pos[2])))
                if isinstance(spawn.get("yaw"), (int, float)):
                    info["spawn_yaw"] = float(spawn["yaw"])
                if isinstance(spawn.get("pitch"), (int, float)):
                    info["spawn_pitch"] = float(spawn["pitch"])
                if isinstance(spawn.get("dimension"), str):
                    info["spawn_dimension"] = spawn["dimension"]
            except (TypeError, ValueError):
                pass
    player = data.get("Player")
    if isinstance(player, dict):
        position = player.get("Pos")
        if isinstance(position, list) and len(position) >= 3:
            try:
                info["player_x"] = float(position[0])
                info["player_y"] = float(position[1])
                info["player_z"] = float(position[2])
            except (TypeError, ValueError):
                pass
    if isinstance(data.get("LevelName"), str):
        info["level_name"] = data["LevelName"]
    return info


def parse_gzip_data(raw: bytes):
    import gzip
    return parse(gzip.decompress(raw))


def find_nearest_existing_chunk(region_dir: str, center):
    """Find the closest chunk with a region header entry."""
    cx0, cz0 = center
    best = None
    best_distance = None
    for rx, rz, path in list_region_files(region_dir):
        for local_x, local_z, _offset, _timestamp in iter_region_headers(path):
            cx = rx * 32 + local_x
            cz = rz * 32 + local_z
            distance = (cx - cx0) * (cx - cx0) + (cz - cz0) * (cz - cz0)
            if best_distance is None or distance < best_distance:
                best_distance = distance
                best = (cx, cz)
    return best


def resolve_world_paths(path: str, dimension: str = "overworld"):
    """Return ``(world_dir_or_None, region_dir)`` for a world or region path."""
    if not os.path.exists(path):
        raise NoChunksError("パスが存在しません: %s" % path)
    if os.path.isdir(path):
        if os.path.isfile(os.path.join(path, "level.dat")):
            old = {"overworld": "region", "nether": "DIM-1/region", "end": "DIM1/region"}
            new = {"overworld": "dimensions/minecraft/overworld/region",
                   "nether": "dimensions/minecraft/the_nether/region",
                   "end": "dimensions/minecraft/the_end/region"}
            if dimension not in old:
                raise NoChunksError("不明な dimension: %s" % dimension)
            # 1.21.9+ world layout ("dimensions/<namespace>/<dimension>/region")
            new_dir = os.path.join(path, new[dimension])
            old_dir = os.path.join(path, old[dimension])
            region_dir = new_dir if os.path.isdir(new_dir) else old_dir
            return path, region_dir
        if os.path.isdir(os.path.join(path, "region")):
            return path, os.path.join(path, "region")
        for rel in ("dimensions/minecraft/overworld/region",
                    "dimensions/minecraft/the_nether/region",
                    "dimensions/minecraft/the_end/region"):
            cand = os.path.join(path, rel)
            if os.path.isdir(cand) and any(f[2] for f in list_region_files(cand)):
                return None, cand
        if any(f[2] for f in list_region_files(path)):
            return None, path
    elif path.endswith(".mca"):
        return None, os.path.dirname(path) or "."
    raise NoChunksError("Minecraft ワールド (level.dat / region) が見つかりません: %s" % path)


def load_chunks(region_dir: str, center, radius: int, world: BlockPalette, warnings=None):
    """Load chunks within ``radius`` of center chunk.

    Returns ``(chunks, center_chunk)`` where chunks is a list of
    ``(cx, cz, data_version, sections, status)``.
    """
    cx0, cz0 = center
    min_cx, max_cx = cx0 - radius, cx0 + radius
    min_cz, max_cz = cz0 - radius, cz0 + radius
    wanted = set()
    for cx in range(min_cx, max_cx + 1):
        for cz in range(min_cz, max_cz + 1):
            wanted.add((cx, cz))
    chunks = []
    for rx, rz, path in list_region_files(region_dir):
        if rx * 32 > max_cx or rx * 32 + 31 < min_cx:
            continue
        if rz * 32 > max_cz or rz * 32 + 31 < min_cz:
            continue
        region_center = (rx * 32 + 16, rz * 32 + 16)
        for cx, cz, root in iter_region_chunks(path, wanted=wanted, warnings=warnings):
            actual = chunk_coordinates(root, (cx, cz))
            if actual != (cx, cz):
                cx, cz = actual
                if not (min_cx <= cx <= max_cx and min_cz <= cz <= max_cz) or (cx, cz) not in wanted:
                    continue
                wanted.discard((cx, cz))
            else:
                wanted.discard((cx, cz))
            level = chunk_level(root)
            status = level.get("Status", "")
            data_version, sections = decode_chunk(root, world, warnings)
            chunks.append((cx, cz, data_version, sections, status))
    return chunks, (cx0, cz0)


__all__ = [
    "BlockPalette", "RegionError", "NoChunksError", "SECTOR",
    "list_region_files", "iter_region_headers",
    "iter_region_chunks", "decode_chunk", "chunk_coordinates",
    "read_level_dat", "find_nearest_existing_chunk", "resolve_world_paths",
    "load_chunks", "region_chunk_bounds", "parse_region_filename",
]
