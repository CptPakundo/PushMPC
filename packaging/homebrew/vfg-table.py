# SPDX-License-Identifier: GPL-3.0-or-later
# VFG-EMA's weight table (Experimental on the Mac) from NVIDIA's frame-generation library: the same cut as
# pmml_cli vfg-weights --extract (pmml/src/vfg_ema.cpp vfgEmaTableExtent), for the Homebrew formula, which has no pmml_cli.
#   python3 -I vfg-table.py LIB OUT      writes the table alone to OUT, prints its size and SHA-256
import hashlib, os, struct, sys


def table_at(data, h):
    """the table's end for the candidate header at h, or an error string"""
    if len(data) - h < 16:
        return None, "no FGXEMA32 table in the file"
    version, count = struct.unpack_from("<II", data, h + 8)
    if version != 1 or count == 0 or count > 4096:
        return None, "unsupported FGXEMA32 header"
    pos = h + 16
    for _ in range(count):
        if len(data) - pos < 84:
            return None, "truncated FGXEMA32 tensor header"
        name_len = struct.unpack_from("<I", data, pos)[0]
        nbytes = struct.unpack_from("<Q", data, pos + 76)[0]
        pos += 84
        if name_len == 0 or name_len > 512 or name_len > len(data) - pos or nbytes > len(data) - pos - name_len:
            return None, "malformed FGXEMA32 tensor entry"
        pos += name_len + nbytes
    return pos, None


def extent(data):
    # every occurrence of the magic is tried: NVIDIA's Linux library also holds it as a code immediate before the table
    first = None
    h = data.find(b"FGXEMA32")
    while h >= 0:
        end, err = table_at(data, h)
        if end is not None:
            return h, end
        first = first or err
        h = data.find(b"FGXEMA32", h + 1)
    sys.exit(first or "no FGXEMA32 table in the file")


def main():
    if len(sys.argv) != 3:
        sys.exit("usage: vfg-table.py LIB OUT")
    with open(sys.argv[1], "rb") as f:
        data = f.read()
    b, e = extent(data)
    os.makedirs(os.path.dirname(os.path.abspath(sys.argv[2])), exist_ok=True)
    tmp = sys.argv[2] + ".tmp"
    with open(tmp, "wb") as f:
        f.write(data[b:e])
    os.replace(tmp, sys.argv[2])
    print("VFG-EMA table %d bytes, sha256 %s -> %s" % (e - b, hashlib.sha256(data[b:e]).hexdigest(), sys.argv[2]))


if __name__ == "__main__":
    main()
