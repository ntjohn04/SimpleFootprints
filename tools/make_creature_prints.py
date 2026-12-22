"""Creature print textures for Simple Footprints.

Same look as the humanoid prints (tools/make_footprints.py does the depth -> diffuse / normal work); only the shapes
are new. One grayscale DEPTH image per shape in textures_src/, white = pressed deepest, FRONT of the foot at the
BOTTOM (as the humanoid prints: the engine points a decal's top back along the walking direction). Square, since
these prints are roughly round; the plugin will size each creature's decal.

    creature_{shape}_depth.png    edit freely (keep it square) and re-run; missing files are regenerated
    data/Textures/SimpleFootprints/creature_{shape}.dds, creature_{shape}_n.dds   (shapes listed in SHAPES; the
                                  plugin's Creatures::kCreatureShapeFiles must match)
    preview_creatures.png         trail per shape on snow, dirt and sand

Usage: .venv/Scripts/python.exe -I tools/make_creature_prints.py [--regenerate]
"""
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

sys.path.insert(0, str(Path(__file__).resolve().parent))
import make_footprints as mf  # noqa: E402

mf.W = mf.H = 128  # square prints; mf's helpers read these at call time
SRC = mf.SRC


def grid():
    v, u = np.mgrid[0:mf.H, 0:mf.W].astype(np.float64)
    return (u + 0.5) / mf.W * 2 - 1, (v + 0.5) / mf.H * 2 - 1  # u: left..right, v: back (top) .. front (bottom)


def blob(u, v, cx, cy, rx, ry, angle=0.0):
    """Hard ellipse mask (soften afterwards with a blur)."""
    c, s = np.cos(angle), np.sin(angle)
    x, y = (u - cx) * c + (v - cy) * s, -(u - cx) * s + (v - cy) * c
    return ((x / rx) ** 2 + (y / ry) ** 2 <= 1).astype(np.float64)


def capsule(u, v, x0, y0, x1, y1, r0, r1):
    """Hard mask of a segment with radius tapering r0 -> r1, and t (0..1) along it."""
    dx, dy = x1 - x0, y1 - y0
    t = np.clip(((u - x0) * dx + (v - y0) * dy) / (dx * dx + dy * dy), 0, 1)
    d = np.hypot(u - (x0 + t * dx), v - (y0 + t * dy))
    return (d <= r0 + (r1 - r0) * t).astype(np.float64), t


def finish(depth, seed, blur=2.5, noise=0.10, edge_wobble=0.0):
    depth = depth * (1 + noise * mf.value_noise(seed, 4))
    return np.clip(mf.gaussian_blur(np.clip(depth, 0, None), blur), 0, 1)


# ---- shapes ------------------------------------------------------------------------------------------------------

def horse_hoof():
    # Round, a bit longer than wide: a deep hoof wall around the rim, shallower sole, and the V of the frog pointing
    # to the toe, opening at the heel, where the wall turns in (heel bulbs) leaving a notch.
    u, v = grid()
    wob = 0.03 * mf.value_noise(21, 3)
    r = np.hypot(u / 0.70, (v - 0.04) / 0.80) + wob
    outline = (r <= 1).astype(np.float64)
    notch = blob(u, v, 0, -0.86, 0.16, 0.22)                      # gap between the heel bulbs at the back
    outline *= 1 - notch
    wall = ((r > 0.80) & (r <= 1)).astype(np.float64)
    frog_width = np.clip((0.35 - v) / 1.05, 0, None) * 0.42      # widest at the heel, a point toward the toe
    frog = ((np.abs(u) < frog_width) & (v > -0.75) & (v < 0.35)).astype(np.float64)
    depth = outline * (0.55 + 0.45 * wall - 0.25 * frog)
    return finish(mf.gaussian_blur(depth, 1.5), seed=22, blur=2.5)


def cloven_hoof():
    # Two toes, each a teardrop pointed at the front and rounded at the back, a gap between them, deepest at the
    # tips; two faint dewclaw dots behind.
    u, v = grid()
    depth = np.zeros_like(u)
    for side in (-1, 1):
        toe, t = capsule(u, v, side * 0.24, -0.40, side * 0.11, 0.72, 0.26, 0.06)
        depth = np.maximum(depth, toe * (0.65 + 0.35 * t))
        dew = blob(u, v, side * 0.30, -0.86, 0.08, 0.06)
        depth = np.maximum(depth, dew * 0.35)
    depth *= 1 - (np.abs(u) < 0.03 + 0.02 * np.clip(v, 0, 1)).astype(np.float64) * (v > -0.55)  # the cleft
    return finish(depth, seed=31, blur=2.2)


def paw():
    # Main pad (wide, three soft lobes at the back) and four oval toe pads in an arc in front; no claw marks, so one
    # shape works for dogs, wolves, cats and bears alike.
    u, v = grid()
    main = blob(u, v, 0, -0.18, 0.44, 0.34)
    for x in (-0.24, 0, 0.24):                                    # trilobed back edge
        main = np.maximum(main, blob(u, v, x, -0.36, 0.20, 0.20))
    main *= 1 - blob(u, v, 0, 0.30, 0.18, 0.18) * (v > 0.05)     # slight dent in the front edge
    depth = main * (0.85 + 0.15 * mf.value_noise(41, 2))
    for x, y, ang in ((-0.52, 0.18, -0.35), (-0.19, 0.50, -0.1), (0.19, 0.50, 0.1), (0.52, 0.18, 0.35)):
        depth = np.maximum(depth, blob(u, v, x, y, 0.15, 0.20, ang))
    return finish(depth, seed=42, blur=2.5)


def bird_claw():
    # Three long toes forward, spreading, and one toe back, joined at a small central pad; deeper toward the claw
    # tips. Dragons, chickens, hagravens.
    u, v = grid()
    cx, cy = 0.0, -0.18
    depth = blob(u, v, cx, cy, 0.17, 0.17) * 0.8
    for x1, y1 in ((-0.62, 0.70), (0.0, 0.88), (0.62, 0.70), (0.0, -0.88)):
        back = y1 < 0
        toe, t = capsule(u, v, cx, cy, x1, y1, 0.11, 0.05)
        knuckles = 0.85 + 0.15 * np.cos(t * np.pi * (4 if not back else 2))
        depth = np.maximum(depth, toe * (0.6 + 0.4 * t) * knuckles)
        tip = blob(u, v, x1 + (x1 - cx) * 0.08, y1 + (y1 - cy) * 0.08, 0.05, 0.05)
        depth = np.maximum(depth, tip)                            # claw point
    return finish(depth, seed=51, blur=1.8)


def big_round_pad():
    # Mammoth: a big, nearly round print with a rough edge, a cracked uneven sole and small nail marks along the
    # front edge.
    u, v = grid()
    r = np.hypot(u / 0.86, v / 0.82) + 0.06 * mf.value_noise(61, 3)
    depth = (r <= 1).astype(np.float64) * (0.7 + 0.2 * np.clip(r, 0, 1))
    cracks = np.abs(mf.value_noise(62, 6, octaves=2))
    depth -= (r <= 1) * 0.25 * np.exp(-(cracks / 0.03) ** 2)
    for a in np.radians((-50, -25, 0, 25, 50)):
        depth = np.maximum(depth, blob(u, v, 0.80 * np.sin(a), 0.76 * np.cos(a), 0.10, 0.07, -a) * 1.0)
    return finish(depth, seed=63, blur=2.5, noise=0.15)


def troll_foot():
    # Trolls: a big flat foot (heel at the back) with three short, nubby toes splayed at the front, joined near
    # their bases by shallow webbing, each ending in a small claw point.
    u, v = grid()
    depth = blob(u, v, 0, -0.18, 0.46, 0.62) * 0.85                       # big flat sole
    web = blob(u, v, 0, 0.36, 0.50, 0.20) * (v > 0.2)
    depth = np.maximum(depth, web * 0.35)
    for x1, y1 in ((-0.46, 0.64), (0.0, 0.72), (0.46, 0.64)):
        x0, y0 = x1 * 0.6, 0.28
        toe, t = capsule(u, v, x0, y0, x1, y1, 0.17, 0.12)
        depth = np.maximum(depth, toe * (0.82 + 0.12 * t))
        dx, dy = x1 - x0, y1 - y0
        n = np.hypot(dx, dy)
        claw, ct = capsule(u, v, x1 + dx / n * 0.08, y1 + dy / n * 0.08, x1 + dx / n * 0.17, y1 + dy / n * 0.17, 0.06, 0.015)
        depth = np.maximum(depth, claw * (1.0 + 0.1 * ct))
    return finish(depth, seed=71, blur=2.0)


SHAPES = {
    "horse_hoof": horse_hoof,
    "cloven_hoof": cloven_hoof,
    "paw": paw,
    "bird_claw": bird_claw,
    "troll_foot": troll_foot,
}
UNUSED = {"big_round_pad": big_round_pad}  # drawn, not shipped (only right at an exact size)


def load_or_make(shape, regenerate):
    path = SRC / f"creature_{shape}_depth.png"
    if regenerate or not path.exists():
        depth = SHAPES[shape]()
        depth /= max(depth.max(), 1e-6)
        Image.fromarray((depth * 255).round().astype(np.uint8), "L").save(path)
        print(f"generated {path.relative_to(mf.ROOT)}")
    img = Image.open(path).convert("L").resize((mf.W, mf.H), Image.LANCZOS)
    return np.asarray(img, dtype=np.float64) / 255.0


# ---- preview -----------------------------------------------------------------------------------------------------

def make_preview(textures):
    size = 72                                                     # print size in the preview
    tile_w, tile_h = size * 3, size * 6
    grounds = list(mf.GROUNDS.items())
    sheet = np.zeros((tile_h * len(grounds), tile_w * len(textures), 3))
    for gi, (gname, gcolor) in enumerate(grounds):
        for si, (shape, (diffuse, normal)) in enumerate(textures.items()):
            tile = mf.ground_tile(gcolor, tile_w, tile_h, seed=gi * 10 + si)
            diff = np.dstack([
                np.asarray(Image.fromarray(diffuse[..., :3].astype(np.uint8), "RGB").resize((size, size), Image.LANCZOS), dtype=np.float64),
                np.asarray(Image.fromarray(diffuse[..., 3].astype(np.uint8), "L").resize((size, size), Image.LANCZOS), dtype=np.float64)])
            norm = np.asarray(Image.fromarray(normal[..., :3].astype(np.uint8), "RGB").resize((size, size), Image.LANCZOS), dtype=np.float64)
            for step in range(5):
                x = tile_w // 2 - size // 2 + (size // 2 if step % 2 else -size // 2)
                y = tile_h - size - 8 - step * size
                mf.composite(tile, diff, norm, x, max(0, y))
            sheet[gi * tile_h:(gi + 1) * tile_h, si * tile_w:(si + 1) * tile_w] = tile
    img = Image.fromarray(np.clip(sheet, 0, 255).astype(np.uint8), "RGB")
    draw = ImageDraw.Draw(img)
    for si, shape in enumerate(textures):
        draw.text((si * tile_w + 6, 4), shape, fill=(255, 0, 255))
    img.save(SRC / "preview_creatures.png")
    print(f"wrote {(SRC / 'preview_creatures.png').relative_to(mf.ROOT)}")


def main():
    regenerate = "--regenerate" in sys.argv
    textures = {}
    for shape in SHAPES:
        depth = load_or_make(shape, regenerate)
        textures[shape] = (mf.make_diffuse(depth, "barefoot", 1.0, seed=201), mf.make_normal(depth))
        mf.write_dds(mf.OUT / f"creature_{shape}.dds", textures[shape][0])
        mf.write_dds(mf.OUT / f"creature_{shape}_n.dds", textures[shape][1])
    for old in mf.OUT.glob("creature_*.dds"):
        if old.stem.removesuffix("_n").removeprefix("creature_") not in SHAPES:
            old.unlink()
    print(f"wrote {2 * len(SHAPES)} DDS files to {mf.OUT.relative_to(mf.ROOT)}")
    make_preview(textures)


if __name__ == "__main__":
    main()
