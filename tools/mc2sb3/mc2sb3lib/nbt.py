"""Minimal, dependency-free Minecraft NBT reader.

Only decoding is implemented.  Values are returned as plain Python objects:

* TAG_Byte, TAG_Short, TAG_Int, TAG_Long -> int (signed)
* TAG_Float, TAG_Double               -> float
* TAG_Byte_Array                      -> bytes (unsigned 0..255)
* TAG_String                          -> str
* TAG_List                            -> list
* TAG_Compound                        -> dict
* TAG_Int_Array                       -> list[int]
* TAG_Long_Array                      -> list[int] (signed 64-bit)
"""

from __future__ import annotations

import gzip
import struct
import zlib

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


class NBTError(ValueError):
    """Raised for malformed NBT data."""


class _Reader:
    __slots__ = ("data", "pos", "end")

    def __init__(self, data: bytes):
        self.data = data
        self.pos = 0
        self.end = len(data)

    def need(self, n: int) -> None:
        if self.pos + n > self.end:
            raise NBTError("unexpected end of NBT data")

    def u8(self) -> int:
        self.need(1)
        value = self.data[self.pos]
        self.pos += 1
        return value

    def i8(self) -> int:
        self.need(1)
        value = struct.unpack_from(">b", self.data, self.pos)[0]
        self.pos += 1
        return value

    def i16(self) -> int:
        self.need(2)
        value = struct.unpack_from(">h", self.data, self.pos)[0]
        self.pos += 2
        return value

    def u16(self) -> int:
        self.need(2)
        value = struct.unpack_from(">H", self.data, self.pos)[0]
        self.pos += 2
        return value

    def i32(self) -> int:
        self.need(4)
        value = struct.unpack_from(">i", self.data, self.pos)[0]
        self.pos += 4
        return value

    def i64(self) -> int:
        self.need(8)
        value = struct.unpack_from(">q", self.data, self.pos)[0]
        self.pos += 8
        return value

    def f32(self) -> float:
        self.need(4)
        value = struct.unpack_from(">f", self.data, self.pos)[0]
        self.pos += 4
        return value

    def f64(self) -> float:
        self.need(8)
        value = struct.unpack_from(">d", self.data, self.pos)[0]
        self.pos += 8
        return value

    def raw(self, n: int) -> bytes:
        self.need(n)
        value = self.data[self.pos:self.pos + n]
        self.pos += n
        return value

    def string(self) -> str:
        length = self.u16()
        return self.raw(length).decode("utf-8", "replace")

    def payload(self, tag: int):
        if tag == TAG_BYTE:
            return self.i8()
        if tag == TAG_SHORT:
            return self.i16()
        if tag == TAG_INT:
            return self.i32()
        if tag == TAG_LONG:
            return self.i64()
        if tag == TAG_FLOAT:
            return self.f32()
        if tag == TAG_DOUBLE:
            return self.f64()
        if tag == TAG_BYTE_ARRAY:
            length = self.i32()
            if length < 0:
                raise NBTError("negative byte array length")
            return self.raw(length)
        if tag == TAG_STRING:
            return self.string()
        if tag == TAG_LIST:
            element = self.u8()
            length = self.i32()
            if length < 0:
                raise NBTError("negative list length")
            if element == TAG_END and length > 0:
                raise NBTError("non-empty TAG_End list")
            return [self.payload(element) for _ in range(length)]
        if tag == TAG_COMPOUND:
            result = {}
            while True:
                child = self.u8()
                if child == TAG_END:
                    return result
                name = self.string()
                result[name] = self.payload(child)
        if tag == TAG_INT_ARRAY:
            length = self.i32()
            if length < 0:
                raise NBTError("negative int array length")
            self.need(length * 4)
            values = struct.unpack_from(">%di" % length, self.data, self.pos)
            self.pos += length * 4
            return list(values)
        if tag == TAG_LONG_ARRAY:
            length = self.i32()
            if length < 0:
                raise NBTError("negative long array length")
            self.need(length * 8)
            values = struct.unpack_from(">%dq" % length, self.data, self.pos)
            self.pos += length * 8
            return list(values)
        raise NBTError("unknown NBT tag %d" % tag)


def parse_root(data: bytes):
    """Parse uncompressed NBT and return ``(root_name, root_value)``."""
    reader = _Reader(data)
    tag = reader.u8()
    if tag != TAG_COMPOUND:
        # Some tools wrap an arbitrary root; support it anyway.
        if tag == TAG_END:
            return "", None
        name = reader.string()
        return name, reader.payload(tag)
    name = reader.string()
    value = reader.payload(TAG_COMPOUND)
    return name, value


def parse(data: bytes):
    """Parse uncompressed NBT and return the root compound value."""
    return parse_root(data)[1]


def decompress(data: bytes, compression: int) -> bytes:
    """Decompress a region payload (1=gzip, 2=zlib, 3=none)."""
    if compression == 1:
        return gzip.decompress(data)
    if compression == 2:
        return zlib.decompress(data)
    if compression == 3:
        return data
    raise NBTError("unsupported NBT compression type %d" % compression)


def parse_gzip(data: bytes):
    return parse_root(gzip.decompress(data))[1]


def parse_zlib(data: bytes):
    return parse_root(zlib.decompress(data))[1]


def parse_file_gzip(path):
    with open(path, "rb") as handle:
        return parse_root(gzip.decompress(handle.read()))[1]


__all__ = [
    "NBTError",
    "TAG_BYTE",
    "TAG_SHORT",
    "TAG_INT",
    "TAG_LONG",
    "TAG_FLOAT",
    "TAG_DOUBLE",
    "TAG_BYTE_ARRAY",
    "TAG_STRING",
    "TAG_LIST",
    "TAG_COMPOUND",
    "TAG_INT_ARRAY",
    "TAG_LONG_ARRAY",
    "parse",
    "parse_root",
    "parse_file_gzip",
    "parse_gzip",
    "parse_zlib",
    "decompress",
]
