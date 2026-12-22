"""Builds the footstep puff models from vanilla ImpactArrowWood.nif (read from the game's own archive).

Keeps only its ground-dust particle system: the debris-bits and wood-chip systems are detached from the root
(their child links set to none; no other structural change). The puff settings below are then written into copies:

    data/Meshes/SimpleFootprints/puff_raw.nif                         the stripped model (the plugin's template)
    data/Meshes/SimpleFootprints/puffs/g<G>/<surface>_<state>_<NN>.nif  baked puffs, COPIES per surface and state
    src/PuffData.h                                                    the same settings and byte offsets, for the plugin

Why so many files:
  * the engine runs only one puff per model file at a time, so each surface and state has COPIES identical files;
  * the game only finds model files that existed when it started, and keeps loaded models cached, so a colour change
    in the menu is written into the next of GENERATIONS spare sets (the plugin rewrites them; never new names).
The plugin patches the same values (src/Particles.cpp Patched) in the same float32 order as patch() here, so with
default settings it finds the shipped files already right and writes nothing.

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

COPIES = 20       # = the plugin's kMaxAlive: puffs alive at once
GENERATIONS = 3   # file sets: the active one plus spares for colour changes made in game

# Tuned in game. Ranges are (min, max); count and opacity are picked per puff (spread over the copies), the rest per
# particle by the engine (centre +- half range).
STATES = {
    "walk":   dict(count=(2, 3), speed=(0, 5),   up=(0, 25),  spread=80,  size=(35, 40),  life=(0.75, 1.75), opacity=(0.15, 0.25)),
    "run":    dict(count=(3, 4), speed=(25, 50), up=(5, 20),  spread=100, size=(35, 50),  life=(0.75, 1.75), opacity=(0.15, 0.30)),
    "sprint": dict(count=(4, 6), speed=(60, 90), up=(20, 60), spread=160, size=(50, 100), life=(1.5, 2.5),   opacity=(0.20, 0.35)),
}
SURFACES = {"snow": (135, 145, 158), "ash": (132, 125, 122)}  # default colours, 0-255
HOLD = 0.1         # fraction of life at full opacity before fading out
STRENGTH = 1.0     # default opacity multiplier (menu: Puff strength)
YAW_JITTER = 15.0  # unused by the impact route; kept for reference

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


# ---- patching: mirrors Particles.cpp Patched() operation by operation in float32 -----------------------------------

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


def write_header(offsets):
    def r(pair, fmt=None):
        return "{ " + ", ".join(str(v) if fmt == "int" else cpp_float(v) for v in pair) + " }"

    lines = [
        "#pragma once",
        "",
        "// Generated by tools/make_puff.py: puff settings and where they sit in puff_raw.nif. Edit the script, not this.",
        "namespace PuffData",
        "{",
        "\t// Byte offsets in puff_raw.nif (ground-dust system).",
        f"\tinline constexpr std::size_t kEmitter = {offsets['kEmitter']};  // NiPSysEmitter: speed, speedVar, declination, declVar, planar, planarVar, color[4], radius, radiusVar, life, lifeVar",
        f"\tinline constexpr std::size_t kColorModifier = {offsets['kColorModifier']};  // BSPSysSimpleColorModifier: fadeIn, fadeOut, color1End, color2Start, color2End, color3Start, colors[3][4]",
        f"\tinline constexpr std::size_t kBirthRate = {offsets['kBirthRate']};  // emitter controller birth rate (particles/s while active for 1/15 s)",
        f"\tinline constexpr std::size_t kShaderFlags = {offsets['kShaderFlags']};  // BSEffectShaderProperty flags1, flags2",
        f"\tinline constexpr std::size_t kLightingInfluence = {offsets['kLightingInfluence']};  // BSEffectShaderProperty lighting influence (u8)",
        f"\tinline constexpr std::size_t kFileSize = {offsets['kFileSize']};",
        "",
        f"\tinline constexpr int   kCopies = {COPIES};",
        f"\tinline constexpr int   kGenerations = {GENERATIONS};",
        f"\tinline constexpr float kHold = {cpp_float(HOLD)};",
        f"\tinline constexpr float kDefaultStrength = {cpp_float(STRENGTH)};",
        "",
        "\tstruct State",
        "\t{",
        "\t\tconst char* name;",
        "\t\tint         count[2];",
        "\t\tfloat       speed[2], up[2], spread, size[2], life[2], opacity[2];",
        "\t};",
        "\tinline constexpr State kStates[]{",
    ]
    for name, s in STATES.items():
        lines.append(f"\t\t{{ \"{name}\", {r(s['count'], 'int')}, {r(s['speed'])}, {r(s['up'])}, {cpp_float(s['spread'])}, {r(s['size'])}, {r(s['life'])}, {r(s['opacity'])} }},")
    lines += ["\t};", "", "\tstruct Surface", "\t{", "\t\tconst char* name;", "\t\tint         color[3];  // default, 0-255", "\t};",
              "\tinline constexpr Surface kSurfaces[]{"]
    for name, color in SURFACES.items():
        lines.append(f"\t\t{{ \"{name}\", {{ {color[0]}, {color[1]}, {color[2]} }} }},")
    lines += ["\t};", "}", ""]
    (ROOT / "src" / "PuffData.h").write_text("\n".join(lines))


def main():
    data_dir = Path(sys.argv[1]) if len(sys.argv) > 1 else DEFAULT_DATA
    ensure_vanilla(data_dir)
    raw = build_puff()
    offsets = field_offsets(raw)
    for old in list(OUT.glob("*.nif")) + list(OUT.glob("lab/*.nif")) + list(OUT.glob("puffs/*/*.nif")):
        old.unlink()
    for empty in (OUT / "lab",):
        if empty.exists() and not any(empty.iterdir()):
            empty.rmdir()
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / "puff_raw.nif").write_bytes(raw)
    files = 0
    for g in range(GENERATIONS):
        folder = OUT / "puffs" / f"g{g}"
        folder.mkdir(parents=True, exist_ok=True)
        for surface, color in SURFACES.items():
            for state_name, state in STATES.items():
                for copy in range(COPIES):
                    (folder / f"{surface}_{state_name}_{copy:02}.nif").write_bytes(patch(raw, offsets, state, color, copy, STRENGTH))
                    files += 1
    write_header(offsets)
    print(f"wrote puff_raw.nif, {files} puff models ({GENERATIONS} sets) and src/PuffData.h")


if __name__ == "__main__":
    main()
