#!/var/jb/usr/bin/python3
"""Exercise the launchd program's spool maintenance against checkout-local state."""
import fcntl
import os
from pathlib import Path
import stat
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from Tools.build_tools import FLIGHT, PREFS, compile_signed


def check(label, condition):
    print(("PASS " if condition else "FAIL ") + label, flush=True)
    if not condition:
        raise AssertionError(label)


def exercise(work):
    checker = work / "hx_attrib"
    transport = ["-DCFPreferencesCopyAppValue=HXTestCopy", "-DCFPreferencesSetAppValue=HXTestSet",
                 "-DCFPreferencesAppSynchronize=HXTestSync", "Tests/PreferenceFixture.m",
                 "-fobjc-arc", "-framework", "Foundation"]
    compile_signed(checker, ["Tools/hx_attrib.c", *transport, *FLIGHT, *PREFS])
    state = work / "state"
    current = state / "gui-flight.spool"
    previous = state / "gui-flight.spool.1"

    env = dict(os.environ, HX_DISABLE="1", TMPDIR=str(work), HX_TEST_PREF_FILE=str(work / "prefs.plist"))

    def tick(ok=True):
        result = subprocess.run([checker, "--state-dir", state], capture_output=True, text=True,
                                env=env, timeout=15)
        if (result.returncode == 0) != ok:
            raise AssertionError(f"checker exited {result.returncode}: {result.stdout}{result.stderr}")
        return result

    tick()
    props = current.stat()
    check("mobile checker provisions an empty owner-only GUI spool on first run",
          os.geteuid() == props.st_uid == 501 and stat.S_IMODE(props.st_mode) == 0o600 and props.st_size == 0)
    state.chmod(0o750)
    data = bytes(range(256)) * (4 * 1024 * 1024 // 256)
    with current.open("ab", buffering=0) as writer:
        writer.write(data[:-1])
        tick()
        check("observer preserves directory mode, active inode and contents below 4 MiB",
              stat.S_IMODE(state.stat().st_mode) == 0o750 and current.stat().st_ino == props.st_ino
              and current.read_bytes() == data[:-1] and not previous.exists())
        fcntl.flock(writer, fcntl.LOCK_SH)
        writer.write(data[-1:])
        tick()
        check("observer defers rotation while a producer holds its shared lock",
              current.stat().st_size == len(data) and not previous.exists())
        fcntl.flock(writer, fcntl.LOCK_UN)
        previous.mkdir()
        tick(ok=False)
        check("failed snapshot publication preserves every active byte", current.read_bytes() == data)
        previous.rmdir()
        tick()
        check("4 MiB rotation publishes exact private snapshot and empties current inode",
              previous.read_bytes() == data and stat.S_IMODE(previous.stat().st_mode) == 0o600
              and current.stat().st_ino == props.st_ino and current.stat().st_size == 0)
        writer.write(b"next")
        check("descriptor opened before rotation appends to the current spool", current.read_bytes() == b"next")
        writer.write(data)
        tick()
        check("second rotation replaces the previous snapshot", previous.read_bytes() == b"next" + data
              and current.stat().st_ino == props.st_ino and not current.read_bytes())
    current.unlink()
    other = work / "other"
    other.write_bytes(b"untouched")
    other.chmod(0o600)
    current.symlink_to(other)
    tick(ok=False)
    check("observer rejects a symlink at the active spool", other.read_bytes() == b"untouched")
    current.unlink()
    os.link(other, current)
    tick(ok=False)
    check("observer rejects hard-linked active spool", other.stat().st_nlink == 2 and other.read_bytes() == b"untouched")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=ROOT) as temp:
        exercise(Path(temp))
