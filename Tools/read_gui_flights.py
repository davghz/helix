#!/var/jb/usr/bin/python3
"""Read GUI flight evidence from the two retained Helix spool files."""
import argparse
from collections import defaultdict
from contextlib import nullcontext
from dataclasses import dataclass, field
import fcntl
import hashlib
import json
import os
from pathlib import Path
import re
import stat
import struct
from uuid import UUID

SIZE = 160
PAYLOAD = 120
# The production observer rotates at 4 MiB. Allow concurrent writers to
# overshoot, but never read an unbounded file or allocate a declared length.
FILE_LIMIT = 8 * 1024 * 1024
FRAME_HEADERS = (struct.pack("<4sHH", b"HXFL", 2, SIZE), struct.pack("<4sHH", b"HXJD", 1, SIZE))
HEADER = re.compile(b"|".join(map(re.escape, FRAME_HEADERS)))
PHASES = {1: "PREPARED", 2: "BEGIN", 3: "RETURNED", 4: "FAILED", 5: "PARTIAL"}
NO_INDEX = 0xffffffff
ZERO_UUID = bytes(16)


@dataclass
class GUIFlight:
    manifest: dict
    records: list
    errors: dict
    incomplete_tail: bool


@dataclass
class Frames:
    records: dict = field(default_factory=dict)
    chunks: dict = field(default_factory=lambda: defaultdict(dict))
    conflict: bool = False
    torn_sequence: int = 0

    def add(self, frame):
        seq, = struct.unpack_from("<Q", frame, 8)
        if frame[:4] == b"HXJD":
            total, offset = struct.unpack_from("<II", frame, 32)
            max_length = FILE_LIMIT if seq == 1 else 4096
            if not 0 <= offset < total <= max_length or offset % PAYLOAD:
                self.conflict = True
                return
            items, key = self.chunks[seq], offset
        else:
            items, key = self.records, seq
        if items.setdefault(key, frame) != frame:
            self.conflict = True

    def data(self, seq):
        chunks = self.chunks[seq]
        length, = struct.unpack_from("<I", chunks.get(0, b""), 32)
        if len(chunks) != (length + PAYLOAD - 1) // PAYLOAD:
            raise ValueError("incomplete chunks")
        pieces = []
        for offset in range(0, length, PAYLOAD):
            frame = chunks[offset]
            end = 40 + min(PAYLOAD, length - offset)
            if int.from_bytes(frame[32:36], "little") != length or any(frame[end:]):
                raise ValueError("invalid chunk length or padding")
            pieces.append(frame[40:end])
        return b"".join(pieces)


def unique_fields(pairs):
    values = dict(pairs)
    if len(values) != len(pairs):
        raise ValueError("duplicate JSON field")
    return values


def decode(launch, frames):
    if frames.conflict or 1 not in frames.records or 1 not in frames.chunks:
        raise ValueError("missing or conflicting frames")
    raw = frames.data(1)
    digest = hashlib.sha256(raw).digest()
    manifest = json.loads(raw.decode("utf-8"), object_pairs_hook=unique_fields)
    if (not isinstance(manifest, dict) or type(manifest["schema"]) is not int or
            manifest["schema"] != 1 or type(manifest["pid"]) is not int or
            type(manifest["processStartUsec"]) is not int or
            manifest["launchUUID"] != str(UUID(bytes=launch))):
        raise ValueError("manifest identity mismatch")
    candidates = manifest["candidates"]
    if not isinstance(candidates, list) or not candidates:
        raise ValueError("invalid candidate table")
    for i, candidate in enumerate(candidates):
        if (not isinstance(candidate, dict) or type(candidate["index"]) is not int or
                candidate["index"] != i or type(candidate["accepted"]) is not bool or
                not all(isinstance(candidate[key], str) for key in
                        ("stem", "plistPath", "partnerPath", "reason"))):
            raise ValueError("invalid candidate")
    boot = UUID(manifest["bootUUID"]).bytes
    epoch = UUID(manifest["policyEpoch"]).bytes
    records, errors = [], {}
    active, last, stopped = None, -1, False
    expected_flags, = struct.unpack_from("<I", frames.records[1], 28)
    for expected, seq in enumerate(sorted(frames.records), 1):
        frame = frames.records[seq]
        phase, index, pid, flags, start = struct.unpack_from("<IIIIQ", frame, 16)
        if (seq != expected or flags not in (0, 1) or flags != expected_flags or
                frame[128:] != digest or frame[56:72] != boot or frame[88:104] != epoch or
                pid != manifest["pid"] or pid < 1 or start != manifest["processStartUsec"] or
                (flags == 0 and (not start or boot == ZERO_UUID)) or any(frame[124:128])):
            raise ValueError("sequence or manifest binding mismatch")
        if (seq == 1) != (phase == 1) or phase not in PHASES or stopped:
            raise ValueError("invalid transition")
        result, = struct.unpack_from("<i", frame, 120)
        if (phase in (1, 2, 3) and result != 0) or (phase == 4 and result == 0):
            raise ValueError("invalid result for phase")
        candidate = None if index == NO_INDEX else candidates[index]
        uuid = ZERO_UUID
        if candidate is not None and "uuid" in candidate:
            uuid = UUID(candidate["uuid"]).bytes
        if frame[104:120] != uuid:
            raise ValueError("candidate identity mismatch")
        if phase == 1 and index != NO_INDEX:
            raise ValueError("invalid PREPARED candidate")
        if phase == 2:
            if active is not None or index <= last or candidate is None or not candidate["accepted"]:
                raise ValueError("invalid BEGIN")
            active = index
        if phase in (3, 4):
            if active != index:
                raise ValueError("outcome without matching BEGIN")
            active, last = None, index
            if phase == 4:
                errors[seq] = frames.data(seq)
        if phase == 5:
            stopped = True
        records.append(frame)
    unbound = set(frames.chunks).difference({1, *errors})
    # FAILED detail is appended before its commit frame. A write failure or
    # exit can leave chunks without that commit. Keep the acknowledged prefix
    # and explicitly flag it; the bytes cannot establish a failure or crash.
    if unbound and (unbound != {len(records) + 1} or active is None or stopped):
        raise ValueError("unbound data")
    incomplete_tail = bool(unbound) or frames.torn_sequence > len(records)
    return GUIFlight(manifest, records, errors, incomplete_tail)


def open_spool(path):
    try:
        fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
    except FileNotFoundError:
        return nullcontext(None)
    return os.fdopen(fd, "rb")


def snapshot(stream):
    if stream is None:
        return b""
    info = os.fstat(stream.fileno())
    if not stat.S_ISREG(info.st_mode) or info.st_size > FILE_LIMIT:
        raise ValueError("invalid or oversized GUI spool file")
    return stream.read(info.st_size)


def scan(state):
    groups = defaultdict(Frames)
    rejected = skipped_bytes = 0
    # Rotation replaces the backup and truncates current under an exclusive
    # lock on the stable current inode. Take a shared lock for both snapshots.
    # An active rotation returns EWOULDBLOCK, and ordinary appenders can run.
    with open_spool(state / "gui-flight.spool") as current:
        if current is not None:
            fcntl.flock(current, fcntl.LOCK_SH | fcntl.LOCK_NB)
        with open_spool(state / "gui-flight.spool.1") as previous:
            snapshots = (snapshot(previous), snapshot(current))
    for data in snapshots:
        pos = 0
        while pos < len(data):
            match = HEADER.search(data, pos)
            if not match:
                skipped_bytes += len(data) - pos
                break
            start = match.start()
            skipped_bytes += start - pos
            # A short append can be followed immediately by another writer's
            # frame, even when the torn frame's entire header was written.
            boundary = start + SIZE
            following = data[boundary:boundary + 8]
            # UUIDs and digests are arbitrary binary data. Prefer a complete
            # frame on a known boundary over a magic string inside its payload.
            aligned = boundary <= len(data) and any(h.startswith(following) for h in FRAME_HEADERS)
            interior = None if aligned else HEADER.search(data, start + 1, boundary + 7)
            pos = interior.start() if interior else min(boundary, len(data))
            frame = data[start:pos]
            launch = frame[72:88] if frame[:4] == b"HXFL" else frame[16:32]
            if len(frame) < SIZE:
                skipped_bytes += len(frame)
                if len(launch) == 16 and launch != ZERO_UUID:
                    group = groups[launch]
                    seq, = struct.unpack_from("<Q", frame, 8)
                    group.torn_sequence = max(group.torn_sequence, seq)
            elif launch != ZERO_UUID:
                groups[launch].add(frame)
    flights = {}
    for launch, frames in groups.items():
        try:
            flights[str(UUID(bytes=launch))] = decode(launch, frames)
        except (KeyError, IndexError, ValueError, TypeError, AttributeError, RecursionError, struct.error):
            rejected += 1
    return flights, rejected, skipped_bytes


def read_gui_flights(state: Path):
    return scan(state)[0]


def describe(flight):
    events = []
    for frame in flight.records:
        seq, phase, index = struct.unpack_from("<QII", frame, 8)
        result, = struct.unpack_from("<i", frame, 120)
        event = {"sequence": seq, "phase": PHASES[phase], "result": result}
        if index != NO_INDEX:
            event["candidate"] = flight.manifest["candidates"][index]["stem"]
        if seq in flight.errors:
            event["dyldDetail"] = flight.errors[seq].decode("utf-8", errors="replace")
        events.append(event)
    return {"manifest": flight.manifest, "acknowledgedEvents": events,
            "incompleteTail": flight.incomplete_tail, "crashDisposition": "not_assessed",
            "incompleteProcessIdentity": bool(flight.records[0][28] & 1)}


def read_incident(path, flights):
    if __package__:
        from .ips_evidence import correlate_incident
    else:
        from ips_evidence import correlate_incident
    with open_spool(path) as stream:
        if stream is None:
            raise FileNotFoundError(path)
        info = os.fstat(stream.fileno())
        if not stat.S_ISREG(info.st_mode) or info.st_size > FILE_LIMIT:
            raise ValueError("invalid or oversized IPS file")
        header = json.loads(stream.readline(16384), object_pairs_hook=unique_fields)
        if str(header["bug_type"]) != "309":
            return {"disposition": "not_assessed", "reason": "not_a_crash_report"}
        body = stream.read(FILE_LIMIT + 1)
        if len(body) > FILE_LIMIT:
            raise ValueError("oversized IPS file")
    return correlate_incident(flights, header, json.loads(body, object_pairs_hook=unique_fields))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("state", type=Path, help="directory containing gui-flight.spool and its backup")
    parser.add_argument("--incident", type=Path, help="compare one iOS JSON .ips crash report with the retained launches")
    args = parser.parse_args()
    try:
        flights, rejected, skipped = scan(args.state)
        output = {"flights": {key: describe(f) for key, f in flights.items()},
                  "rejectedLaunches": rejected, "unframedBytes": skipped}
        if args.incident:
            evidence = read_incident(args.incident, flights)
            output["incidentEvidence"] = evidence
            if "launchUUID" in evidence:
                output["flights"][evidence["launchUUID"]]["crashDisposition"] = evidence["disposition"]
    except (OSError, ValueError, TypeError, KeyError, IndexError, AttributeError, RecursionError) as exc:
        parser.exit(1, f"{exc}\n")
    print(json.dumps(output, indent=2))
