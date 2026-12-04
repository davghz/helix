# Helix 0.5.0 — close the remaining gaps (Codex + Wren)

Read `plan/WORKORDER-1.0.md` and `HANDOFF.md` first for context. Helix is now the
live injector on this device: SpringBoard loads `CustomCoverLS` through Helix's
own `TweakLoader.dylib`. Everything below is measured on the device today.
Do not re-derive it, and do not regress it.

## What is already WORKING (do not break)

- `com.davghz.helix 0.4.0` installed and configured (`ii`).
- SpringBoard (pid 15538) logs `prepare`, accepted CustomCoverLS, then
  `result=loaded`. CustomCoverLS is mapped in the process. So the loader works.
- `Tests/test_loader.py` passes 100/100 as mobile after three fixes Wren applied:
  the flight journal no longer blocks loading when unwritable; `record()` tolerates
  a NULL journal; `HXLog` falls back to `loader-mobile.log` when a GUI process
  cannot append to the root-owned `loader.log`.

## GAP A — the flight journal is unavailable inside SpringBoard

Measured log line from the live process:

    journal unavailable error=Operation not permitted - loading without flight evidence

Facts:
- `/var/mobile/Library/Helix` and `v3/` are mobile-owned 0755; `v3/flights` is
  mobile-owned 1777. `mobile` CAN `mkdir` there. **SpringBoard CANNOT.**
- Proof of the sandbox difference: SpringBoard appends fine to a pre-existing
  0666 `loader-mobile.log`, but was denied creating a new directory under
  `v3/flights` (existing flight dirs are 0700 from a prior `mobile` run).
- Consequence: SpringBoard launches have no crash-attribution evidence at all.
  That is the single most important thing Helix is supposed to do better than
  ElleKit, and it is currently dark for the process that matters most.

Required design (pick and justify; do not guess):
1. Determine exactly which syscall returns EPERM inside the sandbox. Instrument
   with a diagnostic build if needed. Candidates: `openat` with `O_CREAT` on a new
   directory, `mkdirat`, `renameat`, `fchmod`, or the launch-directory `openat`
   with `O_DIRECTORY|O_NOFOLLOW`. Report the real errno and call, don't theorize.
2. Choose a journal mechanism that a sandboxed GUI process can actually use.
   Options to evaluate and recommend one:
   a. A pre-existing, pre-created journal file (never create-many-dirs) appended
      with one `write()` of a fixed-size record — appending works under this
      sandbox, as the log proves. Compaction by the supervisor, not the client.
   b. Write to a file descriptor inherited from the launching process (does the
      dyld hook give us one? check, do not assume).
   c. Defer the evidence to the external supervisor daemon, which runs
      unsandboxed, using only a best-effort `write()` of a single record from the
      sandboxed process.
   Whichever you pick, the property that must hold: **the absence of evidence
   must never prevent a tweak from loading**, and the presence of evidence must
   be achievable from SpringBoard.
3. Keep the existing record format if you can (160-byte schema 2) so the
   attribution rules in `plan/PLAN.md` section 4 still apply. If you must change
   it, bump the version and keep a reader for the old one.

## GAP B — HermesPresence cannot load because it is unsigned

Measured `dlerror`:

    code signature in '/var/jb/usr/lib/TweakInject/HermesPresence.dylib'
    not valid for use in process: mapped file has no cdhash, completely
    unsigned? Code has to be at least ad-hoc signed.

This is not a Helix bug. Do NOT modify HermesPresence — it belongs to another
project and its install state is not ours to change. Instead:
- Make Helix REPORT it well: the loader must distinguish "unsigned / no cdhash /
  invalid signature" from a generic dlopen failure and surface it as a specific
  reason code plus a one-line human-readable explanation naming the file and the
  fix (ad-hoc sign). A user seeing this should not have to read dlerror prose.
- Add a test for that classification using a deliberately unsigned fixture dylib.

## GAP C — attribution still has no observer

`Tools/hx_attrib` exists and is packaged, but nothing runs it. The plan calls for
launchd. Add a LaunchDaemon (label `com.davghz.helix.attrib`, `ProgramArguments`
absolute, runs as mobile) that invokes `hx_attrib` on load and on an interval, and
make sure it can never recursively inject: it must run with `HX_DISABLE=1`.
Verify by reading back the plist and by confirming the job's program path exists.

## Constraints

- On-device toolchain only: `/var/jb/usr/bin/clang-16 -isysroot
  /var/jb/usr/share/SDKs/iPhoneOS.sdk -fuse-ld=/var/jb/usr/bin/ld64 -target
  arm64-apple-ios15.0`, sign with `ldid -S -Cadhoc`. No `/bin/sh`; use
  `/var/jb/usr/bin/bash`. Device has NO `pgrep`, NO `strings`, NO `log` binary,
  NO `setsid`. Use `ps ax -o pid=,comm=`, `llvm-strings`, `os_log`.
- Do NOT install, do NOT respring, do NOT modify `/var/jb/usr/bin/sbreload`, do
  not touch `/var/jb/usr/lib/TweakInject/*`, do not write outside your copy.
  Leave the installed 0.4.0 running.
- Keep `Tests/test_loader.py` at 100/100 and `Tests/test_gaps.py` at 35/35. If a
  test encodes behaviour you are deliberately changing, update the test AND say
  so explicitly in your report with the old vs new expectation.
- Bump `control` to 0.5.0.
- Every claim needs pasted real output. A false pass is worse than a failure.

## Deliverables

- Code for Gaps A, B, C.
- Tests: the journal mechanism proven from a *simulated* sandboxed identity (you
  cannot respring to get real SpringBoard — instead demonstrate the exact syscall
  that fails and prove your chosen mechanism uses only calls that succeed; state
  clearly which part is simulated).
- `HANDOFF-0.5.0.md`: what changed, the exact EPERM syscall you identified, the
  chosen journal mechanism and why, real test output, and what remains unverified
  until a respring.
- A `packages/*_0.5.0_*.deb` that builds cleanly.

Work now.
