#!/var/jb/usr/bin/python3
"""Reproduce the unwritable-journal case in isolation and print real output."""
import os, shutil, subprocess, plistlib
from pathlib import Path
import sys
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from Tools.build_tools import compile_signed

ROOT = Path(__file__).resolve().parents[1]
work = Path("/var/jb/tmp/jdbg")
if work.exists():
    shutil.rmtree(work)
work.mkdir(parents=True)
state, tweaks, marker = (work / n for n in ("state", "tweaks", "marker"))
tweaks.mkdir()
env = dict(os.environ, HX_DISABLE="1", TMPDIR=str(work), HX_TEST_MARKER=str(marker))
flags = [f'-D{k}="{v}"' for k, v in [
    ("HX_STATE_DIR", state), ("HX_LOG_PATH", state / "loader.log"),
    ("HX_SAFE_MODE_FLAG", work / "b.safe"), ("HX_MANUAL_SAFE_FLAG", work / "m.safe"),
    ("HX_AUTO_SAFE_FLAG", work / "a.safe"), ("HX_ELLEKIT_SAFE_FLAG", work / ".eksafemode"),
    ("HX_TWEAK_DIR", tweaks), ("HX_TWEAK_DIR_ALT", tweaks)]]
flags += ["-Werror", f"-DHX_PACKAGE_OWNER={os.getuid()}"]
LOADER = ["Sources/HelixLoader.c", "Sources/HXLog.c", "Sources/HXFilter.c",
          "Sources/HXDiscover.c", "Sources/HXValidate.c", "Sources/HXLoad.c",
          "Sources/HXJournal.c", "Sources/HelixStore.c", "Sources/HelixCompat.c",
          "Sources/HelixGenome.c", "Sources/HelixFlight.c"]
LIBS = ["-framework", "Foundation", "-framework", "CoreFoundation", "-lobjc"]

host = work / "Fixture.app" / "Fixture"
host.parent.mkdir()
compile_signed(host, [*flags, "Tests/HXTransactionHost.c", *LOADER, *LIBS, "-Wl,-export_dynamic"])
fixture = work / "fixture.dylib"
compile_signed(fixture, ["-dynamiclib", "Tests/HXTransactionFixture.c"])

(tweaks / "Alpha.plist").write_bytes(plistlib.dumps({"Filter": {"Executables": ["SpringBoard"]}}))
shutil.copy2(fixture, tweaks / "Alpha.dylib")

state.mkdir()
(state / "v3").write_bytes(b"unusable")
r = subprocess.run([host, "run", tweaks], env=env, capture_output=True, text=True)
print("rc:", r.returncode)
print("stdout:", r.stdout)
print("stderr:", r.stderr)
print("marker exists:", marker.exists())
print("flights:", list(state.glob("v3/flights/*")))
