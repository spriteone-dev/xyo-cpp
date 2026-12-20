"""Unit and optional end-to-end tests for mc2sb3.

Run from tools/mc2sb3:

    python3 -m unittest discover -s tests -v

The optional render test needs the xyo binary
(``packages/xyo-cpp/build/xyo``) and is skipped when it is not present.
"""

from __future__ import annotations

import array
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
import zipfile
import zlib

TOOL_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, TOOL_DIR)
sys.path.insert(0, TESTS_DIR)

from mc2sb3lib.anvil import BlockPalette, NoChunksError, decode_chunk, resolve_world_paths  # noqa: E402
from mc2sb3lib.assets import AssetManager  # noqa: E402
from mc2sb3lib.blocks import is_renderable  # noqa: E402
from mc2sb3lib.colors import BlockColors, ResourcePack, decode_png, face_colors, rgb_to_int  # noqa: E402
from mc2sb3lib.convert import ConvertError, convert_world, parse_resolution, spawn_camera  # noqa: E402
from mc2sb3lib.mesh import VoxelVolume, build_volume, greedy_mesh  # noqa: E402
from mc2sb3lib.models import ModelRepository  # noqa: E402
from mc2sb3lib.textures import MaterialStore, TextureStore  # noqa: E402
from mc2sb3lib.scratch3d import scratch_pen_origins  # noqa: E402
from mc2sb3lib.nbt import parse_root  # noqa: E402
from mc2sb3lib.sb3 import Project  # noqa: E402
from mc2sb3lib.scratch3d import STAGE_H, STAGE_W, generate_viewer, make_hud_svg, make_sky_svg  # noqa: E402

from world_fixture import (  # noqa: E402
    TAG_COMPOUND, TAG_INT, TAG_LIST, TAG_STRING, TagInt, TagList, build_chunk_legacy_blocks,
    build_chunk_legacy_palette, build_chunk_modern, compound, encode_nbt_compound,
    make_test_world, write_level_dat, write_region,
)


def make_volume(nx, ny, nz, cells, x0=0, y0=0, z0=0):
    data = array.array("H", [0]) * (nx * ny * nz)
    for x, y, z, value in cells:
        data[((y - y0) * nz + (z - z0)) * nx + (x - x0)] = value
    return VoxelVolume(x0, y0, z0, nx, ny, nz, data)


def make_png(width, height, pixel_fn):
    """Create a minimal 8-bit RGBA PNG without external dependencies."""
    raw = bytearray()
    for y in range(height):
        raw.append(0)
        for x in range(width):
            raw.extend(pixel_fn(x, y))

    def chunk(tag, data):
        return (struct.pack(">I", len(data)) + tag + data +
                struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF))

    header = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) +
            chunk(b"IDAT", zlib.compress(bytes(raw))) + chunk(b"IEND", b""))


def make_model_pack(path):
    """Create a tiny resource pack with full-cube and slab test models."""
    red = make_png(16, 16, lambda x, y: (255, 0, 0, 255))
    blue = make_png(16, 16, lambda x, y: (0, 0, 255, 255))
    clear = make_png(16, 16, lambda x, y: (0, 255, 0, 0))

    def write_json(archive, name, value):
        archive.writestr("assets/minecraft/" + name, json.dumps(value))

    with zipfile.ZipFile(path, "w") as archive:
        archive.writestr("assets/minecraft/textures/block/test_red.png", red)
        archive.writestr("assets/minecraft/textures/block/test_blue.png", blue)
        archive.writestr("assets/minecraft/textures/block/test_clear.png", clear)
        write_json(archive, "models/block/test_cube.json", {
            "elements": [{
                "from": [0, 0, 0], "to": [16, 16, 16],
                "faces": {
                    "down": {"texture": "#all", "cullface": "down"},
                    "up": {"texture": "#all", "cullface": "up"},
                    "north": {"texture": "#all", "cullface": "north"},
                    "south": {"texture": "#all", "cullface": "south"},
                    "west": {"texture": "#all", "cullface": "west"},
                    "east": {"texture": "#all", "cullface": "east"},
                },
            }],
        })
        write_json(archive, "models/block/test_full_blue.json", {
            "parent": "minecraft:block/test_cube",
            "textures": {"all": "minecraft:block/test_blue"},
        })
        write_json(archive, "models/block/test_full_red.json", {
            "parent": "minecraft:block/test_cube",
            "textures": {"all": "minecraft:block/test_red"},
        })
        write_json(archive, "models/block/test_glass.json", {
            "parent": "minecraft:block/test_cube",
            "textures": {"all": "minecraft:block/test_clear"},
        })
        write_json(archive, "models/block/test_slab.json", {
            "elements": [{
                "from": [0, 0, 0], "to": [16, 8, 16],
                "faces": {
                    "down": {"texture": "#all", "cullface": "down"},
                    "up": {"texture": "#all", "cullface": "up"},
                    "north": {"texture": "#all", "cullface": "north"},
                    "south": {"texture": "#all", "cullface": "south"},
                    "west": {"texture": "#all", "cullface": "west"},
                    "east": {"texture": "#all", "cullface": "east"},
                },
            }],
            "textures": {"all": "minecraft:block/test_blue"},
        })
        write_json(archive, "blockstates/model_test_block.json", {
            "variants": {
                "kind=red": {"model": "minecraft:block/test_full_red"},
                "kind=blue": {"model": "minecraft:block/test_full_blue"},
            },
        })
        write_json(archive, "blockstates/model_slab.json", {
            "variants": {"": {"model": "minecraft:block/test_slab"}},
        })
        write_json(archive, "blockstates/model_glass.json", {
            "variants": {"": {"model": "minecraft:block/test_glass"}},
        })
    return path


def make_model_world(path):
    """A tiny world containing one full cube and one half-height test slab."""
    def fill(x, y, z):
        if (x, y, z) == (8, 64, 8):
            return ("minecraft:model_test_block", {"kind": "red"})
        if (x, y, z) == (9, 64, 8):
            return "minecraft:model_slab"
        return "minecraft:air"

    chunks = {(0, 0): build_chunk_modern(0, 0, fill)}
    write_region(os.path.join(path, "region", "r.0.0.mca"), chunks)
    write_level_dat(os.path.join(path, "level.dat"), "Model Test World", (8, 65, 8))


def make_transparent_world(path):
    """An opaque full cube touching a cut-out transparent full cube."""
    def fill(x, y, z):
        if (x, y, z) == (8, 64, 8):
            return ("minecraft:model_test_block", {"kind": "red"})
        if (x, y, z) == (7, 64, 8):
            return "minecraft:model_glass"
        return "minecraft:air"

    chunks = {(0, 0): build_chunk_modern(0, 0, fill)}
    write_region(os.path.join(path, "region", "r.0.0.mca"), chunks)
    write_level_dat(os.path.join(path, "level.dat"), "Transparent Test", (8, 65, 8))


def read_ppm(path):
    with open(path, "rb") as handle:
        data = handle.read()
    if data[:2] != b"P6":
        raise ValueError("not a binary PPM")
    tokens = []
    pos = 2
    while len(tokens) < 3:
        while data[pos:pos + 1] in b" \t\r\n":
            pos += 1
        if data[pos:pos + 1] == b"#":
            while data[pos:pos + 1] not in b"\r\n":
                pos += 1
            continue
        start = pos
        while data[pos:pos + 1] not in b" \t\r\n":
            pos += 1
        tokens.append(int(data[start:pos]))
    pos += 1
    width, height, _maxval = tokens
    pixels = data[pos:pos + width * height * 3]
    if len(pixels) != width * height * 3:
        raise ValueError("truncated PPM")
    return width, height, pixels


def count_near(pixels, width, height, rgb, tolerance=2, y_start=0):
    r, g, b = rgb
    count = 0
    for y in range(y_start, height):
        row = y * width * 3
        for x in range(width):
            i = row + x * 3
            if abs(pixels[i] - r) <= tolerance and abs(pixels[i + 1] - g) <= tolerance and abs(pixels[i + 2] - b) <= tolerance:
                count += 1
    return count


class NBTAndAnvilTests(unittest.TestCase):
    def test_root_roundtrip(self):
        root = compound(
            ("DataVersion", TAG_INT, TagInt(3465)),
            ("Name", TAG_STRING, "hello"),
            ("Items", TAG_LIST, TagList(TAG_INT, [TagInt(1), TagInt(2)])),
        )
        raw = encode_nbt_compound(root)
        name, parsed = parse_root(raw)
        self.assertEqual(name, "")
        self.assertEqual(parsed["DataVersion"], 3465)
        self.assertEqual(parsed["Name"], "hello")
        self.assertEqual(parsed["Items"], [1, 2])

    @staticmethod
    def _roundtrip_builder_chunk(chunk):
        # build_chunk_* returns a "tagged compound" tree; decode_chunk expects
        # the parsed NBT representation (as produced by iter_region_chunks).
        return parse_root(encode_nbt_compound(chunk))[1]

    def test_decode_modern_palette_crossing(self):
        # A 20-entry palette uses 5-bit indices, so entries span 64-bit
        # boundaries in the packed long array.
        names = ["stone", "dirt", "grass_block", "sand", "gravel", "oak_planks",
                 "spruce_planks", "birch_planks", "oak_log", "birch_log",
                 "stone_bricks", "glass", "gold_block", "iron_block", "bricks",
                 "clay", "mossy_cobblestone", "obsidian", "granite", "diorite"]
        def name_at(x, y, z):
            return names[(x + 16 * (z % 16) + 256 * y) % len(names)]
        chunk = self._roundtrip_builder_chunk(
            build_chunk_modern(2, 3, lambda x, y, z: name_at(x, y, z) if 0 <= y < 16 else None))
        palette = BlockPalette()
        data_version, sections = decode_chunk(chunk, palette)
        self.assertEqual(data_version, 3465)
        self.assertIn(0, sections)
        ids = sections[0]
        self.assertGreaterEqual(len(palette.names), 20)
        for (lx, ly, lz) in ((0, 0, 0), (5, 3, 2), (15, 7, 9), (7, 15, 15), (12, 8, 3)):
            index = lx + lz * 16 + ly * 256
            self.assertEqual(palette.names[ids[index]], name_at(2 * 16 + lx, ly, 3 * 16 + lz))

    def test_legacy_variants_decode_to_same_blocks(self):
        fill = lambda x, y, z: ("grass_block" if y == 65 else
                                ("dirt" if 0 <= y < 65 else None))
        modern = build_chunk_modern(0, 0, fill)
        palette_v = build_chunk_legacy_palette(0, 0, fill)
        legacy = build_chunk_legacy_blocks(0, 0, fill)
        results = []
        for chunk in (modern, palette_v, legacy):
            pal = BlockPalette()
            _dv, sections = decode_chunk(self._roundtrip_builder_chunk(chunk), pal)
            total = sum(1 for sec in sections.values() for v in sec if v)
            counts = {}
            for sec in sections.values():
                for v in sec:
                    if v:
                        counts[pal.names[v]] = counts.get(pal.names[v], 0) + 1
            results.append((total, counts))
        self.assertEqual(results[0][0], results[1][0])
        self.assertEqual(results[0][0], results[2][0])
        self.assertEqual(results[0][1].get("grass_block"), 256)
        self.assertEqual(results[0][1].get("dirt"), 256 * 65)

    def test_resolve_world_paths(self):
        with tempfile.TemporaryDirectory() as tmp:
            world = os.path.join(tmp, "world")
            make_test_world(world)
            wd, rd = resolve_world_paths(world)
            self.assertEqual(wd, world)
            self.assertTrue(os.path.isdir(rd))
            # 1.21.9+ layout
            world2 = os.path.join(tmp, "world_new")
            new_region = os.path.join(world2, "dimensions", "minecraft", "overworld", "region")
            os.makedirs(new_region)
            shutil.copy(os.path.join(rd, "r.0.0.mca"), new_region)
            write_level_dat(os.path.join(world2, "level.dat"))
            wd2, rd2 = resolve_world_paths(world2)
            self.assertEqual(wd2, world2)
            self.assertEqual(rd2, new_region)


class MeshTests(unittest.TestCase):
    def test_single_block_six_faces(self):
        volume = make_volume(1, 1, 1, [(0, 0, 0, 1)])
        colors = [[0x102030] * 6, [0x112233] * 6]
        mesh = greedy_mesh(volume, colors)
        self.assertEqual(len(mesh), 6)
        self.assertEqual(mesh.normal_counts(), [1, 1, 1, 1, 1, 1])
        self.assertEqual(mesh.bounds(), (0, 0, 0, 1, 1, 1))
        self.assertEqual(sorted(mesh.planes), [0, 0, 0, 1, 1, 1])
        self.assertTrue(all(color == 0x112233 for color in mesh.colors))

    def test_greedy_merges_flat_slab(self):
        cells = [(x, 0, z, 1) for x in range(4) for z in range(4)]
        volume = make_volume(4, 1, 4, cells)
        colors = [[0] * 6, [0xAABBCC] * 6]
        mesh = greedy_mesh(volume, colors)
        # one merged top, one bottom and four merged side walls
        self.assertEqual(len(mesh), 6)
        self.assertEqual(mesh.normal_counts(), [1, 1, 1, 1, 1, 1])
        top_index = mesh.normals.index(2)
        top_x = [mesh.coords[c * 3][top_index] for c in range(4)]
        top_z = [mesh.coords[c * 3 + 2][top_index] for c in range(4)]
        self.assertEqual(sorted(set(top_x)), [0, 4])
        self.assertEqual(sorted(set(top_z)), [0, 4])

    def test_adjacent_blocks_merge_internal_face(self):
        volume = make_volume(2, 1, 1, [(0, 0, 0, 1), (1, 0, 0, 1)])
        colors = [[0] * 6, [0xFFFFFF] * 6]
        mesh = greedy_mesh(volume, colors)
        self.assertEqual(len(mesh), 6)  # 2x1x1 cuboid, not 12
        self.assertEqual(mesh.normal_counts(), [1, 1, 1, 1, 1, 1])

    def test_volume_stats_and_explicit_y(self):
        fill = lambda x, y, z: ("stone" if 60 <= y <= 64 else None)
        chunks = [(0, 0, 3465, {3: array.array("H", [0]) * 4096}, "full")]
        # build a section 3 (y=48..63) with a stone pillar
        sec = array.array("H", [0]) * 4096
        for y in range(12, 16):  # world y 60..63
            for z in range(16):
                for x in range(16):
                    sec[x + z * 16 + y * 256] = 1
        chunks = [(0, 0, 3465, {3: sec}, "full")]
        stats = {}
        volume = build_volume(chunks, y_min=61, y_max=63, stats=stats)
        self.assertEqual(volume.ny, 3)
        self.assertEqual(volume.blocks, 3 * 16 * 16)
        self.assertEqual(stats["volume"], (16, 3, 16))

    def test_spawn_camera_yaw_conversion(self):
        volume = make_volume(16, 8, 16, [])
        cam = spawn_camera(volume, (8, 3, 8), yaw=90.0, pitch=20.0, auto_turn=False)
        self.assertIsNotNone(cam)
        self.assertAlmostEqual(cam[0], 8.5)
        self.assertAlmostEqual(cam[1], 4.62)
        self.assertAlmostEqual(cam[2], 8.5)
        self.assertAlmostEqual(cam[3], -90.0)
        self.assertAlmostEqual(cam[4], -20.0)
        # outside the selected volume -> fall back to the caller
        self.assertIsNone(spawn_camera(volume, (100, 3, 100), auto_turn=False))

    def test_spawn_camera_auto_turns_from_wall(self):
        nx = ny = nz = 9
        cells = [(x, y, z, 1) for x in range(nx) for y in range(ny) for z in range(nz)]
        # carve a 1x16 corridor along -Z at x=4, y=3
        open_cells = {(4, 3, z) for z in range(0, 5)}
        cells = [(x, y, z, v) for (x, y, z, v) in cells if (x, y, z) not in open_cells]
        volume = make_volume(nx, ny, nz, cells)
        cam = spawn_camera(volume, (4, 2, 4), yaw=0.0, pitch=0.0, auto_turn=True)
        self.assertAlmostEqual(cam[3], 180.0)
        self.assertAlmostEqual(cam[4], -14.0)


class ColorTests(unittest.TestCase):
    def test_builtin_colors(self):
        colors = BlockColors()
        self.assertEqual(colors.colors("stone"), ((127, 127, 127), (127, 127, 127)))
        self.assertEqual(colors.colors("water")[0], (63, 118, 228))
        self.assertEqual(colors.colors("red_concrete"), ((176, 46, 38), (165, 43, 35)))
        top, side = colors.colors("oak_log")
        self.assertEqual(top, (184, 148, 95))
        self.assertEqual(side, (107, 81, 51))
        self.assertEqual(colors.colors("air"), ((0, 0, 0), (0, 0, 0)))
        self.assertEqual(colors.unknown, set())

    def test_unknown_color_is_tracked(self):
        colors = BlockColors()
        top, side = colors.colors("not_a_real_block")
        self.assertEqual(len(top), 3)
        self.assertIn("not_a_real_block", colors.unknown)

    def test_face_shading(self):
        self.assertEqual(face_colors(((100, 200, 40), (80, 100, 60)))[2], (100, 200, 40))
        self.assertEqual(face_colors(((100, 200, 40), (80, 100, 60)))[0], (66, 82, 49))

    def test_png_decode_and_resource_pack(self):
        png = make_png(2, 2, lambda x, y: (200, 30, 40, 255))
        w, h, pixels = decode_png(png)
        self.assertEqual((w, h), (2, 2))
        self.assertEqual(pixels[0], (200, 30, 40, 255))
        with tempfile.TemporaryDirectory() as tmp:
            pack_path = os.path.join(tmp, "pack.zip")
            with zipfile.ZipFile(pack_path, "w") as archive:
                archive.writestr("assets/minecraft/textures/block/stone.png", png)
                archive.writestr("assets/minecraft/textures/block/grass_block_top.png",
                                 make_png(1, 1, lambda x, y: (10, 220, 30, 255)))
                archive.writestr("assets/minecraft/textures/block/grass_block_side.png",
                                 make_png(1, 1, lambda x, y: (100, 60, 30, 255)))
            pack = ResourcePack(pack_path)
            colors = BlockColors(pack)
            self.assertEqual(colors.colors("stone"), ((200, 30, 40), (200, 30, 40)))
            self.assertEqual(colors.colors("grass_block")[0], (10, 220, 30))
            self.assertEqual(colors.colors("grass_block")[1], (100, 60, 30))
            # an untextured block falls back to the built-in table
            self.assertEqual(colors.colors("sand")[0], (219, 211, 160))

    def test_png_alpha_weighting(self):
        # 2x1 PNG: one opaque red pixel and one fully transparent green pixel
        png = make_png(2, 1, lambda x, y: (255, 0, 0, 255) if x == 0 else (0, 255, 0, 0))
        with tempfile.TemporaryDirectory() as tmp:
            pack_path = os.path.join(tmp, "pack.zip")
            with zipfile.ZipFile(pack_path, "w") as archive:
                archive.writestr("assets/minecraft/textures/block/stone.png", png)
            self.assertEqual(BlockColors(ResourcePack(pack_path)).colors("stone")[0], (255, 0, 0))


class ModelResolutionTests(unittest.TestCase):
    def test_block_palette_keeps_properties(self):
        palette = BlockPalette()
        east = palette.id_for("oak_stairs", {"facing": "east", "half": "bottom"})
        west = palette.id_for("oak_stairs", {"facing": "west", "half": "bottom"})
        again = palette.id_for("oak_stairs", {"half": "bottom", "facing": "east"})
        self.assertEqual(east, again)
        self.assertNotEqual(east, west)
        self.assertEqual(palette.names[east], "oak_stairs")
        self.assertEqual(palette.properties[east], {"facing": "east", "half": "bottom"})
        self.assertEqual(palette.properties[west]["facing"], "west")

    def test_model_parent_texture_and_variant_resolution(self):
        with tempfile.TemporaryDirectory() as tmp:
            pack = make_model_pack(os.path.join(tmp, "pack.zip"))
            assets = AssetManager([pack])
            textures = TextureStore(assets)
            materials = MaterialStore(textures)
            repo = ModelRepository(assets, textures, materials, BlockColors(), shade=False)
            red = repo.resolve_state("model_test_block", {"kind": "red"})
            blue = repo.resolve_state("model_test_block", {"kind": "blue"})
            self.assertTrue(red.full_cube)
            self.assertEqual(len(red.face_materials), 6)
            red_pixels = materials.materials[red.face_materials[2]]
            blue_pixels = materials.materials[blue.face_materials[2]]
            self.assertEqual(red_pixels[0], 0xFF0000)
            self.assertEqual(blue_pixels[0], 0x0000FF)
            self.assertTrue(red.opaque)
            glass = repo.resolve_state("model_glass", {})
            self.assertTrue(glass.full_cube)
            self.assertFalse(glass.opaque)
            slab = repo.resolve_state("model_slab", {})
            self.assertFalse(slab.full_cube)
            self.assertEqual(len(slab.faces), 6)
            top = [face for face in slab.faces if face.normal_code == 2]
            self.assertEqual(len(top), 1)
            self.assertAlmostEqual(top[0].plane_local, 0.5)
            assets.close()


class ConversionTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls._tmp = tempfile.TemporaryDirectory()
        cls.tmp = cls._tmp.name
        cls.world_modern = os.path.join(cls.tmp, "modern")
        cls.world_palette = os.path.join(cls.tmp, "palette")
        cls.world_legacy = os.path.join(cls.tmp, "legacy")
        make_test_world(cls.world_modern)
        make_test_world(cls.world_palette, version="palette")
        make_test_world(cls.world_legacy, version="legacy")

    @classmethod
    def tearDownClass(cls):
        cls._tmp.cleanup()

    def _convert(self, world, name, **kwargs):
        out = os.path.join(self.tmp, name + ".sb3")
        result = convert_world(world, out, progress=None, **kwargs)
        return out, result

    def test_convert_modern_world_structure(self):
        out, result = self._convert(self.world_modern, "modern", radius=0, scale=2, overview=True)
        self.assertGreater(result["faces"], 0)
        self.assertTrue(os.path.isfile(out))
        with zipfile.ZipFile(out) as archive:
            names = set(archive.namelist())
            project = json.loads(archive.read("project.json"))
            self.assertIn("project.json", names)
            for target in project["targets"]:
                for costume in target["costumes"]:
                    self.assertIn(costume["md5ext"], names)
        self.assertEqual(project["extensions"], ["pen"])
        self.assertEqual(project["meta"]["agent"], "mc2sb3")
        self.assertEqual([t["name"] for t in project["targets"]], ["Stage", "3D View", "HUD"])
        render = project["targets"][1]
        hud = project["targets"][2]
        self.assertFalse(render["visible"])
        self.assertTrue(hud["visible"])
        self.assertGreater(len(render["blocks"]), 600)
        opcodes = {b["opcode"] for b in render["blocks"].values() if isinstance(b, dict)}
        for expected in ("procedures_definition", "procedures_call", "pen_setPenColorToColor",
                         "pen_setPenSizeTo", "pen_clear", "pen_penDown", "pen_penUp",
                         "operator_mathop", "sensing_keypressed", "control_forever",
                         "control_repeat", "data_itemoflist", "data_replaceitemoflist"):
            self.assertIn(expected, opcodes)
        lists = {v[0]: v[1] for v in render["lists"].values()}
        for name in ("v0x", "v0y", "v0z", "v3x", "v3y", "v3z", "fcolor", "fnorm", "fplane"):
            self.assertEqual(len(lists[name]), result["faces"], name)
        width, height = parse_resolution(2)
        self.assertEqual(len(lists["fb_stamp"]), width * height)
        self.assertEqual(len(lists["fb_depth"]), width * height)
        self.assertEqual(len(lists["fb_color"]), width * height)
        self.assertEqual(set(lists["fb_stamp"]), {0})
        # all pen inputs are variable reporters; warp procedures are present
        protos = [b for b in render["blocks"].values()
                  if isinstance(b, dict) and b["opcode"] == "procedures_prototype"]
        codes = {p["mutation"]["proccode"].split(" ")[0]: p["mutation"] for p in protos}
        self.assertTrue(codes["render_frame"]["warp"] == "true")
        self.assertTrue(codes["raster_triangle"]["warp"] == "true")
        self.assertEqual(len(codes["raster_triangle"]["argumentids"].split(",")), 10)

    def test_convert_textured_models_with_resource_pack(self):
        pack = make_model_pack(os.path.join(self.tmp, "model_pack.zip"))
        world = os.path.join(self.tmp, "model_world")
        make_model_world(world)
        out = os.path.join(self.tmp, "model.sb3")
        result = convert_world(world, out, radius=1, scale=2, overview=True,
                               resource_pack=pack, models=True, progress=None)
        self.assertEqual(result["mode"], "textured")
        self.assertTrue(os.path.isfile(out))
        # The full cube keeps its face towards the slab (a non-full neighbour),
        # while the slab's cullfaced west side is removed: 6 + 5 faces.
        self.assertEqual(result["faces"], 11)
        with zipfile.ZipFile(out) as archive:
            project = json.loads(archive.read("project.json"))
        render = project["targets"][1]
        lists = {v[0]: v[1] for v in render["lists"].values()}
        for name in ("fmat", "tex_pixels", "v0u", "v0v", "v3u", "v3v"):
            self.assertIn(name, lists)
        self.assertNotIn("fcolor", lists)
        self.assertEqual(len(lists["fmat"]), result["faces"])
        self.assertEqual(len(lists["fb_stamp"]), 240 * 180)
        self.assertGreater(len(lists["tex_pixels"]), 0)
        # Check the generated renderer contains the textured triangle procedure.
        opcodes = {block["opcode"] for block in render["blocks"].values() if isinstance(block, dict)}
        self.assertIn("procedures_definition", opcodes)
        protos = [block for block in render["blocks"].values()
                  if isinstance(block, dict) and block["opcode"] == "procedures_prototype"]
        procedures = {p["mutation"]["proccode"].split(" ")[0]: p["mutation"] for p in protos}
        self.assertIn("raster_triangle_tex", procedures)
        self.assertEqual(len(procedures["raster_triangle_tex"]["argumentids"].split(",")), 16)

    def test_pen_origin_compensates_scratch_width_quirk(self):
        # Widths 1 and 3 get +0.5 stage units added by scratch-render.
        self.assertEqual(scratch_pen_origins(1.0), (-240.5, 179.5))
        self.assertEqual(scratch_pen_origins(2.0), (-240.0, 180.0))
        self.assertEqual(scratch_pen_origins(3.0), (-240.5, 179.5))
        self.assertEqual(scratch_pen_origins(4.0), (-240.0, 180.0))

    def test_default_resolution_is_full_480x360(self):
        out, result = self._convert(self.world_modern, "default_res", radius=0, overview=True)
        self.assertEqual(result["resolution"], (STAGE_W, STAGE_H))
        self.assertTrue(os.path.isfile(out))

    def test_transparent_neighbor_keeps_opaque_faces(self):
        pack = make_model_pack(os.path.join(self.tmp, "transparent_pack.zip"))
        world = os.path.join(self.tmp, "transparent_world")
        make_transparent_world(world)
        out = os.path.join(self.tmp, "transparent.sb3")
        result = convert_world(world, out, radius=1, scale=3, overview=True,
                               resource_pack=pack, models=True, progress=None)
        # The opaque cube keeps its face towards the transparent neighbour and
        # the transparent cube's face towards the opaque neighbour is culled:
        # 6 faces for the opaque cube + 5 for the transparent cube.
        self.assertEqual(result["faces"], 11)

    def test_convert_palette_and_legacy_worlds(self):
        for version in ("palette", "legacy"):
            out, result = self._convert(getattr(self, "world_" + version), version,
                                        radius=0, scale=3, overview=True)
            self.assertGreater(result["faces"], 0, version)
            self.assertTrue(zipfile.is_zipfile(out))

    def test_no_input_file(self):
        with self.assertRaises(NoChunksError):
            resolve_world_paths(os.path.join(self.tmp, "does_not_exist"))
        with self.assertRaises(ConvertError):
            convert_world(os.path.join(self.tmp, "missing_world"),
                          os.path.join(self.tmp, "bad.sb3"), progress=None)
        empty_region = os.path.join(self.tmp, "empty_region")
        os.makedirs(empty_region, exist_ok=True)
        with self.assertRaises(ConvertError):
            convert_world(empty_region, os.path.join(self.tmp, "bad2.sb3"), progress=None)

    def test_resolution_helpers(self):
        self.assertEqual(parse_resolution(1), (480, 360))
        self.assertEqual(parse_resolution(4), (120, 90))
        with self.assertRaises(ConvertError):
            parse_resolution(5)
        self.assertTrue(make_sky_svg().startswith("<svg"))
        self.assertIn("fill-opacity", make_hud_svg("title", ["line"]))

    def test_generate_viewer_rejects_oversize_resolution(self):
        volume = make_volume(1, 1, 1, [(0, 0, 0, 1)])
        mesh = greedy_mesh(volume, [[0] * 6, [0xFFFFFF] * 6])
        project = Project()
        with self.assertRaises(ValueError):
            generate_viewer(project, mesh, (0, 0, 0, 0, 0), width=480, height=480)


@unittest.skipUnless(os.environ.get("MC2SB3_XYO_E2E", "1") != "0", "XYO E2E test disabled")
class XyoRenderTest(unittest.TestCase):
    def setUp(self):
        self.xyo = os.environ.get("XYO_BIN") or os.path.abspath(
            os.path.join(TOOL_DIR, "..", "..", "packages", "xyo-cpp", "build", "xyo"))
        if not os.path.isfile(self.xyo):
            self.skipTest("xyo binary not found: %s" % self.xyo)

    def test_generated_project_renders_terrain(self):
        with tempfile.TemporaryDirectory() as tmp:
            world = os.path.join(tmp, "world")
            make_test_world(world)
            out = os.path.join(tmp, "test.sb3")
            result = convert_world(world, out, radius=1, scale=2, overview=True, progress=None)
            self.assertGreater(result["faces"], 50)
            ppm = os.path.join(tmp, "shot.ppm")
            env = dict(os.environ, SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy",
                       XYO_SHOT=ppm, XYO_EXIT_FRAMES="4")
            proc = subprocess.run([self.xyo, "play", out], env=env, cwd=tmp,
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=120)
            if not os.path.isfile(ppm):
                self.skipTest("xyo play produced no screenshot (SDL renderer unavailable?): %s"
                              % proc.stderr.decode("utf-8", "replace")[-200:])
            self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", "replace")[-500:])
            width, height, pixels = read_ppm(ppm)
            self.assertEqual((width, height), (STAGE_W * 2, STAGE_H * 2))
            # The synthetic world has a grass-covered hill; its top-face colour
            # must be visible in the rendered frame.
            grass_top = rgb_to_int(face_colors(BlockColors().colors("grass_block"))[2])
            rgb = ((grass_top >> 16) & 0xFF, (grass_top >> 8) & 0xFF, grass_top & 0xFF)
            count = count_near(pixels, width, height, rgb, tolerance=2)
            self.assertGreater(count, 500, "terrain colour not found in screenshot")

    def test_textured_project_renders_material(self):
        with tempfile.TemporaryDirectory() as tmp:
            world = os.path.join(tmp, "world")
            pack = make_model_pack(os.path.join(tmp, "pack.zip"))
            make_model_world(world)
            out = os.path.join(tmp, "textured.sb3")
            result = convert_world(
                world, out, radius=1, scale=2, progress=None,
                resource_pack=pack, models=True, shade=False,
                camera=(8.5, 65.2, 10.5, 180.0, -18.0))
            self.assertEqual(result["mode"], "textured")
            ppm = os.path.join(tmp, "shot.ppm")
            env = dict(os.environ, SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy",
                       XYO_SHOT=ppm, XYO_EXIT_FRAMES="4")
            proc = subprocess.run([self.xyo, "play", out], env=env, cwd=tmp,
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=120)
            if not os.path.isfile(ppm):
                self.skipTest("xyo play produced no screenshot: %s"
                              % proc.stderr.decode("utf-8", "replace")[-200:])
            self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", "replace")[-500:])
            width, height, pixels = read_ppm(ppm)
            self.assertEqual((width, height), (STAGE_W * 2, STAGE_H * 2))
            count = count_near(pixels, width, height, (255, 0, 0), tolerance=2)
            self.assertGreater(count, 200, "textured red block was not rendered")


if __name__ == "__main__":
    unittest.main()
