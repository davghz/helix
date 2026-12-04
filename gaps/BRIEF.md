# Helix 0.4.0 — close two gaps (task brief)

You are building on an existing, installed iOS jailbreak package. Read this whole
file before writing code.

## Facts about the machine and the tree

- Device: iPhone X (iPhone10,6), iOS 15.6.1, jailbroken with Dopamine 3.0.13,
  rootless (bootstrap at `/var/jb`). arm64.
- Project root: `/var/jb/var/mobile/hermes/work/helix`. You may write here.
- Helix 0.3.0 is INSTALLED (`dpkg -l com.davghz.helix`). Do not install, remove,
  or respring. Do not write anything under `/var/jb/usr`, `/var/jb/Library`, or
  `/var/jb/var/lib/dpkg` — those are root-owned. Build artifacts only; the
  operator performs the install.
- Compile with the on-device toolchain, exactly like the existing `build.py`:
  ```
  /var/jb/usr/bin/clang-16 -isysroot /var/jb/usr/share/SDKs/iPhoneOS.sdk \
      -fuse-ld=/var/jb/usr/bin/ld64 -target arm64-apple-ios15.0 ...
  ```
  Sign every binary you intend to RUN with `ldid -S -Cadhoc <file>`.
  An unsigned binary dies with `Killed: 9` and looks like a code bug.
- Useful tools live at `/var/jb/usr/lib/llvm-16/bin/` (`llvm-nm`, `llvm-objdump`).
  Bare `nm`, `otool`, `objdump` do not exist. There is no `/bin/sh`, use
  `/var/jb/usr/bin/bash`. Python 3 is `/var/jb/usr/bin/python3`.
- `PreferenceLoader` 2.2.6 is installed. It reads **specifier plists** from
  `/var/jb/Library/PreferenceLoader/Preferences/<Name>/<Name>.plist`.
  `/var/jb/Library/PreferenceBundles/` is currently empty. `Preferences.framework`
  exists at `/System/Library/PrivateFrameworks/Preferences.framework` but ships
  **no headers in the SDK** — so a PreferenceBundle must forward-declare the
  classes it uses and bind them at load time.

## Existing code you are extending

    Sources/HelixDNA.h        genome structs (HXGene, HXGenome), pure C
    Sources/HelixGenome.c     load/save/observe/report/evolve, C only, no ObjC
    Sources/HelixLoader.c     the loader engine, exposes HXLoaderRun() + report
    Sources/HelixLoader.h     HXLoaderReport / HXLoadResult
    Sources/HelixLoader.m     the in-process agent (constructor), ObjC
    Sources/HelixSubstrate.c  CydiaSubstrate ABI (MSHook*) — DO NOT TOUCH
    Sources/HelixHook.c       inline hook, known-blocked — DO NOT TOUCH
    build.py                  builds framework + TweakLoader.dylib + .deb
    control                   package metadata (currently 0.3.0)

State file is a struct-dumped blob at `/var/mobile/Library/Helix/genome.bin`
**and** the loader logs to `/var/mobile/Library/Helix/loader.log`.
Note the rootless trap: `/var/mobile` and `/var/jb/var/mobile` are DIFFERENT
directories on this device, not symlinks. The genome path above is correct as
written — keep both paths exactly as they are.

## GAP 1 — crash attribution is dead code

In `Sources/HelixLoader.m`, `gOurFault` is declared, read at line ~107, and
**never assigned**. So `hxGenomeReport(..., gOurFault)` always reports
`crashed = false`, and the genome can never learn that a process died because of
a tweak it injected. Confirmed by grep: two occurrences, one declaration, one
read. The comment claims "a crash before this point is caught by the previous
process's recorded attempts" — nothing implements that either; `attempts` is
incremented but no observer exists to say "the process that was mid-injection
never checked in".

Build a real attribution path, **out of process**, so it survives the die-in-the-
child problem:

- Before `dlopen`, write an "in-flight" record: process name, bundle id, the
  exact tweak about to be loaded, generation, and a monotonic timestamp. One
  bespoke small file (or one append record) per process, atomic via temp+rename.
- On successful settle (the existing 5s `dispatch_after`), clear the in-flight
  record and record success.
- A crash leaves the record behind. Something that is NOT the dying process must
  notice it. Implement that as a **standalone checker executable**
  (`Tools/hx_attrib`), not inside the loader: it reads in-flight records, and
  for any record whose process is no longer alive (check via `kill(pid,0)`
  recorded pid, or a boot-time/timestamp bound if the pid is gone/ambiguous),
  it increments `crashes` and applies the crash penalty for that tweak+process
  pair, then archives the record. Be conservative: if it cannot prove the
  process died after the injection began, treat it as "unknown", not a crash.
- Add the fields you need to `HXGene` (e.g. `quarantined`, `quarantineReason`
  as a small enum, `consecutiveCrashes`) and bump the on-disk genome format
  version. **Handle the old format**: if `version` does not match, migrate
  fields that still map and reset the rest. Do not silently discard a user's
  genome, and do not crash on it.
- Quarantine rule: N consecutive confirmed crashes (N configurable, default 3)
  sets `quarantined = 1` and a reason enum such as
  `HXQ_REASON_REPEATED_CRASH`. A quarantined tweak+process pair must be skipped
  by the loader and must say so in the report and the log.

## GAP 2 — no user-visible state, no why, no retry

There is currently no way for a user to see what Helix believes, why something
stopped loading, or to undo it. Build two pieces:

1. **A state file any tool can read** — `Tools/hx_state` prints and can modify
   Helix's view: list genes with fitness/attempts/successes/crashes/quarantined/
   reason in a stable, machine-readable form (`--json`) and a human form, plus
   `hx_state unquarantine <process> [<tweak>]` and `hx_state reset`.
   This is the nonprivileged test surface: it must work as `mobile` with no root
   and no respring.

2. **A settings pane** — `Layout/Library/PreferenceLoader/Preferences/Helix/Helix.plist`,
   a PreferenceLoader **specifier plist** (see the installed CustomCover pane at
   `/var/jb/Library/PreferenceLoader/Preferences/CustomCover/CustomCover.plist`
   for the exact dialect: `PSLinkCell`, `PSGroupCell` with `footerText`,
   `PSSwitchCell` with `defaults`/`key`, `PSListItemsController` with
   `validTitles`/`validValues`).
   It must show, for the settings it exposes, **saved value vs currently active
   value**, validate input rather than silently accepting or silently correcting
   it, and offer a **scoped, confirmed reset** that names what it restores.
   Put the pane's keys in a real preferences domain and document the domain.
   If a specifier plist cannot express saved-vs-active, say so in `GAPS.md` and
   implement the smallest custom `PSListController`-based PreferenceBundle that
   can — but only after the specifier route has been shown to be insufficient,
   and forward-declare the private classes rather than pulling in headers that
   do not exist.

## Deliverables

- Working code in the tree above, integrated so `build.py` produces a 0.4.0 deb.
  Bump `control` to 0.4.0 and keep `Architecture: iphoneos-arm64`.
- `Tools/hx_attrib` and `Tools/hx_state`, both building with a `Tools/Makefile`
  or a `build_tools.py`, both signed, both runnable as `mobile`.
- Tests under `Tests/` that actually run on this device and print a pass/fail
  line per assertion, in the style of the existing `Tests/test_preflight.py`.
  Cover at minimum: old-format genome migration, in-flight record left behind
  then attributed, record for a still-living process NOT attributed, three
  consecutive crashes causing quarantine, unquarantine clearing it, and the
  saved-vs-active distinction in whatever form you implemented it.
- `GAPS.md` at the project root: what you built, what you verified with real
  command output, what is unverified, and every place you had to guess.

## Rules

- Never claim a test passed unless you ran it and pasted its real output. If
  something fails and you cannot fix it, write down the failure exactly. A false
  success claim is worse than a reported failure.
- Do not install, do not respring, do not write outside the project root (except
  the two runtime paths `/var/mobile/Library/Helix/*` which you may read and
  create for tests — back up any existing file first).
- Do not touch `HelixSubstrate.c`, `HelixHook.c`, or anything about inline
  hooking. That capability is blocked by kernel code signing and is out of
  scope for this task.
- ASCII only in source and docs.
- Keep the existing public functions working: `HXLoaderRun`, `HXLoaderRunDefaults`,
  `HXLoaderVersion`, and the genome API in `HelixDNA.h` may gain functions but
  must not lose or change the meaning of existing ones without saying so.
