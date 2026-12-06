"""Format the supplied artwork for Android and pixel-sized Windows icons."""

import io
import struct
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageEnhance, ImageFilter, ImageOps

WINDOWS_SIZES = (16, 20, 24, 28, 32, 36, 40, 48, 64, 96, 128, 256)


def small_icon(subject: Image.Image, size: int) -> Image.Image:
    high = size * 4
    image = ImageEnhance.Contrast(subject.convert("RGB")).enhance(1.22).resize((size, size), Image.Resampling.LANCZOS)
    image = image.filter(ImageFilter.UnsharpMask(radius=0.55, percent=110, threshold=2)).convert("RGBA")
    mask = Image.new("L", (high, high))
    ImageDraw.Draw(mask).rounded_rectangle((0, 0, high - 1, high - 1), radius=high * 0.18, fill=255)
    image.putalpha(mask.resize((size, size), Image.Resampling.LANCZOS))
    return image


def prepare(source: Path, output: Path, focus_rose: bool):
    with Image.open(source) as original:
        art = ImageOps.fit(ImageOps.exif_transpose(original).convert("RGBA"), (512, 512), Image.Resampling.LANCZOS)
    art.save(output / "icon.png", optimize=True)
    # Concentrate on the light rose from the supplied cover when Windows has only a few pixels.
    subject = art.crop((185, 257, 308, 380)) if focus_rose else art
    small_icon(subject, 96).save(output / "mark.png", optimize=True)
    directory, images = [], []
    offset = 6 + 16 * len(WINDOWS_SIZES)
    for size in WINDOWS_SIZES:
        bitmap = small_icon(subject, size) if size <= 48 else art.resize((size, size), Image.Resampling.LANCZOS)
        with io.BytesIO() as buffer:
            bitmap.save(buffer, format="PNG", optimize=True)
            data = buffer.getvalue()
        directory.append(struct.pack("<BBBBHHII", size % 256, size % 256, 0, 0, 1, 32, len(data), offset))
        images.append(data)
        offset += len(data)
    (output / "icon.ico").write_bytes(struct.pack("<HHH", 0, 1, len(images)) + b"".join(directory + images))


if __name__ == "__main__":
    prepare(Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3] == "rose")
