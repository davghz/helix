#!/var/jb/usr/bin/python3
"""Read one existing iOS tracev3 file and the Helix flight for the specified PID."""
import argparse
import ctypes
import hashlib
import json
from pathlib import Path
import re
import struct
from uuid import UUID


def denied_syscalls(trace, pid):
    # iOS stores the unified log in aligned chunks. A 0x600d chunkset is
    # compressed with Apple's framed LZ4. Match only the recorded PID and event.
    decode = ctypes.CDLL("/usr/lib/libcompression.dylib").compression_decode_buffer
    decode.restype = ctypes.c_size_t
    decode.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p,
                       ctypes.c_size_t, ctypes.c_void_p, ctypes.c_int]
    target = re.compile(rb"Sandbox: SpringBoard\(" + str(pid).encode() +
                        rb"\) deny\(1\) syscall-unix ([0-9]+)\x00")
    decoded = ctypes.create_string_buffer(1 << 20)
    with trace.open("rb") as stream:
        while header := stream.read(16):
            tag, _, size = struct.unpack("<IIQ", header)
            if tag != 0x600d:
                stream.seek((size + 7) & ~7, 1)
                continue
            block = stream.read(size)
            if len(block) != size:
                raise ValueError("incomplete tracev3 chunk")
            stream.seek((-size) & 7, 1)
            length = decode(decoded, len(decoded), block, len(block), None, 0x100)
            if not length or length == len(decoded):
                raise ValueError("could not decode complete LZ4 chunk")
            for match in target.finditer(decoded.raw[:length]):
                yield match.group(0)[:-1].decode(), int(match.group(1))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("trace", type=Path)
    parser.add_argument("pid", type=int)
    args = parser.parse_args()
    state = Path("/var/mobile/Library/Helix")
    for line in (state / "loader-mobile.log").read_text().splitlines():
        if f" pid={args.pid} image=SpringBoard " in line and " journal unavailable " in line:
            print(f"pid={args.pid}", line.split(" journal unavailable ", 1)[1])
    numbers = set()
    for event, number in denied_syscalls(args.trace, args.pid):
        print(event)
        numbers.add(number)
    if not numbers:
        raise SystemExit("No matching sandbox denial in the selected archive.")
    table = Path("/var/jb/usr/share/SDKs/iPhoneOS.sdk/usr/include/sys/syscall.h")
    for name, value in re.findall(r"^#define\s+(SYS_\w+)\s+(\d+)\s*$", table.read_text(), re.M):
        if int(value) in numbers:
            print(f"{table.name}: {name} = {value}")
    found = False
    for manifest in (state / "v3/flights").glob("*/intent.json"):
        raw = manifest.read_bytes()
        flight = json.loads(raw)
        if flight["pid"] != args.pid or flight["image"] != "SpringBoard":
            continue
        found = True
        print(f"launch={manifest.parent.name} pid={flight['pid']} executable={flight['executablePath']}")
        print("files=" + ",".join(sorted(f.name for f in manifest.parent.iterdir())))
        first = (manifest.parent / "00000000000000000001.bin").read_bytes()
        magic, schema, size, sequence, phase = struct.unpack_from("<4sHHQI", first)
        print(f"magic={magic.decode()} schema={schema} bytes={size} sequence={sequence} phase={phase}")
        if (len(first) != 160 or struct.unpack_from("<I", first, 24)[0] != args.pid or
                first[72:88] != UUID(manifest.parent.name).bytes or
                first[128:] != hashlib.sha256(raw).digest()):
            raise ValueError("first flight record does not match this launch manifest")
        print("record PID, launch UUID and SHA-256 match the manifest")
    if not found:
        raise SystemExit("No corresponding launch manifest in the installed flight directory.")


if __name__ == "__main__":
    main()
