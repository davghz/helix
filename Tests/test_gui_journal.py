#!/var/jb/usr/bin/python3
"""Compare the directory journal and GUI spool under checkout-local kernel denials."""
import json
import os
from pathlib import Path
import stat
import struct
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from Tools.build_tools import compile_signed


def main():
    with tempfile.TemporaryDirectory(dir=ROOT) as temp:
        work = Path(temp)
        probe = work / "probe"
        compile_signed(probe, ["-Werror", "-Dlinkat=hxProbeLinkAt", "Tests/HXGUIJournalProbe.c",
                               "Sources/HXJournal.c", "Sources/HXLog.c", "-framework", "CoreFoundation"])
        legacy = work / "legacy"
        env = dict(os.environ, HX_DISABLE="1")
        subprocess.run([probe, "legacy", legacy], check=True, env=env)
        launch, = (legacy / "v3/flights").iterdir()
        files = sorted(p.name for p in launch.iterdir())
        assert files == ["00000000000000000001.bin", "intent.json"], files
        assert json.loads((launch / "intent.json").read_bytes())["image"] == "JournalProbe"
        print("legacy fixture files=" + ",".join(files), flush=True)

        state = work / "gui"
        state.mkdir(mode=0o755)
        spool = state / "gui-flight.spool"
        spool.touch(mode=0o600)
        # This also denies attempts to create a directory or a replacement
        # spool entry. Existing regular file contents remain writable.
        os.chflags(state, stat.UF_IMMUTABLE)
        try:
            with subprocess.Popen([probe, "gui", state], env=env) as proc:
                try:
                    assert proc.wait(timeout=15) == 0
                finally:
                    if proc.poll() is None:
                        proc.kill()
                        proc.wait()
        finally:
            os.chflags(state, 0)
        assert list(state.iterdir()) == [spool]
        data = spool.read_bytes()
        assert len(data) % 160 == 0
        records = [data[i:i + 160] for i in range(0, len(data), 160)]
        assert all(r[:4] in (b"HXFL", b"HXJD") for r in records)
        phases = [r for r in records if r[:4] == b"HXFL"]
        assert 0 < len(phases) < len(records)
        assert [struct.unpack_from("<I", r, 16)[0] for r in phases] == [1, 2, 3]
        assert [struct.unpack_from("<Q", r, 8)[0] for r in phases] == [1, 2, 3]
        assert all(struct.unpack_from("<HH", r, 4) == (2, 160) and
                   struct.unpack_from("<I", r, 24)[0] == proc.pid and
                   r[72:88] == phases[0][72:88] for r in phases)
        print(f"GUI fixture spool={len(data)} bytes record_size=160 "
              "phases=PREPARED,BEGIN,RETURNED directory_entries=1")


if __name__ == "__main__":
    main()
