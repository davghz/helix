# Helix

Helix is the tweak-injection layer for a rootless iOS jailbreak (Dopamine /
palera1n) — the piece that loads every tweak into every app and provides the
hooking primitives those tweaks call. It is a drop-in replacement for ElleKit:
it owns the system tweak-loader slot that Dopamine's dyld hook inserts into each
process, and it supplies the full CydiaSubstrate / libhooker ABI
(`MSHookFunction`, `MSHookMessageEx`, `LHHookFunctions`, symbol lookup, in-process
`__TEXT` patching, …) that both tweaks and Dopamine's own `rootlesshooks` import.
One package provides the loader, the hooking engine, the substrate ABI symlinks,
a crash-quarantine/safe-mode supervisor, and a Preferences pane.

Developed on-device: iPhone10,6 (iPhone X), iOS 15.6.1, Dopamine 3.0.13,
bootstrap at `/var/jb`.

## Status — 1.0.0, running on hardware

Verified on the device, with evidence:

- Helix **fully replaces ElleKit**. The `replace` package owns the tweak loader
  (`/var/jb/usr/lib/TweakLoader.dylib`) and the `CydiaSubstrate`, `libsubstrate`,
  `libhooker` and `libblackjack` ABI paths — all symlinked to
  `Helix.framework/Helix` — and ElleKit is removed. SpringBoard and every app
  load their tweaks through Helix's own loader.
- Every GUI launch is journaled. A real launch record read back with
  `Tools/read_gui_flights.py` shows `SpringBoard pid=22307` with per-tweak
  `PREPARED -> BEGIN -> RETURNED` transitions.
- `Tests/test_loader.py` 100/100, `Tests/test_gaps.py` 35/35,
  `Tests/test_loader_archive.py` 21/21, as user `mobile`.
- The package installs and configures cleanly (`ii`).
- In-process **C function** hooking works on Dopamine 15.6.1 — in the main
  executable, in the shared cache, and **inside a container-sandboxed App Store
  app** (verified live: a shared-cache `libSystem cbrt` hook under YouTube's
  sandbox returns the replacement and a working original). `mprotect(RW)` on
  `__TEXT` fails EACCES; `mach_vm_protect(R|W|VM_PROT_COPY)` succeeds and the
  patched code runs. See "Capability" below.

What is **not** claimed:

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
| 1 | Objective-C runtime swizzling (`MSHookMessageEx`, legacy `MSHookMessage`, libblackjack `LBHookMessage`) | works in-process, no privilege |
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

Two package variants are built from `Layout/DEBIAN/<variant>/`:

```sh
/var/jb/usr/bin/python3 build.py                     # coexist (default)
/var/jb/usr/bin/python3 build.py --variant replace   # gated, see below
sudo dpkg -i packages/com.davghz.helix_1.0.0+replace_iphoneos-arm64.deb
```

- **coexist** (`1.0.0`): `Depends: ellekit`. Helix owns only
  `/var/jb/usr/lib/TweakLoader.dylib`, taken with `dpkg-divert` in preinst (ElleKit's
  copy goes to `TweakLoader.dylib.ellekit`), not with `Replaces`. ElleKit upgrades no
  longer collide with Helix, and removing Helix restores ElleKit's loader (postrm also
  recreates ElleKit's link when 0.5.1's `Replaces` already took the path from ElleKit's
  file list). ElleKit keeps providing CydiaSubstrate, libsubstrate, libhooker and
  libblackjack.
- **replace** (`1.0.0+replace`): `Provides: mobilesubstrate (= 99),
  org.coolstar.libhooker (= 1.6.9)`, `Conflicts`/`Replaces: ellekit`. It ships
  `CydiaSubstrate.framework/CydiaSubstrate`, `libsubstrate.dylib`, `libhooker.dylib`
  and `libblackjack.dylib` as links to `Helix.framework/Helix`, `TweakInject.dylib`
  as a link to `TweakLoader.dylib`, and the `MobileSubstrate/DynamicLibraries` →
  `TweakInject` link. Dopamine's `rootlesshooks.dylib` imports `MSHookFunction`
  through CydiaSubstrate, so `build.py --variant replace` refuses to build unless
  `REPLACE_READY` (Tools/packaging.py) or `HX_REPLACE_READY=1` is set **and**
  `Tests/ReplaceGateProbe.c` proves the staged framework's `MSHookFunction` patches a
  function and returns a working original.

Both postinsts load the `com.davghz.helix.attrib` job right away (`launchctl
bootstrap`, after a `bootout` when it is already loaded, falling back to `load -w`)
and never fail the install or restart anything. prerm boots the job out on remove.
A new process picks up the installed loader on its next launch.

## Crash protection

- **Per-tweak skips.** An unreadable or invalid filter plist or dylib, or a package file
  replaced between discovery and `dlopen`, skips only that tweak with a logged reason.
  The remaining tweaks of the process still load.
- **Sandboxed apps.** A denied lookup of `auto.safe` (EACCES/EPERM) means "flag absent"
  and a denied state directory means "no policy, no journal"; tweaks still load.
- **Pair quarantine.** `hx_attrib` (every 60 s, as mobile) reads the v3 journals. A
  process that died while a `BEGIN` window was open (inside `dlopen` of one tweak) is an
  attributed death of that (process, tweak) pair. `CrashThreshold` consecutive
  attributed deaths (default 3) quarantine the pair; a clean `RETURNED` ends a streak.
  `hx_state unquarantine PROCESS [TWEAK]` lifts it. Each launch counts once
  (`attrib.seen`), and consumed non-GUI launch directories are deleted.
- **SpringBoard safe mode.** While SpringBoard loads its tweaks, and for 30 s after, a
  crash signal writes `/var/mobile/Library/Helix/auto.safe` (or ElleKit's
  `/var/mobile/.eksafemode` when that fails); the next SpringBoard comes up with no
  tweaks. A respring of that safe-mode SpringBoard (SIGTERM/SIGINT) clears both flags,
  as does `hx_state safe-mode off`. `hx_state safe-mode [on|off]` shows or sets it.
- **Volume Up at boot.** Holding Volume Up while SpringBoard launches enters safe mode
  for that boot, matching ElleKit's MobileSafety trigger. The loader reads the button
  through the private `IOHIDEventSystemClient` HID SPI (the same path ElleKit uses) and,
  if it is held, writes the `auto.safe` flag before the gate is read so the launch loads
  no tweaks. An unreadable or released button never triggers it, and the check runs only
  in SpringBoard. A respring clears it like any other automatic entry.
- **Safe-mode indicator.** When SpringBoard comes up in automatic/ElleKit safe mode, an
  alert ("Safe Mode") reports that tweaks are off and how to leave — respring or
  `hx_state safe-mode off` — with an *Exit Safe Mode* button that clears the flag and
  resprings. UIKit is reached through the Objective-C runtime, so the loader gains no
  UIKit link dependency; the alert is deferred to the main queue once the UI is up and
  never blocks the boot. (ElleKit's red status bar and status-bar re-tap are omitted as
  fragile reimplementations of private UIKit internals.)
## Tests

All run on-device as `mobile`, no root:

```sh
/var/jb/usr/bin/python3 -B Tests/test_loader.py
/var/jb/usr/bin/python3 -B Tests/test_gaps.py
/var/jb/usr/bin/python3 -B Tests/test_libhooker_images.py
/var/jb/usr/bin/python3 -B Tests/test_image_lookup.py
/var/jb/usr/bin/python3 -B Tests/test_ips_evidence.py
/var/jb/usr/bin/python3 -B Tests/test_tweak_providers.py
/var/jb/usr/bin/python3 -B Tests/test_loader_archive.py [--replace-stage] packages/<deb>
/var/jb/usr/bin/python3 -B Tests/test_maintainer_scripts.py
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

Objective-C message hooking is served through three entry points that share one
core. `MSHookMessageEx(cls, sel, imp, &orig)` is the modern form. `MSHookMessage(cls,
sel, imp, prefix)` is the legacy pre-Ex form: it returns the original `IMP`
directly and, when `prefix` is non-NULL, also publishes the original as
`<prefix><selector>` on the owning class so an old-style tweak can call through.
`LBHookMessage(cls, sel, imp, &orig)` is libblackjack's form; unlike ElleKit, which
ships it returning `void`, Helix returns the real `enum LIBHOOKER_ERR`
(`LIBHOOKER_OK`, or `LIBHOOKER_ERR_SELECTOR_NOT_FOUND` when the selector is not
implemented — in which case, matching ElleKit's semantics, it adds nothing). All
three replace an existing instance method, else an existing class method on the
metaclass. `MSHookIvar` is not an exported symbol in either Substrate or Helix: it
is a header-only C++ template in Theos's `CydiaSubstrate.h`/`substrate.h`, so a
tweak gets it from the Theos SDK and it expands inline to an `ivar_getOffset`
computation that needs no runtime support from the loader.

## Layout

```
Sources/            loader, modules, substrate ABI, state, journal
Tools/              hx_state (inspect/modify state), hx_attrib (attribution sweep),
                    read_gui_flights.py (decode the spool)
Tests/              on-device suites and fixtures
Layout/             package staging (Layout/DEBIAN/{coexist,replace}: control + maintainer scripts)
plan/               architecture (PLAN.md) and work orders
HANDOFF.md          module map and verified/unverified split for 0.4.0
HANDOFF-0.5.0.md    the same for 0.5.0, including the linkat finding
```

## Licence

GPL-3.0. See `LICENSE`.
