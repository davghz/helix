#!/var/jb/usr/bin/python3
"""Check report-to-journal correlation without touching device state."""
import copy
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "Tools"))
from ips_evidence import correlate_incident
from read_gui_flights import GUIFlight, NO_INDEX, read_incident


def frame(phase, index):
    record = bytearray(160)
    struct.pack_into("<II", record, 16, phase, index)
    return record


class IncidentTests(unittest.TestCase):
    def setUp(self):
        incident = "f752e83b-e57e-4a3d-914b-353b3ba14177"
        uuid = "ba055a7b-9126-419d-b407-e7cf29200d27"
        self.header = {"bug_type": "309", "bundleID": "test.app", "incident_id": incident}
        self.body = {
            "bug_type": "309", "incident": incident, "pid": 103, "procName": "App", "procPath": "/App",
            "bundleInfo": {"CFBundleIdentifier": "test.app"}, "procLaunch": "2026-01-01 00:00:00.1234 +0000",
            "captureTime": "2026-01-01 00:00:05.3210 +0000", "exception": {"type": "EXC_BAD_ACCESS"},
            "faultingThread": 0, "threads": [{"triggered": True, "frames": [{"imageIndex": 0, "imageOffset": 16}],
                                             "threadState": {"pc": {"value": 4112, "matchesCrashFrame": 1}}}],
            "usedImages": [{"uuid": uuid, "path": "/Tweak.dylib", "source": "P", "base": 4096, "size": 512},
                           {"uuid": "839d2c7a-a455-4497-b74f-a06b27b54344", "path": "/OS.dylib",
                            "source": "P", "base": 8192, "size": 512}]}
        candidate = {"index": 0, "accepted": True, "uuid": uuid, "partnerPath": "/Tweak.dylib", "stem": "Tweak"}
        manifest = {"pid": 103, "processStartUsec": 1767225600123432, "launchUUID": "2763f0ee-c2fe-4542-8640-5acc62bc2dac",
                    "bootUUID": "5160c894-fbff-49df-96f2-054af1bf1657", "image": "App", "executablePath": "/App",
                    "bundleID": "test.app", "candidates": [candidate]}
        self.flight = GUIFlight(manifest, [frame(1, NO_INDEX), frame(2, 0)], {}, False)
        self.flights = {manifest["launchUUID"]: self.flight}

    def evidence(self):
        return correlate_incident(self.flights, self.header, self.body)

    def test_begin_and_returned(self):
        expected = {"disposition": "faulting_instruction_in_candidate", "launchUUID": self.flight.manifest["launchUUID"],
                    "incidentUUID": self.header["incident_id"], "candidate": "Tweak",
                    "imageUUID": self.body["usedImages"][0]["uuid"]}
        self.assertEqual(self.evidence(), expected)
        self.flight.records.append(frame(3, 0))
        self.body["bootSessionUUID"] = self.flight.manifest["bootUUID"].upper()
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / "fixture.ips"
            p.write_text(json.dumps(self.header) + "\n" + json.dumps(self.body))
            self.assertEqual(read_incident(p, self.flights), expected)

    def test_process_identity(self):
        for field, bad in (("pid", 104), ("procLaunch", "2026-01-01 00:00:00.1235 +0000"),
                           ("procName", "Other"), ("procPath", "/Other"),
                           ("bootSessionUUID", "3d1cdc09-9633-46a6-b0e2-dada1dd8f477"),
                           ("incident", "86cdd785-1085-4cb1-9e12-77069b372fe6")):
            with self.subTest(field=field):
                altered = dict(self.body, **{field: bad})
                self.assertEqual(correlate_incident(self.flights, self.header, altered)["disposition"], "not_assessed")
        self.flights["another"] = copy.deepcopy(self.flight)
        self.assertEqual(self.evidence()["reason"], "ambiguous_launch")

    def test_reject_stack_only(self):
        t = self.body["threads"][0]
        t["frames"].insert(0, {"imageIndex": 1, "imageOffset": 20})
        t["threadState"]["pc"]["value"] = 8212
        self.assertEqual(self.evidence()["reason"], "no_matching_candidate")

    def test_require_unique_consistent_instruction(self):
        self.body["threads"][0]["threadState"]["pc"]["value"] = 4100
        self.assertEqual(self.evidence()["reason"], "unconfirmed_instruction")
        self.body["threads"][0]["threadState"]["pc"]["value"] = 4112
        self.body["usedImages"][1]["base"] = 4096
        self.assertEqual(self.evidence()["reason"], "unconfirmed_instruction")
        self.body["usedImages"][1]["base"] = 8192
        self.body["threads"].append(copy.deepcopy(self.body["threads"][0]))
        self.assertEqual(self.evidence()["reason"], "unconfirmed_instruction")

    def test_require_journaled_image(self):
        self.flight.records.pop()
        self.assertEqual(self.evidence()["reason"], "candidate_load_unconfirmed")
        self.flight.records.extend([frame(2, 0), frame(4, 0)])
        self.assertEqual(self.evidence()["reason"], "candidate_load_unconfirmed")
        self.flight.records.pop()
        self.body["usedImages"][0]["path"] = "/Other.dylib"
        self.assertEqual(self.evidence()["reason"], "candidate_identity_mismatch")
        self.flight.manifest["candidates"] *= 2
        self.assertEqual(self.evidence()["reason"], "ambiguous_candidate")

    def test_incomplete_journal(self):
        self.flight.records[0][28] = 1
        self.assertEqual(self.evidence()["reason"], "incomplete_journal")
        self.flight.records[0][28] = 0
        self.flight.incomplete_tail = True
        self.assertEqual(self.evidence()["reason"], "incomplete_journal")

    def test_exclude_resource_simulated_and_external_termination(self):
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / "resource.ips"
            p.write_text('{"bug_type":"145"}\nResource sample without a JSON thread body\n')
            self.assertEqual(read_incident(p, self.flights)["reason"], "not_a_crash_report")
        for field in ("isNonFatal", "isSimulated"):
            with self.subTest(field=field):
                self.assertEqual(correlate_incident(self.flights, self.header,
                                                    dict(self.body, **{field: 1}))["reason"], "not_a_crash_report")
        for exception in ({"type": "EXC_RESOURCE"}, {"type": "EXC_CRASH", "signal": "SIGKILL"}):
            self.body["exception"] = exception
            self.assertEqual(self.evidence()["reason"], "unsupported_exception")


if __name__ == "__main__":
    unittest.main()
