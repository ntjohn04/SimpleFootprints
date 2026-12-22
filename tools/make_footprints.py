"""Footprint texture pipeline for Simple Footprints.

Source of truth: one grayscale DEPTH image per print type in textures_src/
    footprint_barefoot_depth.png, footprint_footwear_depth.png
    white = pressed in deepest, black = untouched ground. Heel at the TOP, toes at the bottom
    (the engine orients decals with the texture's top pointing back along the walking direction).
    Drawn as a RIGHT foot; the left foot is mirrored automatically.

If a depth PNG is missing (or --regenerate is given) it is generated procedurally. Edit the PNGs freely
(any size, but keep the 1:2 width:height aspect) and re-run this script.

Outputs:
    (all DDS are BC3 / DXT5 with mipmaps)
    data/Textures/SimpleFootprints/barefoot_{l,r}.dds                   diffuse, one look for every surface
    data/Textures/SimpleFootprints/footwear_{surface}_{l,r}.dds         diffuse per surface (see LOOKS)
    data/Textures/SimpleFootprints/{barefoot,footwear}_{l,r}_n.dds              normal map from depth
    textures_src/preview.png                                          trails on snow / dirt / sand

Usage: .venv/Scripts/python.exe tools/make_footprints.py [--regenerate]
"""
import io
import struct
import sys
from pathlib import Path

import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parent.parent
SRC = ROOT / "textures_src"
OUT = ROOT / "data" / "Textures" / "SimpleFootprints"

W, H = 128, 256  # texture size; the decal is placed with the same 1:2 aspect
KINDS = ("barefoot", "footwear")

# Look: a pure darkening plus a normal map so the dent catches light. The tint is (near) black so blending is a
# uniform multiply that keeps the ground's own hue; a grey tint visibly shifts blue snow toward warm.
TINT = (4, 4, 5)
MAX_ALPHA = {"barefoot": 0.30, "footwear": 0.27}

# Depth cues without a parallax shader (same for every look):
#   floor - darkening of the bottom of the print
#   wall  - extra darkening just inside the edge (the dent's walls are in shade): reads as depth, not as a stain
#   lip   - lightening just outside the edge (pushed-up material), uneven in width and strength so it never
#           reads as an outline
FLOOR, WALL, LIP = 0.80, 0.55, 0.10

# Looks: strength multiplier per ground surface (1.0 = the snow look). Barefoot prints are never boosted (one look
# for every surface); footwear prints get stronger on busy, mid-tone ground where a soft print would vanish.
# Names must match the plugin's Settings::Surface order (snow, mud, dirt, sand, gravel, grass, ash).
LOOKS = {
    "barefoot": {"all": 1.0},
    "footwear": {"snow": 1.0, "mud": 2.2, "dirt": 1.6, "sand": 2.4, "gravel": 1.7, "grass": 1.2, "ash": 1.8},
}
NORMAL_STRENGTH = 1.4


# ---------------------------------------------------------------------------------------------------------------
# Procedural depth maps
# ---------------------------------------------------------------------------------------------------------------

def grid():
    # u: -1 (image left) .. 1 (image right), scaled so units are equal in both axes; v: -1 (top/heel) .. 1 (toes).
    v, u = np.mgrid[0:H, 0:W].astype(np.float64)
    u = (u + 0.5) / W * 2.0 - 1.0
    v = (v + 0.5) / H * 2.0 - 1.0
    return u * (W / H), v


def ellipse(u, v, cx, cy, rx, ry, soft=0.35):
    """1 inside, falling smoothly to 0 across a soft band at the edge."""
    e = np.sqrt(((u - cx) / rx) ** 2 + ((v - cy) / ry) ** 2)
    return np.clip((1.0 + soft - e) / (2.0 * soft), 0.0, 1.0) ** 1.5


def smooth_union(*fields, k=12.0):
    stacked = np.stack(fields)
    return np.log(np.sum(np.exp(k * stacked), axis=0)) / k - np.log(len(fields)) / k * 0.35


def gaussian_blur(img, sigma):
    if sigma <= 0:
        return img
    radius = int(sigma * 3) + 1
    x = np.arange(-radius, radius + 1)
    kernel = np.exp(-(x ** 2) / (2 * sigma ** 2))
    kernel /= kernel.sum()
    padded = np.pad(img, radius, mode="edge")
    tmp = np.apply_along_axis(lambda r: np.convolve(r, kernel, mode="valid"), 1, padded)
    return np.apply_along_axis(lambda c: np.convolve(c, kernel, mode="valid"), 0, tmp)


def value_noise(seed, cells, octaves=3):
    rng = np.random.default_rng(seed)
    total = np.zeros((H, W))
    amp, norm = 1.0, 0.0
    for o in range(octaves):
        n = cells * (2 ** o)
        small = Image.fromarray((rng.random((n * 2, n)) * 255).astype(np.uint8), "L")
        total += amp * (np.asarray(small.resize((W, H), Image.BICUBIC), dtype=np.float64) / 255.0 - 0.5)
        norm += amp
        amp *= 0.5
    return total / norm


HEEL_V, TOE_V = -0.80, 0.82  # foot extent in v (heel at the top)
WIDTH_SCALE = 1.12           # applied to every half-width below


def outline(lateral, medial, seed, wobble=0.015, center_shift=0.025, toe_slant=0.0, heel_shift=0.0):
    """Soft mask of one continuous sole outline.

    lateral / medial: lists of (t, half-width) control points, t = 0 at the heel tip .. 1 at the toe tip, in
    u-units (the texture is 1.0 wide). Right foot, heel up: lateral (outer) side is image LEFT, medial RIGHT.
    Half-widths are rounded off at both ends so heel and toe are circular caps.
    toe_slant > 0 makes the toe reach further on the medial (big-toe) side; heel_shift > 0 moves the heel
    toward the lateral side. Both break the mirror symmetry so the print reads as a foot, not an oval.
    """
    u, v = grid()
    t = (v - HEEL_V) / (TOE_V - HEEL_V)
    tc = np.clip(t, 0, 1)
    lat = np.interp(tc, *zip(*lateral)) * WIDTH_SCALE
    med = np.interp(tc, *zip(*medial)) * WIDTH_SCALE
    # forefoot angles inward, heel sits slightly outward; organic edge wobble
    ur = u - center_shift * tc + heel_shift * (1 - tc) ** 2 + wobble * value_noise(seed, 3)
    t_toe = t - toe_slant * ur                                    # medial side of the toe cap reaches further
    cap = np.sqrt(np.clip(1 - np.clip((0.12 - t) / 0.12, 0, None) ** 2, 0, 1))
    cap *= np.sqrt(np.clip(1 - np.clip((t_toe - 0.88) / 0.12, 0, None) ** 2, 0, 1))
    cap[(t < 0) | (t_toe > 1)] = 0
    lat, med = lat * cap, med * cap
    inside = (ur > -lat) & (ur < med) & (lat + med > 0.005)
    return gaussian_blur(inside.astype(np.float64), 4.5), t, ur


def bump(t, center, width):
    return np.exp(-(((t - center) / width) ** 2))


def footwear_depth():
    # A slightly deformed oval: gentle waist at the arch (more on the inner side), fuller ball, rounded toe.
    mask, t, ur = outline(
        lateral=[(0, .23), (.1, .255), (.22, .262), (.38, .25), (.52, .248), (.66, .272), (.78, .29), (.9, .27), (1, .22)],
        medial=[(0, .22), (.1, .245), (.22, .245), (.38, .2), (.52, .18), (.66, .25), (.78, .31), (.9, .305), (1, .27)],
        seed=3, center_shift=0.05, toe_slant=0.22, heel_shift=0.02)
    weight = 0.84 + 0.16 * bump(t, 0.16, 0.14) + 0.12 * bump(t, 0.74, 0.14)
    # Arch: faint, fading most toward the inner (medial, +ur) edge, like a raised arch barely touching.
    medial_side = np.clip(0.5 + ur * 3.0, 0, 1)
    weight -= bump(t, 0.47, 0.13) * (0.22 + 0.33 * medial_side)
    depth = mask * np.clip(weight, 0, None) * (1.0 + 0.08 * value_noise(7, 4))
    return np.clip(gaussian_blur(depth, 2.5), 0, 1)


def barefoot_depth():
    # Deliberately vague: heel pad, outer-edge band (inner arch lifted), ball pad, a shallow gap, then a soft
    # lumpy toe band with no distinct toes - plausible for beast-race feet too.
    mask, t, ur = outline(
        lateral=[(0, .22), (.1, .245), (.22, .25), (.36, .225), (.5, .215), (.62, .25), (.74, .29), (.86, .285), (.95, .26), (1, .22)],
        medial=[(0, .22), (.1, .245), (.22, .24), (.32, .15), (.45, .06), (.56, .1), (.66, .23), (.76, .3), (.86, .295), (.95, .27), (1, .22)],
        seed=5, wobble=0.02, center_shift=0.04, toe_slant=0.12, heel_shift=0.012)
    weight = 0.75 + 0.25 * bump(t, 0.15, 0.13) + 0.2 * bump(t, 0.72, 0.09) - 0.3 * bump(t, 0.45, 0.1)
    # Toe line slants and curves: the big-toe (medial, +ur) side reaches further than the little-toe side.
    toe_line = 0.845 + 0.10 * ur - 0.25 * ur ** 2
    weight -= 0.24 * bump(t - toe_line, 0.0, 0.055)                # soft gap between ball and toes
    lumps = 0.5 + 0.5 * np.cos((ur + 0.03) * np.pi * 8)           # ~4-5 soft bumps across the toe band
    toe_band = bump(t - toe_line, 0.075, 0.06)
    weight -= 0.16 * toe_band * (1 - lumps)
    depth = mask * np.clip(weight, 0, None) * (1.0 + 0.12 * value_noise(11, 4))
    return np.clip(gaussian_blur(depth, 3.5), 0, 1)


GENERATORS = {"barefoot": barefoot_depth, "footwear": footwear_depth}


def load_or_make_depth(kind, regenerate):
    path = SRC / f"footprint_{kind}_depth.png"
    if regenerate or not path.exists():
        depth = GENERATORS[kind]()
        depth = depth / max(depth.max(), 1e-6)
        Image.fromarray((depth * 255).round().astype(np.uint8), "L").save(path)
        print(f"generated {path.relative_to(ROOT)}")
    img = Image.open(path).convert("L").resize((W, H), Image.LANCZOS)
    return np.asarray(img, dtype=np.float64) / 255.0


# ---------------------------------------------------------------------------------------------------------------
# Texture building
# ---------------------------------------------------------------------------------------------------------------

def make_diffuse(depth, kind, strength, seed):
    d = np.clip(depth, 0, 1)
    _, v = grid()
    soft = gaussian_blur(d, 2.0)
    gy, gx = np.gradient(soft)
    edge = np.sqrt(gx ** 2 + gy ** 2)
    edge /= max(edge.max(), 1e-6)
    wall = edge * np.clip(d * 3.0, 0, 1)                         # inside half of the edge band only
    wall *= np.clip(0.8 + 0.6 * value_noise(seed + 2, 3), 0.4, 1.3)
    dark = MAX_ALPHA[kind] * strength * (FLOOR * d ** 1.15 + WALL * wall)

    # Lip: blend a tight and a wide halo with a noise mask (uneven width), then vary its strength along the
    # outline with more noise, plus a little extra ridge at the toe from pushing off.
    def halo(sigma):
        h = np.clip(gaussian_blur(d, sigma) - d, 0, None)
        return h / max(h.max(), 1e-6)
    width_mix = np.clip(0.5 + 1.4 * value_noise(seed, 3), 0, 1)
    lip = (halo(3.5) * (1 - width_mix) + halo(9.0) * width_mix) * np.clip(1 - d * 4, 0, 1)
    contrast = np.clip(0.55 + 1.3 * value_noise(seed + 1, 3), 0.1, 1.5)
    toe_ridge = 1.0 + 0.45 * np.exp(-(((v - 0.72) / 0.22) ** 2))
    lip *= contrast * toe_ridge
    lip /= max(np.percentile(lip, 99.5), 1e-6)                    # keep the overall strength where it was
    light = LIP * np.clip(lip, 0, 1.5)

    # One colour per texel: lighten (white) where the lip wins, darken (near-black) elsewhere.
    signed = light - dark
    rgba = np.zeros((H, W, 4))
    color = np.where(signed[..., None] > 0, np.array([255.0, 255.0, 255.0]), np.array(TINT, dtype=np.float64))
    rgba[..., :3] = color
    rgba[..., 3] = np.clip(np.abs(signed), 0, 0.85) * 255
    return rgba


def make_normal(depth):
    height = -gaussian_blur(depth, 1.0)  # a footprint is a depression
    gy, gx = np.gradient(height)
    nx, ny, nz = -gx * NORMAL_STRENGTH * W / 32, -gy * NORMAL_STRENGTH * W / 32, np.ones_like(height)
    length = np.sqrt(nx ** 2 + ny ** 2 + nz ** 2)
    rgba = np.zeros((H, W, 4))
    rgba[..., 0] = (nx / length * 0.5 + 0.5) * 255
    rgba[..., 1] = (-ny / length * 0.5 + 0.5) * 255  # DirectX-style green, as Skyrim uses
    rgba[..., 2] = (nz / length * 0.5 + 0.5) * 255
    rgba[..., 3] = 0  # no specular
    return rgba


def write_dds(path, rgba):
    """BC3 (DXT5) compressed DDS with a full mip chain: a quarter of the uncompressed size, and soft alpha gradients
    like ours survive it well. (BC7 would be marginally better but needs an external encoder.)"""
    # Colour and alpha are downsampled separately: Pillow's RGBA resize premultiplies alpha, which would blacken
    # the colour of transparent texels (and all of a normal map, whose alpha is 0).
    data = np.clip(rgba, 0, 255).round().astype(np.uint8)
    h, w = data.shape[:2]
    rgb, alpha = Image.fromarray(data[..., :3], "RGB"), Image.fromarray(data[..., 3], "L")
    body, levels, lw, lh = b"", 0, w, h
    while True:
        level = Image.fromarray(np.dstack([np.asarray(rgb), np.asarray(alpha)]), "RGBA")
        encoded = io.BytesIO()
        level.save(encoded, "DDS", pixel_format="DXT5")
        body += encoded.getvalue()[128:]  # Pillow's own header is 4 + 124 bytes; keep the blocks
        levels += 1
        if lw == 1 and lh == 1:
            break
        lw, lh = max(1, lw // 2), max(1, lh // 2)
        rgb, alpha = rgb.resize((lw, lh), Image.BOX), alpha.resize((lw, lh), Image.BOX)
    flags = 0x1 | 0x2 | 0x4 | 0x1000 | 0x20000 | 0x80000  # caps, height, width, pixel format, mip count, linear size
    pixel_format = struct.pack("<II4sIIIII", 32, 0x4, b"DXT5", 0, 0, 0, 0, 0)
    top_size = max(1, (w + 3) // 4) * max(1, (h + 3) // 4) * 16
    header = struct.pack("<IIIIIII", 124, flags, h, w, top_size, 0, levels) + b"\0" * 44 + pixel_format
    header += struct.pack("<IIIII", 0x8 | 0x1000 | 0x400000, 0, 0, 0, 0)  # complex, texture, mipmap
    path.write_bytes(b"DDS " + header + body)


# ---------------------------------------------------------------------------------------------------------------
# Preview
# ---------------------------------------------------------------------------------------------------------------

GROUNDS = {"snow": (228, 233, 240), "dirt": (112, 88, 64), "sand": (196, 176, 136)}


def ground_tile(color, w, h, seed):
    rng = np.random.default_rng(seed)
    small = rng.random((h // 16 + 1, w // 16 + 1))
    noise = np.asarray(Image.fromarray((small * 255).astype(np.uint8)).resize((w, h), Image.BICUBIC), dtype=np.float64) / 255
    grain = rng.random((h, w))
    base = np.array(color, dtype=np.float64)
    return base * (0.92 + 0.10 * noise[..., None] + 0.04 * grain[..., None])


def composite(bg, diffuse, normal, x, y):
    """Blend one print onto bg at top-left (x, y). Prints in the preview point toes UP (texture rotated 180)."""
    d = diffuse[::-1, ::-1]
    n = normal[::-1, ::-1].copy()
    nx = (n[..., 0] / 255 - 0.5) * -2  # undo the 180 rotation of the vectors
    ny = (n[..., 1] / 255 - 0.5) * -2
    nz = n[..., 2] / 255 * 2 - 1
    light = np.array([-0.5, 0.6, 0.62])  # from upper left (x right, y up)
    light /= np.linalg.norm(light)
    shade = np.clip(nx * light[0] + ny * light[1] + nz * light[2], 0, 1) / light[2]
    h, w = d.shape[:2]
    region = bg[y:y + h, x:x + w]
    a = d[..., 3:4] / 255
    lit = region * shade[..., None] ** 0.8
    region[:] = lit * (1 - a) + d[..., :3] * a
    return bg


def look_for(kind, ground):
    return ground if ground in LOOKS[kind] else "all"


def make_preview(textures):
    scale = 0.5
    pw, ph = int(W * scale), int(H * scale)
    cols, rows = 2 * len(GROUNDS), 1
    tile_w, tile_h = pw * 3, ph * 5
    sheet = np.zeros((tile_h * rows, tile_w * cols, 3))
    col = 0
    for gi, (gname, gcolor) in enumerate(GROUNDS.items()):
        for kind in KINDS:
            tile = ground_tile(gcolor, tile_w, tile_h, seed=gi * 10 + col)
            for step in range(4):
                side = "l" if step % 2 == 0 else "r"
                diffuse, normal = textures[kind, look_for(kind, gname), side]
                diff = np.dstack([
                    np.asarray(Image.fromarray(diffuse[..., :3].astype(np.uint8), "RGB").resize((pw, ph), Image.LANCZOS), dtype=np.float64),
                    np.asarray(Image.fromarray(diffuse[..., 3].astype(np.uint8), "L").resize((pw, ph), Image.LANCZOS), dtype=np.float64)])
                norm = np.asarray(Image.fromarray(normal[..., :3].astype(np.uint8), "RGB").resize((pw, ph), Image.LANCZOS), dtype=np.float64)
                x = tile_w // 2 - pw + (pw // 2 if side == "r" else -pw // 4) + pw // 4
                y = tile_h - ph - 10 - step * int(ph * 1.05)
                composite(tile, diff, norm, x, max(0, y))
            sheet[:, col * tile_w:(col + 1) * tile_w] = tile
            col += 1
    img = Image.fromarray(np.clip(sheet, 0, 255).astype(np.uint8), "RGB")
    # Labels
    from PIL import ImageDraw
    draw = ImageDraw.Draw(img)
    col = 0
    for gname in GROUNDS:
        for kind in KINDS:
            draw.text((col * tile_w + 6, 4), f"{gname} / {kind}", fill=(255, 0, 255))
            col += 1
    img.save(SRC / "preview.png")
    print(f"wrote {(SRC / 'preview.png').relative_to(ROOT)}")


def main():
    regenerate = "--regenerate" in sys.argv
    SRC.mkdir(exist_ok=True)
    OUT.mkdir(parents=True, exist_ok=True)
    for old in OUT.glob("*.dds"):
        if not old.name.startswith("creature_"):  # creature prints come from make_creature_prints.py
            old.unlink()  # drop textures from earlier layouts
    textures = {}
    written = 0
    for ki, kind in enumerate(KINDS):
        depth_r = load_or_make_depth(kind, regenerate)
        for side, depth in (("r", depth_r), ("l", depth_r[:, ::-1])):
            normal = make_normal(depth)
            write_dds(OUT / f"{kind}_{side}_n.dds", normal)
            written += 1
            for look, strength in LOOKS[kind].items():
                diffuse = make_diffuse(depth, kind, strength, seed=101 + ki * 10)
                name = f"{kind}_{side}.dds" if look == "all" else f"{kind}_{look}_{side}.dds"
                write_dds(OUT / name, diffuse)
                textures[kind, look, side] = (diffuse, normal)
                written += 1
    print(f"wrote {written} DDS files to {OUT.relative_to(ROOT)}")
    make_preview(textures)


if __name__ == "__main__":
    main()
