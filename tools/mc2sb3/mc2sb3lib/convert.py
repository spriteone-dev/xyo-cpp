"""High-level conversion pipeline: Minecraft world -> SB3 viewer."""

from __future__ import annotations

import math
import os
import time

from .anvil import (
    BlockPalette, NoChunksError, find_nearest_existing_chunk, list_region_files,
    load_chunks, read_level_dat, resolve_world_paths,
)
from .assets import AssetError, AssetManager
from .colors import BlockColors, ResourcePack
from .mesh import build_color_tables, build_volume, greedy_mesh
from .model_mesh import build_model_mesh
from .models import ModelRepository
from .scratch3d import generate_viewer, STAGE_W, STAGE_H
from .scratch3d_tex import generate_textured_viewer
from .sb3 import Project
from .textures import MaterialStore, TextureStore


class ConvertError(Exception):
    pass


def parse_resolution(scale: int):
    if scale not in (1, 2, 3, 4):
        raise ConvertError("--scale は 1〜4 の整数で指定してください")
    return STAGE_W // scale, STAGE_H // scale


def surface_top(volume, wx, wz):
    """Return the highest occupied y in a world column, or None."""
    dx = wx - volume.x0
    dz = wz - volume.z0
    if dx < 0 or dz < 0 or dx >= volume.nx or dz >= volume.nz:
        return None
    data = volume.data
    nx, nz = volume.nx, volume.nz
    for y in range(volume.ny - 1, -1, -1):
        if data[(y * nz + dz) * nx + dx]:
            return volume.y0 + y
    return None


def overview_camera(volume):
    """Pick a pleasant default camera position for the selected volume."""
    cx = volume.x0 + volume.nx / 2.0
    cz = volume.z0 + volume.nz / 2.0
    span = max(volume.nx, volume.nz)
    top = volume.y0 + volume.ny
    return (cx, top + 0.14 * span + 5.0, volume.z0 + volume.nz + 0.28 * span, 180.0, -22.0)


def _solid_at(volume, x, y, z):
    ix = math.floor(x) - volume.x0
    iy = math.floor(y) - volume.y0
    iz = math.floor(z) - volume.z0
    if ix < 0 or iy < 0 or iz < 0 or ix >= volume.nx or iy >= volume.ny or iz >= volume.nz:
        return False
    return volume.data[(iy * volume.nz + iz) * volume.nx + ix] != 0


def _ray_free_distance(volume, x, y, z, yaw):
    """How far the camera can move horizontally before hitting a block."""
    angle = math.radians(yaw)
    dx = math.sin(angle)
    dz = math.cos(angle)
    distance = 0.25
    while distance <= 32.0:
        px = x + dx * distance
        pz = z + dz * distance
        if _solid_at(volume, px, y, pz) or _solid_at(volume, px, y - 0.6, pz):
            return distance
        distance += 0.25
    return 32.25


def spawn_camera(volume, spawn, yaw=None, pitch=None, auto_turn=True):
    """First-person camera at the world spawn (eye height 1.62 blocks).

    Returns ``None`` if the spawn does not lie inside the selected volume, in
    which case the caller falls back to the overview camera.  If the spawn is
    facing a nearby wall (common in underground rooms), turn toward the most
    open horizontal direction so the first frame shows something interesting.
    """
    if spawn is None:
        return None
    sx, sy, sz = spawn
    x = math.floor(sx) + 0.5
    z = math.floor(sz) + 0.5
    y = sy + 1.62
    if not (volume.x0 <= x <= volume.x0 + volume.nx and
            volume.z0 <= z <= volume.z0 + volume.nz):
        return None
    if not (volume.y0 - 1.0 <= y <= volume.y0 + volume.ny + 2.0):
        return None
    # Minecraft: yaw 0 = south (+Z), 90 = west; pitch positive = down.
    # This viewer: yaw positive = clockwise toward +X, pitch positive = up.
    viewer_yaw = -(yaw if yaw is not None else 0.0)
    viewer_pitch = -pitch if pitch is not None else -10.0
    if auto_turn:
        forward = _ray_free_distance(volume, x, y, z, viewer_yaw)
        if forward < 4.0:
            best_yaw = viewer_yaw
            best_distance = forward
            for k in range(1, 16):
                candidate = k * 22.5
                distance = _ray_free_distance(volume, x, y, z, candidate)
                if distance > best_distance + 0.25:
                    best_distance = distance
                    best_yaw = candidate
            if best_distance > forward + 1.0:
                viewer_yaw = best_yaw
                viewer_pitch = -14.0
    return (x, y, z, viewer_yaw, viewer_pitch)


def convert_world(
        world_path, output_path, *,
        center_chunk=None, radius=2, dimension="overworld",
        y_min=None, y_max=None, resource_pack=None, client_jar=None,
        models=False, tex_size=16,
        scale=1, fov=70.0, camera=None, title=None, shade=True,
        include_partial=True, overview=False, progress=print):
    """Convert *world_path* to an SB3 viewer at *output_path*.

    Returns a dictionary with statistics about the generated project.
    """
    started = time.time()
    textured = bool(client_jar or models)
    if progress is None:
        progress = lambda *a, **k: None
    warnings = []
    try:
        world_dir, region_dir = resolve_world_paths(world_path, dimension)
    except NoChunksError as exc:
        raise ConvertError(str(exc))
    if not os.path.isdir(region_dir) or not list_region_files(region_dir):
        raise ConvertError("region ファイル (.mca) が見つかりません: %s" % region_dir)

    level = {}
    level_dat = os.path.join(world_dir, "level.dat") if world_dir else None
    if level_dat and os.path.isfile(level_dat):
        level = read_level_dat(level_dat)
    level_name = level.get("level_name")
    if not level_name:
        base = world_dir or os.path.dirname(os.path.abspath(region_dir))
        level_name = os.path.basename(base.rstrip("/\\")) or "Minecraft World"

    spawn = None
    if dimension == "overworld":
        # The level.dat spawn is an Overworld position.  For the Nether/End,
        # fall back to the first region instead of reusing Overworld numbers.
        if all(key in level for key in ("spawn_x", "spawn_y", "spawn_z")):
            spawn = (level["spawn_x"], level["spawn_y"], level["spawn_z"])
        elif all(key in level for key in ("player_x", "player_y", "player_z")):
            spawn = (level["player_x"], level["player_y"], level["player_z"])

    if center_chunk is not None:
        center = (int(center_chunk[0]), int(center_chunk[1]))
    elif spawn is not None:
        center = (math.floor(spawn[0] / 16.0), math.floor(spawn[2] / 16.0))
    else:
        # No level.dat: use the centre of the first region, moved to the
        # nearest existing chunk.
        first = list_region_files(region_dir)[0]
        center = find_nearest_existing_chunk(region_dir, (first[0] * 32 + 16, first[1] * 32 + 16)) or (0, 0)

    progress("ワールド: %s" % level_name)
    progress("region: %s" % region_dir)
    progress("中心チャンク: %d, %d / 半径: %d チャンク (%.0f×%.0f ブロック)" % (
        center[0], center[1], radius, (2 * radius + 1) * 16, (2 * radius + 1) * 16))

    palette = BlockPalette(model_mode=textured)
    chunks, center = load_chunks(region_dir, center, radius, palette, warnings)
    if not chunks:
        replacement = find_nearest_existing_chunk(region_dir, center)
        if replacement is None or replacement == center:
            raise ConvertError("指定範囲にチャンクがありません (--center-chunk / --radius を確認してください)")
        warnings.append("指定範囲にチャンクが無いため、近いチャンク (%d, %d) に移動しました" % replacement)
        center = replacement
        chunks, center = load_chunks(region_dir, center, radius, palette, warnings)
    if not chunks:
        raise ConvertError("描画できるチャンクがありません")
    if not include_partial:
        chunks = [c for c in chunks if str(c[4]).lower() in ("full", "minecraft:full", "")]
        if not chunks:
            raise ConvertError("完成済みのチャンクがありません")

    total_chunks = 0
    progress("%d チャンクを読み込みました" % len(chunks))

    # ---- volume + mesh ----
    stats = {}
    volume = build_volume(chunks, y_min=y_min, y_max=y_max, progress=progress, stats=stats)
    total_chunks = len({(c[0], c[1]) for c in chunks})

    pack = None
    if resource_pack:
        try:
            pack = ResourcePack(resource_pack)
        except Exception as exc:
            raise ConvertError("リソースパックを開けません: %s" % exc)
    block_colors = BlockColors(pack)

    assets = None
    material_store = None
    texture_pixels = None
    texture_size = 16
    model_warnings = []
    if textured:
        if tex_size not in (8, 16):
            raise ConvertError("--tex-size は 8 または 16 にしてください")
        texture_size = tex_size
        sources = []
        if resource_pack:
            sources.append(resource_pack)
        if client_jar:
            sources.append(client_jar)
        if not sources:
            raise ConvertError("--models には --resource-pack または --client-jar が必要です")
        try:
            assets = AssetManager(sources)
        except AssetError as exc:
            raise ConvertError(str(exc))
        texture_store = TextureStore(assets, size=texture_size)
        material_store = MaterialStore(texture_store, size=texture_size)
        repository = ModelRepository(
            assets, texture_store, material_store, block_colors,
            shade=shade, progress=progress)
        mesh = build_model_mesh(volume, palette, repository, progress=progress, stats=stats)
        model_warnings = sorted(repository.warnings)
        if len(mesh) == 0:
            raise ConvertError("メッシュが空です")
        if len(material_store) * texture_size * texture_size > 200000:
            assets.close()
            raise ConvertError(
                "テクスチャデータが Scratch のリスト上限 (200000) を超えています "
                "(%d マテリアル)。--tex-size 8 か、より小さい --radius / 高さ範囲を試してください" % len(material_store))
        texture_pixels = material_store.flattened()
        assets.close()
        assets = None
        progress("テクスチャ付きモデル: %d マテリアル / %d テクスチャ" % (
            len(material_store), len(texture_store._cache)))
        stats["materials"] = len(material_store)
    else:
        color_table = build_color_tables(palette.names, block_colors, shade=shade)
        mesh = greedy_mesh(volume, color_table, progress=progress, stats=stats)
        if len(mesh) == 0:
            raise ConvertError("メッシュが空です")
    warnings.extend(model_warnings)

    # ---- camera ----
    if camera is None:
        if overview:
            camera = overview_camera(volume)
        else:
            camera = spawn_camera(volume, spawn, level.get("spawn_yaw"), level.get("spawn_pitch"))
            if camera is None:
                camera = overview_camera(volume)
    cam = tuple(float(x) for x in camera)
    if len(cam) != 5:
        raise ConvertError("camera は x,y,z,yaw,pitch の 5 値で指定してください")

    width, height = parse_resolution(scale)
    unknown = sorted(block_colors.unknown)

    # ---- information panel ----
    face_count = len(mesh)
    world_size = "%d×%d×%d" % (volume.nx, volume.ny, volume.nz)
    shown_name = level_name if len(level_name) <= 38 else level_name[:37] + "…"
    info = [
        "ワールド: {}".format(shown_name),
        "WASD: 移動  ←→↑↓: 視点  Q/E: 上下  Space: 加速",
        "ブロック: {:,} / 面: {:,} / チャンク: {}".format(
            stats["blocks"], face_count, total_chunks),
        "範囲: {}  Y: {}〜{}  解像度: {}×{}".format(
            world_size, volume.y0, volume.y0 + volume.ny - 1, width, height),
    ]
    if textured:
        info.append("描画: テクスチャ付きブロックモデル")
    if unknown:
        info.append("色未定義: {} 種 (近似色で描画)".format(len(unknown)))
    if title is None:
        title = "Minecraft World Viewer"

    # ---- SB3 ----
    project = Project()
    if textured:
        generate_textured_viewer(
            project, mesh, cam, textures=texture_pixels, tex_size=texture_size,
            width=width, height=height, fov=fov, title=title, info_lines=info)
    else:
        generate_viewer(project, mesh, cam, width=width, height=height, fov=fov,
                        title=title, info_lines=info, debug_stats=stats)
    output_dir = os.path.dirname(os.path.abspath(output_path))
    if output_dir and not os.path.isdir(output_dir):
        os.makedirs(output_dir, exist_ok=True)
    json_size = project.write(output_path)

    elapsed = time.time() - started
    result = {
        "output": os.path.abspath(output_path),
        "chunks": total_chunks,
        "blocks": stats["blocks"],
        "faces": face_count,
        "face_normals": stats.get("face_normals"),
        "volume": stats.get("volume"),
        "resolution": (width, height),
        "scale": scale,
        "mode": "textured" if textured else "flat",
        "materials": len(material_store) if material_store is not None else 0,
        "camera": cam,
        "world": level_name,
        "center_chunk": center,
        "radius": radius,
        "json_bytes": json_size,
        "warnings": warnings,
        "unknown_blocks": unknown,
        "seconds": elapsed,
    }
    progress("出力: %s" % result["output"])
    progress("  面数: {:,} / ブロック: {:,} / JSON: {:,} バイト / {:.2f}s".format(
        face_count, stats["blocks"], json_size, elapsed))
    for warning in warnings[:10]:
        progress("  注意: %s" % warning)
    if len(warnings) > 10:
        progress("  注意: 他 %d 件" % (len(warnings) - 10))
    return result


__all__ = ["convert_world", "ConvertError", "parse_resolution", "surface_top", "overview_camera", "spawn_camera"]
