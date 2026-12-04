# Helix 1.0 — implementation brief (Codex + Wren)

Helix is NOT an experiment and NOT a companion to ElleKit. Helix is the tweak
injection layer for this device, built to replace ElleKit and be better than it.
The genetic/DNA framing is retired: no fitness, no mutation, no dormancy scoring,
no "genome" as a metaphor in user-facing surfaces. Keep the file name
`HelixDNA.h` / `HelixGenome.c` if a rename would churn call sites, but treat them
as a legacy state store, nothing more. Do not extend them.

Read `plan/PLAN.md` first. It is the architecture. This file is the work order.

## Where things stand, measured today (do not re-derive)

- Helix 0.4.0 is INSTALLED and CONFIGURED (`ii`).
- `/var/jb/usr/lib/TweakLoader.dylib` is Helix's 89,760-byte loader and IS mapped
  into SpringBoard (pid 11401 at time of writing).
- `libinjector.dylib` is NOT mapped in SpringBoard (0 hits). `libellekit.dylib`
  IS mapped (835 exports) and supplies the substrate ABI.
- `CustomCoverLS.dylib` loads in SpringBoard. Your tweak still works.
- Therefore: Helix occupies the loader slot and is loading tweaks; ElleKit is
  still the injected ABI. That is the hybrid to end in M4, not now.
- The loader's own log (`/var/mobile/Library/Helix/loader.log`) records only
  non-GUI processes because the file is root:wheel 0644 and SpringBoard runs as
  mobile. It cannot append. This is why there are zero SpringBoard log lines
  despite SpringBoard clearly having loaded the loader.

## Objective for this pass

Modular, agent-built, production-grade tweak injection. Concretely, in order:

1. **Observability first.** A loader whose loads are invisible is undebuggable.
   Move logging to a path the loading process can always write: open the log
   O_WRONLY|O_APPEND|O_CREAT with mode 0666 and, if open fails with EACCES,
   fall back to the system log. Log to `/var/mobile/Library/Helix/loader.log`
   normally and `NSLog`/`os_log` always for GUI processes. Include: image name,
   bundle id, matched tweak stems, resolved partner paths, load result, and the
   identity of whichever binary performed the load (`_NSGetExecutablePath` plus
   the constructor-supplied image path). A GUI process must never be a silent
   blank in the record.

2. **Modularise the loader.** `Sources/HelixLoader.c` is one 542-line file doing
   enumeration, filter parsing, Mach-O validation, dlopen, logging and policy.
   Split into modules with one job each and a header per module:
   `HXFilter` (plist parse + bundle/executable/class matching), `HXValidate`
   (bounded Mach-O header check: magic, slice, cpusubtype, MH_DYLIB, load-command
   bounds, install_name), `HXDiscover` (directory enumeration, dedupe by dev/inode,
   the two root spellings), `HXLoad` (dlopen + handles + per-process transaction),
   `HXJournal` (flight records), `HXLog` (the writer above). `HelixLoader.c`
   becomes orchestration only. Every module must be unit-testable in a host
   process with no jailbreak.

3. **Fix the filter bug now.** `hx_plist_wants_us` compares BOTH the bundle id and
   the image name against `Filter.Bundles` and `Filter.Executables`. Substrate
   semantics: `Bundles` is bundle identifiers only, `Executables` is executable
   basenames only. Today a `Bundles` entry of `com.apple.springboard` only works
   because of the loose `hasSuffix:` fallback, and an `Executables` entry of
   `com.apple.springboard` wrongly matches nothing-wrong-but-lucky. Separate the
   two comparisons properly, add `Classes` via `NSClassFromString` without loading
   an image, and treat a missing/empty Filter as a rejection with a reason.

4. **One transaction per process.** Present: no guard against recursive entry and
   no record that a load attempt began. Add a process-wide once-guard plus a
   pre-commit intent record (the plan's flight record) so a launch that dies
   inside `dlopen` is diagnosable from outside rather than inferred.

5. **Safe mode that cannot itself break.** Honour, in this order and before any
   CoreFoundation/logging/allocation: `HX_DISABLE`, `DISABLE_TWEAKS`,
   `/var/jb/basebin/.safe_mode`, `/var/jb/var/lib/helix/manual.safe`,
   `/var/mobile/Library/Helix/auto.safe`. Any indeterminate stat result means
   "load nothing".

## Constraints

- Build with the on-device toolchain already used by `build.py`:
  `/var/jb/usr/bin/clang-16 -isysroot /var/jb/usr/share/SDKs/iPhoneOS.sdk
  -fuse-ld=/var/jb/usr/bin/ld64 -target arm64-apple-ios15.0`, sign with
  `ldid -S -Cadhoc`. No `/bin/sh`; use `/var/jb/usr/bin/bash`.
- Keep the four exported substrate symbols and the install paths working:
  `MSHookFunction`, `MSHookMessageEx`, `MSGetImageByName`, `MSFindSymbol` from
  `Library/Frameworks/Helix.framework/Helix`, and the loader at
  `usr/lib/TweakLoader.dylib`. Do not break `CustomCoverLS` or `PreferenceLoader`.
- Do NOT install, do NOT respring, do NOT touch `/var/jb/usr/bin/sbreload`, do not
  write outside your working copy. The operator installs.
- Do not attempt in-process inline C patching of signed pages. It SIGBUSes; that
  is kernel code signing. Objective-C swizzling in-process is fine and is tier 1.
- Every claim of "works" needs a command whose real output you pasted. A false
  pass is worse than a reported failure.
- ASCII only in source and docs.

## Deliverables

- The modular loader sources plus `Sources/*.h` headers.
- Unit tests runnable on this device as mobile, in the style of
  `Tests/test_gaps.py` (one PASS/FAIL line per assertion, real output).
  Cover: bundle-vs-executable filter separation (including the
  `com.apple.springboard` vs `SpringBoard` trap in both directions), OpenStep +
  binary + XML plist parsing, Mach-O validation accepting a real dylib and
  rejecting a truncated/ wrong-CPU/ non-MH_DYLIB file, dedupe of the two tweak
  directory spellings, recursive-entry guard, safe-mode gate ordering, and a log
  line actually being written for a simulated GUI process identity.
- `Tools/hx_state` still works against the live v1/v2 state and against a
  fixture directory. Do not regress the three fixes already applied in
  `Sources/HelixStore.c` and `Tools/build_tools.py`.
- `HANDOFF.md`: module map (file -> responsibility -> test), what you verified
  with real output, what is unverified, and the next milestone.

Work now. Report at the end with the test output pasted verbatim.
