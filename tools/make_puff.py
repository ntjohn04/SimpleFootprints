"""Builds the footstep puff models from vanilla ImpactArrowWood.nif (read from the game's own archive).

Keeps only its ground-dust particle system: the debris-bits and wood-chip systems are detached from the root
(their child links set to none; no other structural change). The puff settings below are then baked into:

    data/Meshes/SimpleFootprints/puffs/<surface>_<state>_<N>.nif   COPIES per surface and movement state
    src/PuffData.h                                                 file names and lifetimes, for the plugin

Each puff's look is fixed in its file (the impact route gives the plugin no handle on the puff it plays, and editing
a loaded model breaks spawning). The engine already randomises every particle's speed, angle, size and life within
the ranges below; the COPIES only add per-step variety in particle count and opacity, which a file can't randomise.

Usage: .venv/Scripts/python.exe tools/make_puff.py ["<Skyrim Data folder>"]
"""
import math
import struct
import subprocess
import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
import nif_info  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
VANILLA = ROOT / "ref" / "vanilla" / "impactarrowwood.nif"
OUT = ROOT / "data" / "Meshes" / "SimpleFootprints"
DEFAULT_DATA = Path(r"C:\Program Files (x86)\Steam\steamapps\common\Skyrim Special Edition\Data")
KEEP = "GroundDust02-Emitter"

COPIES = 2  # per surface and state: the low and high end of the count and opacity ranges, picked at random per step

# Tuned in game. Ranges are (min, max); count and opacity are picked per puff (spread over the copies), the rest per
# particle by the engine (centre +- half range).
STATES = {
    "walk":   dict(count=(2, 3), speed=(0, 5),   up=(0, 25),  spread=80,  size=(35, 40),  life=(0.75, 1.75), opacity=(0.15, 0.25)),
    "run":    dict(count=(3, 4), speed=(25, 50), up=(5, 20),  spread=100, size=(35, 50),  life=(0.75, 1.75), opacity=(0.15, 0.30)),
    "sprint": dict(count=(4, 6), speed=(60, 90), up=(20, 60), spread=160, size=(50, 100), life=(1.5, 2.5),   opacity=(0.20, 0.35)),
}
SURFACES = {"snow": (135, 145, 158), "ash": (132, 125, 122)}  # colours, 0-255 (scene lighting tints them further)
HOLD = 0.1      # fraction of life at full opacity before fading out
STRENGTH = 1.0  # opacity multiplier

f32 = np.float32


def ensure_vanilla(data_dir):
    if VANILLA.exists():
        return
    for archive in ("Skyrim - Meshes0.bsa", "Skyrim - Meshes1.bsa"):
        result = subprocess.run([sys.executable, "-I", str(Path(__file__).parent / "bsa_extract.py"), str(data_dir / archive),
                                 r"meshes\effects\impacteffects\impactarrowwood.nif", str(VANILLA)])
        if result.returncode == 0:
            return
    raise SystemExit("could not extract impactarrowwood.nif from the vanilla archives")


def node_children_offset(data, block_offset):
    """Offset of a NiNode's children count (Skyrim SE layout)."""
    o = block_offset + 4                                   # name
    extra = struct.unpack_from("<I", data, o)[0]
    o += 4 + 4 * extra + 4 + 4                             # extra data refs, controller, flags
    o += 12 + 36 + 4 + 4                                   # translation, rotation, scale, collision
    return o


def build_puff():
    data = bytearray(VANILLA.read_bytes())
    header = nif_info.read_header(bytes(data))
    blocks, strings = header["blocks"], header["strings"]
    o = node_children_offset(data, blocks[0][3])
    for k in range(struct.unpack_from("<I", data, o)[0]):
        ref = struct.unpack_from("<i", data, o + 4 + 4 * k)[0]
        if ref < 0:
            continue
        name_index = struct.unpack_from("<i", data, blocks[ref][3])[0]
        name = strings[name_index] if name_index >= 0 else ""
        if name.endswith("-Emitter") and name != KEEP:
            struct.pack_into("<i", data, o + 4 + 4 * k, -1)  # detach this particle system
    return bytes(data)


def field_offsets(puff):
    """Byte offsets of the values patched, all in the ground-dust system (the first of each block type)."""
    blocks = nif_info.read_header(puff)["blocks"]
    first = lambda kind: next(b[3] for b in blocks if b[1] == kind)
    modifier_fields = 13                                   # NiPSysModifier: name, order, target, active
    emitter = first("NiPSysCylinderEmitter") + modifier_fields
    colors = first("BSPSysSimpleColorModifier") + modifier_fields
    rate = first("NiFloatInterpolator")
    # BSEffectShaderProperty: name, extra data refs, controller, flags1, flags2, uv offset/scale, texture, then
    # texture clamp mode and lighting influence bytes.
    o = first("BSEffectShaderProperty") + 4
    o += 4 + 4 * struct.unpack_from("<I", puff, o)[0] + 4
    shader_flags = o
    o += 8 + 16
    o += 4 + struct.unpack_from("<I", puff, o)[0]
    lighting_influence = o + 1
    assert struct.unpack_from("<II", puff, shader_flags) == (0xC0000000, 0x00000020), "unexpected shader flags"
    assert abs(struct.unpack_from("<f", puff, emitter)[0] - 9.0) < 1e-4, "unexpected emitter values"
    assert abs(struct.unpack_from("<f", puff, rate)[0] - 60.0) < 1e-4, "unexpected birth rate"
    return dict(kEmitter=emitter, kColorModifier=colors, kBirthRate=rate, kShaderFlags=shader_flags,
                kLightingInfluence=lighting_influence, kFileSize=len(puff))


# ---- patching ------------------------------------------------------------------------------------------------------

PI = f32(math.pi)


def rad(degrees):
    return f32(degrees) * PI / f32(180.0)


def mid(r):
    return f32(0.5) * (f32(r[0]) + f32(r[1]))


def half(r):
    return f32(0.5) * (f32(r[1]) - f32(r[0]))


def per_copy(state, copy, strength):
    """Count and opacity of one copy: two different fixed permutations spread them evenly over their ranges."""
    tc = f32((copy * 7) % COPIES) / f32(COPIES - 1)
    to = f32((copy * 13) % COPIES) / f32(COPIES - 1)
    lo, hi = state["count"]
    count = int(np.floor(f32(lo) + tc * f32(hi - lo) + f32(0.5)))
    olo, ohi = state["opacity"]
    opacity = min((f32(olo) + to * (f32(ohi) - f32(olo))) * f32(strength), f32(1.0))
    return count, opacity


def patch(raw, offsets, state, color255, copy, strength):
    data = bytearray(raw)

    def put(offset, values):
        for v in values:
            struct.pack_into("<f", data, offset, f32(v))
            offset += 4

    put(offsets["kEmitter"], [mid(state["speed"]), half(state["speed"]),
                              rad(f32(90.0) - mid(state["up"])), rad(half(state["up"])),
                              f32(0.0), rad(state["spread"])])
    put(offsets["kEmitter"] + 40, [mid(state["size"]), half(state["size"]), mid(state["life"]), half(state["life"])])
    c = [f32(v) / f32(255.0) for v in color255]
    count, opacity = per_copy(state, copy, strength)
    put(offsets["kColorModifier"] + 8, [0.0, 0.0, HOLD, 1.0])
    put(offsets["kColorModifier"] + 24, [c[0], c[1], c[2], 0.0,
                                         c[0], c[1], c[2], opacity,
                                         min(c[0] * f32(1.08), f32(1.0)), min(c[1] * f32(1.08), f32(1.0)), min(c[2] * f32(1.08), f32(1.0)), 0.0])
    put(offsets["kBirthRate"], [(f32(count) + f32(0.5)) / (f32(1.0) / f32(15.0))])
    # Lit like vanilla outdoor ambient effects (blowing snow, fog): Effect Lighting + External Emittance.
    flags1, flags2 = struct.unpack_from("<II", data, offsets["kShaderFlags"])
    struct.pack_into("<II", data, offsets["kShaderFlags"], flags1 | (1 << 29), flags2 | (1 << 30))
    data[offsets["kLightingInfluence"]] = 255
    return bytes(data)


# ---- outputs ---------------------------------------------------------------------------------------------------------

def cpp_float(v):
    text = f"{float(v):g}"
    return (text if "." in text or "e" in text else text + ".0") + "f"


def write_header():
    lines = [
        "#pragma once",
        "",
        "// Generated by tools/make_puff.py: the baked puff files. Edit the script, not this.",
        "namespace PuffData",
        "{",
        f"\tinline constexpr int kCopies = {COPIES};  // files per surface and state (per-step variety)",
        "",
        "\tstruct State",
        "\t{",
        "\t\tconst char* name;",
        "\t\tfloat       maxLife;  // seconds",
        "\t};",
        "\tinline constexpr State kStates[]{",
    ]
    for name, state in STATES.items():
        lines.append(f"\t\t{{ \"{name}\", {cpp_float(state['life'][1])} }},")
    lines += ["\t};", "", "\tinline constexpr const char* kSurfaces[]{ " + ", ".join(f'"{name}"' for name in SURFACES) + " };", "}", ""]
    (ROOT / "src" / "PuffData.h").write_text("\n".join(lines))


def main():
    data_dir = Path(sys.argv[1]) if len(sys.argv) > 1 else DEFAULT_DATA
    ensure_vanilla(data_dir)
    raw = build_puff()
    offsets = field_offsets(raw)
    for old in OUT.rglob("*.nif"):
        old.unlink()
    for folder in sorted((p for p in OUT.rglob("*") if p.is_dir()), key=lambda p: len(p.parts), reverse=True):
        if not any(folder.iterdir()):
            folder.rmdir()
    folder = OUT / "puffs"
    folder.mkdir(parents=True, exist_ok=True)
    files = 0
    for surface, color in SURFACES.items():
        for state_name, state in STATES.items():
            for copy in range(COPIES):
                (folder / f"{surface}_{state_name}_{copy}.nif").write_bytes(patch(raw, offsets, state, color, copy, STRENGTH))
                files += 1
    write_header()
    print(f"wrote {files} puff models and src/PuffData.h")


if __name__ == "__main__":
    main()
