#!/var/jb/usr/bin/python3
"""Build the production modules and exercise them in owned mobile processes."""
import hashlib
import json
import os
from pathlib import Path
import plistlib
import select
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from build import LOADER_LIBS, LOADER_SOURCES
from Tools.build_tools import ATTRIB, FLIGHT, compile_signed
from Tools.read_gui_flights import read_gui_flights
from gui_journal_contention import exercise_contention


def check(label, condition):
    print(("PASS " if condition else "FAIL ") + label, flush=True)
    if not condition:
        raise AssertionError(label)


def run_tests(work):
    state, tweaks, marker = (work / name for name in ("state", "tweaks", "marker"))
    log = state / "loader.log"
    safe = [work / name for name in ("bootstrap.safe", "manual.safe", "auto.safe", ".eksafemode")]
    alias = work / "tweaks-alias"
    tweaks.mkdir()
    alias.symlink_to(tweaks)
    env = dict(os.environ, HX_DISABLE="1", TMPDIR=str(work), HX_TEST_MARKER=str(marker))
    def defines(**overrides):
        paths = dict(HX_STATE_DIR=state, HX_LOG_DIR=state, HX_LOG_PATH=log, HX_SAFE_MODE_FLAG=safe[0],
                     HX_MANUAL_SAFE_FLAG=safe[1], HX_AUTO_SAFE_FLAG=safe[2], HX_ELLEKIT_SAFE_FLAG=safe[3],
                     HX_TWEAK_DIR=alias, HX_TWEAK_DIR_ALT=tweaks)
        paths.update(overrides)
        return [f'-D{key}="{value}"' for key, value in paths.items()] + [
            "-Werror", f"-DHX_PACKAGE_OWNER={os.getuid()}"]

    flags = defines()
    state_tool = ROOT / "Tools/hx_state"

    def compile(name, args):
        path = work / name
        compile_signed(path, args)
        return path

    def run(*args, child_env=env, **kw):
        return subprocess.run(args, check=True, env=child_env, text=True, timeout=45, **kw)

    check("loader tests run on device as mobile", os.getuid() == 501)
    real = compile("real.dylib", ["-dynamiclib", "-DHX_FIXTURE_PASSIVE", "Tests/FlightFixture.c"])
    filters = compile("filters", ["-Werror", "Tests/HXFilterTests.m", "Sources/HXFilter.c",
                                  "-framework", "Foundation", *LOADER_LIBS])
    run(filters, work / "filter.plist")
    files = compile("files", ["-Werror", "Tests/HXFilesTests.c",
                              "Sources/HXDiscover.c", "Sources/HXValidate.c"])
    (work / "files-fixture").mkdir()
    run(files, work / "files-fixture", real)
    evidence = compile("evidence", ["-Werror", "Tests/HXEvidenceTests.m", "Sources/HXLog.c",
                                    "Sources/HXJournal.c", "-framework", "Foundation", *LOADER_LIBS])
    (work / "evidence-fixture").mkdir()
    run(evidence, work / "evidence-fixture")

    app = work / "Fixture.app"
    app.mkdir()
    host = compile("Fixture.app/Fixture", [*flags, "Tests/HXTransactionHost.c", *LOADER_SOURCES,
                                            *LOADER_LIBS, "-Wl,-export_dynamic"])
    constructor = compile("TweakLoader.dylib", [*flags, "-dynamiclib", "-fvisibility=hidden",
                          "-DHX_WITH_CONSTRUCTOR", *LOADER_SOURCES, *LOADER_LIBS])
    fixture = compile("fixture.dylib", ["-dynamiclib", "Tests/HXTransactionFixture.c"])
    legacy = compile("legacy", [*flags, "Tests/FlightHost.c", *FLIGHT, *LOADER_LIBS])
    transport = ["-DCFPreferencesCopyAppValue=HXTestCopy", "-DCFPreferencesSetAppValue=HXTestSet",
                 "-DCFPreferencesAppSynchronize=HXTestSync", "Tests/PreferenceFixture.m",
                 "-fobjc-arc", "-framework", "Foundation"]
    attrib = compile("hx_attrib", [*transport, *ATTRIB])
    run(host, "gates")
    installed = (Path("/var/jb/usr/lib/TweakInject"), Path("/var/jb/Library/MobileSubstrate/DynamicLibraries"))
    run(host, "inspect", *installed, "PreferenceLoader", "Preferences", "com.apple.Preferences")
    for stem in ("HermesPresence", "SatinLock", "SnowCover15"):
        if any(os.path.lexists(root / (stem + suffix)) for root in installed for suffix in (".dylib", ".plist")):
            run(host, "inspect", *installed, stem, "SpringBoard", "com.apple.springboard")
        else:
            print(f"SKIP optional installed SpringBoard tweak {stem} is absent", flush=True)

    def reset(provision=True):
        if state.exists():
            shutil.rmtree(state)
        if provision:
            state.mkdir()
            (state / "gui-flight.spool").touch(mode=0o600)
        for f in tweaks.iterdir():
            f.unlink()
        marker.unlink(missing_ok=True)

    def candidate(stem, target="SpringBoard", dylib=fixture):
        (tweaks / (stem + ".plist")).write_bytes(plistlib.dumps({"Filter": {"Executables": [target]}}))
        shutil.copy2(dylib, tweaks / (stem + ".dylib"))

    def launches():
        return list(read_gui_flights(state).values())

    def manifest():
        launch, = launches()
        return launch.manifest

    def transitions():
        launch, = launches()
        return [struct.unpack_from("<II", record, 16) for record in launch.records]

    def host_run(mode="run"):
        return run(host, mode, tweaks, capture_output=True).stdout

    candidate("Alpha")
    run(host, "inspect", tweaks, alias, "Alpha", "SpringBoard", "com.apple.springboard")
    for key, fixture_key in (("_MSSafeMode", "HX_TEST_MS_SAFE"), ("_SafeMode", "HX_TEST_SAFE")):
        requested = dict(env, **{fixture_key: "1"})
        explicit = run(host, "run", tweaks, child_env=requested, capture_output=True)
        run(host, "constructor", constructor, child_env=requested)
        check(f"{key}=1 blocks explicit and default entry before scanning",
              "safe=1 scanned=0" in explicit.stdout and not state.exists() and not marker.exists())
    check("explicit disabled entry writes no log, flight or constructor marker",
          "safe=1 scanned=0" in host_run("disabled") and not state.exists() and not marker.exists())
    for flag in safe:
        flag.touch()
        try:
            check(f"{flag.name} blocks explicit and default entry before logging",
                  "safe=1 scanned=0" in host_run() and
                  run(host, "constructor", constructor).returncode == 0 and not state.exists())
        finally:
            flag.unlink()

    reset()
    candidate("Miss", target="Other")
    check("unmatched GUI gets an identity line and zero flights",
          "matched=0 loaded=0" in host_run() and "image=SpringBoard" in log.read_text() and
          "matched=0 loaded=0" in log.read_text() and not (state / "gui-flight.spool").stat().st_size and not marker.exists())

    reset()
    candidate("Alpha")
    candidate("Beta", dylib=real)
    candidate("Miss", target="Other")
    os.link(tweaks / "Alpha.dylib", tweaks / "AlsoAlpha.dylib")
    shutil.copyfile(tweaks / "Alpha.plist", tweaks / "AlsoAlpha.plist")
    proc = subprocess.Popen([host, "run", tweaks], env=dict(env, HX_TEST_STOP="1"), stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, text=True)
    try:
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline:
            pid, status = os.waitpid(proc.pid, os.WNOHANG | os.WUNTRACED)
            if pid:
                if not os.WIFSTOPPED(status):
                    raise RuntimeError(f"constructor exited before stop: {status}")
                break
            time.sleep(.025)
        else:
            raise RuntimeError("timed out waiting for constructor")
        data = manifest()
        decisions = [(c["stem"], c["accepted"]) for c in data["candidates"]]
        check("complete ordered intent with skips is readable inside the first constructor",
              decisions == [("Alpha", True), ("AlsoAlpha", False), ("Beta", True), ("Miss", False)]
              and data["pid"] == proc.pid and data["bundleID"] == "com.apple.springboard")
        check("outstanding BEGIN names the constructor that is stopped",
              transitions() == [(1, 0xFFFFFFFF), (2, 0)])
        check("recursive entry from inside dlopen returns EALREADY",
              marker.read_text() == "entered reentry_refused=1\n")
        os.kill(proc.pid, signal.SIGCONT)
        stdout, stderr = proc.communicate(timeout=20)
        check("commit loads distinct accepted partners once and records both returns",
              proc.returncode == 0 and "rc=2 safe=0 scanned=4 matched=3 loaded=2" in stdout and
              transitions()[-3:] == [(3, 0), (2, 2), (3, 2)])
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        proc.stdout.close()
        proc.stderr.close()

    reset()
    candidate("Alpha")
    check("eight competing threads admit one transaction and publish one flight",
          host_run("race").strip() == "owners=1 refusals=7" and len(launches()) == 1 and
          marker.read_text() == "entered reentry_refused=1\n")

    reset()
    candidate("Alpha")
    exited = subprocess.run([host, "run", tweaks], env=dict(env, HX_TEST_EXIT="1"), timeout=20)
    check("exit inside dlopen leaves the exact outstanding BEGIN readable after death",
          exited.returncode == 23 and transitions() == [(1, 0xFFFFFFFF), (2, 0)] and
          manifest()["candidates"][0]["stem"] == "Alpha")

    reset()
    dependency = compile("dependency.dylib", ["-dynamiclib", "-DHX_FIXTURE_PASSIVE",
                         "Tests/FlightFixture.c", "-install_name", "@loader_path/HXAbsent.dylib"])
    failing = compile("failing.dylib", ["-dynamiclib", "-DHX_FIXTURE_PASSIVE",
                      "Tests/FlightFixture.c", "-Xlinker", "-needed_library", "-Xlinker", str(dependency)])
    candidate("Failing", dylib=failing)
    output = host_run()
    check("dyld missing dependency persists FAILED and the actual dlerror text",
          "loaded=0 failed=1 code=4" in output and [p for p, _ in transitions()] == [1, 2, 4] and
          b"HXAbsent.dylib" in launches()[0].errors[3] and
          "HXAbsent.dylib" in log.read_text())

    reset()
    candidate("Alpha")
    candidate("Beta", dylib=real)
    def paused(change):
        with subprocess.Popen([host, "prepare", tweaks], env=env, text=True,
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE) as proc:
            try:
                if not select.select([proc.stdout], [], [], 15)[0] or proc.stdout.readline() != "prepared\n":
                    raise RuntimeError("fixture failed before publishing PREPARED")
                change()
                stdout, _ = proc.communicate("\n", timeout=20)
                return stdout
            finally:
                if proc.poll() is None:
                    proc.kill()

    try:
        output = paused(safe[3].touch)
        check("ElleKit marker raised after preparation prevents all constructors at commit",
              "rc=-1 safe=1" in output and not marker.exists() and
              transitions() == [(1, 0xFFFFFFFF)])
    finally:
        safe[3].unlink(missing_ok=True)

    reset()
    candidate("Alpha")
    candidate("Beta", dylib=real)
    output = paused(lambda: (tweaks / "Beta.dylib").rename(tweaks / "hidden"))
    check("a file replaced before commit skips only that tweak; the others still load",
          "rc=1 safe=0 scanned=2 matched=2 loaded=1 failed=1" in output and marker.exists() and
          [phase for phase, _ in transitions()] == [1, 2, 3] and
          "stem=Beta partner=" in log.read_text() and "skipped=package file changed" in log.read_text())
    check("second commit of the same plan returns EALREADY", "commit_once=1" in output)

    reset()
    candidate("Alpha")
    candidate("Beta", dylib=real)
    stopped = subprocess.run([host, "run", tweaks], env=dict(env, HX_TEST_DISABLE_NEXT="1"),
                             capture_output=True, check=True, text=True, timeout=20)
    check("disable raised in first constructor stops the second and records PARTIAL",
          "rc=-1 safe=1 scanned=2 matched=2 loaded=1" in stopped.stdout and
          [phase for phase, _ in transitions()] == [1, 2, 3, 5])

    reset(provision=False)
    candidate("Alpha")
    state.mkdir()
    missing_evidence = ("loaded=1" in host_run() and marker.exists()
                        and "phase=PREPARED errno=2 " in log.read_text()
                        and not (state / "gui-flight.spool").exists() and not (state / "v3").exists())
    exercise_contention(host, tweaks, state, env, reset, candidate, real, failing)
    check("missing or contended evidence still loads eligible partners and logs the lost phase",
          missing_evidence)

    reset()
    candidate("Alpha")
    run(legacy, "--seed-history", "SpringBoard", "Alpha", "3")
    source = (state / "genome.bin").read_bytes()
    check("modular loader preserves and explains legacy pair quarantine",
          "loaded=0 failed=1 code=7" in host_run() and not marker.exists() and
          manifest()["candidates"][0]["reason"] == "pair quarantine" and
          (state / "genome.bin").read_bytes() == source)

    reset()
    candidate("Alpha", target="Fixture", dylib=real)
    run(host, "constructor", constructor)
    data = manifest()
    check("armed constructor discovers aliased roots once and identifies its own image",
          len(data["candidates"]) == 1 and data["image"] == "Fixture" and
          Path(data["executablePath"]).samefile(host) and Path(data["loaderPath"]).samefile(constructor)
          and [phase for phase, _ in transitions()] == [1, 2, 3])

    # ---- L1: one unreadable filter or partner skips only that tweak ----
    reset()
    candidate("Alpha")
    candidate("Beta", dylib=real)
    candidate("Gamma", dylib=real)
    (tweaks / "Beta.plist").chmod(0)
    try:
        output = host_run()
    finally:
        (tweaks / "Beta.plist").chmod(0o644)
    check("an unreadable filter plist skips only its own tweak with a logged reason",
          "rc=2 safe=0 scanned=3 matched=2 loaded=2" in output and marker.exists() and
          "cannot open filter plist: Permission denied" in log.read_text())

    reset()
    candidate("Alpha")
    candidate("Beta", dylib=real)
    candidate("Gamma", dylib=real)
    (tweaks / "Beta.dylib").chmod(0)
    try:
        output = host_run()
    finally:
        (tweaks / "Beta.dylib").chmod(0o755)
    check("an unreadable partner dylib skips only its own tweak with a logged reason",
          "rc=2 safe=0 scanned=3 matched=3 loaded=2" in output and marker.exists() and
          "cannot open partner: Permission denied" in log.read_text())

    # ---- L2: a sandbox-style denial of mobile's Library is "absent", not safe mode ----
    denied = work / "denied"
    denied_state = denied / "state"
    (work / "Denied.app").mkdir()
    denied_host = compile("Denied.app/Denied", [*defines(
        HX_STATE_DIR=denied_state, HX_LOG_DIR=denied_state, HX_LOG_PATH=denied_state / "loader.log",
        HX_AUTO_SAFE_FLAG=denied / "auto.safe"), "Tests/HXTransactionHost.c", *LOADER_SOURCES,
        *LOADER_LIBS, "-Wl,-export_dynamic"])
    reset()
    candidate("Alpha")
    candidate("Beta", dylib=real)
    denied_state.mkdir(parents=True)
    (denied / "auto.safe").touch()
    denied.chmod(0)
    try:
        output = run(denied_host, "run", tweaks, capture_output=True).stdout
    finally:
        denied.chmod(0o755)
    check("denied auto.safe lookup and denied state directory still load every eligible tweak",
          "rc=2 safe=0 scanned=2 matched=2 loaded=2" in output and marker.exists())
    shutil.rmtree(denied)

    # ---- L5: SpringBoard crash during tweak load raises the safe-mode flag ----
    reset()
    candidate("Alpha")
    crashed = subprocess.run([host, "run", tweaks], env=dict(env, HX_TEST_CRASH="1"),
                             capture_output=True, text=True, timeout=45)
    check("SpringBoard crash inside a tweak constructor writes the automatic safe-mode flag",
          crashed.returncode < 0 and safe[2].exists() and
          "while loading Alpha" in safe[2].read_text())
    marker.unlink(missing_ok=True)
    check("the next SpringBoard launch starts in safe mode and loads nothing",
          "safe=1 scanned=0" in host_run() and not marker.exists())
    springboard = work / "SpringBoard.app" / "SpringBoard"
    springboard.parent.mkdir()
    shutil.copy2(host, springboard)
    with subprocess.Popen([springboard, "constructor-wait", constructor], env=env,
                          stdout=subprocess.PIPE, text=True) as proc:
        try:
            ready = select.select([proc.stdout], [], [], 15)[0] and proc.stdout.readline() == "ready\n"
            still_safe = safe[2].exists()
            proc.send_signal(signal.SIGTERM)
            proc.wait(timeout=15)
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait()
    check("SIGTERM to the safe-mode SpringBoard (a respring) clears the flag",
          ready and still_safe and proc.returncode == -signal.SIGTERM and not safe[2].exists() and
          "safe mode active gate=auto" in log.read_text())
    check("after the respring tweaks load again", "loaded=1" in host_run() and marker.exists())
    run(state_tool, "--state-dir", state, "safe-mode", "on")
    on = run(state_tool, "--state-dir", state, "safe-mode", capture_output=True).stdout
    run(state_tool, "--state-dir", state, "safe-mode", "off")
    check("hx_state safe-mode on/off toggles the automatic flag",
          "safe mode on" in on and not (state / "auto.safe").exists())

    # ---- L4: deaths inside BEGIN windows feed pair quarantine ----
    attrib_env = dict(env, HX_TEST_PREF_FILE=str(work / "absent-prefs.plist"))

    def attribute():
        return run(attrib, "--state-dir", state, capture_output=True, child_env=attrib_env).stdout

    def crash_once(*args, executable=host):
        result = subprocess.run([executable, "run", tweaks, *args], env=dict(env, HX_TEST_CRASH="1"),
                                capture_output=True, timeout=45)
        safe[2].unlink(missing_ok=True)  # the SpringBoard safe-mode flag from this crash
        marker.unlink(missing_ok=True)
        return result.returncode

    def pair(process, tweak):
        rows = json.loads(run(state_tool, "--state-dir", state, "--json", capture_output=True).stdout)["genes"]
        return next((g for g in rows if g["process"] == process and g["tweak"] == tweak), None)

    reset()
    candidate("Alpha")
    candidate("Beta", dylib=real)
    first_rc = crash_once()
    first, again = attribute(), attribute()
    check("a death inside a BEGIN window is attributed exactly once",
          first_rc < 0 and "attributed death process=SpringBoard tweak=Alpha streak=1" in first and
          "attributed" not in again and pair("SpringBoard", "Alpha")["crashes"] == 1)
    crash_once()
    crash_once()
    third = attribute()
    check("the third consecutive attributed death quarantines the pair",
          "streak=3" in third and "quarantined process=SpringBoard tweak=Alpha" in third and
          pair("SpringBoard", "Alpha")["quarantined"])
    output = host_run()
    check("the quarantined pair is skipped while its neighbour loads",
          "rc=1 safe=0 scanned=2 matched=2 loaded=1 failed=1 code=7" in output)
    run(state_tool, "--state-dir", state, "unquarantine", "SpringBoard", "Alpha")
    crash_once()
    host_run()
    marker.unlink(missing_ok=True)
    attribute()
    row = pair("SpringBoard", "Alpha")
    check("after unquarantine a crash then a clean RETURNED leaves no streak",
          not row["quarantined"] and row["crashes"] == 4 and row["consecutiveCrashes"] == 0)
    uncounted = pair("SpringBoard", "Beta")
    check("returned tweaks never get pair records", uncounted is None)

    cli = work / "clihost"
    shutil.copy2(host, cli)
    reset()
    candidate("Alpha", target="clihost")
    cli_rc = crash_once("clihost", executable=cli)
    launches_dir = state / "v3" / "flights"
    before = sorted(p.name for p in launches_dir.iterdir())
    out = attribute()
    check("a non-GUI launch directory is attributed and then consumed",
          cli_rc < 0 and len(before) == 1 and "attributed death process=clihost tweak=Alpha streak=1" in out
          and not any(launches_dir.iterdir()))

    # ---- L7: non-GUI launch directories are bounded per uid ----
    bounded = compile("bounded", [*defines(), "-DHX_FLIGHTS_PER_UID=3", "Tests/HXTransactionHost.c",
                                  *LOADER_SOURCES, *LOADER_LIBS, "-Wl,-export_dynamic"])
    reset()
    candidate("Alpha", target="bounded", dylib=real)
    for _ in range(6):
        run(bounded, "run", tweaks, "bounded", capture_output=True)
    check("v3/flights keeps at most HX_FLIGHTS_PER_UID launch directories per uid",
          len(list(launches_dir.iterdir())) == 3)

    live = Path("/var/mobile/Library/Helix/genome.bin")
    before = hashlib.sha256(live.read_bytes()).hexdigest()
    view = json.loads(run(ROOT / "Tools/hx_state", "--json", capture_output=True).stdout)
    check("hx_state reads the live state and preserves its SHA-256",
          view["version"] == 2 and isinstance(view["genes"], list) and
          hashlib.sha256(live.read_bytes()).hexdigest() == before)
    print(f"live state version={view['version']} rows={len(view['genes'])} sha256={before}", flush=True)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=ROOT) as tmp:
        run_tests(Path(tmp))
