"""Read-only extraction of single files from a Skyrim SE BSA (version 105) archive.

Usage: python tools/bsa_extract.py <archive.bsa> <path inside archive> <output file>
       python tools/bsa_extract.py <archive.bsa> --list <substring>
Example: python tools/bsa_extract.py "...\\Skyrim - Meshes1.bsa" meshes\\effects\\impacteffects\\impactarrowwood.nif ref\\x.nif
The archive is only opened for reading.
"""
import struct
import sys
from pathlib import Path

import lz4.frame


def read_index(f):
    magic, version, _, flags, folder_count, file_count, _, _, _, _ = struct.unpack("<4sIIIIIIIHH", f.read(36))
    if magic != b"BSA\0" or version != 105:
        raise SystemExit(f"not an SSE BSA (magic {magic}, version {version})")
    folders = [struct.unpack("<QIIQ", f.read(24)) for _ in range(folder_count)]
    entries = []  # (folder name, file size field, offset)
    for _, count, _, _ in folders:
        name_len = f.read(1)[0]
        folder = f.read(name_len)[:-1].decode("cp1252")
        for _ in range(count):
            _, size, offset = struct.unpack("<QII", f.read(16))
            entries.append((folder, size, offset))
    raw = b""
    while raw.count(b"\0") < file_count:
        chunk = f.read(65536)
        if not chunk:
            break
        raw += chunk
    file_names = raw.split(b"\0")[:file_count]
    index = {}
    for (folder, size, offset), name in zip(entries, file_names):
        index[f"{folder}\\{name.decode('cp1252')}".lower()] = (size, offset)
    return flags, index


def extract(f, flags, size, offset):
    compressed = bool(flags & 0x4) != bool(size & 0x40000000)
    size &= 0x3FFFFFFF
    f.seek(offset)
    if flags & 0x100:  # file names embedded before data
        skip = f.read(1)[0]
        f.read(skip)
        size -= skip + 1
    if compressed:
        original = struct.unpack("<I", f.read(4))[0]
        data = lz4.frame.decompress(f.read(size - 4))
        assert len(data) == original, (len(data), original)
        return data
    return f.read(size)


def main():
    archive = Path(sys.argv[1])
    with archive.open("rb") as f:
        flags, index = read_index(f)
        if sys.argv[2] == "--list":
            for path in sorted(p for p in index if sys.argv[3].lower() in p):
                print(path)
            return
        key = sys.argv[2].lower().replace("/", "\\")
        if key not in index:
            raise SystemExit(f"{key} not found in {archive.name}")
        data = extract(f, flags, *index[key])
    out = Path(sys.argv[3])
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(data)
    print(f"extracted {key} ({len(data)} bytes) -> {out}")


if __name__ == "__main__":
    main()
