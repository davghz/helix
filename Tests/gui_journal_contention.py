"""Exercise unavailable journal phases with the signed fixtures in test_loader."""
import errno
import fcntl
import os
import select
import signal
import struct
import subprocess
import time

from Tools.read_gui_flights import read_gui_flights


def wait_for_constructor(proc):
    deadline = time.monotonic() + 15
    while time.monotonic() < deadline:
        pid, status = os.waitpid(proc.pid, os.WNOHANG | os.WUNTRACED)
        if pid:
            if os.WIFSTOPPED(status) and os.WSTOPSIG(status) == signal.SIGSTOP:
                return
            proc.returncode = os.waitstatus_to_exitcode(status)
            raise RuntimeError(f"fixture exited before constructor stop: {proc.returncode}")
        time.sleep(.025)
    raise TimeoutError("first constructor did not stop")


def exercise_contention(host, tweaks, state, env, reset, candidate, real, failing):
    spool = state / "gui-flight.spool"
    for phase in ("BEGIN", "RETURNED", "FAILED"):
        reset()
        if phase == "FAILED":
            candidate("Alpha", dylib=failing)
        else:
            candidate("Alpha")
        candidate("Beta", dylib=real)
        inside = phase == "RETURNED"
        args = [host, "run" if inside else "prepare", tweaks]
        with subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True,
                              env=dict(env, HX_TEST_STOP="1") if inside else env) as proc:
            try:
                if inside:
                    wait_for_constructor(proc)
                elif not select.select([proc.stdout], [], [], 15)[0] or proc.stdout.readline() != "prepared\n":
                    raise RuntimeError("host did not publish PREPARED")
                with spool.open("r+b", buffering=0) as observer:
                    if phase == "FAILED":
                        # The next 160-byte BEGIN reaches the production limit.
                        # The first write of the FAILED detail then gets ENOSPC.
                        observer.truncate(4 * 1024 * 1024 - 160)
                    else:
                        # Hold this until the client exits. A blocking producer
                        # would hang on this lock and hit the deadline below.
                        fcntl.flock(observer, fcntl.LOCK_EX | fcntl.LOCK_NB)
                    started = time.monotonic()
                    if inside:
                        os.kill(proc.pid, signal.SIGCONT)
                    output, _ = proc.communicate(None if inside else "\n", timeout=15)
                    elapsed = time.monotonic() - started
            finally:
                if proc.poll() is None:
                    proc.kill()
                    proc.wait()
        error = errno.ENOSPC if phase == "FAILED" else errno.EWOULDBLOCK
        summary = ("rc=1 safe=0 scanned=2 matched=2 loaded=1 failed=1 code=4" if phase == "FAILED" else
                   "rc=2 safe=0 scanned=2 matched=2 loaded=2 failed=0")
        assert proc.returncode == 0 and summary in output, output
        log = (state / "loader.log").read_text()
        assert f"journal unavailable phase={phase} errno={error} " in log, log
        assert any("stem=Beta " in s and " result=loaded" in s for s in log.splitlines()), log
        flight, = read_gui_flights(state).values()
        phases = [struct.unpack_from("<I", r, 16)[0] for r in flight.records]
        assert phases == ([1] if phase == "BEGIN" else [1, 2]), phases
        print(f"contention phase={phase} errno={error} last_published={phases[-1]} "
              f"elapsed={elapsed:.3f}s {output.splitlines()[-1]}", flush=True)
