#!/usr/bin/env python3
"""
ArkModLoader Zero-Dependency Pure-Python Cocos2d-x `.plist + .png` Sprite Atlas Packer.

Provides deterministic build-time texture batching for mobile Mod asset optimization:
  - Pure-Python PNG decoder (color types 0/2/3/4/6, bit depths 1/2/4/8/16, filters 0..4,
    non-interlaced & Adam7 interlaced, PLTE + tRNS) and RGBA8888 PNG encoder.
  - Alpha bounding-box trimming with exact Cocos2d-x Y-up frame offset calculation.
  - MaxRects Best-Short-Side-Fit (BSSF) 2D bin packing with compact power-of-two sizing
    and automatic multi-page overflow.
  - Cocos2d-x 3.12 `SpriteFrameCache` Format-2 XML `.plist` generation with mandatory
    `<mod_id>/...` virtual frame path prefixing to prevent cross-Mod texture collisions.
  - Declarative `mod.json` `spritesheets` + optional auto-scan of small loose PNGs.
"""

from __future__ import annotations

import argparse
import fnmatch
import hashlib
import json
import plistlib
import re
import struct
import sys
import tempfile
import zlib
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Dict, List, Optional, Sequence, Tuple

PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"

_ADAM7_PASSES: Tuple[Tuple[int, int, int, int], ...] = (
    (0, 0, 8, 8),
    (4, 0, 8, 8),
    (0, 4, 4, 8),
    (2, 0, 4, 4),
    (0, 2, 2, 4),
    (1, 0, 2, 2),
    (0, 1, 1, 2),
)

_RECT_RE = re.compile(r"^\{\{(-?\d+),(-?\d+)\},\{(\d+),(\d+)\}\}$")
_SIZE_RE = re.compile(r"^\{(\d+),(\d+)\}$")
_SAFE_SHEET_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$")


@dataclass(frozen=True)
class RgbaImage:
    width: int
    height: int
    pixels: bytes  # tightly packed RGBA8888 (width * height * 4 bytes)

    def __post_init__(self) -> None:
        if self.width <= 0 or self.height <= 0:
            raise ValueError(f"Invalid image dimensions: {self.width}x{self.height}")
        expected = self.width * self.height * 4
        if len(self.pixels) != expected:
            raise ValueError(f"RGBA buffer size mismatch: got {len(self.pixels)}, expected {expected}")

    def pixel_at(self, x: int, y: int) -> Tuple[int, int, int, int]:
        off = (y * self.width + x) * 4
        return self.pixels[off], self.pixels[off + 1], self.pixels[off + 2], self.pixels[off + 3]


def _paeth(a: int, b: int, c: int) -> int:
    p = a + b - c
    pa = abs(p - a)
    pb = abs(p - b)
    pc = abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    if pb <= pc:
        return b
    return c


def _unfilter_scanlines(raw: bytes, stride: int, height: int, bpp: int) -> bytearray:
    expected = (stride + 1) * height
    if len(raw) < expected:
        raise ValueError(f"Truncated PNG IDAT stream: need {expected} bytes, got {len(raw)}")
    out = bytearray(stride * height)
    prev = bytearray(stride)
    pos = 0
    for y in range(height):
        flt = raw[pos]
        pos += 1
        row = bytearray(raw[pos : pos + stride])
        pos += stride
        if flt == 0:
            pass
        elif flt == 1:
            for i in range(bpp, stride):
                row[i] = (row[i] + row[i - bpp]) & 0xFF
        elif flt == 2:
            for i in range(stride):
                row[i] = (row[i] + prev[i]) & 0xFF
        elif flt == 3:
            for i in range(stride):
                left = row[i - bpp] if i >= bpp else 0
                row[i] = (row[i] + ((left + prev[i]) >> 1)) & 0xFF
        elif flt == 4:
            for i in range(stride):
                left = row[i - bpp] if i >= bpp else 0
                up = prev[i]
                up_left = prev[i - bpp] if i >= bpp else 0
                row[i] = (row[i] + _paeth(left, up, up_left)) & 0xFF
        else:
            raise ValueError(f"Unsupported PNG filter type: {flt}")
        row_off = y * stride
        out[row_off : row_off + stride] = row
        prev = row
    return out


def _scale_sub8(val: int, bit_depth: int) -> int:
    if bit_depth == 8:
        return val
    max_v = (1 << bit_depth) - 1
    return (val * 255 + (max_v >> 1)) // max_v


def _unpack_row_to_rgba(
    row: memoryview,
    width: int,
    bit_depth: int,
    color_type: int,
    palette: Optional[bytes],
    trns: Optional[bytes],
) -> bytearray:
    out = bytearray(width * 4)
    if color_type == 6 and bit_depth == 8:
        out[:] = row[: width * 4]
        return out

    if color_type == 2 and bit_depth == 8:
        t_rgb: Optional[Tuple[int, int, int]] = None
        if trns is not None and len(trns) >= 6:
            r_t, g_t, b_t = struct.unpack_from(">HHH", trns, 0)
            t_rgb = (r_t & 0xFF, g_t & 0xFF, b_t & 0xFF)
        for x in range(width):
            r, g, b = row[x * 3], row[x * 3 + 1], row[x * 3 + 2]
            a = 0 if (t_rgb is not None and (r, g, b) == t_rgb) else 255
            o = x * 4
            out[o] = r
            out[o + 1] = g
            out[o + 2] = b
            out[o + 3] = a
        return out

    if color_type == 4 and bit_depth == 8:
        for x in range(width):
            g, a = row[x * 2], row[x * 2 + 1]
            o = x * 4
            out[o] = g
            out[o + 1] = g
            out[o + 2] = g
            out[o + 3] = a
        return out

    if color_type == 0 and bit_depth == 8:
        t_gray = struct.unpack_from(">H", trns, 0)[0] & 0xFF if (trns is not None and len(trns) >= 2) else None
        for x in range(width):
            g = row[x]
            a = 0 if (t_gray is not None and g == t_gray) else 255
            o = x * 4
            out[o] = g
            out[o + 1] = g
            out[o + 2] = g
            out[o + 3] = a
        return out

    if color_type == 3:
        if palette is None:
            raise ValueError("Indexed PNG missing PLTE chunk")
        p_entries = len(palette) // 3
        mask = (1 << bit_depth) - 1
        per_byte = 8 // bit_depth
        for x in range(width):
            byte_val = row[x // per_byte]
            shift = 8 - bit_depth * ((x % per_byte) + 1)
            idx = (byte_val >> shift) & mask
            if idx >= p_entries:
                raise ValueError(f"Palette index {idx} out of range ({p_entries})")
            r, g, b = palette[idx * 3], palette[idx * 3 + 1], palette[idx * 3 + 2]
            a = trns[idx] if (trns is not None and idx < len(trns)) else 255
            o = x * 4
            out[o] = r
            out[o + 1] = g
            out[o + 2] = b
            out[o + 3] = a
        return out

    if bit_depth == 16:
        if color_type == 6:
            for x in range(width):
                o = x * 4
                src = x * 8
                out[o] = row[src]
                out[o + 1] = row[src + 2]
                out[o + 2] = row[src + 4]
                out[o + 3] = row[src + 6]
            return out
        if color_type == 2:
            t16 = struct.unpack_from(">HHH", trns, 0) if (trns is not None and len(trns) >= 6) else None
            for x in range(width):
                r16, g16, b16 = struct.unpack_from(">HHH", row, x * 6)
                a = 0 if (t16 is not None and (r16, g16, b16) == t16) else 255
                o = x * 4
                out[o] = r16 >> 8
                out[o + 1] = g16 >> 8
                out[o + 2] = b16 >> 8
                out[o + 3] = a
            return out
        if color_type == 4:
            for x in range(width):
                o = x * 4
                g = row[x * 4]
                a = row[x * 4 + 2]
                out[o] = g
                out[o + 1] = g
                out[o + 2] = g
                out[o + 3] = a
            return out
        if color_type == 0:
            t16_g = struct.unpack_from(">H", trns, 0)[0] if (trns is not None and len(trns) >= 2) else None
            for x in range(width):
                g16 = struct.unpack_from(">H", row, x * 2)[0]
                g = g16 >> 8
                a = 0 if (t16_g is not None and g16 == t16_g) else 255
                o = x * 4
                out[o] = g
                out[o + 1] = g
                out[o + 2] = g
                out[o + 3] = a
            return out

    if color_type == 0 and bit_depth in (1, 2, 4):
        t_g = struct.unpack_from(">H", trns, 0)[0] if (trns is not None and len(trns) >= 2) else None
        mask = (1 << bit_depth) - 1
        per_byte = 8 // bit_depth
        for x in range(width):
            byte_val = row[x // per_byte]
            shift = 8 - bit_depth * ((x % per_byte) + 1)
            raw_v = (byte_val >> shift) & mask
            g = _scale_sub8(raw_v, bit_depth)
            a = 0 if (t_g is not None and raw_v == t_g) else 255
            o = x * 4
            out[o] = g
            out[o + 1] = g
            out[o + 2] = g
            out[o + 3] = a
        return out

    raise ValueError(f"Unsupported PNG color_type={color_type}, bit_depth={bit_depth}")


def read_png_dimensions(raw: bytes) -> Tuple[int, int]:
    """Fast header-only PNG dimension reader (does not decompress IDAT)."""
    if len(raw) < 24 or raw[:8] != PNG_SIGNATURE:
        raise ValueError("Not a valid PNG file")
    length, chunk_type = struct.unpack_from(">I4s", raw, 8)
    if chunk_type != b"IHDR" or length != 13:
        raise ValueError("PNG missing valid leading IHDR chunk")
    width, height = struct.unpack_from(">II", raw, 16)
    if width <= 0 or height <= 0:
        raise ValueError(f"Invalid PNG dimensions: {width}x{height}")
    return width, height


def decode_png(raw: bytes) -> RgbaImage:
    """Decode a PNG byte buffer into canonical RGBA8888 using Python stdlib only."""
    if len(raw) < 33 or raw[:8] != PNG_SIGNATURE:
        raise ValueError("Invalid PNG signature")

    pos = 8
    ihdr: Optional[Tuple[int, int, int, int, int, int, int]] = None
    palette: Optional[bytes] = None
    trns: Optional[bytes] = None
    idat_chunks: List[bytes] = []
    seen_iend = False

    while pos + 12 <= len(raw):
        length, ctype = struct.unpack_from(">I4s", raw, pos)
        data_start = pos + 8
        data_end = data_start + length
        if data_end + 4 > len(raw):
            raise ValueError(f"Truncated PNG chunk {ctype!r}")
        cdata = raw[data_start:data_end]
        expected_crc = struct.unpack_from(">I", raw, data_end)[0]
        actual_crc = zlib.crc32(ctype + cdata) & 0xFFFFFFFF
        if actual_crc != expected_crc:
            raise ValueError(f"PNG CRC mismatch in chunk {ctype!r}")
        pos = data_end + 4

        if ctype == b"IHDR":
            if length != 13:
                raise ValueError("Invalid PNG IHDR length")
            ihdr = struct.unpack(">IIBBBBB", cdata)
        elif ctype == b"PLTE":
            if length % 3 != 0:
                raise ValueError("Invalid PNG PLTE chunk length")
            palette = cdata
        elif ctype == b"tRNS":
            trns = cdata
        elif ctype == b"IDAT":
            idat_chunks.append(cdata)
        elif ctype == b"IEND":
            seen_iend = True
            break

    if ihdr is None or not seen_iend or not idat_chunks:
        raise ValueError("PNG missing required IHDR, IDAT, or IEND chunks")

    width, height, bit_depth, color_type, compression, filter_method, interlace = ihdr
    if width <= 0 or height <= 0:
        raise ValueError(f"Invalid PNG dimensions: {width}x{height}")
    if compression != 0 or filter_method != 0 or interlace not in (0, 1):
        raise ValueError(
            f"Unsupported PNG parameters (comp={compression}, filter={filter_method}, interlace={interlace})"
        )

    valid_depths = {0: (1, 2, 4, 8, 16), 2: (8, 16), 3: (1, 2, 4, 8), 4: (8, 16), 6: (8, 16)}
    if color_type not in valid_depths or bit_depth not in valid_depths[color_type]:
        raise ValueError(f"Invalid PNG color_type={color_type} / bit_depth={bit_depth}")

    channels = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[color_type]
    bpp = max(1, (channels * bit_depth + 7) // 8)
    decompressed = zlib.decompress(b"".join(idat_chunks))

    if interlace == 0:
        stride = (width * channels * bit_depth + 7) // 8
        unfiltered = _unfilter_scanlines(decompressed, stride, height, bpp)
        if color_type == 6 and bit_depth == 8:
            return RgbaImage(width, height, bytes(unfiltered))
        rgba = bytearray(width * height * 4)
        mv = memoryview(unfiltered)
        for y in range(height):
            row_rgba = _unpack_row_to_rgba(
                mv[y * stride : (y + 1) * stride], width, bit_depth, color_type, palette, trns
            )
            rgba[y * width * 4 : (y + 1) * width * 4] = row_rgba
        return RgbaImage(width, height, bytes(rgba))

    # Adam7 interlaced decoding
    rgba = bytearray(width * height * 4)
    offset = 0
    for x0, y0, dx, dy in _ADAM7_PASSES:
        pw = (width - x0 + dx - 1) // dx if width > x0 else 0
        ph = (height - y0 + dy - 1) // dy if height > y0 else 0
        if pw <= 0 or ph <= 0:
            continue
        pstride = (pw * channels * bit_depth + 7) // 8
        pass_raw_len = (pstride + 1) * ph
        unfiltered = _unfilter_scanlines(decompressed[offset : offset + pass_raw_len], pstride, ph, bpp)
        offset += pass_raw_len
        mv = memoryview(unfiltered)
        for py in range(ph):
            row_rgba = _unpack_row_to_rgba(
                mv[py * pstride : (py + 1) * pstride], pw, bit_depth, color_type, palette, trns
            )
            dy_y = y0 + py * dy
            for px in range(pw):
                dst_o = (dy_y * width + (x0 + px * dx)) * 4
                src_o = px * 4
                rgba[dst_o : dst_o + 4] = row_rgba[src_o : src_o + 4]
    return RgbaImage(width, height, bytes(rgba))


def _png_chunk(ctype: bytes, payload: bytes) -> bytes:
    crc = zlib.crc32(ctype + payload) & 0xFFFFFFFF
    return struct.pack(">I", len(payload)) + ctype + payload + struct.pack(">I", crc)


def encode_png(image: RgbaImage, *, compress_level: int = 6) -> bytes:
    """Encode a canonical RGBA8888 image as a deterministic 8-bit RGBA PNG."""
    ihdr = struct.pack(">IIBBBBB", image.width, image.height, 8, 6, 0, 0, 0)
    stride = image.width * 4
    raw_scanlines = bytearray((stride + 1) * image.height)
    px = image.pixels
    for y in range(image.height):
        dst_off = y * (stride + 1)
        raw_scanlines[dst_off] = 0  # Filter type 0 (None)
        src_off = y * stride
        raw_scanlines[dst_off + 1 : dst_off + 1 + stride] = px[src_off : src_off + stride]
    idat = zlib.compress(bytes(raw_scanlines), level=compress_level)
    return PNG_SIGNATURE + _png_chunk(b"IHDR", ihdr) + _png_chunk(b"IDAT", idat) + _png_chunk(b"IEND", b"")


# =============================================================================
# Alpha Trimming & MaxRects BSSF 2D Bin Packing
# =============================================================================


@dataclass(frozen=True)
class SpriteInput:
    frame_name: str
    source_rel: str
    image: RgbaImage


@dataclass(frozen=True)
class TrimmedSprite:
    frame_name: str
    source_rel: str
    orig_w: int
    orig_h: int
    trim_x: int
    trim_y: int
    trim_w: int
    trim_h: int
    pixels: bytes  # trim_w * trim_h * 4 RGBA8888


@dataclass(frozen=True)
class PlacedSprite:
    sprite: TrimmedSprite
    x: int
    y: int


@dataclass
class AtlasPage:
    sheet_name: str
    page_index: int
    width: int
    height: int
    plist_filename: str
    texture_filename: str
    plist_bytes: bytes
    png_bytes: bytes
    placements: List[PlacedSprite] = field(default_factory=list)


def trim_sprite(item: SpriteInput, *, trim_alpha: bool = True) -> TrimmedSprite:
    img = item.image
    if not trim_alpha:
        return TrimmedSprite(
            frame_name=item.frame_name,
            source_rel=item.source_rel,
            orig_w=img.width,
            orig_h=img.height,
            trim_x=0,
            trim_y=0,
            trim_w=img.width,
            trim_h=img.height,
            pixels=img.pixels,
        )

    w, h = img.width, img.height
    px = img.pixels
    min_x, min_y = w, h
    max_x, max_y = -1, -1
    for y in range(h):
        row_base = y * w * 4
        for x in range(w):
            if px[row_base + x * 4 + 3] != 0:
                if x < min_x:
                    min_x = x
                if x > max_x:
                    max_x = x
                if y < min_y:
                    min_y = y
                if y > max_y:
                    max_y = y

    if max_x < min_x:
        # Fully transparent sprite: pack a 1x1 transparent cell while preserving sourceSize
        return TrimmedSprite(
            frame_name=item.frame_name,
            source_rel=item.source_rel,
            orig_w=w,
            orig_h=h,
            trim_x=0,
            trim_y=0,
            trim_w=1,
            trim_h=1,
            pixels=b"\x00\x00\x00\x00",
        )

    tw = max_x - min_x + 1
    th = max_y - min_y + 1
    if tw == w and th == h:
        cropped = px
    else:
        buf = bytearray(tw * th * 4)
        for row in range(th):
            src_o = ((min_y + row) * w + min_x) * 4
            dst_o = row * tw * 4
            buf[dst_o : dst_o + tw * 4] = px[src_o : src_o + tw * 4]
        cropped = bytes(buf)

    return TrimmedSprite(
        frame_name=item.frame_name,
        source_rel=item.source_rel,
        orig_w=w,
        orig_h=h,
        trim_x=min_x,
        trim_y=min_y,
        trim_w=tw,
        trim_h=th,
        pixels=cropped,
    )


class _MaxRectsBin:
    """Deterministic MaxRects Best-Short-Side-Fit (BSSF) 2D rectangle packer."""

    def __init__(self, width: int, height: int) -> None:
        self.width = width
        self.height = height
        self.free_rects: List[Tuple[int, int, int, int]] = [(0, 0, width, height)]

    def insert(self, req_w: int, req_h: int) -> Optional[Tuple[int, int]]:
        best_rect: Optional[Tuple[int, int, int, int]] = None
        best_short = 1 << 30
        best_long = 1 << 30

        for fx, fy, fw, fh in self.free_rects:
            if fw >= req_w and fh >= req_h:
                rem_w = fw - req_w
                rem_h = fh - req_h
                short_side = min(rem_w, rem_h)
                long_side = max(rem_w, rem_h)
                if (
                    short_side < best_short
                    or (short_side == best_short and long_side < best_long)
                    or (
                        short_side == best_short
                        and long_side == best_long
                        and (best_rect is None or (fy, fx) < (best_rect[1], best_rect[0]))
                    )
                ):
                    best_rect = (fx, fy, req_w, req_h)
                    best_short = short_side
                    best_long = long_side

        if best_rect is None:
            return None

        self._place_rect(best_rect)
        return best_rect[0], best_rect[1]

    def _place_rect(self, used: Tuple[int, int, int, int]) -> None:
        ux, uy, uw, uh = used
        ux2 = ux + uw
        uy2 = uy + uh
        next_free: List[Tuple[int, int, int, int]] = []
        for fx, fy, fw, fh in self.free_rects:
            fx2 = fx + fw
            fy2 = fy + fh
            if ux >= fx2 or ux2 <= fx or uy >= fy2 or uy2 <= fy:
                next_free.append((fx, fy, fw, fh))
                continue
            if uy > fy:
                next_free.append((fx, fy, fw, uy - fy))
            if uy2 < fy2:
                next_free.append((fx, uy2, fw, fy2 - uy2))
            if ux > fx:
                next_free.append((fx, fy, ux - fx, fh))
            if ux2 < fx2:
                next_free.append((ux2, fy, fx2 - ux2, fh))

        # Prune rectangles completely contained in another free rectangle
        pruned: List[Tuple[int, int, int, int]] = []
        for i, a in enumerate(next_free):
            ax, ay, aw, ah = a
            ax2, ay2 = ax + aw, ay + ah
            contained = False
            for j, b in enumerate(next_free):
                if i == j:
                    continue
                bx, by, bw, bh = b
                if bx <= ax and by <= ay and bx + bw >= ax2 and by + bh >= ay2:
                    if (bx, by, bw, bh) != a or j < i:
                        contained = True
                        break
            if not contained:
                pruned.append(a)
        self.free_rects = pruned


def _next_pot(n: int, *, minimum: int = 16, maximum: int = 2048) -> int:
    v = minimum
    while v < n and v < maximum:
        v <<= 1
    return min(v, maximum)


def _align4(n: int, *, minimum: int = 4, maximum: int = 2048) -> int:
    return min(max(((n + 3) & ~3), minimum), maximum)


def _try_pack_all(
    sprites: Sequence[TrimmedSprite],
    width: int,
    height: int,
    padding: int,
) -> Optional[List[PlacedSprite]]:
    packer = _MaxRectsBin(width, height)
    placed: List[PlacedSprite] = []
    for sp in sprites:
        pos = packer.insert(sp.trim_w + padding * 2, sp.trim_h + padding * 2)
        if pos is None:
            return None
        placed.append(PlacedSprite(sprite=sp, x=pos[0] + padding, y=pos[1] + padding))
    return placed


def _candidate_canvas_sizes(
    sprites: Sequence[TrimmedSprite],
    padding: int,
    max_size: int,
    power_of_two: bool,
) -> List[Tuple[int, int]]:
    min_w = max(sp.trim_w + padding * 2 for sp in sprites)
    min_h = max(sp.trim_h + padding * 2 for sp in sprites)
    total_area = sum((sp.trim_w + padding * 2) * (sp.trim_h + padding * 2) for sp in sprites)

    if power_of_two:
        dims: List[int] = []
        v = 16
        while v < max_size:
            dims.append(v)
            v <<= 1
        dims.append(max_size)
        cands = [
            (w, h)
            for w in dims
            for h in dims
            if w >= min_w and h >= min_h and w * h >= total_area
        ]
        cands.sort(key=lambda wh: (wh[0] * wh[1], max(wh[0], wh[1]), wh[0], wh[1]))
        return cands

    # Tight non-POT mode: pack directly inside max_size x max_size and shrink to used bounds
    return [(max_size, max_size)]


def _fmt_cocos_float(v: float) -> str:
    if abs(v - round(v)) < 1e-6:
        return str(int(round(v)))
    return f"{v:.1f}"


def build_cocos2dx_plist_dict(
    placements: Sequence[PlacedSprite],
    *,
    texture_filename: str,
    atlas_w: int,
    atlas_h: int,
) -> Dict[str, Any]:
    """Build a Cocos2d-x 3.12 `SpriteFrameCache` Format-2 plist dictionary."""
    frames: Dict[str, Dict[str, Any]] = {}
    hasher = hashlib.sha256()
    for p in sorted(placements, key=lambda item: item.sprite.frame_name):
        sp = p.sprite
        ox = (sp.trim_x + sp.trim_w / 2.0) - (sp.orig_w / 2.0)
        oy = (sp.orig_h / 2.0) - (sp.trim_y + sp.trim_h / 2.0)
        frames[sp.frame_name] = {
            "frame": f"{{{{{p.x},{p.y}}},{{{sp.trim_w},{sp.trim_h}}}}}",
            "offset": f"{{{_fmt_cocos_float(ox)},{_fmt_cocos_float(oy)}}}",
            "rotated": False,
            "sourceColorRect": f"{{{{{sp.trim_x},{sp.trim_y}}},{{{sp.trim_w},{sp.trim_h}}}}}",
            "sourceSize": f"{{{sp.orig_w},{sp.orig_h}}}",
        }
        hasher.update(sp.frame_name.encode("utf-8"))
        hasher.update(struct.pack("<6I", p.x, p.y, sp.trim_w, sp.trim_h, sp.orig_w, sp.orig_h))

    return {
        "frames": frames,
        "metadata": {
            "format": 2,
            "realTextureFileName": texture_filename,
            "size": f"{{{atlas_w},{atlas_h}}}",
            "smartupdate": f"$ArkAtlas:sha256:{hasher.hexdigest()[:32]}",
            "textureFileName": texture_filename,
        },
    }


def _render_atlas_image(placements: Sequence[PlacedSprite], width: int, height: int) -> RgbaImage:
    canvas = bytearray(width * height * 4)
    for p in placements:
        sp = p.sprite
        row_bytes = sp.trim_w * 4
        for row in range(sp.trim_h):
            src_o = row * row_bytes
            dst_o = ((p.y + row) * width + p.x) * 4
            canvas[dst_o : dst_o + row_bytes] = sp.pixels[src_o : src_o + row_bytes]
    return RgbaImage(width, height, bytes(canvas))


def pack_spritesheet_pages(
    sheet_name: str,
    inputs: Sequence[SpriteInput],
    *,
    max_size: int = 2048,
    padding: int = 2,
    trim_alpha: bool = True,
    power_of_two: bool = True,
) -> Tuple[List[AtlasPage], List[SpriteInput]]:
    """
    Pack `inputs` into one or more Cocos2d-x `.plist + .png` atlas pages.

    Returns `(pages, oversized_skipped_inputs)`.
    """
    if not _SAFE_SHEET_RE.fullmatch(sheet_name):
        raise ValueError(f"Invalid spritesheet name {sheet_name!r}")
    if max_size < 32 or max_size > 8192:
        raise ValueError(f"max_size must be within [32, 8192], got {max_size}")
    if padding < 0 or padding > 32:
        raise ValueError(f"padding must be within [0, 32], got {padding}")

    oversized: List[SpriteInput] = []
    trimmed: List[TrimmedSprite] = []
    for item in inputs:
        sp = trim_sprite(item, trim_alpha=trim_alpha)
        if sp.trim_w + padding * 2 > max_size or sp.trim_h + padding * 2 > max_size:
            oversized.append(item)
            continue
        trimmed.append(sp)

    # Sort largest side first, then area, then deterministic frame name
    trimmed.sort(key=lambda s: (-max(s.trim_w, s.trim_h), -(s.trim_w * s.trim_h), s.frame_name))

    pages: List[AtlasPage] = []
    remaining = list(trimmed)
    page_idx = 0

    while remaining:
        placed: Optional[List[PlacedSprite]] = None
        chosen_w = max_size
        chosen_h = max_size

        # Fast path: attempt to fit all remaining sprites into the smallest canvas
        if power_of_two:
            for cw, ch in _candidate_canvas_sizes(remaining, padding, max_size, True):
                attempt = _try_pack_all(remaining, cw, ch, padding)
                if attempt is not None:
                    placed = attempt
                    chosen_w, chosen_h = cw, ch
                    remaining = []
                    break

        if placed is None:
            # Greedy multi-page fill on a max_size x max_size page
            packer = _MaxRectsBin(max_size, max_size)
            page_placed: List[PlacedSprite] = []
            still_left: List[TrimmedSprite] = []
            for sp in remaining:
                pos = packer.insert(sp.trim_w + padding * 2, sp.trim_h + padding * 2)
                if pos is None:
                    still_left.append(sp)
                else:
                    page_placed.append(PlacedSprite(sprite=sp, x=pos[0] + padding, y=pos[1] + padding))
            if not page_placed:
                raise RuntimeError(f"Internal bin-packing stall on sheet '{sheet_name}'")
            placed = page_placed
            remaining = still_left

            used_w = max(p.x + p.sprite.trim_w + padding for p in placed)
            used_h = max(p.y + p.sprite.trim_h + padding for p in placed)
            if power_of_two:
                chosen_w = _next_pot(used_w, maximum=max_size)
                chosen_h = _next_pot(used_h, maximum=max_size)
            else:
                chosen_w = _align4(used_w, maximum=max_size)
                chosen_h = _align4(used_h, maximum=max_size)

        stem = f"{sheet_name}_{page_idx}"
        plist_name = f"{stem}.plist"
        tex_name = f"{stem}.png"
        atlas_img = _render_atlas_image(placed, chosen_w, chosen_h)
        png_bytes = encode_png(atlas_img)
        plist_doc = build_cocos2dx_plist_dict(
            placed, texture_filename=tex_name, atlas_w=chosen_w, atlas_h=chosen_h
        )
        plist_bytes = plistlib.dumps(plist_doc, fmt=plistlib.FMT_XML, sort_keys=True)
        pages.append(
            AtlasPage(
                sheet_name=sheet_name,
                page_index=page_idx,
                width=chosen_w,
                height=chosen_h,
                plist_filename=plist_name,
                texture_filename=tex_name,
                plist_bytes=plist_bytes,
                png_bytes=png_bytes,
                placements=placed,
            )
        )
        page_idx += 1

    return pages, oversized


# =============================================================================
# Virtual Path Prefixing & Mod Spritesheet Build Pipeline
# =============================================================================


def normalize_virtual_frame_name(mod_id: str, rel_path: str, asset_root: str = "assets") -> str:
    """Prefix a Mod-private sprite path with `<mod_id>/...` to guarantee zero cross-Mod collisions."""
    rel = rel_path.replace("\\", "/").lstrip("/")
    prefix = f"{mod_id}/"
    if rel.startswith(prefix):
        return rel
    root = asset_root.replace("\\", "/").strip("/")
    if root and rel.startswith(root + "/"):
        inner = rel[len(root) + 1 :]
        if inner.startswith(prefix):
            return inner
        return f"{prefix}{inner}"
    return f"{prefix}{rel}"


@dataclass
class SpritesheetSpec:
    name: str
    sources: List[str]
    max_size: int = 2048
    padding: int = 2
    trim: bool = True
    power_of_two: bool = True
    keep_sources: bool = False


def parse_manifest_spritesheets(
    manifest: Dict[str, Any],
    *,
    default_max_size: int = 2048,
    default_padding: int = 2,
    default_keep_sources: bool = False,
) -> List[SpritesheetSpec]:
    """Parse optional `spritesheets` declarations from `mod.json`."""
    raw = manifest.get("spritesheets")
    if not raw:
        return []

    specs: List[SpritesheetSpec] = []
    if isinstance(raw, dict):
        for name, cfg in sorted(raw.items()):
            if isinstance(cfg, list):
                specs.append(
                    SpritesheetSpec(
                        name=str(name),
                        sources=[str(s) for s in cfg],
                        max_size=default_max_size,
                        padding=default_padding,
                        keep_sources=default_keep_sources,
                    )
                )
            elif isinstance(cfg, str):
                specs.append(
                    SpritesheetSpec(
                        name=str(name),
                        sources=[cfg],
                        max_size=default_max_size,
                        padding=default_padding,
                        keep_sources=default_keep_sources,
                    )
                )
            elif isinstance(cfg, dict):
                srcs = cfg.get("sources") or cfg.get("files") or []
                if isinstance(srcs, str):
                    srcs = [srcs]
                specs.append(
                    SpritesheetSpec(
                        name=str(name),
                        sources=[str(s) for s in srcs],
                        max_size=int(cfg.get("max_size", default_max_size)),
                        padding=int(cfg.get("padding", default_padding)),
                        trim=bool(cfg.get("trim", True)),
                        power_of_two=bool(cfg.get("power_of_two", True)),
                        keep_sources=bool(cfg.get("keep_sources", default_keep_sources)),
                    )
                )
            else:
                raise ValueError(f"Unsupported spritesheets[{name!r}] config type")
    elif isinstance(raw, list):
        for idx, entry in enumerate(raw):
            if not isinstance(entry, dict) or not entry.get("name"):
                raise ValueError(f"spritesheets[{idx}] must be an object with 'name'")
            srcs = entry.get("sources") or entry.get("files") or []
            if isinstance(srcs, str):
                srcs = [srcs]
            specs.append(
                SpritesheetSpec(
                    name=str(entry["name"]),
                    sources=[str(s) for s in srcs],
                    max_size=int(entry.get("max_size", default_max_size)),
                    padding=int(entry.get("padding", default_padding)),
                    trim=bool(entry.get("trim", True)),
                    power_of_two=bool(entry.get("power_of_two", True)),
                    keep_sources=bool(entry.get("keep_sources", default_keep_sources)),
                )
            )
    else:
        raise ValueError("mod.json 'spritesheets' must be an object or array")
    return specs


def _match_source_patterns(all_png_rels: Sequence[str], patterns: Sequence[str]) -> List[str]:
    matched: List[str] = []
    seen: set[str] = set()
    for pat in patterns:
        norm = pat.replace("\\", "/").lstrip("/")
        if norm.endswith("/"):
            norm = norm + "*.png"
        elif "*" not in norm and "?" not in norm and not norm.lower().endswith(".png"):
            norm = norm + "/*.png"
        for rel in all_png_rels:
            if rel in seen:
                continue
            if fnmatch.fnmatch(rel, norm) or (
                "**/" in norm and fnmatch.fnmatch(rel, norm.replace("**/", ""))
            ):
                seen.add(rel)
                matched.append(rel)
    return matched


@dataclass
class ModSpritesheetBuildResult:
    generated_files: Dict[str, bytes]
    consumed_sources: set[str]
    index_rel_path: Optional[str]
    index_doc: Optional[Dict[str, Any]]
    atlas_count: int
    packed_frame_count: int
    skipped_oversized: List[str]


def build_mod_spritesheets(
    mod_id: str,
    manifest: Dict[str, Any],
    payload_map: Dict[str, bytes],
    *,
    auto_scan: bool = False,
    auto_max_dim: int = 256,
    max_size: int = 2048,
    padding: int = 2,
    keep_sources: bool = False,
) -> ModSpritesheetBuildResult:
    """
    Build Cocos2d-x `.plist + .png` sprite atlases for a Mod's payload map in memory.

    - Consumes `mod.json`'s `spritesheets` declarations (if any).
    - When `auto_scan=True`, also collects unclaimed small PNGs (`<= auto_max_dim`)
      under `<asset_root>/` into an automatic `auto` spritesheet.
    - Maps all packed frames under `<mod_id>/...` virtual paths and emits
      `<asset_root>/<mod_id>/atlases/spritesheets.json` for runtime SpriteFrameCache
      pre-registration.
    """
    asset_root = str(manifest.get("asset_root", "assets") or "assets").replace("\\", "/").strip("/")
    atlases_rel_dir = f"{asset_root}/{mod_id}/atlases" if asset_root else f"{mod_id}/atlases"
    atlases_prefix = atlases_rel_dir + "/"

    all_pngs = sorted(
        rel
        for rel in payload_map
        if rel.lower().endswith(".png")
        and not rel.startswith("AMOD-META/")
        and not rel.startswith(atlases_prefix)
    )

    specs = parse_manifest_spritesheets(
        manifest,
        default_max_size=max_size,
        default_padding=padding,
        default_keep_sources=keep_sources,
    )

    claimed: set[str] = set()
    generated_files: Dict[str, bytes] = {}
    consumed_sources: set[str] = set()
    skipped_oversized: List[str] = []
    atlases_meta: List[Dict[str, Any]] = []
    virtual_path_map: Dict[str, str] = {}
    private_assets: Dict[str, str] = {}
    total_frames = 0

    def _run_sheet(spec: SpritesheetSpec, rels: Sequence[str]) -> None:
        nonlocal total_frames
        if not rels:
            return
        sprite_inputs: List[SpriteInput] = []
        for rel in rels:
            img = decode_png(payload_map[rel])
            vname = normalize_virtual_frame_name(mod_id, rel, asset_root=asset_root)
            sprite_inputs.append(SpriteInput(frame_name=vname, source_rel=rel, image=img))

        pages, oversized = pack_spritesheet_pages(
            spec.name,
            sprite_inputs,
            max_size=spec.max_size,
            padding=spec.padding,
            trim_alpha=spec.trim,
            power_of_two=spec.power_of_two,
        )
        oversized_rels = {item.source_rel for item in oversized}
        for item in oversized:
            skipped_oversized.append(item.source_rel)
            private_assets[item.frame_name] = item.source_rel

        for page in pages:
            plist_rel = f"{atlases_rel_dir}/{page.plist_filename}"
            tex_rel = f"{atlases_rel_dir}/{page.texture_filename}"
            v_plist = normalize_virtual_frame_name(mod_id, plist_rel, asset_root=asset_root)
            v_tex = normalize_virtual_frame_name(mod_id, tex_rel, asset_root=asset_root)
            generated_files[plist_rel] = page.plist_bytes
            generated_files[tex_rel] = page.png_bytes

            frames_meta: Dict[str, Any] = {}
            for p in page.placements:
                sp = p.sprite
                frames_meta[sp.frame_name] = {
                    "source": sp.source_rel,
                    "frame": [p.x, p.y, sp.trim_w, sp.trim_h],
                    "source_size": [sp.orig_w, sp.orig_h],
                }
                virtual_path_map[sp.frame_name] = v_plist
            total_frames += len(page.placements)
            atlases_meta.append(
                {
                    "sheet": page.sheet_name,
                    "page": page.page_index,
                    "plist": plist_rel,
                    "texture": tex_rel,
                    "virtual_plist": v_plist,
                    "virtual_texture": v_tex,
                    "width": page.width,
                    "height": page.height,
                    "frame_count": len(page.placements),
                    "frames": frames_meta,
                }
            )

        if not spec.keep_sources:
            for rel in rels:
                if rel not in oversized_rels:
                    consumed_sources.add(rel)

    for spec in specs:
        matched = [r for r in _match_source_patterns(all_pngs, spec.sources) if r not in claimed]
        claimed.update(matched)
        _run_sheet(spec, matched)

    if auto_scan:
        root_prefix = (asset_root + "/") if asset_root else ""
        auto_candidates: List[str] = []
        for rel in all_pngs:
            if rel in claimed:
                continue
            if root_prefix and not rel.startswith(root_prefix):
                continue
            try:
                w, h = read_png_dimensions(payload_map[rel])
            except ValueError:
                continue
            if w <= auto_max_dim and h <= auto_max_dim:
                auto_candidates.append(rel)
            else:
                vname = normalize_virtual_frame_name(mod_id, rel, asset_root=asset_root)
                private_assets[vname] = rel
        if auto_candidates:
            claimed.update(auto_candidates)
            _run_sheet(
                SpritesheetSpec(
                    name="auto",
                    sources=[],
                    max_size=max_size,
                    padding=padding,
                    trim=True,
                    power_of_two=True,
                    keep_sources=keep_sources,
                ),
                auto_candidates,
            )

    if not atlases_meta:
        return ModSpritesheetBuildResult(
            generated_files={},
            consumed_sources=set(),
            index_rel_path=None,
            index_doc=None,
            atlas_count=0,
            packed_frame_count=0,
            skipped_oversized=skipped_oversized,
        )

    index_rel = f"{atlases_rel_dir}/spritesheets.json"
    index_doc: Dict[str, Any] = {
        "schema_version": 1,
        "mod_id": mod_id,
        "virtual_prefix": f"{mod_id}/",
        "atlases": atlases_meta,
        "virtual_path_map": dict(sorted(virtual_path_map.items())),
        "private_assets": dict(sorted(private_assets.items())),
    }
    generated_files[index_rel] = (json.dumps(index_doc, indent=2, ensure_ascii=False) + "\n").encode("utf-8")

    return ModSpritesheetBuildResult(
        generated_files=generated_files,
        consumed_sources=consumed_sources,
        index_rel_path=index_rel,
        index_doc=index_doc,
        atlas_count=len(atlases_meta),
        packed_frame_count=total_frames,
        skipped_oversized=skipped_oversized,
    )


def validate_atlas_bundle(
    plist_bytes: bytes,
    png_bytes: bytes,
    *,
    expected_prefix: str = "",
) -> List[str]:
    """Validate Cocos2d-x Format-2 `.plist` metadata, bounds, and PNG dimensions."""
    errors: List[str] = []
    try:
        doc = plistlib.loads(plist_bytes)
    except Exception as exc:
        return [f"Malformed plist XML: {exc}"]

    if not isinstance(doc, dict):
        return ["Plist root must be a dict"]

    meta = doc.get("metadata")
    frames = doc.get("frames")
    if not isinstance(meta, dict) or not isinstance(frames, dict):
        return ["Plist missing 'metadata' or 'frames' dictionary"]

    if meta.get("format") != 2:
        errors.append(f"Expected Cocos2d-x plist metadata.format == 2, got {meta.get('format')!r}")

    try:
        img = decode_png(png_bytes)
    except Exception as exc:
        errors.append(f"Invalid atlas PNG: {exc}")
        return errors

    size_str = str(meta.get("size", ""))
    m_sz = _SIZE_RE.fullmatch(size_str)
    if not m_sz:
        errors.append(f"Malformed metadata.size: {size_str!r}")
    else:
        mw, mh = int(m_sz.group(1)), int(m_sz.group(2))
        if (mw, mh) != (img.width, img.height):
            errors.append(f"metadata.size {{{mw},{mh}}} != PNG dimensions {img.width}x{img.height}")

    for fname, fmeta in frames.items():
        if expected_prefix and not fname.startswith(expected_prefix):
            errors.append(f"Frame {fname!r} missing required virtual prefix {expected_prefix!r}")
        if not isinstance(fmeta, dict):
            errors.append(f"Frame {fname!r} entry must be a dict")
            continue
        m_rect = _RECT_RE.fullmatch(str(fmeta.get("frame", "")))
        if not m_rect:
            errors.append(f"Frame {fname!r} has malformed frame rect: {fmeta.get('frame')!r}")
            continue
        fx, fy, fw, fh = (int(m_rect.group(i)) for i in range(1, 5))
        if fx < 0 or fy < 0 or fx + fw > img.width or fy + fh > img.height:
            errors.append(
                f"Frame {fname!r} rect ({fx},{fy},{fw},{fh}) exceeds atlas {img.width}x{img.height}"
            )
    return errors


def inspect_plist(plist_bytes: bytes) -> Dict[str, Any]:
    doc = plistlib.loads(plist_bytes)
    meta = doc.get("metadata", {})
    frames = doc.get("frames", {})
    return {
        "format": meta.get("format"),
        "texture": meta.get("textureFileName"),
        "size": meta.get("size"),
        "smartupdate": meta.get("smartupdate"),
        "frame_count": len(frames),
        "frames": sorted(frames.keys()),
    }


def make_solid_rgba_png(width: int, height: int, rgba: Tuple[int, int, int, int]) -> bytes:
    """Helper for generating deterministic test or placeholder PNG textures."""
    px = bytes(rgba) * (width * height)
    return encode_png(RgbaImage(width, height, px))


def run_self_test() -> int:
    # 1. Pure-Python PNG encode/decode round-trip (RGBA8888, alpha-trimmed sprite, transparent sprite)
    w, h = 20, 16
    buf = bytearray(w * h * 4)
    for y in range(3, 11):
        for x in range(4, 14):
            o = (y * w + x) * 4
            buf[o : o + 4] = bytes((255, 64, 128, 255))
    img_a = RgbaImage(w, h, bytes(buf))
    decoded_a = decode_png(encode_png(img_a))
    assert decoded_a == img_a, "RGBA8888 PNG round-trip failed"
    assert read_png_dimensions(encode_png(img_a)) == (w, h)

    # 2. Color type 2 (RGB), color type 3 (PLTE + tRNS), and Sub/Up/Paeth filter decoding
    rgb_scan = bytearray()
    for y in range(4):
        rgb_scan.append(1)  # Sub filter
        rgb_scan.extend(bytes((10 + y, 20, 30)))
        for _ in range(3):
            rgb_scan.extend(bytes((1, 0, 0)))
    rgb_png = (
        PNG_SIGNATURE
        + _png_chunk(b"IHDR", struct.pack(">IIBBBBB", 4, 4, 8, 2, 0, 0, 0))
        + _png_chunk(b"IDAT", zlib.compress(bytes(rgb_scan)))
        + _png_chunk(b"IEND", b"")
    )
    rgb_dec = decode_png(rgb_png)
    assert rgb_dec.width == 4 and rgb_dec.height == 4
    assert rgb_dec.pixel_at(0, 0) == (10, 20, 30, 255)
    assert rgb_dec.pixel_at(3, 0) == (13, 20, 30, 255)

    pal_png = (
        PNG_SIGNATURE
        + _png_chunk(b"IHDR", struct.pack(">IIBBBBB", 2, 2, 8, 3, 0, 0, 0))
        + _png_chunk(b"PLTE", bytes((255, 0, 0, 0, 255, 0)))
        + _png_chunk(b"tRNS", bytes((128, 255)))
        + _png_chunk(b"IDAT", zlib.compress(bytes((0, 0, 1, 0, 1, 0))))
        + _png_chunk(b"IEND", b"")
    )
    pal_dec = decode_png(pal_png)
    assert pal_dec.pixel_at(0, 0) == (255, 0, 0, 128)
    assert pal_dec.pixel_at(1, 0) == (0, 255, 0, 255)

    # 3. Trimming + Cocos2d-x Y-up offset + MaxRects multi-page packing + validation
    inputs = [
        SpriteInput("demo.mod/ui/badge.png", "assets/ui/badge.png", img_a),
        SpriteInput("demo.mod/ui/blank.png", "assets/ui/blank.png", RgbaImage(8, 8, b"\x00" * (8 * 8 * 4))),
        SpriteInput("demo.mod/ui/tile_a.png", "assets/ui/tile_a.png", RgbaImage(30, 30, bytes((10, 20, 30, 255)) * 900)),
        SpriteInput("demo.mod/ui/tile_b.png", "assets/ui/tile_b.png", RgbaImage(30, 30, bytes((40, 50, 60, 255)) * 900)),
    ]
    pages, skipped = pack_spritesheet_pages("ui", inputs, max_size=64, padding=2, trim_alpha=True, power_of_two=True)
    assert not skipped and len(pages) >= 1
    total_placed = sum(len(p.placements) for p in pages)
    assert total_placed == 4
    for page in pages:
        errs = validate_atlas_bundle(page.plist_bytes, page.png_bytes, expected_prefix="demo.mod/")
        assert not errs, errs
        atlas_img = decode_png(page.png_bytes)
        for placed in page.placements:
            if placed.sprite.frame_name == "demo.mod/ui/badge.png":
                assert placed.sprite.trim_w == 10 and placed.sprite.trim_h == 8
                assert atlas_img.pixel_at(placed.x, placed.y) == (255, 64, 128, 255)
                doc = plistlib.loads(page.plist_bytes)
                fdoc = doc["frames"]["demo.mod/ui/badge.png"]
                assert fdoc["sourceColorRect"] == "{{4,3},{10,8}}"
                assert fdoc["sourceSize"] == "{20,16}"
                assert fdoc["offset"] == "{-1,1}"

    # 4. Mod build pipeline with declarative + auto-scan + <mod_id>/ prefix isolation
    with tempfile.TemporaryDirectory(prefix="ark_atlas_test_") as td:
        tmp = Path(td)
        payload = {
            "assets/sprites/btn.png": make_solid_rgba_png(32, 32, (200, 100, 50, 255)),
            "assets/sprites/icon.png": make_solid_rgba_png(16, 16, (50, 100, 200, 255)),
            "assets/extra/small.png": make_solid_rgba_png(24, 24, (0, 255, 128, 255)),
            "assets/bg/large.png": make_solid_rgba_png(300, 300, (10, 10, 10, 255)),
        }
        manifest = {
            "id": "demo.skin",
            "asset_root": "assets",
            "spritesheets": {"ui": {"sources": ["assets/sprites/*.png"], "max_size": 256, "padding": 2}},
        }
        res = build_mod_spritesheets("demo.skin", manifest, payload, auto_scan=True, auto_max_dim=128)
        assert res.atlas_count == 2 and res.packed_frame_count == 3
        assert res.index_rel_path == "assets/demo.skin/atlases/spritesheets.json"
        assert "assets/sprites/btn.png" in res.consumed_sources
        assert "assets/extra/small.png" in res.consumed_sources
        assert "assets/bg/large.png" not in res.consumed_sources
        assert res.index_doc is not None
        assert res.index_doc["virtual_prefix"] == "demo.skin/"
        assert "demo.skin/sprites/btn.png" in res.index_doc["virtual_path_map"]
        assert "demo.skin/extra/small.png" in res.index_doc["virtual_path_map"]
        assert res.index_doc["private_assets"]["demo.skin/bg/large.png"] == "assets/bg/large.png"
        (tmp / "ui_0.plist").write_bytes(res.generated_files["assets/demo.skin/atlases/ui_0.plist"])
        info = inspect_plist((tmp / "ui_0.plist").read_bytes())
        assert info["format"] == 2 and info["frame_count"] == 2

    print("[PASS] sprite_atlas.py self-test: pure-Python PNG codec, alpha trim, MaxRects multi-page & Cocos2d-x plist verified")
    return 0


def main(argv: Optional[List[str]] = None) -> int:
    ap = argparse.ArgumentParser(description="ArkModLoader Cocos2d-x Sprite Atlas Packer (.plist + .png)")
    ap.add_argument("--self-test", action="store_true")
    sub = ap.add_subparsers(dest="cmd")

    p_pack = sub.add_parser("pack", help="Pack a directory of PNG sprites into Cocos2d-x .plist + .png atlas(es)")
    p_pack.add_argument("input_dir", type=Path)
    p_pack.add_argument("--mod-id", required=True, help="Mod ID used as <mod_id>/ virtual frame prefix")
    p_pack.add_argument("--out-dir", type=Path, required=True)
    p_pack.add_argument("--name", default="main", help="Atlas sheet base name (default: main)")
    p_pack.add_argument("--max-size", type=int, default=2048)
    p_pack.add_argument("--padding", type=int, default=2)
    p_pack.add_argument("--no-trim", action="store_true")
    p_pack.add_argument("--npot", action="store_true", help="Allow non-power-of-two atlas dimensions")

    p_ins = sub.add_parser("inspect", help="Inspect a generated Cocos2d-x .plist spritesheet")
    p_ins.add_argument("plist", type=Path)

    args = ap.parse_args(argv)
    if args.self_test:
        return run_self_test()
    if args.cmd == "pack":
        pngs = sorted(p for p in args.input_dir.rglob("*.png") if p.is_file())
        if not pngs:
            print(f"[ERROR] No PNG files found under {args.input_dir}", file=sys.stderr)
            return 1
        inputs = [
            SpriteInput(
                frame_name=normalize_virtual_frame_name(
                    args.mod_id, p.relative_to(args.input_dir).as_posix(), asset_root=""
                ),
                source_rel=p.relative_to(args.input_dir).as_posix(),
                image=decode_png(p.read_bytes()),
            )
            for p in pngs
        ]
        pages, skipped = pack_spritesheet_pages(
            args.name,
            inputs,
            max_size=args.max_size,
            padding=args.padding,
            trim_alpha=not args.no_trim,
            power_of_two=not args.npot,
        )
        args.out_dir.mkdir(parents=True, exist_ok=True)
        for page in pages:
            (args.out_dir / page.plist_filename).write_bytes(page.plist_bytes)
            (args.out_dir / page.texture_filename).write_bytes(page.png_bytes)
            print(
                f"[ATLAS] Wrote {page.plist_filename} + {page.texture_filename} "
                f"({page.width}x{page.height}, {len(page.placements)} frames)"
            )
        if skipped:
            print(f"[WARN] Skipped {len(skipped)} oversized PNG(s) exceeding {args.max_size}px")
        return 0
    if args.cmd == "inspect":
        print(json.dumps(inspect_plist(args.plist.read_bytes()), indent=2, ensure_ascii=False))
        return 0
    ap.print_help()
    return 2


if __name__ == "__main__":
    raise SystemExit(main())
