#!/var/jb/usr/bin/python3
"""Offline frame reconstruction and rejection cases using an owned spool."""
import fcntl
import hashlib
import json
from pathlib import Path
import struct
import sys
import tempfile
from uuid import UUID, uuid4

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from Tools.read_gui_flights import NO_INDEX, read_gui_flights, scan
from test_loader import check


def test_reader(state):
    launch, epoch, image = (uuid4() for _ in range(3))
    # Embedded frame magic is legal in a binary UUID.
    boot = UUID(bytes=struct.pack("<4sHH", b"HXFL", 2, 160) + uuid4().bytes[8:])
    manifest = {"schema": 1, "launchUUID": str(launch), "bootUUID": str(boot), "policyEpoch": str(epoch),
                "pid": 37, "processStartUsec": 911, "image": "Fixture", "bundleID": "test.Fixture",
                "loaderPath": "/Fixture/Loader", "executablePath": "/Fixture/App",
                "candidates": [{"index": 0, "accepted": True, "stem": "Fixture", "reason": "accepted",
                                "partnerPath": "/Fixture/A", "plistPath": "/Fixture/P", "uuid": str(image)}]}
    raw = json.dumps(manifest).encode()
    error = b"missing dependency"

    def chunks(seq, data):
        result = []
        for offset in range(0, len(data), 120):
            header = struct.pack("<4sHHQ16sII", b"HXJD", 1, 160, seq, launch.bytes, len(data), offset)
            result.append(header + data[offset:offset+120].ljust(120, b"\x00"))
        return result

    def phase(seq, kind, index, result):
        header = struct.pack("<4sHHQIIIIQQQ", b"HXFL", 2, 160, seq, kind, index, 37, 0, 911, seq, 5)
        ident = boot.bytes + launch.bytes + epoch.bytes + (image.bytes if index == 0 else bytes(16))
        return header + ident + struct.pack("<iI", result, 0) + hashlib.sha256(raw).digest()

    prepared = phase(1, 1, NO_INDEX, 0)
    begin = phase(2, 2, 0, 0)
    failed = phase(3, 4, 0, -1)
    first = b"".join(chunks(1, raw)) + prepared + begin
    last = b"".join(chunks(3, error)) + failed
    prev = state / "gui-flight.spool.1"
    curr = state / "gui-flight.spool"
    prev.write_bytes(first)
    curr.write_bytes(first + last)
    with curr.open("rb") as rotating:
        fcntl.flock(rotating, fcntl.LOCK_EX)
        try:
            read_gui_flights(state)
        except BlockingIOError:
            check("reader returns busy during an exclusive rotation", True)
        else:
            raise AssertionError("reader failed to take the rotation lock")
    flight = read_gui_flights(state)[str(launch)]
    check("reader merges identical frames across rotation and binds dyld detail to FAILED",
          flight.manifest == manifest and flight.records == [prepared, begin, failed] and flight.errors == {3: error})
    prev.write_bytes(b"")
    curr.write_bytes(first[:77] + first + last + b"HXF")
    flights, rejected, skipped = scan(state)
    check("reader skips torn appends and recovers the following complete frames",
          flights[str(launch)].records == flight.records and rejected == 0 and skipped == 80)
    for label, tail in (("orphan detail", last[:-160]), ("torn detail", last[:77])):
        curr.write_bytes(first + tail)
        prefix = read_gui_flights(state)[str(launch)]
        check("reader marks " + label + " without assigning a failure or crash",
              prefix.records == [prepared, begin] and not prefix.errors and prefix.incomplete_tail)
    for label, wire in (
        ("conflicting duplicate", first + last + phase(3, 4, 0, 9)),
        ("missing manifest fragment", first[160:] + last),
        ("invalid manifest hash", first[:-1] + bytes([first[-1] ^ 1]) + last),
        ("missing transition", first[:-160] + last),
        ("unbound dyld detail", first + b"".join(chunks(4, error))),
        ("unbound candidate", first[:-160] + phase(2, 2, 1, 0)),
    ):
        curr.write_bytes(wire)
        check("reader rejects " + label, scan(state)[:2] == ({}, 1))


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=ROOT) as temp:
        test_reader(Path(temp))
