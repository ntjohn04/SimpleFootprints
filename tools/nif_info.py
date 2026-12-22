"""Lists the blocks of a Skyrim SE NIF (20.2.0.7, BS version 100) from its header: index, type, size, offset.

Usage: python tools/nif_info.py <file.nif>
"""
import struct
import sys
from pathlib import Path


def read_header(data):
    end = data.index(b"\n") + 1
    pos = end
    version, endian, user_version, num_blocks = struct.unpack_from("<IBII", data, pos)
    pos += 13
    bs_version = struct.unpack_from("<I", data, pos)[0]
    pos += 4
    for _ in range(3 if bs_version > 130 or bs_version < 103 else 3):  # author, process script, export script
        n = data[pos]
        pos += 1 + n
    num_types = struct.unpack_from("<H", data, pos)[0]
    pos += 2
    types = []
    for _ in range(num_types):
        n = struct.unpack_from("<I", data, pos)[0]
        types.append(data[pos + 4:pos + 4 + n].decode())
        pos += 4 + n
    type_index = struct.unpack_from(f"<{num_blocks}H", data, pos)
    pos += 2 * num_blocks
    sizes = struct.unpack_from(f"<{num_blocks}I", data, pos)
    pos += 4 * num_blocks
    num_strings, _ = struct.unpack_from("<II", data, pos)
    pos += 8
    strings = []
    for _ in range(num_strings):
        n = struct.unpack_from("<I", data, pos)[0]
        strings.append(data[pos + 4:pos + 4 + n].decode("cp1252"))
        pos += 4 + n
    num_groups = struct.unpack_from("<I", data, pos)[0]
    pos += 4 + 4 * num_groups
    blocks = []
    offset = pos
    for i in range(num_blocks):
        blocks.append((i, types[type_index[i]], sizes[i], offset))
        offset += sizes[i]
    return dict(version=version, user_version=user_version, bs_version=bs_version, blocks=blocks, strings=strings,
                data_start=pos, end=offset, size=len(data))


def main():
    data = Path(sys.argv[1]).read_bytes()
    h = read_header(data)
    print(f"{sys.argv[1]}: version {h['version']:08X} user {h['user_version']} bs {h['bs_version']}, "
          f"{len(h['blocks'])} blocks, data ends at {h['end']} of {h['size']} bytes")
    print("strings:", h["strings"])
    for i, t, size, offset in h["blocks"]:
        print(f"  [{i:2}] {t:<36} {size:5} bytes @ {offset}")


if __name__ == "__main__":
    main()
