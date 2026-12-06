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
from Tools.build_tools import FLIGHT, compile_signed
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
    flags = [f'-D{key}="{value}"' for key, value in [
        ("HX_STATE_DIR", state), ("HX_LOG_DIR", state), ("HX_LOG_PATH", log), ("HX_SAFE_MODE_FLAG", safe[0]),
        ("HX_MANUAL_SAFE_FLAG", safe[1]), ("HX_AUTO_SAFE_FLAG", safe[2]), ("HX_ELLEKIT_SAFE_FLAG", safe[3]),
        ("HX_TWEAK_DIR", alias), ("HX_TWEAK_DIR_ALT", tweaks)]]
    flags.extend(["-Werror", f"-DHX_PACKAGE_OWNER={os.getuid()}"])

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
    check("replacement of a later file before commit invokes zero constructors",
          "rc=-1 safe=0" in output and not marker.exists() and transitions()[-1][0] == 5 and
          all(phase != 2 for phase, _ in transitions()))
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
          manifest()["candidates"][0]["reason"] == "legacy pair quarantine" and
          (state / "genome.bin").read_bytes() == source)

    reset()
    candidate("Alpha", target="Fixture", dylib=real)
    run(host, "constructor", constructor)
    data = manifest()
    check("armed constructor discovers aliased roots once and identifies its own image",
          len(data["candidates"]) == 1 and data["image"] == "Fixture" and
          Path(data["executablePath"]).samefile(host) and Path(data["loaderPath"]).samefile(constructor)
          and [phase for phase, _ in transitions()] == [1, 2, 3])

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
