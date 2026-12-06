# Helix

A tweak injection layer for rootless iOS (Dopamine / palera1n), built to replace
ElleKit. It provides a CydiaSubstrate-compatible ABI and owns the system tweak
loader slot that Dopamine's dyld hook inserts into every process.

Developed on-device: iPhone10,6 (iPhone X), iOS 15.6.1, Dopamine 3.0.13,
bootstrap at `/var/jb`.

## Status — 0.5.0, running on hardware

Verified on the device, with evidence:

- SpringBoard loads its tweaks through **Helix's own**
  `/var/jb/usr/lib/TweakLoader.dylib`, not ElleKit's injector.
- Every GUI launch is journaled. A real launch record read back with
  `Tools/read_gui_flights.py` shows `SpringBoard pid=22307` with per-tweak
  `PREPARED -> BEGIN -> RETURNED` transitions.
- `Tests/test_loader.py` 100/100, `Tests/test_gaps.py` 35/35,
  `Tests/test_loader_archive.py` 21/21, as user `mobile`.
- The package installs and configures cleanly (`ii`).

What is **not** claimed:

- ElleKit is still installed and still supplies the
  `CydiaSubstrate.framework/CydiaSubstrate` symlink target. Helix owns the loader;
  it does not yet own that ABI path. Removing ElleKit is the final migration step.
- In-process **C function** hooking works on Dopamine 15.6.1 (iPhone X), in the
  executable and in the shared cache. `mprotect(RW)` on `__TEXT` fails with EACCES,
  but `mach_vm_protect(R|W|VM_PROT_COPY)` succeeds, and the patched code runs. It has
  not yet been tested inside a container-sandboxed app. See "Capability" below.
- Crash attribution records an *attempt window*. It does not prove which
  instruction faulted. Attribution is deliberately conservative: anything it
  cannot corroborate is recorded as unknown.

## How the loader works

`HelixLoader.c` is orchestration only. The work is split into modules that can be
unit-tested in a host process with no jailbreak:

| Module | Responsibility |
| --- | --- |
| `HXDiscover` | Union the two tweak-directory spellings, enumerate each inode once, detect duplicate stems |
| `HXFilter` | Binary/XML/OpenStep filter plists. `Bundles` matches bundle identifiers, `Executables` matches executable basenames, `Classes` matches registered classes. `Mode` and `CoreFoundationVersion` supported |
| `HXValidate` | Bounded Mach-O validation: magic, slice, cpusubtype, `MH_DYLIB`, load-command bounds, install name |
| `HXLoad` | Per-process once-guard, ordered gates, acknowledged `BEGIN` before `dlopen`, recheck of file identity after the constructor |
| `HXJournal` | Pre-commit intent manifest plus a 160-byte versioned flight record |
| `HXLog` | One append per event; falls back to a process-writable file when a GUI process is denied the main log |

Two design rules worth stating, because both were learned the hard way:

1. **Evidence must never block a load.** A sandboxed GUI process can be denied
   filesystem operations that a shell can perform. Refusing to load when the
   journal is unwritable makes an injector that silently loads nothing. Journal
   failures are logged and the load proceeds.
2. **A silent process is worse than a broken one.** SpringBoard could not append
   to a root-owned log and was therefore invisible in the record while happily
   loading tweaks. Logging now falls back to a path the loading process can write.

### The GUI journal

iOS denies `linkat` (syscall 471) to SpringBoard. The 0.4 loader built its flight
record with a hard-link-then-rename sequence and got `EPERM` mid-publish, which
disabled all SpringBoard evidence. That was confirmed from the device's own
sandbox log, not inferred:

```
Sandbox: SpringBoard(15538) deny(1) syscall-unix 471
syscall.h: SYS_linkat = 471
```

0.5.0 appends fixed 160-byte frames to a pre-created file
(`gui-flight.spool`, mode 0600, owned by `mobile`) using a single `write()` and no
directory-entry changes, so the sandboxed path touches only operations that are
permitted. Non-GUI clients still use the private per-launch directory format.
`hx_attrib` alone compacts the spool.

## Capability

| Tier | Mechanism | Status |
| --- | --- | --- |
| 1 | Objective-C runtime swizzling (`MSHookMessageEx`) | works in-process, no privilege |
| 2 | C function hooking (`MSHookFunction`, `LHHookFunctions`, `MSHookMemory`, `LHPatchMemory`) | works in-process. A `VM_PROT_COPY` writer issues the raw `mach_vm_protect` trap from Helix's own page and suspends other threads while it writes. A full ARM64 prologue relocator handles B/BL/B.cond/CB/TB/ADR/ADRP and literal loads. `HXHookMemoryRaw` and `HXHookMemoryRawFallback` let an out-of-process writer take over. See `Tests/hook/` |
| 2b | Symbol-pointer rebinding (`HXRebindSymbols`, `hx_apply_interpose`) | works. It applies `__interpose` tuples, which dyld ignores in dlopen()ed tweaks |

`Helix.framework/Helix` is mapped into SpringBoard and exports
`MSHookFunction`, `MSHookMessageEx`, `MSGetImageByName`, `MSFindSymbol` — the four
symbols `basebin/rootlesshooks.dylib` imports.

## Build

On the device, no Theos required:

```sh
/var/jb/usr/bin/python3 build.py
```

Uses `clang-16` from the bootstrap with `iPhoneOS.sdk`, links with `ld64`, signs
with `ldid -S -Cadhoc`, and writes `com.davghz.helix_<version>_iphoneos-arm64.deb`
here and in `packages/`.

## Install

```sh
sudo dpkg -i packages/com.davghz.helix_0.5.1_iphoneos-arm64.deb
```

The package's postinst exits without restarting processes. A new process picks up
the installed loader on its next launch.

Back out to the previous loader at any time with the older archive.

## Tests

All run on-device as `mobile`, no root:

```sh
/var/jb/usr/bin/python3 -B Tests/test_loader.py
/var/jb/usr/bin/python3 -B Tests/test_gaps.py
/var/jb/usr/bin/python3 -B Tests/test_libhooker_images.py
/var/jb/usr/bin/python3 -B Tests/test_image_lookup.py
/var/jb/usr/bin/python3 -B Tests/test_ips_evidence.py
/var/jb/usr/bin/python3 -B Tests/test_tweak_providers.py
/var/jb/usr/bin/python3 -B Tests/test_loader_archive.py packages/<deb>
```

Read live GUI evidence:

```sh
/var/jb/usr/bin/python3 -B Tools/read_gui_flights.py /var/mobile/Library/Helix
```

The checkout reader also accepts `--incident PATH.ips`. It can identify a
journaled tweak containing the reported faulting instruction when the process,
image UUID, and instruction address agree. Determining the cause of the crash
requires separate evidence.

### Checking which library supplies a tweak’s hooks

Run `python3 -B Tools/check_tweak_providers.py --live` to check the running
processes on the arm64 device. This matches the executable path, PID, process
start time, and boot identity against the journal. Omit `--live` to inspect
retained launches. It checks
each installed tweak against the recorded loader returns and the Mach-O imports
of the installed binary and its required third-party libraries. It exits with status 1 when a provider is mixed or
unverified. A wrapper that loads a second library dynamically needs independent
evidence for the second library. A successful load alone establishes that the
constructor returned.

In the 0.5.1 candidate, `MSGetImageByName` accepts a loaded image path or a unique
basename. `MSCloseImage` accepts a borrowed reference and leaves its lifetime with the
caller. `MSFindSymbol` looks up a symbol in four steps:
1. public exports, through dyld;
2. the image's own `LC_SYMTAB`, which holds private and static symbols;
3. for shared-cache images, the cache's local-symbol file (`.symbols`, checked by UUID);
4. with a null image, the global exports and then every loaded image's symtab.

The framework also exports the libhooker calls `LHOpenImage`, `LHCloseImage`,
`LHFindSymbols`, `LHStrError`, `LHHookFunctions`, `LHPatchMemory` and
`LHExecMemory`. `LHFindSymbols` writes every result and reports whether all names
resolved. `LHHookFunctions` and `LHPatchMemory` return the number of entries
applied. The loader
also honors the ElleKit safe-mode marker and the two legacy safe-mode variables
when they reach loader entry.

## Layout

```
Sources/            loader, modules, substrate ABI, state, journal
Tools/              hx_state (inspect/modify state), hx_attrib (attribution sweep),
                    read_gui_flights.py (decode the spool)
Tests/              on-device suites and fixtures
Layout/, layout/    package staging
plan/               architecture (PLAN.md) and work orders
HANDOFF.md          module map and verified/unverified split for 0.4.0
HANDOFF-0.5.0.md    the same for 0.5.0, including the linkat finding
```

## Licence

GPL-3.0. See `LICENSE`.
