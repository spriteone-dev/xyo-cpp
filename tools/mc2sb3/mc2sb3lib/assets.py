"""Read Minecraft assets from a client jar and/or resource pack(s)."""

from __future__ import annotations

import json
import os
import zipfile


class AssetError(Exception):
    pass


class AssetSource:
    """One zip/jar or directory that contains ``assets/...`` files."""

    def __init__(self, path: str):
        self.path = path
        self._zip = None
        self._names = None
        if os.path.isdir(path):
            self.kind = "dir"
        elif zipfile.is_zipfile(path):
            self.kind = "zip"
            self._zip = zipfile.ZipFile(path)
            self._names = set(self._zip.namelist())
        else:
            raise AssetError("アセット（クライアント JAR / リソースパック）ではありません: %s" % path)

    def close(self):
        if self._zip is not None:
            self._zip.close()
            self._zip = None

    def _safe_join(self, relative: str) -> str:
        relative = relative.replace("\\", "/").lstrip("/")
        candidate = os.path.abspath(os.path.join(self.path, relative))
        root = os.path.abspath(self.path)
        if candidate != root and not candidate.startswith(root + os.sep):
            raise AssetError("不正なアセットパス: %s" % relative)
        return candidate

    def read(self, relative: str):
        relative = relative.replace("\\", "/").lstrip("/")
        if self.kind == "zip":
            if relative not in self._names:
                return None
            try:
                return self._zip.read(relative)
            except KeyError:
                return None
        full = self._safe_join(relative)
        if not os.path.isfile(full):
            return None
        try:
            with open(full, "rb") as handle:
                return handle.read()
        except OSError:
            return None

    def has(self, relative: str) -> bool:
        relative = relative.replace("\\", "/").lstrip("/")
        if self.kind == "zip":
            return relative in self._names
        return os.path.isfile(self._safe_join(relative))


def _split_ref(ref: str, default_namespace: str = "minecraft"):
    """Split ``namespace:path`` into ``(namespace, path)``."""
    if ":" in ref:
        namespace, path = ref.split(":", 1)
    else:
        namespace, path = default_namespace, ref
    return namespace or default_namespace, path


class AssetManager:
    """Search a list of asset sources in priority order.

    We intentionally keep this independent of Minecraft's resource-pack
    overlay machinery (``overlay`` ranges); a resource pack is expected to
    provide the files it wants to override and missing files fall through to
    the client jar.
    """

    def __init__(self, sources):
        self.sources = []
        for source in sources:
            if source is None:
                continue
            if isinstance(source, AssetSource):
                self.sources.append(source)
            elif isinstance(source, str):
                self.sources.append(AssetSource(source))
        self._json_cache = {}
        self._bytes_cache = {}

    def close(self):
        for source in self.sources:
            source.close()

    def read(self, relative: str):
        if relative in self._bytes_cache:
            return self._bytes_cache[relative]
        for source in self.sources:
            data = source.read(relative)
            if data is not None:
                self._bytes_cache[relative] = data
                return data
        self._bytes_cache[relative] = None
        return None

    def read_json(self, relative: str):
        if relative in self._json_cache:
            return self._json_cache[relative]
        data = self.read(relative)
        result = None
        if data is not None:
            try:
                result = json.loads(data.decode("utf-8"))
            except (ValueError, UnicodeDecodeError):
                result = None
        self._json_cache[relative] = result
        return result

    def has(self, relative: str) -> bool:
        return any(source.has(relative) for source in self.sources)

    # ---- Minecraft asset helpers -------------------------------------
    def read_blockstate(self, block_name: str):
        namespace, path = _split_ref(block_name)
        return self.read_json("assets/%s/blockstates/%s.json" % (namespace, path))

    def model_path(self, model_ref: str):
        namespace, path = _split_ref(model_ref)
        return "assets/%s/models/%s.json" % (namespace, path)

    def read_model(self, model_ref: str):
        return self.read_json(self.model_path(model_ref))

    def texture_path(self, texture_ref: str):
        namespace, path = _split_ref(texture_ref)
        return "assets/%s/textures/%s.png" % (namespace, path)

    def read_texture_bytes(self, texture_ref: str):
        # Old resource packs used textures/blocks; vanilla has always used
        # textures/block for modern versions, but a legacy pack may only have
        # the plural directory.
        path = self.texture_path(texture_ref)
        data = self.read(path)
        if data is None:
            legacy = path.replace("/textures/block/", "/textures/blocks/")
            if legacy != path:
                data = self.read(legacy)
        return data
