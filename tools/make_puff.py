"""Builds the footstep puff models from vanilla ImpactArrowWood.nif (read from the game's own archive).

Keeps only its ground-dust particle system: the debris-bits and wood-chip systems are detached from the root
(their child links set to none; no other structural change). Every particle setting is then tuned live by the
plugin on the loaded model, so the copies here are identical:
    data/Meshes/SimpleFootprints/puff_<surface>_<n>.nif   (one template per surface, COPIES files each)

Usage: .venv/Scripts/python.exe tools/make_puff.py ["<Skyrim Data folder>"]
"""
import struct
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import nif_info  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
VANILLA = ROOT / "ref" / "vanilla" / "impactarrowwood.nif"
OUT = ROOT / "data" / "Meshes" / "SimpleFootprints"
DEFAULT_DATA = Path(r"C:\Program Files (x86)\Steam\steamapps\common\Skyrim Special Edition\Data")
SURFACES = ("snow", "mud", "dirt", "sand", "gravel", "grass", "ash")  # Settings::Surface order
COPIES = 4
KEEP = "GroundDust02-Emitter"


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
    root = blocks[0]
    o = node_children_offset(data, root[3])
    count = struct.unpack_from("<I", data, o)[0]
    kept = []
    for k in range(count):
        ref = struct.unpack_from("<i", data, o + 4 + 4 * k)[0]
        if ref < 0:
            continue
        name_index = struct.unpack_from("<i", data, blocks[ref][3])[0]
        name = strings[name_index] if name_index >= 0 else ""
        is_emitter_node = name.endswith("-Emitter")
        if is_emitter_node and name != KEEP:
            struct.pack_into("<i", data, o + 4 + 4 * k, -1)  # detach this particle system
        else:
            kept.append(name)
    print(f"root children kept: {kept}")
    return bytes(data)


def main():
    data_dir = Path(sys.argv[1]) if len(sys.argv) > 1 else DEFAULT_DATA
    ensure_vanilla(data_dir)
    puff = build_puff()
    OUT.mkdir(parents=True, exist_ok=True)
    for old in OUT.glob("puff_*.nif"):
        old.unlink()
    for surface in SURFACES:
        for n in range(COPIES):
            (OUT / f"puff_{surface}_{n}.nif").write_bytes(puff)
    # Debug controls for the lab (never edited by the plugin): the stripped model and the untouched vanilla file.
    for name in ("puff_raw", "puff_test_a", "puff_test_b"):
        (OUT / f"{name}.nif").write_bytes(puff)
    (OUT / "vanilla_copy.nif").write_bytes(VANILLA.read_bytes())
    print(f"wrote {len(SURFACES) * COPIES} puff models + 2 controls to {OUT.relative_to(ROOT)}")


if __name__ == "__main__":
    main()
