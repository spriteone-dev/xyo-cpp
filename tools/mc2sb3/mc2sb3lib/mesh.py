"""Building a dense voxel volume and a greedy-meshed visible-face mesh."""

from __future__ import annotations

import array
import time
from dataclasses import dataclass

from .colors import BlockColors, face_colors, rgb_to_int


class MeshError(Exception):
    pass


@dataclass
class VoxelVolume:
    x0: int
    y0: int
    z0: int
    nx: int
    ny: int
    nz: int
    data: "array.array"
    chunks_used: int = 0
    blocks: int = 0

    def cell_index(self, x, y, z):
        return ((y - self.y0) * self.nz + (z - self.z0)) * self.nx + (x - self.x0)


class Mesh:
    """Quad soup stored as parallel coordinate / colour arrays."""

    def __init__(self):
        # corners are stored vertex-major: c0x,c0y,c0z,c1x,...
        self.coords = [[] for _ in range(12)]
        self.colors = []
        self.normals = []
        self.planes = []
        self.axis_counts = [0, 0, 0]

    def __len__(self):
        return len(self.colors)

    def add_quad(self, corners, color, normal, plane):
        for i, xyz in enumerate(corners):
            self.coords[i * 3].append(xyz[0])
            self.coords[i * 3 + 1].append(xyz[1])
            self.coords[i * 3 + 2].append(xyz[2])
        self.colors.append(color)
        self.normals.append(normal)
        self.planes.append(plane)
        self.axis_counts[normal // 2] += 1

    def normal_counts(self):
        counts = [0] * 6
        for n in self.normals:
            counts[n] += 1
        return counts

    def bounds(self):
        if not self.colors:
            return None
        xs = self.coords[0] + self.coords[3] + self.coords[6] + self.coords[9]
        ys = self.coords[1] + self.coords[4] + self.coords[7] + self.coords[10]
        zs = self.coords[2] + self.coords[5] + self.coords[8] + self.coords[11]
        return (min(xs), min(ys), min(zs), max(xs), max(ys), max(zs))


def build_volume(chunks, y_min=None, y_max=None, progress=None, stats=None):
    """Assemble decoded chunks into a dense 16-block-aligned volume."""
    if not chunks:
        raise MeshError("チャンクがありません")
    if progress:
        progress("ボクセルボリュームを構築中…")
    min_cx = min(c[0] for c in chunks)
    max_cx = max(c[0] for c in chunks)
    min_cz = min(c[1] for c in chunks)
    max_cz = max(c[1] for c in chunks)
    x0 = min_cx * 16
    z0 = min_cz * 16
    nx = (max_cx - min_cx + 1) * 16
    nz = (max_cz - min_cz + 1) * 16

    low_y = None
    high_y = None
    for _cx, _cz, _dv, sections, _status in chunks:
        for sy, ids in sections.items():
            if not any(ids):
                continue
            ylo = sy * 16
            yhi = ylo + 15
            if low_y is None or ylo < low_y:
                low_y = ylo
            if high_y is None or yhi > high_y:
                high_y = yhi
    if low_y is None:
        raise MeshError("選択した範囲に描画できるブロックがありません")
    if y_min is not None:
        low_y = max(low_y, y_min)
    if y_max is not None:
        high_y = min(high_y, y_max)
    if low_y > high_y:
        raise MeshError("Y 範囲にブロックがありません (y_min=%s, y_max=%s)" % (y_min, y_max))
    y0 = low_y
    ny = high_y - y0 + 1
    size = nx * ny * nz
    data = array.array("H", [0]) * size
    blocks = 0
    chunks_used = 0

    for cx, cz, _dv, sections, _status in chunks:
        used = False
        wx_base = cx * 16 - x0
        wz_base = cz * 16 - z0
        for sy, ids in sections.items():
            if not ids:
                continue
            section_y = sy * 16
            for ly in range(16):
                wy = section_y + ly
                if wy < y0 or wy > high_y:
                    continue
                dy = wy - y0
                src_y = ly * 256
                dst_y = dy * nz
                for lz in range(16):
                    dz = wz_base + lz
                    if dz < 0 or dz >= nz:
                        continue
                    src_row = src_y + lz * 16
                    dst_row = (dst_y + dz) * nx + wx_base
                    if wx_base < 0 or wx_base + 15 >= nx:
                        for lx in range(16):
                            wx = wx_base + lx
                            if 0 <= wx < nx:
                                value = ids[src_row + lx]
                                if value:
                                    data[dst_row + lx] = value
                                    blocks += 1
                                    used = True
                    else:
                        for lx in range(16):
                            value = ids[src_row + lx]
                            if value:
                                data[dst_row + lx] = value
                                blocks += 1
                                used = True
        if used:
            chunks_used += 1

    if blocks == 0:
        raise MeshError("選択した範囲に描画できるブロックがありません")
    volume = VoxelVolume(x0, y0, z0, nx, ny, nz, data, chunks_used, blocks)
    if stats is not None:
        stats["volume"] = (nx, ny, nz)
        stats["blocks"] = blocks
        stats["chunks_used"] = chunks_used
    if progress:
        progress("  %d×%d×%d = %d セル / %d ブロック (%d チャンク)" % (
            nx, ny, nz, size, blocks, chunks_used))
    return volume


def build_color_tables(palette_names, block_colors: BlockColors, shade=True):
    """Return six packed RGB colours per palette id."""
    table = []
    for name in palette_names:
        table.append(tuple(rgb_to_int(rgb) for rgb in face_colors(block_colors.colors(name), shade=shade)))
    return table


def _greedy_emit(mask, nu, nv, emit):
    for v in range(nv):
        row = v * nu
        for u in range(nu):
            val = mask[row + u]
            if val == 0:
                continue
            width = 1
            while u + width < nu and mask[row + u + width] == val:
                width += 1
            height = 1
            while v + height < nv:
                base = (v + height) * nu + u
                ok = True
                for k in range(width):
                    if mask[base + k] != val:
                        ok = False
                        break
                if not ok:
                    break
                height += 1
            for vv in range(v, v + height):
                base = vv * nu + u
                for k in range(width):
                    mask[base + k] = 0
            emit(u, v, width, height, val - 1)


def greedy_mesh(volume: VoxelVolume, color_table, progress=None, stats=None):
    """Create a visible-face mesh.  All six face directions are emitted."""
    nx, ny, nz = volume.nx, volume.ny, volume.nz
    x0, y0, z0 = volume.x0, volume.y0, volume.z0
    data = volume.data
    mesh = Mesh()

    def add_face(axis, plus, u0, v0, w, h, plane, color):
        world_plane = (x0, y0, z0)[axis] + plane
        if axis == 0:  # x
            X = x0 + plane
            Y0 = y0 + v0
            Y1 = Y0 + h
            Z0 = z0 + u0
            Z1 = Z0 + w
            corners = ((X, Y0, Z0), (X, Y0, Z1), (X, Y1, Z1), (X, Y1, Z0))
            normal = 0 if plus else 1
        elif axis == 1:  # y
            Y = y0 + plane
            X0 = x0 + u0
            X1 = X0 + w
            Z0 = z0 + v0
            Z1 = Z0 + h
            corners = ((X0, Y, Z0), (X1, Y, Z0), (X1, Y, Z1), (X0, Y, Z1))
            normal = 2 if plus else 3
        else:  # z
            Z = z0 + plane
            X0 = x0 + u0
            X1 = X0 + w
            Y0 = y0 + v0
            Y1 = Y0 + h
            corners = ((X0, Y0, Z), (X1, Y0, Z), (X1, Y1, Z), (X0, Y1, Z))
            normal = 4 if plus else 5
        mesh.add_quad(corners, color, normal, world_plane)

    started = time.time()

    # x axis: u=z, v=y; mask size nz*ny
    nu, nv = nz, ny
    total_mask = nu * nv
    for p in range(nx + 1):
        plus_mask = [0] * total_mask
        minus_mask = [0] * total_mask
        # cells at x = p-1 (+) and x = p (-)
        xp_minus = p - 1
        xp_plus = p
        if xp_minus >= 0:
            for v in range(ny):
                ybase = v * nz
                for u in range(nz):
                    idx = (ybase + u) * nx + xp_minus
                    a = data[idx]
                    b = data[idx + 1] if p < nx else 0
                    if a and not b:
                        plus_mask[v * nz + u] = color_table[a][0] + 1
        if xp_plus < nx:
            for v in range(ny):
                ybase = v * nz
                for u in range(nz):
                    idx = (ybase + u) * nx + xp_plus
                    b = data[idx]
                    a = data[idx - 1] if p > 0 else 0
                    if b and not a:
                        minus_mask[v * nz + u] = color_table[b][1] + 1
        _greedy_emit(plus_mask, nu, nv, lambda u, v, w, h, c, _p=p: add_face(0, True, u, v, w, h, _p, c))
        _greedy_emit(minus_mask, nu, nv, lambda u, v, w, h, c, _p=p: add_face(0, False, u, v, w, h, _p, c))
        if progress and (p % 32 == 0):
            progress("  x 面 %d/%d …" % (p, nx))

    # y axis: u=x, v=z; mask size nx*nz
    nu, nv = nx, nz
    total_mask = nu * nv
    for p in range(ny + 1):
        plus_mask = [0] * total_mask
        minus_mask = [0] * total_mask
        yp_minus = p - 1
        yp_plus = p
        if yp_minus >= 0:
            row_base = yp_minus * nz * nx
            for v in range(nz):
                zbase = row_base + v * nx
                mbase = v * nx
                for u in range(nx):
                    a = data[zbase + u]
                    b = data[zbase + u + nz * nx] if p < ny else 0
                    if a and not b:
                        plus_mask[mbase + u] = color_table[a][2] + 1
        if yp_plus < ny:
            row_base = yp_plus * nz * nx
            for v in range(nz):
                zbase = row_base + v * nx
                mbase = v * nx
                for u in range(nx):
                    b = data[zbase + u]
                    a = data[zbase + u - nz * nx] if p > 0 else 0
                    if b and not a:
                        minus_mask[mbase + u] = color_table[b][3] + 1
        _greedy_emit(plus_mask, nu, nv, lambda u, v, w, h, c, _p=p: add_face(1, True, u, v, w, h, _p, c))
        _greedy_emit(minus_mask, nu, nv, lambda u, v, w, h, c, _p=p: add_face(1, False, u, v, w, h, _p, c))
        if progress and (p % 32 == 0):
            progress("  y 面 %d/%d …" % (p, ny))

    # z axis: u=x, v=y; mask size nx*ny
    nu, nv = nx, ny
    total_mask = nu * nv
    for p in range(nz + 1):
        plus_mask = [0] * total_mask
        minus_mask = [0] * total_mask
        zp_minus = p - 1
        zp_plus = p
        if zp_minus >= 0:
            for v in range(ny):
                row_base = v * nz * nx
                mbase = v * nx
                for u in range(nx):
                    a = data[row_base + zp_minus * nx + u]
                    b = data[row_base + zp_plus * nx + u] if p < nz else 0
                    if a and not b:
                        plus_mask[mbase + u] = color_table[a][4] + 1
        if zp_plus < nz:
            for v in range(ny):
                row_base = v * nz * nx
                mbase = v * nx
                for u in range(nx):
                    b = data[row_base + zp_plus * nx + u]
                    a = data[row_base + zp_minus * nx + u] if p > 0 else 0
                    if b and not a:
                        minus_mask[mbase + u] = color_table[b][5] + 1
        _greedy_emit(plus_mask, nu, nv, lambda u, v, w, h, c, _p=p: add_face(2, True, u, v, w, h, _p, c))
        _greedy_emit(minus_mask, nu, nv, lambda u, v, w, h, c, _p=p: add_face(2, False, u, v, w, h, _p, c))
        if progress and (p % 32 == 0):
            progress("  z 面 %d/%d …" % (p, nz))

    if stats is not None:
        stats["faces"] = len(mesh)
        stats["face_normals"] = mesh.normal_counts()
        stats["mesh_seconds"] = time.time() - started
    if progress:
        progress("メッシュ完成: %d 面 (x:%d y:%d z:%d) / %.2fs" % (
            len(mesh), mesh.axis_counts[0], mesh.axis_counts[1], mesh.axis_counts[2], time.time() - started))
    return mesh


__all__ = [
    "MeshError", "VoxelVolume", "Mesh", "build_volume", "build_color_tables",
    "greedy_mesh",
]
