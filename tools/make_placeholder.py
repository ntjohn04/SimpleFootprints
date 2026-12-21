"""Writes the build-1 placeholder footprint textures (uncompressed 32-bit DDS with full mip chain).

Diffuse: neon magenta square with a yellow arrow pointing to the texture's top edge, so in game you can
see both where a print lands and which way it is oriented. Normal: flat.
Usage: python tools/make_placeholder.py
"""
import struct
from pathlib import Path

SIZE = 64
OUT = Path(__file__).resolve().parent.parent / "data" / "Textures" / "SimpleFootprints"

MAGENTA = (255, 0, 255, 255)
YELLOW = (255, 255, 0, 255)
FLAT_NORMAL = (128, 128, 255, 255)


def placeholder_pixel(x: int, y: int) -> tuple:
    # y = 0 is the top row of the texture. Arrow: triangle head in the top half, shaft below it.
    cx = SIZE / 2
    u = x + 0.5
    v = y + 0.5
    head_top, head_bottom = SIZE * 0.12, SIZE * 0.50
    if head_top <= v <= head_bottom:
        half = (v - head_top) / (head_bottom - head_top) * SIZE * 0.32
        if abs(u - cx) <= half:
            return YELLOW
    if head_bottom < v <= SIZE * 0.88 and abs(u - cx) <= SIZE * 0.09:
        return YELLOW
    return MAGENTA


def build_mips(base: list) -> list:
    levels = [base]
    size = SIZE
    while size > 1:
        prev, half = levels[-1], size // 2
        mip = []
        for y in range(half):
            for x in range(half):
                px = [prev[(2 * y + dy) * size + 2 * x + dx] for dy in (0, 1) for dx in (0, 1)]
                mip.append(tuple(sum(p[c] for p in px) // 4 for c in range(4)))
        levels.append(mip)
        size = half
    return levels


def write_dds(path: Path, pixels: list) -> None:
    levels = build_mips(pixels)
    DDSD_CAPS, DDSD_HEIGHT, DDSD_WIDTH, DDSD_PITCH, DDSD_PIXELFORMAT, DDSD_MIPMAPCOUNT = 0x1, 0x2, 0x4, 0x8, 0x1000, 0x20000
    flags = DDSD_CAPS | DDSD_HEIGHT | DDSD_WIDTH | DDSD_PITCH | DDSD_PIXELFORMAT | DDSD_MIPMAPCOUNT
    DDPF_ALPHAPIXELS, DDPF_RGB = 0x1, 0x40
    DDSCAPS_COMPLEX, DDSCAPS_TEXTURE, DDSCAPS_MIPMAP = 0x8, 0x1000, 0x400000
    pixel_format = struct.pack("<II4sIIIII", 32, DDPF_ALPHAPIXELS | DDPF_RGB, b"\0\0\0\0", 32,
                               0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000)
    header = struct.pack("<IIIIIII", 124, flags, SIZE, SIZE, SIZE * 4, 0, len(levels))
    header += b"\0" * 44 + pixel_format
    header += struct.pack("<IIIII", DDSCAPS_COMPLEX | DDSCAPS_TEXTURE | DDSCAPS_MIPMAP, 0, 0, 0, 0)
    assert len(header) == 124
    body = b"".join(bytes((b, g, r, a)) for level in levels for (r, g, b, a) in level)
    path.write_bytes(b"DDS " + header + body)
    print(f"wrote {path} ({len(levels)} mips)")


def main() -> None:
    OUT.mkdir(parents=True, exist_ok=True)
    write_dds(OUT / "placeholder.dds", [placeholder_pixel(x, y) for y in range(SIZE) for x in range(SIZE)])
    write_dds(OUT / "placeholder_n.dds", [FLAT_NORMAL] * (SIZE * SIZE))


if __name__ == "__main__":
    main()
