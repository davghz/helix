#!/var/jb/usr/bin/python3
"""Device regressions for the legacy state, flight checker, ABI, and preference pane."""
import json
import os
from pathlib import Path
import plistlib
import shutil
import select
import signal
import struct
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from Tools.build_tools import FLIGHT, PANE_HOST_SYMBOLS, PREFS, STORE, compile_signed

PASSED = 0


def check(name, condition):
    global PASSED
    print(("PASS " if condition else "FAIL ") + name, flush=True)
    if not condition:
        raise AssertionError(name)
    PASSED += 1


def v1_genome():
    # Independent encoding of the original arm64 struct, including tail padding.
    data = bytearray(106528)
    struct.pack_into("<II", data, 0, 1, 2)
    struct.pack_into("<192s192sfIIIQB", data, 8, b"Legacy", b"org.fixture.legacy",
                     1.25, 7, 5, 2, 12345, 1)
    # A second gene with no name, exactly as the shipped 0.3.0 loader wrote them
    # for utility processes. This once made the whole genome unsavable.
    struct.pack_into("<192s192sfIIIQB", data, 8 + 416, b"", b"",
                     0.0, 3, 0, 0, 999, 1)
    struct.pack_into("<ffffI", data, 8 + 416 * 256, 0.08, 2.5, 1, -1, 27)
    return data


def run_tests(work):
    state = work / "state"
    state.mkdir()
    fixtures = work / "fixtures"
    fixtures.mkdir()
    prefs = work / "prefs.plist"
    env = dict(os.environ, HX_DISABLE="1", TMPDIR=str(work), HX_TEST_PREF_FILE=str(prefs))
    flags = [f'-DHX_STATE_DIR="{state}"']
    transport = ["-DCFPreferencesCopyAppValue=HXTestCopy", "-DCFPreferencesSetAppValue=HXTestSet",
                 "-DCFPreferencesAppSynchronize=HXTestSync", "Tests/PreferenceFixture.m",
                 "-fobjc-arc", "-framework", "Foundation"]
    host = work / "host"
    compile_signed(host, [*flags, "Tests/FlightHost.c", *FLIGHT])
    fixture = fixtures / "Example.dylib"
    compile_signed(fixture, ["-dynamiclib", "Tests/FlightFixture.c"])
    images = [fixture]
    checker = work / "checker"
    compile_signed(checker, [*flags, *transport, "Tools/hx_attrib.c", *FLIGHT, *PREFS])
    base = ROOT / "Layout/Library"
    bundle = work / "HelixPrefs.bundle"
    shutil.copytree(base / "PreferenceBundles/HelixPrefs.bundle", bundle)
    shutil.copy2(base / "PreferenceLoader/Preferences/Helix/Helix.plist", bundle / "Helix.plist")
    compile_signed(bundle / "HelixPrefs", [*flags, *transport, "-bundle", "Sources/HelixSettings.m",
                                           *STORE, *PREFS, "-framework", "UIKit", *PANE_HOST_SYMBOLS])
    probe = work / "probe"
    compile_signed(probe, ["Tests/PaneProbe.m", "-fobjc-arc", "-framework", "UIKit",
                           "-framework", "Foundation"])
    state_cmd = [ROOT / "Tools/hx_state", "--state-dir", state]
    attrib_cmd = [ROOT / "Tools/hx_attrib", "--state-dir", state]
    genome = state / "genome.bin"

    def run(*args, ok=True):
        result = subprocess.run(args, env=env, text=True, capture_output=True, timeout=30)
        if ok and result.returncode:
            raise RuntimeError(f"{args}: {result.returncode}\n{result.stdout}{result.stderr}")
        return result

    def view():
        return json.loads(run(*state_cmd, "--json").stdout)

    def gene(image="Fixture", tweak="Example"):
        return next(p for p in view()["genes"] if p["process"] == image and p["tweak"] == tweak)

    def stop_host(image="Fixture"):
        proc = subprocess.Popen([host, image, "wait", *images],
                                env=dict(env, HX_FIXTURE_STOP="1"), stdout=subprocess.DEVNULL)
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline:
            pid, status = os.waitpid(proc.pid, os.WUNTRACED | os.WNOHANG)
            if pid:
                break
            time.sleep(0.025)
        else:
            proc.kill()
            proc.wait()
            raise RuntimeError("fixture did not stop within 15 seconds")
        if pid != proc.pid or not os.WIFSTOPPED(status):
            raise RuntimeError(f"fixture did not stop inside its constructor: status={status}")
        return proc

    def die(proc):
        proc.send_signal(signal.SIGKILL)
        proc.wait(timeout=10)

    check("running as mobile", os.getuid() == 501)
    absent = work / "missing-state"
    missing = run(ROOT / "Tools/hx_state", "--state-dir", absent, "--json")
    check("absent state can be listed without creating a directory",
          json.loads(missing.stdout)["genes"] == [] and not absent.exists())
    initial = v1_genome()
    genome.write_bytes(initial)
    data = view()
    old = data["genes"][0]
    check("v1 listing preserves source bytes, directory contents and process history, and initializes pair fields",
          data["generation"] == 27 and genome.read_bytes() == initial and list(state.iterdir()) == [genome]
          and (old["process"], old["bundleID"], old["fitness"], old["attempts"], old["successes"],
           old["crashes"], old["lastSeen"], old["tweak"], old["consecutiveCrashes"], old["reason"]) ==
          ("Legacy", "org.fixture.legacy", 1.25, 7, 5, 2, 12345, "", 0, "none"))
    unknown = b"\x63\x00\x00\x00future-format"
    saved = genome.read_bytes()
    genome.write_bytes(unknown)
    check("unsupported genome rejected and preserved",
          run(*state_cmd, "--json", ok=False).returncode == 1 and genome.read_bytes() == unknown)
    genome.write_bytes(saved)
    check("shipped checker runs as mobile", run(*attrib_cmd).returncode == 0)
    check("first state writer migrates v1 on disk with strategy and generation",
          struct.unpack_from("<I", genome.read_bytes())[0] == 2 and
          struct.pack("<ffffI", 0.08, 2.5, 1, -1, 27) in genome.read_bytes())
    run(checker)
    proc = stop_host()
    try:
        files = list(state.glob("flight-*"))
        check("one exact in-flight record inside dlopen stays pending while its process is stopped",
              len(files) == 1 and b"Example\0" in files[0].read_bytes() and b"Fixture\0" in files[0].read_bytes()
              and "pending " in run(checker).stdout and files[0].exists() and gene()["crashes"] == 0)
    finally:
        die(proc)
    check("SIGKILL inside legacy dlopen archives unknown without incrementing crashes",
          "unknown " in run(checker).stdout and not files[0].exists() and
          len(list(state.glob("archive-unknown-*"))) == 1 and gene()["crashes"] == 0)
    archive = next(state.glob("archive-unknown-*"))
    archive.rename(files[0])
    attempts = gene()["attempts"]
    check("v2 listing leaves interrupted retirement for the writer", files[0].exists() and not archive.exists())
    run(checker)
    check("interrupted archival replayed exactly once", archive.exists() and gene()["attempts"] == attempts)
    run(host, "Fixture", "settle", *images)
    check("five-second legacy settlement clears flight and counts a success",
          gene()["successes"] == 1 and not list(state.glob("flight-*")))
    run(host, "--seed-history", "Fixture", "Example", "5")
    p = gene()
    check("seeded historical v2 quarantine and reason survive reading",
          (p["consecutiveCrashes"], p["crashes"], p["reason"], p["quarantined"]) ==
          (5, 5, "repeated_crash", True))
    check("legacy fixture respects historical quarantine",
          "legacy quarantine Fixture / Example" in run(host, "Fixture", "exit", *images).stdout)
    check("same tweak in another process remains eligible",
          "loaded=1" in run(host, "Second", "exit", *images).stdout)
    check("orderly pre-settle exit archived as unknown", "unknown " in run(checker).stdout and
          gene("Second")["crashes"] == 0)
    run(*state_cmd, "unquarantine", "Fixture", "Example")
    check("scoped retry clears reason and streak and keeps history", gene()["reason"] == "none" and
          gene()["consecutiveCrashes"] == 0 and gene()["crashes"] == 5 and not gene()["quarantined"])
    legacy = work / "legacy"
    compile_signed(legacy, [*flags, "Tests/LegacyClient.c", *STORE])
    run(legacy)
    check("0.3.0 caller can load, report and save alongside pair history",
          gene()["crashes"] == 5 and gene("LegacyClient", "")["successes"] == 1)
    check("human listing explains pair state", "Fixture / Example" in run(*state_cmd).stdout)
    prefs.write_bytes(plistlib.dumps({"Unrelated": "keep"}))
    pane = run(probe, bundle, "save").stdout.strip()
    check(f"pane reads separate saved and active values ({pane})", "rows=5 saved=2 active=3" in pane)
    run(checker)
    check("checker activates saved threshold and pane reads it", "saved=2 active=2" in run(probe, bundle).stdout)
    prompt = run(probe, bundle, "prompt").stdout
    check("reset dialog names scope and offers Cancel and Restore",
          "Restore saved threshold to 3? | Cancel | Restore threshold" in prompt and
          "saved=2 active=2" in prompt)
    restored = run(probe, bundle, "reset").stdout
    check("confirmed reset restores only saved threshold",
          "saved=3 active=2" in restored and plistlib.loads(prefs.read_bytes()) == {"Unrelated": "keep"} and
          gene()["crashes"] == 5)
    for invalid in [True, 2.5, "2", 6]:
        prefs.write_bytes(plistlib.dumps({"CrashThreshold": invalid}))
        rejected = run(checker, ok=False)
        check(f"invalid preference {invalid!r} rejected without altering active policy",
              rejected.returncode == 1 and "CrashThreshold" in rejected.stderr and view()["activeThreshold"] == 2)
    die(stop_host("Second"))
    invalid_sweep = run(checker, ok=False)
    check("invalid saved value still permits unknown flight retirement",
          invalid_sweep.returncode == 1 and "unknown " in invalid_sweep.stdout and gene("Second")["crashes"] == 0)
    prefs.write_bytes(plistlib.dumps({"CrashThreshold": 2}))
    run(checker)
    run(host, "--seed-history", "Fixture", "Example", "2")
    check("legacy threshold two applies to explicitly seeded history",
          gene()["quarantined"] and gene()["consecutiveCrashes"] == 2)
    run(*state_cmd, "unquarantine", "Fixture")
    check("process-wide retry restores eligibility", gene()["enabled"] and not gene()["quarantined"])
    proc = stop_host()
    run(*state_cmd, "reset")
    die(proc)
    run(checker)
    check("reset invalidates old flights and preserves active setting",
          view()["genes"] == [] and view()["activeThreshold"] == 2)

    # Alpha returns before Example stops in its constructor.
    alpha = fixtures / "Alpha.dylib"
    compile_signed(alpha, ["-dynamiclib", "-DHX_FIXTURE_PASSIVE", "Tests/FlightFixture.c"])
    images = [alpha, fixture]
    die(stop_host())
    check("SIGKILL in second legacy constructor implicates neither tweak",
          "unknown " in run(checker).stdout and gene()["crashes"] == 0 and gene(tweak="Alpha")["crashes"] == 0)
    proc = subprocess.Popen([host, "Fixture", "wait", *images], env=env, text=True, stdout=subprocess.PIPE)
    try:
        if not select.select([proc.stdout], [], [], 15)[0]:
            raise RuntimeError("fixture did not finish both loads")
        report = proc.stdout.readline()
        check("two returned tweaks share one process journal",
              "loaded=2" in report and len(list(state.glob("flight-*"))) == 1)
    finally:
        die(proc)
        proc.stdout.close()
    with ThreadPoolExecutor(max_workers=2) as pool:
        summaries = list(pool.map(lambda _: run(checker).stdout, range(2)))
    check("ambiguous post-return death is archived once by competing checkers",
          sum("unknown " in output for output in summaries) == 1 and
          gene()["crashes"] == 0 and gene(tweak="Alpha")["crashes"] == 0 and
          gene()["consecutiveCrashes"] == 0)

    # Change the boot cookie on an orphan from a real child to model a reboot.
    die(stop_host())
    orphan = next(state.glob("flight-*"))
    record = bytearray(orphan.read_bytes())
    record[32:48] = bytes(range(16))
    orphan.write_bytes(record)
    check("previous-boot record stays unknown", "unknown " in run(checker).stdout and gene()["crashes"] == 0)

    run(*state_cmd, "reset")
    die(stop_host())
    run(host, "Fixture", "exit", *images)
    die(stop_host())
    check("a backlog of uncorroborated deaths cannot create a quarantine",
          run(checker).stdout.count("unknown ") == 3 and gene()["attempts"] == 3 and
          gene()["crashes"] == 0 and gene()["consecutiveCrashes"] == 0 and not gene()["quarantined"])


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=ROOT) as tmp:
        run_tests(Path(tmp))
    print(f"{PASSED}/{PASSED} assertions passed")
