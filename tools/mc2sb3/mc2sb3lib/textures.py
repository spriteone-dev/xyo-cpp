"""Texture normalisation and material (shaded, tinted) generation."""

from __future__ import annotations

from .colors import decode_png

TEX_SIZE = 16
ALPHA_CUTOFF = 128


def _solid(rgb):
    return [(int(rgb[0]), int(rgb[1]), int(rgb[2]), 255)] * (TEX_SIZE * TEX_SIZE)


class TextureStore:
    """Load Minecraft textures as 16x16 RGBA lists.

    Textures are kept small on purpose: the generated Scratch project samples
    them per pixel, so the output quality is intentionally pixel-art-like and
    the Scratch list sizes stay manageable.  Animated textures use their first
    frame.  RGB tuples are accepted as solid-colour textures (fallback mode).
    """

    def __init__(self, assets=None, size: int = TEX_SIZE):
        self.assets = assets
        self.size = size
        self._cache = {}

    def load(self, ref):
        if isinstance(ref, (tuple, list)):
            if len(ref) >= 3 and all(isinstance(v, (int, float)) for v in ref[:3]):
                return _solid(ref)
            return None
        if not isinstance(ref, str):
            return None
        ref = ref.strip()
        if ref.startswith("#"):
            ref = ref[1:]
        if ref.endswith(".png"):
            ref = ref[:-4]
        if ref in self._cache:
            return self._cache[ref]
        result = None
        data = self.assets.read_texture_bytes(ref) if self.assets is not None else None
        if data is not None:
            try:
                width, height, pixels = decode_png(data)
                frame_h = width if (height > width and height % width == 0) else height
                if width <= 0 or frame_h <= 0:
                    raise ValueError("empty texture")
                size = self.size
                out = []
                for ty in range(size):
                    sy = min(frame_h - 1, ty * frame_h // size)
                    row = sy * width
                    for tx in range(size):
                        sx = min(width - 1, tx * width // size)
                        r, g, b, a = pixels[row + sx]
                        out.append((r, g, b, a))
                result = out
            except Exception:
                result = None
        self._cache[ref] = result
        return result


class MaterialStore:
    """Create shaded/tinted 16x16 texture materials for faces."""

    def __init__(self, textures: TextureStore, size: int = TEX_SIZE):
        self.textures = textures
        self.size = size
        self.materials = []       # list[list[int]]; -1 = transparent pixel
        self.transparent = []     # one flag per material (any -1 pixel)
        self._index = {}

    @staticmethod
    def _tint_tuple(tint):
        if tint is None:
            return None
        return (int(tint[0]), int(tint[1]), int(tint[2]))

    def material(self, layers, shade: float = 1.0):
        """Return a material id for ``layers``.

        ``layers`` is an iterable of ``(texture_ref, tint_rgb_or_None)``.  A
        texture ref may be a resource path or an RGB tuple (solid colour).
        Layers are alpha-blended in order (base first), then shaded.
        """
        norm_layers = []
        for ref, tint in layers:
            if isinstance(ref, (tuple, list)) and len(ref) >= 3 and all(isinstance(v, (int, float)) for v in ref[:3]):
                ref = (int(ref[0]), int(ref[1]), int(ref[2]))
            norm_layers.append((ref, self._tint_tuple(tint)))
        key = (tuple(norm_layers), round(float(shade), 4))
        found = self._index.get(key)
        if found is not None:
            return found

        size = self.size
        total = size * size
        fr = [0.0] * total
        fg = [0.0] * total
        fb = [0.0] * total
        fa = [0.0] * total
        for ref, tint in norm_layers:
            tex = self.textures.load(ref)
            if tex is None:
                continue
            tr = tint[0] if tint is not None else 255
            tg = tint[1] if tint is not None else 255
            tb = tint[2] if tint is not None else 255
            for i in range(total):
                r, g, b, a = tex[i]
                if a <= 0:
                    continue
                sa = a / 255.0
                if tint is not None:
                    r = r * tr // 255
                    g = g * tg // 255
                    b = b * tb // 255
                da = fa[i]
                oa = sa + da * (1.0 - sa)
                if oa <= 0.0:
                    continue
                fr[i] = r * sa + fr[i] * da * (1.0 - sa)
                fg[i] = g * sa + fg[i] * da * (1.0 - sa)
                fb[i] = b * sa + fb[i] * da * (1.0 - sa)
                fa[i] = oa

        pixels = []
        for i in range(total):
            if fa[i] * 255.0 < ALPHA_CUTOFF:
                pixels.append(-1)
                continue
            a = fa[i] if fa[i] > 0 else 1.0
            r = max(0, min(255, int(round(fr[i] / a * shade))))
            g = max(0, min(255, int(round(fg[i] / a * shade))))
            b = max(0, min(255, int(round(fb[i] / a * shade))))
            pixels.append((r << 16) | (g << 8) | b)
        material_id = len(self.materials)
        self.materials.append(pixels)
        self.transparent.append(any(value < 0 for value in pixels))
        self._index[key] = material_id
        return material_id

    def is_transparent(self, material_id: int) -> bool:
        return bool(self.transparent[material_id])

    def flattened(self):
        out = []
        for pixels in self.materials:
            out.extend(pixels)
        return out

    def __len__(self):
        return len(self.materials)
