"""Read-only correlation of an explicit iOS crash report with a retained GUI flight."""
from datetime import datetime, timedelta, timezone
import re
import struct
from uuid import UUID


def unknown(reason):
    return {"disposition": "not_assessed", "reason": reason}


def ips_time(value):
    # iOS 15 reports four fractional digits. The process journal retains six.
    digits = re.fullmatch(r"\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\.(\d{4,6}) [+-]\d{4}", value)
    if not digits:
        raise ValueError("unsupported IPS timestamp precision")
    instant = datetime.strptime(value, "%Y-%m-%d %H:%M:%S.%f %z")
    delta = instant - datetime(1970, 1, 1, tzinfo=timezone.utc)
    return delta // timedelta(microseconds=1), 10 ** (6 - len(digits[1]))


def launch_matches(flights, header, report):
    start, precision = ips_time(report["procLaunch"])
    capture, capture_precision = ips_time(report["captureTime"])
    if capture + capture_precision <= start:
        raise ValueError("crash capture predates process launch")
    pid = report["pid"]
    if type(pid) is not int or pid < 1:
        raise ValueError("invalid crash process ID")
    boot = UUID(report["bootSessionUUID"]) if "bootSessionUUID" in report else None
    matches = []
    for flight in flights.values():
        m = flight.manifest
        if (m["pid"] == pid and m["image"] == report["procName"] and m["executablePath"] == report["procPath"]
                and m["bundleID"] == header["bundleID"] == report["bundleInfo"]["CFBundleIdentifier"]
                and start <= m["processStartUsec"] < start + precision
                and (boot is None or UUID(m["bootUUID"]) == boot)):
            matches.append(flight)
    return matches


def instruction_image(report):
    """Require the triggered thread's PC, first frame and one mapped image to agree."""
    threads, index = report["threads"], report["faultingThread"]
    if (type(index) is not int or not 0 <= index < len(threads)
            or [i for i, t in enumerate(threads) if t.get("triggered") is True] != [index]):
        return None
    thread = threads[index]
    if not thread.get("frames"):
        return None
    frame = thread["frames"][0]
    pc = thread.get("threadState", {}).get("pc", {})
    images, index = report["usedImages"], frame["imageIndex"]
    if type(index) is not int or not 0 <= index < len(images) or pc.get("matchesCrashFrame") != 1:
        return None
    image = images[index]
    offset, address = frame["imageOffset"], pc.get("value")
    if (image.get("source") != "P" or any(type(n) is not int for n in (offset, address, image["base"], image["size"]))
            or not 0 <= offset < image["size"] or address <= 0 or address != image["base"] + offset):
        return None
    owners = [i for i, im in enumerate(images) if im["base"] <= address < im["base"] + im["size"]]
    return image if owners == [index] else None


def correlate_incident(flights, header, report):
    if str(header["bug_type"]) != "309" or str(report["bug_type"]) != "309":
        return unknown("not_a_crash_report")
    if report.get("isNonFatal") or report.get("isSimulated"):
        return unknown("not_a_crash_report")
    exception = report["exception"]
    if exception["type"] == "EXC_CRASH" and exception.get("signal") != "SIGABRT":
        return unknown("unsupported_exception")
    if exception["type"] not in {
            "EXC_BAD_ACCESS", "EXC_BAD_INSTRUCTION", "EXC_ARITHMETIC", "EXC_BREAKPOINT", "EXC_CRASH"}:
        return unknown("unsupported_exception")
    incident = UUID(header["incident_id"])
    if not incident.int or UUID(report["incident"]) != incident:
        return unknown("conflicting_incident_identity")
    matches = launch_matches(flights, header, report)
    if len(matches) != 1:
        return unknown("ambiguous_launch" if matches else "no_matching_launch")
    flight, = matches
    if flight.incomplete_tail or flight.records[0][28] & 1:
        return unknown("incomplete_journal")
    image = instruction_image(report)
    if image is None:
        return unknown("unconfirmed_instruction")
    uuid = UUID(image["uuid"])
    candidates = [c for c in flight.manifest["candidates"] if c.get("uuid") and UUID(c["uuid"]) == uuid]
    if not uuid.int or len(candidates) != 1:
        return unknown("ambiguous_candidate" if len(candidates) > 1 else "no_matching_candidate")
    candidate, = candidates
    if not candidate["accepted"] or candidate["partnerPath"] != image["path"]:
        return unknown("candidate_identity_mismatch")
    phases = set()
    for record in flight.records:
        phase, index = struct.unpack_from("<II", record, 16)
        if index == candidate["index"]:
            phases.add(phase)
    if 2 not in phases or 4 in phases:
        return unknown("candidate_load_unconfirmed")
    return {"disposition": "faulting_instruction_in_candidate", "launchUUID": flight.manifest["launchUUID"],
            "incidentUUID": str(incident), "candidate": candidate["stem"], "imageUUID": str(uuid)}
