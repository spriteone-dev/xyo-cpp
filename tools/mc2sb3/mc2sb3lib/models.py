"""Minecraft block-state / block-model resolution.

This module implements the data-driven parts of Minecraft's block model
format that matter for a static viewer: blockstate variants and multipart
selection, model parent chains, cube elements, face UVs, element and
blockstate rotations, and texture-variable resolution.

The output is deliberately renderer agnostic: full cubes are reduced to one
material per face for greedy merging, while every other element keeps its
actual box faces, UVs and cullface information.
"""

from __future__ import annotations

import math
from dataclasses import dataclass

from .colors import FACE_SHADE

# Normal code convention shared with the Scratch renderer:
# 0:+x, 1:-x, 2:+y, 3:-y, 4:+z, 5:-z
NORMAL_VECTORS = (
    (1.0, 0.0, 0.0),
    (-1.0, 0.0, 0.0),
    (0.0, 1.0, 0.0),
    (0.0, -1.0, 0.0),
    (0.0, 0.0, 1.0),
    (0.0, 0.0, -1.0),
)
FACE_TO_CODE = {
    "east": 0, "west": 1, "up": 2, "down": 3, "south": 4, "north": 5,
}
CODE_TO_FACE = {value: key for key, value in FACE_TO_CODE.items()}
DIRECTION_OFFSETS = (
    (1, 0, 0), (-1, 0, 0), (0, 1, 0), (0, -1, 0), (0, 0, 1), (0, 0, -1),
)

GRASS_TINT = (0x79, 0xC0, 0x5A)
FOLIAGE_TINT = (0x59, 0xAE, 0x30)
WATER_TINT = (0x3F, 0x76, 0xE4)


def tint_for(name: str, tintindex):
    """Return the Minecraft default tint for a block face.

    Biome-dependent colours are fixed to the classic plains defaults.  A
    ``tintindex`` without a known mapping is left untinted (white), which is
    what Minecraft does when a block color returns no tint.
    """
    if tintindex is None or tintindex < 0:
        return None
    if name in ("water", "flowing_water", "bubble_column") or name.endswith("_water"):
        return WATER_TINT
    if name.endswith("_leaves"):
        return FOLIAGE_TINT
    if name in ("grass_block", "grass", "fern", "large_fern", "short_grass", "tall_grass"):
        return GRASS_TINT
    return None


def _rot_x(x, y, z, degrees):
    rad = math.radians(degrees)
    c, s = math.cos(rad), math.sin(rad)
    return x, y * c + z * s, -y * s + z * c


def _rot_y(x, y, z, degrees):
    rad = math.radians(degrees)
    c, s = math.cos(rad), math.sin(rad)
    return x * c - z * s, y, x * s + z * c


def _rot_z(x, y, z, degrees):
    rad = math.radians(degrees)
    c, s = math.cos(rad), math.sin(rad)
    return x * c + y * s, -x * s + y * c, z


def _axis_code(vector):
    """Return the axis normal code for an axis-aligned vector, else None."""
    for code, base in enumerate(NORMAL_VECTORS):
        dot = (abs(vector[0] - base[0]) < 1e-6
               and abs(vector[1] - base[1]) < 1e-6
               and abs(vector[2] - base[2]) < 1e-6)
        if dot:
            return code
    return None


def _dominant_code(vector):
    ax, ay, az = abs(vector[0]), abs(vector[1]), abs(vector[2])
    if ay >= ax and ay >= az:
        return 2 if vector[1] >= 0 else 3
    if ax >= az:
        return 0 if vector[0] >= 0 else 1
    return 4 if vector[2] >= 0 else 5


def _rotate_vector(vec, x=0.0, y=0.0, z=0.0):
    vx, vy, vz = vec
    if x:
        vx, vy, vz = _rot_x(vx, vy, vz, x)
    if y:
        vx, vy, vz = _rot_y(vx, vy, vz, y)
    if z:
        vx, vy, vz = _rot_z(vx, vy, vz, z)
    nx = math.sqrt(vx * vx + vy * vy + vz * vz) or 1.0
    return vx / nx, vy / nx, vz / nx


def _box_face(bounds, face):
    """Return ``(corners, normal)`` for a box face in local block units.

    Corner order is texture top-left, top-right, bottom-right, bottom-left as
    seen from outside, matching Minecraft's face/UV convention.
    """
    x1, y1, z1, x2, y2, z2 = bounds
    if face == "down":
        corners = ((x1, y1, z2), (x2, y1, z2), (x2, y1, z1), (x1, y1, z1))
        normal = (0.0, -1.0, 0.0)
    elif face == "up":
        corners = ((x1, y2, z1), (x2, y2, z1), (x2, y2, z2), (x1, y2, z2))
        normal = (0.0, 1.0, 0.0)
    elif face == "north":
        corners = ((x2, y2, z1), (x1, y2, z1), (x1, y1, z1), (x2, y1, z1))
        normal = (0.0, 0.0, -1.0)
    elif face == "south":
        corners = ((x1, y2, z2), (x2, y2, z2), (x2, y1, z2), (x1, y1, z2))
        normal = (0.0, 0.0, 1.0)
    elif face == "west":
        corners = ((x1, y2, z1), (x1, y2, z2), (x1, y1, z2), (x1, y1, z1))
        normal = (-1.0, 0.0, 0.0)
    else:  # east
        corners = ((x2, y2, z2), (x2, y2, z1), (x2, y1, z1), (x2, y1, z2))
        normal = (1.0, 0.0, 0.0)
    return corners, normal


def _auto_uv(bounds, face):
    x1, y1, z1, x2, y2, z2 = bounds
    if face == "down":
        return (x1, 16.0 - z2, x2, 16.0 - z1)
    if face == "up":
        return (x1, z1, x2, z2)
    if face == "north":
        return (16.0 - x2, 16.0 - y2, 16.0 - x1, 16.0 - y1)
    if face == "south":
        return (x1, 16.0 - y2, x2, 16.0 - y1)
    if face == "west":
        return (z1, 16.0 - y2, z2, 16.0 - y1)
    return (16.0 - z2, 16.0 - y2, 16.0 - z1, 16.0 - y1)  # east


def _rotate_uvs(uvs, degrees, face):
    """Permute the four face UVs for Minecraft's texture rotation."""
    degrees = int(round(degrees)) % 360
    if face == "down":
        degrees = (-degrees) % 360
    if degrees == 0:
        return uvs
    if degrees == 90:
        return (uvs[3], uvs[0], uvs[1], uvs[2])
    if degrees == 180:
        return (uvs[2], uvs[3], uvs[0], uvs[1])
    if degrees == 270:
        return (uvs[1], uvs[2], uvs[3], uvs[0])
    return uvs


@dataclass(frozen=True)
class ModelFace:
    vertices: tuple       # four (x,y,z) in block-local 0..1 units
    uvs: tuple            # four (u,v) texture-repeat coordinates
    material: int
    normal_code: int      # 0..5 axis normal, or 6 = non-axis (no backface cull)
    plane_local: float    # coordinate on the normal axis for axis-aligned faces
    cull: int = -1        # cullface direction code, or -1


@dataclass
class BlockShape:
    full_cube: bool
    face_materials: tuple = ()   # six material ids for full cubes
    faces: tuple = ()            # tuple[ModelFace] for non-full models
    source: str = ""
    opaque: bool = True          # full cube whose textures contain no holes


class ModelRepository:
    """Resolve block states to textured geometry for the mesher."""

    def __init__(self, assets, textures, materials, colors, shade=True, progress=None):
        self.assets = assets
        self.textures = textures
        self.materials = materials
        self.colors = colors
        self.shade = shade
        self.progress = progress
        self.warnings = set()
        self._blockstates = {}
        self._models = {}
        self._shapes = {}

    # ------------------------------------------------------------------
    # Asset access
    # ------------------------------------------------------------------
    def _warn(self, message):
        if message not in self.warnings:
            self.warnings.add(message)
            if self.progress:
                self.progress("  警告: " + message)

    def _blockstate_json(self, name):
        if name in self._blockstates:
            return self._blockstates[name]
        data = None
        if self.assets is not None:
            data = self.assets.read_blockstate(name)
        self._blockstates[name] = data
        return data

    def _resolve_model(self, ref):
        if not isinstance(ref, str):
            return {"elements": [], "textures": {}}
        if ref in self._models:
            return self._models[ref]
        # Guard against malformed cycles in parent chains.
        self._models[ref] = {"elements": [], "textures": {}}
        data = self.assets.read_model(ref) if self.assets is not None else None
        if not isinstance(data, dict):
            result = {"elements": [], "textures": {}}
            self._models[ref] = result
            return result
        parent = data.get("parent")
        if isinstance(parent, str) and parent not in ("builtin/generated", "builtin/entity"):
            base = self._resolve_model(parent)
        else:
            base = {"elements": [], "textures": {}}
        elements = data.get("elements")
        if not isinstance(elements, list):
            elements = base.get("elements", [])
        textures = dict(base.get("textures") or {})
        child_textures = data.get("textures")
        if isinstance(child_textures, dict):
            textures.update(child_textures)
        result = {"elements": elements, "textures": textures}
        self._models[ref] = result
        return result

    # ------------------------------------------------------------------
    # Blockstate selection
    # ------------------------------------------------------------------
    @staticmethod
    def _condition_matches(condition, props):
        for key, expected in condition.items():
            actual = props.get(key)
            if actual is None:
                continue  # legacy data may not carry every property
            values = expected if isinstance(expected, (list, tuple)) else (expected,)
            ok = False
            for value in values:
                if actual == str(value):
                    ok = True
                    break
                # Some resource packs use 'a|b' alternatives.
                if isinstance(value, str) and "|" in value:
                    if actual in value.split("|"):
                        ok = True
                        break
            if not ok:
                return False
        return True

    @classmethod
    def _match_when(cls, when, props):
        if when is None:
            return True
        if isinstance(when, list):
            return any(cls._match_when(item, props) for item in when)
        if not isinstance(when, dict):
            return True
        if "OR" in when:
            items = when.get("OR") or []
            return any(cls._match_when(item, props) for item in items)
        if "AND" in when:
            items = when.get("AND") or []
            return all(cls._match_when(item, props) for item in items)
        return cls._condition_matches(when, props)

    @staticmethod
    def _parse_variant_key(key):
        if not key:
            return {}
        result = {}
        for part in key.split(","):
            if "=" in part:
                name, value = part.split("=", 1)
                result[name.strip()] = value.strip()
        return result

    def _select_applies(self, blockstate, props):
        if not isinstance(blockstate, dict):
            return []
        variants = blockstate.get("variants")
        if isinstance(variants, dict) and variants:
            candidates = []
            for index, (key, apply) in enumerate(variants.items()):
                condition = self._parse_variant_key(key)
                if not self._condition_matches(condition, props):
                    continue
                present = sum(1 for name in condition if name in props)
                candidates.append((-present, index, apply))
            if candidates:
                candidates.sort(key=lambda item: (item[0], item[1]))
                apply = candidates[0][2]
            else:
                # Unknown legacy state: use the first model as a fallback.
                apply = next(iter(variants.values()))
            if isinstance(apply, list):
                apply = apply[0] if apply else None
            if isinstance(apply, dict) and apply.get("model"):
                return [apply]
            return []
        multipart = blockstate.get("multipart")
        if isinstance(multipart, list):
            applies = []
            for part in multipart:
                if not isinstance(part, dict):
                    continue
                if not self._match_when(part.get("when"), props):
                    continue
                apply = part.get("apply")
                if isinstance(apply, list):
                    apply = apply[0] if apply else None
                if isinstance(apply, dict) and apply.get("model"):
                    applies.append(apply)
            return applies
        return []

    # ------------------------------------------------------------------
    # Texture/material helpers
    # ------------------------------------------------------------------
    @staticmethod
    def _deref_texture(raw, textures):
        seen = 0
        while isinstance(raw, str) and raw.startswith("#"):
            key = raw[1:]
            if key not in textures:
                return None
            raw = textures[key]
            seen += 1
            if seen > 16:
                return None
        if isinstance(raw, str) and raw:
            return raw
        return None

    def _fallback_rgb(self, name, normal_code):
        if self.colors is None:
            return (128, 128, 128)
        top, side = self.colors.colors(name)
        if normal_code == 2:
            return top
        return side

    def _single_face_layers(self, name, textures, face, fallback_code):
        raw = face.get("texture")
        ref = self._deref_texture(raw, textures) if raw is not None else None
        tintindex = face.get("tintindex", -1)
        if isinstance(tintindex, str):
            try:
                tintindex = int(tintindex)
            except ValueError:
                tintindex = -1
        if ref is not None:
            tex = self.textures.load(ref)
            if tex is not None:
                return [(ref, tint_for(name, tintindex))]
        # Missing texture: draw a solid fallback colour instead.  Tints are
        # already baked into BlockColors' fallback colours.
        return [(self._fallback_rgb(name, fallback_code), None)]

    def _make_material(self, layers, shade_code, name, textures):
        material_layers = []
        for raw, tintindex in layers:
            ref = self._deref_texture(raw, textures)
            if ref is None:
                continue
            if self.textures.load(ref) is not None:
                material_layers.append((ref, tint_for(name, tintindex)))
            else:
                material_layers.append((self._fallback_rgb(name, shade_code), None))
        if not material_layers:
            material_layers.append((self._fallback_rgb(name, shade_code), None))
        factor = FACE_SHADE[shade_code] if self.shade else 1.0
        return self.materials.material(material_layers, factor)

    # ------------------------------------------------------------------
    # Geometry generation
    # ------------------------------------------------------------------
    @staticmethod
    def _as_bounds(element):
        try:
            a = [float(v) for v in element.get("from", (0, 0, 0))]
            b = [float(v) for v in element.get("to", (16, 16, 16))]
            if len(a) < 3 or len(b) < 3:
                return None
            return (min(a[0], b[0]), min(a[1], b[1]), min(a[2], b[2]),
                    max(a[0], b[0]), max(a[1], b[1]), max(a[2], b[2]))
        except (TypeError, ValueError):
            return None

    @staticmethod
    def _element_rotation(element):
        rotation = element.get("rotation")
        if not isinstance(rotation, dict):
            return None
        origin = rotation.get("origin", (8, 8, 8))
        try:
            origin = tuple(float(v) for v in origin[:3])
        except (TypeError, ValueError):
            origin = (8.0, 8.0, 8.0)
        axes = []
        if "axis" in rotation and "angle" in rotation:
            axis = rotation.get("axis")
            try:
                angle = float(rotation.get("angle", 0))
            except (TypeError, ValueError):
                angle = 0.0
            if axis in ("x", "y", "z"):
                axes.append((axis, angle))
        else:
            for axis in ("x", "y", "z"):
                if axis in rotation:
                    try:
                        angle = float(rotation.get(axis, 0))
                    except (TypeError, ValueError):
                        angle = 0.0
                    if angle:
                        axes.append((axis, angle))
        rescale = bool(rotation.get("rescale")) and any(angle for _, angle in axes)
        return origin, axes, rescale

    @staticmethod
    def _apply_rotation_to_point(point, origin, axes, rescale=False):
        px = point[0] - origin[0]
        py = point[1] - origin[1]
        pz = point[2] - origin[2]
        for axis, angle in axes:
            if axis == "x":
                px, py, pz = _rot_x(px, py, pz, angle)
            elif axis == "y":
                px, py, pz = _rot_y(px, py, pz, angle)
            elif axis == "z":
                px, py, pz = _rot_z(px, py, pz, angle)
        if rescale:
            for axis, angle in axes:
                if not angle:
                    continue
                c = math.cos(math.radians(angle))
                if abs(c) < 1e-6:
                    continue
                factor = 1.0 / abs(c)
                if axis == "x":
                    py *= factor
                    pz *= factor
                elif axis == "y":
                    px *= factor
                    pz *= factor
                elif axis == "z":
                    px *= factor
                    py *= factor
        return origin[0] + px, origin[1] + py, origin[2] + pz

    def _is_full_cube_element(self, element):
        bounds = self._as_bounds(element)
        if bounds is None:
            return False
        if bounds != (0.0, 0.0, 0.0, 16.0, 16.0, 16.0):
            return False
        if element.get("rotation"):
            return False
        return True

    @staticmethod
    def _rotation_is_simple(apply):
        try:
            x = float(apply.get("x", 0)) % 360.0
            z = float(apply.get("z", 0)) % 360.0
            y = float(apply.get("y", 0)) % 360.0
        except (TypeError, ValueError):
            return False
        if abs(x) > 1e-6 or abs(z) > 1e-6:
            return False
        return abs(y - round(y / 90.0) * 90.0) < 1e-6

    def _try_full_cube(self, name, applies, models):
        if len(applies) != 1:
            return None
        apply = applies[0]
        if not self._rotation_is_simple(apply):
            return None
        model = models[0]
        elements = model.get("elements") or []
        if not elements:
            return None
        layers_by_code = {code: [] for code in range(6)}
        for element in elements:
            if not self._is_full_cube_element(element):
                return None
            faces = element.get("faces") or {}
            for face_name, face in faces.items():
                if face_name not in FACE_TO_CODE or not isinstance(face, dict):
                    return None
                code = FACE_TO_CODE[face_name]
                cullface = face.get("cullface")
                if cullface is not None and cullface != face_name:
                    return None
                raw = face.get("texture")
                if raw is None:
                    return None
                tintindex = face.get("tintindex", -1)
                if isinstance(tintindex, str):
                    try:
                        tintindex = int(tintindex)
                    except ValueError:
                        tintindex = -1
                layers_by_code[code].append((raw, tintindex))
        if any(not layers_by_code[code] for code in range(6)):
            return None

        # Blockstate rotations are restricted to Y rotations here.  Map each
        # original face material to its final world direction.
        try:
            rot_y = float(apply.get("y", 0)) % 360.0
        except (TypeError, ValueError):
            rot_y = 0.0
        textures = model.get("textures") or {}
        face_materials = [None] * 6
        for code in range(6):
            final = _rotate_vector(NORMAL_VECTORS[code], y=rot_y)
            final_code = _axis_code(final)
            if final_code is None or face_materials[final_code] is not None:
                return None
            face_materials[final_code] = self._make_material(
                layers_by_code[code], final_code, name, textures)
        if any(m is None for m in face_materials):
            return None
        opaque = all(not self.materials.is_transparent(material_id)
                     for material_id in face_materials)
        return BlockShape(True, tuple(face_materials), (), source="cube", opaque=opaque)

    def _build_fallback_cube(self, name, applies, models):
        """Use a block's particle (or name) texture as a fallback cube."""
        ref = None
        for model in models:
            textures = model.get("textures") or {}
            if "particle" in textures:
                ref = self._deref_texture("#particle", textures)
                if ref:
                    break
        if ref is None:
            candidate = "block/%s" % name
            if self.textures.load(candidate) is not None:
                ref = candidate
        if ref is not None and self.textures.load(ref) is None:
            ref = None
        tint = tint_for(name, 0)
        face_materials = []
        for code in range(6):
            if ref is not None:
                layers = [(ref, tint)]
            else:
                layers = [(self._fallback_rgb(name, code), None)]
            factor = FACE_SHADE[code] if self.shade else 1.0
            material_layers = []
            for layer_ref, layer_tint in layers:
                if isinstance(layer_ref, tuple):
                    material_layers.append((layer_ref, None))
                else:
                    material_layers.append((layer_ref, layer_tint))
            face_materials.append(self.materials.material(material_layers, factor))
        opaque = all(not self.materials.is_transparent(material_id)
                     for material_id in face_materials)
        return BlockShape(True, tuple(face_materials), (), source="fallback", opaque=opaque)

    def _emit_face(self, name, element, face_name, model, apply, out):
        if face_name not in FACE_TO_CODE:
            return
        bounds = self._as_bounds(element)
        if bounds is None:
            return
        face = (element.get("faces") or {}).get(face_name)
        if not isinstance(face, dict):
            return
        raw_corners, normal = _box_face(bounds, face_name)
        uv_rect = face.get("uv")
        if not (isinstance(uv_rect, (list, tuple)) and len(uv_rect) == 4):
            uv_rect = _auto_uv(bounds, face_name)
        try:
            u1, v1, u2, v2 = [float(v) for v in uv_rect]
        except (TypeError, ValueError):
            return
        uvs = ((u1, v1), (u2, v1), (u2, v2), (u1, v2))
        rotation = face.get("rotation", 0)
        try:
            rotation = float(rotation)
        except (TypeError, ValueError):
            rotation = 0.0
        uvs = _rotate_uvs(uvs, rotation, face_name)

        rotation_info = self._element_rotation(element)
        if rotation_info is not None:
            origin, axes, rescale = rotation_info
            corners = [self._apply_rotation_to_point(p, origin, axes, rescale)
                       for p in raw_corners]
            normal = _rotate_vector(normal, *(dict(axes).get(axis, 0.0) for axis in ("x", "y", "z")))
        else:
            corners = list(raw_corners)

        # Blockstate variant rotation (around the block centre).
        try:
            bx = float(apply.get("x", 0))
            by = float(apply.get("y", 0))
            bz = float(apply.get("z", 0))
        except (TypeError, ValueError):
            bx = by = bz = 0.0
        if bx or by or bz:
            centre = (8.0, 8.0, 8.0)
            corners = [self._apply_rotation_to_point(
                p, centre, [("x", bx), ("y", by), ("z", bz)], False) for p in corners]
            normal = _rotate_vector(normal, bx, by, bz)

        normal = _rotate_vector(normal, 0.0, 0.0, 0.0)  # normalise
        axis_code = _axis_code(normal)
        shade_code = _dominant_code(normal)
        if axis_code is not None:
            shade_code = axis_code
        render_code = axis_code if axis_code is not None else 6
        if render_code == 6:
            plane_local = 0.0
        else:
            axis = render_code // 2
            plane_local = sum(p[axis] for p in corners) / 4.0 / 16.0

        # cullface is a direction in the model's local frame.
        cull = -1
        cull_name = face.get("cullface")
        if cull_name in FACE_TO_CODE:
            cvec = NORMAL_VECTORS[FACE_TO_CODE[cull_name]]
            if rotation_info is not None:
                origin, axes, _rescale = rotation_info
                cvec = _rotate_vector(cvec, *(dict(axes).get(axis, 0.0) for axis in ("x", "y", "z")))
            if bx or by or bz:
                cvec = _rotate_vector(cvec, bx, by, bz)
            code = _axis_code(cvec)
            if code is not None:
                cull = code

        textures = model.get("textures") or {}
        layers = self._single_face_layers(name, textures, face, shade_code)
        material = self.materials.material(
            layers, FACE_SHADE[shade_code] if self.shade else 1.0)
        out.append(ModelFace(
            vertices=tuple((p[0] / 16.0, p[1] / 16.0, p[2] / 16.0) for p in corners),
            uvs=tuple((u / 16.0, v / 16.0) for u, v in uvs),
            material=material,
            normal_code=render_code,
            plane_local=plane_local,
            cull=cull,
        ))

    def _build_non_full(self, name, applies, models):
        faces = []
        for apply, model in zip(applies, models):
            for element in model.get("elements") or []:
                if not isinstance(element, dict):
                    continue
                for face_name in element.get("faces") or {}:
                    self._emit_face(name, element, face_name, model, apply, faces)
        if not faces:
            return None
        return BlockShape(False, (), tuple(faces), source="model")

    # ------------------------------------------------------------------
    # Public API
    # ------------------------------------------------------------------
    def resolve_state(self, name, props):
        key = (name, tuple(sorted((props or {}).items())))
        found = self._shapes.get(key)
        if found is not None:
            return found
        blockstate = self._blockstate_json(name)
        applies = self._select_applies(blockstate, props or {})
        models = [self._resolve_model(apply.get("model")) for apply in applies]
        shape = None
        if applies:
            shape = self._try_full_cube(name, applies, models)
            if shape is None:
                shape = self._build_non_full(name, applies, models)
        if shape is None:
            shape = self._build_fallback_cube(name, applies, models)
        self._shapes[key] = shape
        return shape
