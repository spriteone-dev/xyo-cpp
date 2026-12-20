"""Mesh generation for texture/material-based Minecraft block models."""

from __future__ import annotations

import time
from dataclasses import dataclass

from .mesh import VoxelVolume, _greedy_emit

# Axis pairs from the greedy masks:
#   axis 0 (x): mask u=z, v=y
#   axis 1 (y): mask u=x, v=z
#   axis 2 (z): mask u=x, v=y
AXIS_PLUS = (0, 2, 4)
AXIS_MINUS = (1, 3, 5)


@dataclass
class ModelMesh:
    coords: list            # 12 lists (v0x..v3z)
    materials: list
    normals: list
    planes: list
    uvs: list               # 8 lists (v0u..v3v)
    axis_counts: tuple = (0, 0, 0)
    normal_counts: tuple = (0, 0, 0, 0, 0, 0, 0)

    def __len__(self):
        return len(self.materials)


class _Builder:
    def __init__(self):
        self.coords = [[] for _ in range(12)]
        self.materials = []
        self.normals = []
        self.planes = []
        self.uvs = [[] for _ in range(8)]
        self.normal_counts = [0] * 7
        self.axis_counts = [0, 0, 0]

    def add_face(self, corners, uvs, material, normal_code, plane):
        for index, (x, y, z) in enumerate(corners):
            self.coords[index * 3].append(x)
            self.coords[index * 3 + 1].append(y)
            self.coords[index * 3 + 2].append(z)
        for index, (u, v) in enumerate(uvs):
            self.uvs[index * 2].append(u)
            self.uvs[index * 2 + 1].append(v)
        self.materials.append(material)
        self.normals.append(normal_code)
        self.planes.append(plane)
        if 0 <= normal_code < 7:
            self.normal_counts[normal_code] += 1
        if normal_code < 6:
            self.axis_counts[normal_code // 2] += 1


def build_model_mesh(volume: VoxelVolume, palette, repo, progress=None, stats=None):
    """Build textured/model geometry from a dense volume of state ids."""

    nx, ny, nz = volume.nx, volume.ny, volume.nz
    x0, y0, z0 = volume.x0, volume.y0, volume.z0
    data = volume.data
    state_count = len(palette.names)
    shapes = [None] * state_count
    is_full = [False] * state_count
    opaque_full = [False] * state_count
    face_materials = [None] * state_count

    for state_id in range(1, state_count):
        shape = repo.resolve_state(palette.names[state_id], palette.properties[state_id])
        shapes[state_id] = shape
        is_full[state_id] = bool(shape.full_cube and shape.face_materials)
        if is_full[state_id]:
            face_materials[state_id] = shape.face_materials
            opaque_full[state_id] = bool(shape.opaque)
    if progress:
        progress("  モデル解決: %d 状態 (全立方体 %d)" % (
            state_count - 1, sum(1 for x in is_full if x)))

    builder = _Builder()
    started = time.time()

    # ---- full-cube faces: material-keyed greedy meshing -------------------
    face_mats = face_materials
    full = is_full

    def add_full_face(axis, plus, u, v, w, h, plane, material):
        if axis == 0:
            X = x0 + plane
            Y0 = y0 + v
            Y1 = Y0 + h
            Z0 = z0 + u
            Z1 = Z0 + w
            if plus:
                corners = ((X, Y1, Z1), (X, Y1, Z0), (X, Y0, Z0), (X, Y0, Z1))
                code = 0
            else:
                corners = ((X, Y1, Z0), (X, Y1, Z1), (X, Y0, Z1), (X, Y0, Z0))
                code = 1
        elif axis == 1:
            Y = y0 + plane
            X0 = x0 + u
            X1 = X0 + w
            Z0 = z0 + v
            Z1 = Z0 + h
            if plus:
                corners = ((X0, Y, Z0), (X1, Y, Z0), (X1, Y, Z1), (X0, Y, Z1))
                code = 2
            else:
                corners = ((X0, Y, Z1), (X1, Y, Z1), (X1, Y, Z0), (X0, Y, Z0))
                code = 3
            plane = y0 + plane
        else:
            Z = z0 + plane
            X0 = x0 + u
            X1 = X0 + w
            Y0 = y0 + v
            Y1 = Y0 + h
            if plus:
                corners = ((X0, Y1, Z), (X1, Y1, Z), (X1, Y0, Z), (X0, Y0, Z))
                code = 4
            else:
                corners = ((X1, Y1, Z), (X0, Y1, Z), (X0, Y0, Z), (X1, Y0, Z))
                code = 5
            plane = z0 + plane
        uvs = ((0.0, 0.0), (float(w), 0.0), (float(w), float(h)), (0.0, float(h)))
        builder.add_face(corners, uvs, material, code, plane)

    # x planes: u=z, v=y
    nu, nv = nz, ny
    total_mask = nu * nv
    for p in range(nx + 1):
        plus_mask = [0] * total_mask
        minus_mask = [0] * total_mask
        xp_minus = p - 1
        xp_plus = p
        if xp_minus >= 0:
            for v in range(ny):
                ybase = v * nz
                for u in range(nz):
                    idx = (ybase + u) * nx + xp_minus
                    a = data[idx]
                    if a and full[a]:
                        b = data[idx + 1] if p < nx else 0
                        # Opaque faces behind glass/leaves must stay visible.
                        if not (b and opaque_full[b]):
                            plus_mask[v * nz + u] = face_mats[a][0] + 1
        if xp_plus < nx:
            for v in range(ny):
                ybase = v * nz
                for u in range(nz):
                    idx = (ybase + u) * nx + xp_plus
                    b = data[idx]
                    if b and full[b]:
                        a = data[idx - 1] if p > 0 else 0
                        if not (a and opaque_full[a]):
                            minus_mask[v * nz + u] = face_mats[b][1] + 1
        _greedy_emit(plus_mask, nu, nv,
                     lambda u, v, w, h, c, _p=p: add_full_face(0, True, u, v, w, h, _p, c))
        _greedy_emit(minus_mask, nu, nv,
                     lambda u, v, w, h, c, _p=p: add_full_face(0, False, u, v, w, h, _p, c))

    # y planes: u=x, v=z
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
                    if a and full[a]:
                        b = data[zbase + u + nz * nx] if p < ny else 0
                        if not (b and opaque_full[b]):
                            plus_mask[mbase + u] = face_mats[a][2] + 1
        if yp_plus < ny:
            row_base = yp_plus * nz * nx
            for v in range(nz):
                zbase = row_base + v * nx
                mbase = v * nx
                for u in range(nx):
                    b = data[zbase + u]
                    if b and full[b]:
                        a = data[zbase + u - nz * nx] if p > 0 else 0
                        if not (a and opaque_full[a]):
                            minus_mask[mbase + u] = face_mats[b][3] + 1
        _greedy_emit(plus_mask, nu, nv,
                     lambda u, v, w, h, c, _p=p: add_full_face(1, True, u, v, w, h, _p, c))
        _greedy_emit(minus_mask, nu, nv,
                     lambda u, v, w, h, c, _p=p: add_full_face(1, False, u, v, w, h, _p, c))

    # z planes: u=x, v=y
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
                    if a and full[a]:
                        b = data[row_base + zp_plus * nx + u] if p < nz else 0
                        if not (b and opaque_full[b]):
                            plus_mask[mbase + u] = face_mats[a][4] + 1
        if zp_plus < nz:
            for v in range(ny):
                row_base = v * nz * nx
                mbase = v * nx
                for u in range(nx):
                    b = data[row_base + zp_plus * nx + u]
                    if b and full[b]:
                        a = data[row_base + zp_minus * nx + u] if p > 0 else 0
                        if not (a and opaque_full[a]):
                            minus_mask[mbase + u] = face_mats[b][5] + 1
        _greedy_emit(plus_mask, nu, nv,
                     lambda u, v, w, h, c, _p=p: add_full_face(2, True, u, v, w, h, _p, c))
        _greedy_emit(minus_mask, nu, nv,
                     lambda u, v, w, h, c, _p=p: add_full_face(2, False, u, v, w, h, _p, c))

    # ---- non-full block models: emit their individual element faces ------
    offsets = ((1, 0, 0), (-1, 0, 0), (0, 1, 0), (0, -1, 0), (0, 0, 1), (0, 0, -1))

    def neighbor(ix, iy, iz, code, stride_x, stride_y, stride_z):
        dx, dy, dz = offsets[code]
        x = ix + dx
        y = iy + dy
        z = iz + dz
        if x < 0 or x >= nx or y < 0 or y >= ny or z < 0 or z >= nz:
            return 0
        return data[y * stride_y + z * stride_z + x]

    stride_x = 1
    stride_z = nx
    stride_y = nz * nx
    for y in range(ny):
        ybase = y * stride_y
        for z in range(nz):
            zbase = ybase + z * stride_z
            for x in range(nx):
                state_id = data[zbase + x]
                if not state_id or is_full[state_id]:
                    continue
                shape = shapes[state_id]
                if shape is None or not shape.faces:
                    continue
                for face in shape.faces:
                    if face.cull >= 0:
                        nb = neighbor(x, y, z, face.cull, stride_x, stride_y, stride_z)
                        if nb and opaque_full[nb]:
                            continue
                    wx = x0 + x
                    wy = y0 + y
                    wz = z0 + z
                    corners = tuple((wx + p[0], wy + p[1], wz + p[2]) for p in face.vertices)
                    if face.normal_code < 6:
                        axis = face.normal_code // 2
                        plane = (wx, wy, wz)[axis] + face.plane_local
                    else:
                        plane = 0.0
                    builder.add_face(corners, face.uvs, face.material,
                                     face.normal_code, plane)

    mesh = ModelMesh(
        coords=builder.coords,
        materials=builder.materials,
        normals=builder.normals,
        planes=builder.planes,
        uvs=builder.uvs,
        axis_counts=tuple(builder.axis_counts),
        normal_counts=tuple(builder.normal_counts),
    )
    if stats is not None:
        stats["faces"] = len(mesh)
        stats["face_normals"] = list(mesh.normal_counts)
        stats["mesh_seconds"] = time.time() - started
    if progress:
        progress("メッシュ完成: %d 面 (x:%d y:%d z:%d / 非軸:%d) / %.2fs" % (
            len(mesh), mesh.axis_counts[0], mesh.axis_counts[1], mesh.axis_counts[2],
            mesh.normal_counts[6], time.time() - started))
    return mesh


__all__ = ["ModelMesh", "build_model_mesh"]
