#!/var/jb/usr/bin/python3
"""Print a few local (non-exported) code symbols of the shared-cache image at
cache offset argv[1] (hex, from `hxhooktest --cf-offset`), read from the
cache's .symbols file. The device test then checks that MSFindSymbol resolves
each one to an LC_FUNCTION_STARTS entry of that image, which is independent of
this parse."""
import mmap
import struct
import sys

PATH = "/System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64.symbols"
want = int(sys.argv[1], 16)
count = int(sys.argv[2]) if len(sys.argv) > 2 else 6

with open(PATH, "rb") as f:
    whole = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
lso, lss = struct.unpack_from("<QQ", whole, 0x48)
noff, ncount, soff, ssize, eoff, ecount = struct.unpack_from("<6I", whole, lso)

for e in range(ecount):
    offset, start, n = struct.unpack_from("<QII", whole, lso + eoff + 16 * e)
    if offset != want:
        continue
    names = []
    for i in range(start, start + n):
        strx, ntype, nsect, _, _ = struct.unpack_from("<IBBHQ", whole, lso + noff + 16 * i)
        if ntype & 0xE0 or (ntype & 0x0E) != 0x0E or nsect != 1:
            continue
        p = lso + soff + strx
        s = whole[p:whole.find(b"\0", p)]
        if s.startswith(b"_") and b"." not in s:
            names.append(s.decode())
    step = max(1, len(names) // count)
    print(" ".join(names[::step][:count]))
    break
