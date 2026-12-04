# Helix 0.4.0

Built on the iPhone X for arm64 iOS 15. The package is
`com.davghz.helix_0.4.0_iphoneos-arm64.deb` in this directory, with an
identical copy under `packages/`. The device integration suite passed 35/35
assertions as mobile. Commands and their output follow the implementation notes.

## What the loader records

The package builds the constructor in `Sources/HelixLoader.c`. The old
Objective-C constructor now delegates to the same engine. Every eligible
`dlopen` writes a record first. Concurrent or reentrant scans in one process
share a journal. Each entry identifies the process name, bundle ID, full plist
stem, generation, monotonic start time, and phase. The header records PID,
process start time when available, boot UUID, and genome reset epoch. Readers
see an entire revision via temp-file rename. No store lock spans a constructor
or the five-second settle interval.

Five seconds after the last outstanding load returns, the loader rereads the
genome under a lock, records the outcomes and clears the journal. A successful
load earns a reward at settle. A failed `dlopen` receives the existing
failed-attempt penalty. Attempts count finalized observations. A quarantine
skip has result code 7 and a log line naming the process, tweak and reason.
A policy or journal error before loading produces code 8 and skips the candidate.

`Tools/hx_attrib` runs independently. The package includes a launchd job
configured to run it as mobile at load and at 60-second intervals, with
`HX_DISABLE=1` for the checker itself. The interval is an implementation
choice. The executable also supports one-shot use. Its output names each
pending or retired record.

The checker uses a missing PID in the same boot, a valid monotonic timeline
and the persisted phase as evidence of a death during an attempt. It charges
the one call still inside `dlopen`, or the sole unresolved candidate after
return. If two returned candidates could account for the death, it archives
the observation as unknown. A normal exit handler marks unsettled work as
unknown. A matching live PID stays pending. A known different boot or reused
PID yields unknown. When process identity is inaccessible, a live or
permission-denied PID stays pending. Malformed records are preserved under an
invalid-record name.

This establishes a process death after the pre-call marker. It cannot identify
the faulting instruction, an OS kill, or the exit status of an already reaped
process. A direct `_exit` bypasses the orderly-exit marker. In a process with
background work, another thread can be responsible for a death during a load.
These are limits of the requested PID-based attribution. An I/O failure after
a load returns can also leave the last successfully persisted phase on disk.

A crash applies the configured fitness penalty and advances the pair's streak.
The default threshold is 3. A success, a known load failure or an unknown
outcome breaks the streak. Each sweep orders its backlog by monotonic attempt
time. A delayed death predating a recorded success or manual retry can add
historical evidence without advancing the new streak. Quarantine persists
until a retry or genome reset. Changing the threshold applies to subsequent
attribution decisions.

## Persistence and compatibility

The runtime files are `/var/mobile/Library/Helix/genome.bin` and
`/var/mobile/Library/Helix/loader.log`. Journals and archives live beside the
genome. A directory lock serializes read-modify-write operations across
processes. The genome commit includes the journal ID and its disposition.
The next reader completes an interrupted unlink or archive rename before
another transaction can consume the record. Archives are retained for inspection.

Format 2 migrates the known 106528-byte arm64 v1 layout on first open.
It preserves process identities, counters, fitness, enabled state, timestamps,
generation and strategy constants. Each old row has an empty tweak because the
old data contained no per-tweak identity. New quarantine fields start at zero.
V2 has room for 512 genes, including a full 256-row legacy genome. An unknown
version or malformed genome produces an error and preserves the original file.
Capacity exhaustion is reported rather than evicting history.

`HXLoaderRun` still returns the immediate load count and fills the existing
report layout. `HXLoaderRunDefaults` and `HXLoaderVersion` remain exported.
The shipped loader now carries its own policy implementation. Its learning
unit is a process/exact-tweak pair, with success finalized after settle.
Legacy process dormancy still gates loading. Pair eligibility uses explicit
quarantine, so a first fitness penalty cannot prevent the next observation or
cause evolution to lift a quarantine. The six original genome symbols accept
the 0.3.0 structure sizes. Newly compiled clients bind to sized v2 entry points.
The public save operation is a snapshot replacement. Loader, checker and CLI
mutations use locked transactions.

## Reading state and changing settings

```sh
Tools/hx_state
Tools/hx_state --json
Tools/hx_state unquarantine SpringBoard Example
Tools/hx_state unquarantine SpringBoard
Tools/hx_state reset
Tools/hx_attrib
```

A scoped retry clears the reason and streak and re-enables matching genes.
It keeps fitness and historical totals. Genome reset restores empty learned
state and initial strategy constants, rotates the epoch to invalidate earlier
in-flight work, and preserves the active threshold and preferences. Both tools
accept `--state-dir DIRECTORY` before the operation for isolated use.

The saved preference is the integer `CrashThreshold` in domain
`com.davghz.helix`. The pane offers whole numbers 1 through 5. The active
value lives in the genome and changes when the checker reads a valid saved
value. An invalid setting produces a visible status in the pane and a
diagnostic and nonzero exit from the checker. The checker can still process
deaths using its last valid setting.

I inspected the installed CustomCover plist. Its `defaults` and `key` read
a saved preference, its list restricts choices, and its footer is static.
Displaying the live genome value and presenting a confirmed, scoped reset
require controller methods. The Helix entry retains the PreferenceLoader
specifier format. Its bundle loads those same rows, reads both values and
presents Cancel and Restore actions naming the saved threshold. Restore
removes just that key, returning the saved value to 3. The private classes
are forward-declared and resolved at load time. [PreferenceLoader entry handling](https://github.com/DHowett/preferenceloader/blob/master/prefs.xm)

## Device verification

Run from the working copy with the bundled device Python. All test state,
logs, signed fixtures, and fixture preferences used temporary paths inside
this checkout. The crashing fixture stopped in its own constructor. The test
controller killed and reaped that child before asking the separate checker to
attribute it. The pane probe loaded the real device Preferences framework and
the Helix controller. Only its preference transport and state path were
redirected to test files.

```sh
HX_DISABLE=1 /var/jb/usr/bin/python3 build.py
HX_DISABLE=1 /var/jb/usr/bin/python3 Tests/test_gaps.py
```

The standalone tool build is `/var/jb/usr/bin/python3 Tools/build_tools.py`.
The build uses clang-16, the installed iPhoneOS SDK, ld64,
`-target arm64-apple-ios15.0` and `ldid -S -Cadhoc`.

### Package build

```text
  install_name: /var/jb/Library/Frameworks/Helix.framework/Helix
  exported: _MSFindSymbol, _MSGetImageByName, _MSHookFunction, _MSHookMessageEx
  loader: usr/lib/TweakLoader.dylib (89552 bytes, constructor armed)
ld: warning: -undefined dynamic_lookup is deprecated on iOS
dpkg-deb: building package 'com.davghz.helix' in '/private/preboot/20ADEC865CEE75611B564FC73E792275CDB1E88DCA19DB676C6401284BF46F7ECC1062ABFCC45EAD7C9BDA7869126EAF/dopamine-SS9xhY/procursus/tmp/helix-gaps/tmptbcvz48u/com.davghz.helix_0.4.0_iphoneos-arm64.deb'.
  package: /private/preboot/20ADEC865CEE75611B564FC73E792275CDB1E88DCA19DB676C6401284BF46F7ECC1062ABFCC45EAD7C9BDA7869126EAF/dopamine-SS9xhY/procursus/tmp/helix-gaps/com.davghz.helix_0.4.0_iphoneos-arm64.deb (55710 bytes)
  package: /private/preboot/20ADEC865CEE75611B564FC73E792275CDB1E88DCA19DB676C6401284BF46F7ECC1062ABFCC45EAD7C9BDA7869126EAF/dopamine-SS9xhY/procursus/tmp/helix-gaps/packages/com.davghz.helix_0.4.0_iphoneos-arm64.deb
```

### Extracted archive

I inspected the control fields, arm64 Mach-O signatures, job and pane plists,
and framework exports, compared both package copies and the packaged tool
bytes, then executed the extracted tools against a fresh state directory.

```text
Package: com.davghz.helix
Version: 0.4.0
Architecture: iphoneos-arm64
SHA-256 15e68cd5f14f6e3c5cf7a136745d3d51a370a333eaef5c860d0660d082403fb1
arm64 with embedded signature usr/bin/hx_attrib
arm64 with embedded signature usr/bin/hx_state
arm64 with embedded signature usr/lib/TweakLoader.dylib
arm64 with embedded signature Library/Frameworks/Helix.framework/Helix
arm64 with embedded signature Library/PreferenceBundles/HelixPrefs.bundle/HelixPrefs
checker job mobile 60 /var/jb/usr/bin/hx_attrib
pane entry HelixPrefs HXSettingsController
all six v1 and v2 genome API symbols present
{"activeThreshold":3,"generation":0,"genes":[],"version":2}
```

### Integration suite

```text
ld: warning: -undefined dynamic_lookup is deprecated on iOS
PASS running as mobile
PASS v1 migrated on disk with strategy and generation
PASS process history preserved and pair fields initialized
PASS unsupported genome rejected and preserved
PASS shipped checker runs as mobile
PASS one exact in-flight record exists inside dlopen
PASS live stopped process retained without a crash
PASS dead child attributed and archived
PASS interrupted archival replayed exactly once
PASS two consecutive crashes still eligible
PASS five-second success clears flight and breaks streak
PASS three consecutive crashes quarantine the pair
PASS loader report and log explain quarantine
PASS same tweak in another process remains eligible
PASS orderly pre-settle exit archived as unknown
PASS scoped retry clears reason and streak and keeps history
PASS 0.3.0 caller can load, report and save alongside pair history
PASS human listing explains pair state
PASS pane reads separate saved and active values (rows=5 saved=2 active=3)
PASS checker activates saved threshold and pane reads it
PASS reset dialog names scope and offers Cancel and Restore
PASS confirmed reset restores only saved threshold
PASS invalid preference True rejected without altering active policy
PASS invalid preference 2.5 rejected without altering active policy
PASS invalid preference '2' rejected without altering active policy
PASS invalid preference 6 rejected without altering active policy
PASS invalid saved value still permits attribution under active policy
PASS configured two-crash threshold enforced
PASS process-wide retry restores eligibility
PASS reset invalidates old flights and preserves active setting
PASS death inside second dlopen identifies the current tweak
PASS two returned tweaks share one process journal
PASS ambiguous post-return death is archived once by competing checkers
PASS previous-boot record stays unknown
PASS a backlog honors the unknown between two deaths
35/35 assertions passed
```

### Existing genome regression

I compiled `Tests/HelixTest.c` with `Sources/HelixGenome.c` and
`Sources/HelixStore.c`, overriding `HX_STATE_DIR` to a temporary checkout
directory, signed the executable and ran it on the device.

```text
== Helix genome test
  ok   two genes registered
  ok   genome count is 2
  ok   unseen process gets one free try
  ok   clean loads raise fitness above 0.5
  ok   clean process stays enabled
       SpringBoard fitness=3.709 attempts=5 successes=5
  ok   crasher falls below dormancy threshold
  ok   crasher goes dormant
  ok   dormant gene is skipped
       BadProcess fitness=-9.272 attempts=5 crashes=5
       after evolve: mutationRate 0.080 -> 0.072, crashPenalty 2.50 -> 2.62
  ok   crash penalty never loosens after crashes
  ok   generation incremented
  ok   healthy process survives 40 generations
       after 40 gens: SpringBoard fitness=6.66 enabled=1
       Drifty healthy=2.57 -> now -22.92 enabled=0
  ok   late-onset crasher loses fitness
  ok   late-onset crasher is retired
  ok   genome saved
  ok   genome loaded back
  ok   gene count survives roundtrip
  ok   generation survives roundtrip

PASSED (0 failures)
```

### Deployment boundaries

No package was installed, no job was bootstrapped, and no respring was run.
The installed package query returned the following output.

```text
com.davghz.helix 0.3.0
preferenceloader 2.2.6-1
```

Opening Helix from Settings, physically tapping both confirmation buttons,
launchd discovery and scheduling, and behavior in SpringBoard and sandboxed
applications still require deployment testing. The probe exercised the dialog
contents and its reset operation separately. The linker emitted the
dynamic-lookup deprecation warning shown above. The test bundle bound to
Preferences on this iOS version. The archive retains the existing post-install
script, which requests a respring when an operator installs it. The inline
hook and substrate sources have no working-copy changes.
