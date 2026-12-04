# Helix loader handoff

The on-device clang-16 build produced a signed arm64 package in
`artifacts/loader-pass/`. The archive keeps the checkout's 0.4.0 version and
the canonical framework and loader paths. It is a work-order build. The
operator's installed provider and running GUI processes were left in place.

## Module map

| File | Responsibility | Device coverage |
| --- | --- | --- |
| `Sources/HelixLoader.c`, `HelixLoader.h` | Gate entry, identify main executable/bundle and initializer image, coordinate discovery and decisions, project the first 256 results into the legacy report | `Tests/test_loader.py` drives explicit prepare/commit and a signed constructor build in Fixture.app |
| `Sources/HXLog.c`, `HXLog.h` | Append one identity-bearing event, rotate at 256 KiB, create mode 0666 despite umask, repair an owner-opened legacy 0644 file, route GUI and file-error events to os_log | `Tests/HXEvidenceTests.m` checks on-disk bytes, modes, rotation, EACCES and sink selection |
| `Sources/HXFilter.c`, `HXFilter.h` | Parse binary, XML and OpenStep plists. Match exact main/loaded bundle identifiers, executable basename and registered classes. Apply Mode and CoreFoundationVersion. Return the opened plist's identity and a reason | `Tests/HXFilterTests.m` and read-only inspection of the installed CustomCoverLS and PreferenceLoader pairs |
| `Sources/HXDiscover.c`, `HXDiscover.h` | Union the two roots, enumerate each directory inode once, sort pairs, resolve confined package aliases and detect duplicate stems. Incomplete enumeration aborts preparation | `Tests/HXFilesTests.c`, plus the armed constructor with aliased fixture roots |
| `Sources/HXValidate.c`, `HXValidate.h` | Bound thin/fat reads and validate slice ranges, CPU/subtype, MH_DYLIB, load commands, dependency names and install name. Record the UUID or hash UUID-less images | `Tests/HXFilesTests.c`, installed header inspection and the missing-dependency fixture |
| `Sources/HXLoad.c`, `HXLoad.h` | Ordered early gates, once-per-process transaction, policy and identity rechecks, acknowledged BEGIN before dlopen, process-lifetime references, results and partial completion | `Tests/HXTransactionHost.c`, `HXTransactionFixture.c` and `test_loader.py` exercise recursive/concurrent entry, a dying constructor, a changed partner, safe mode between loads, dyld failure and quarantine |
| `Sources/HXJournal.c`, `HXJournal.h` | Publish the pre-commit manifest, SHA-256-bound 160-byte flight record and immutable sequence history and save dyld failure detail | `Tests/HXEvidenceTests.m` decodes the wire bytes. `test_loader.py` reads them from outside the host inside and after dlopen |
| `Sources/HelixStore.c`, `HelixStore.h`, `Tools/hx_state.m` | Read v1/v2 snapshots without creating a directory, migrating a file or replaying a retirement. Existing writers retain migration and retirement | `Tests/test_gaps.py` checks v1/v2 fixtures, compatibility, retry and the pane. `test_loader.py` hashes the live state before and after listing |
| `Sources/HelixFlight.c` | Retire uncorroborated deaths from the legacy format as unknown. Preserve existing historical holds and scoped retry | `Tests/FlightHost.c` and `test_gaps.py` exercise legacy records and explicitly seeded historical holds |
| `build.py`, `Sources/HelixSubstrate.c`, `layout/DEBIAN/postinst` | Build one loader initializer, retain the public ABI, exclude the signed-page patcher and leave activation to the operator | `Tests/test_loader_archive.py` inspects archive paths, Mach-O headers, exports, initializer, signatures and postinst |

## Entry, logging and transaction behavior

Both production entries check environmental presence in the order `HX_DISABLE`,
`DISABLE_TWEAKS`. They then check `/var/jb/basebin/.safe_mode`,
`/var/jb/var/lib/helix/manual.safe` and `/var/mobile/Library/Helix/auto.safe`.
The last path follows the work order. An empty environment value, an existing
flag (including a dangling final symlink), or a probe error other than ENOENT
stops entry before identity lookup, allocation, logging or journal I/O.

After the gate, GUI launches emit the executable path from
`_NSGetExecutablePath` and the actual loader image resolved from the
initializer address with `dladdr`. The normal sink is
`/var/mobile/Library/Helix/loader.log`. A mobile process denied access to an
old root-owned file uses the system log immediately. Each subsequent event
retries the file. Nonmatching utilities produce no scan summary or flight.
The loader links CoreFoundation and libobjc. It resolves NSClassFromString
when present and can query the registered Objective-C classes directly.

`HXLoaderRun` and `HXLoaderRunDefaults` use the same transaction as the new
`HXLoaderPrepareV1` / `HXLoaderCommitV1` calls. The owner frees an explicit
plan with `HXLoaderPlanFreeV1`. Reentry returns EALREADY, including while
another thread is inside a constructor. A successful dlopen reference lasts
until process exit. An aborted commit returns -1. The report retains the
number of partners already loaded.

For a matched launch, read
`/var/mobile/Library/Helix/v3/flights/<launch-uuid>/intent.json` for ordered
decisions, resolved paths and identities. The hexadecimal SHA-256 of that
file corresponds to bytes 128 through 159 of `flight.bin`. Read phase and
candidate index as little-endian u32 at offsets 16 and 20. PREPARED (1)
precedes all calls. BEGIN (2) identifies the outstanding attempt. RETURNED
(3) and FAILED (4) record the outcome. FAILED has a sequence-numbered
`.error` sidecar containing up to 4096 bytes of actual dyld detail. PARTIAL
(5) records an interrupted commit when storage still accepts publication.
A persistent I/O failure can leave the last acknowledged sequence as the
only evidence. Each launch directory is 0700 under a sticky flights parent.

## Verification commands

The test and build processes ran as mobile. The fixture host removes its
inherited disable flag only after startup and uses checkout-local state,
log and safe-mode paths. Inspection of installed plists, partner headers and
the live state was read-only.

```sh
export LC_ALL=C HX_DISABLE=1
/var/jb/usr/bin/python3 -B build.py --output-dir artifacts/loader-pass
/var/jb/usr/bin/python3 -B Tests/test_loader.py
/var/jb/usr/bin/python3 -B Tests/test_gaps.py
/var/jb/usr/bin/python3 -B Tests/test_loader_archive.py artifacts/loader-pass/*.deb
```

The build uses `/var/jb/usr/bin/clang-16`, the device iPhoneOS SDK,
`-fuse-ld=/var/jb/usr/bin/ld64 -target arm64-apple-ios15.0`, and
`/var/jb/usr/bin/ldid -S -Cadhoc`. The build and pane fixture emitted the
linker's deprecation warning for the pane's existing dynamic lookup binding.

## Limits and next milestone

- Fresh SpringBoard activation, visible lock-screen behavior, the live Preferences pane and unified-log retrieval require separate verification. The GUI test read real file bytes and exercised the os_log call in a simulated GUI identity.
- This pass publishes flights from the loader process. Filesystem or sandbox denial during preparation prevents a matched load. Sequence records can identify an attempt that was open when a process exited. Attribution of a fatal instruction requires external evidence.
- Finish M2 with the supervisor, authenticated process watch, immutable filter index, validated replay, five-second SETTLED observation, retention and incident correlation. The current `hx_attrib` handles legacy flights. Pair quarantine in this build reads historical v2 holds. A supervisor is needed to originate corroborated new holds and launch-loop auto.safe decisions.
- Validation checks file identity before and after BEGIN. Path-based dlopen still has a final name-lookup race and dyld resolves dependency availability. Protected package roots are assumed. The fixture exercises a missing dependency through dyld.
- The framework exports all four requested Substrate symbols. MSHookFunction reports the unavailable writer via a NULL original and ENOTSUP, and never patches signed pages. Functional tier-2 hooks belong to M3. Public provider transfer, fresh-process ABI behavior and rollback qualification belong to M4.

## Recorded output

All four commands exited 0. The suites printed 100 loader checks, 37 legacy checks and 18 archive checks, for 155 PASS lines.

Archive SHA-256 from `sha256sum artifacts/loader-pass/*.deb`

```text
a0f4636c1f23ac2b5308699abe95f98b76564f434c479048863788d86c8ba9df  artifacts/loader-pass/com.davghz.helix_0.4.0_iphoneos-arm64.deb
```

### Build

```text
  install_name: /var/jb/Library/Frameworks/Helix.framework/Helix
  exported: _MSFindSymbol, _MSGetImageByName, _MSHookFunction, _MSHookMessageEx
  loader: usr/lib/TweakLoader.dylib (91120 bytes, constructor armed)
ld: warning: -undefined dynamic_lookup is deprecated on iOS
dpkg-deb: building package 'com.davghz.helix' in '/private/preboot/20ADEC865CEE75611B564FC73E792275CDB1E88DCA19DB676C6401284BF46F7ECC1062ABFCC45EAD7C9BDA7869126EAF/dopamine-SS9xhY/procursus/tmp/helix-gaps/tmp90uogdko/com.davghz.helix_0.4.0_iphoneos-arm64.deb'.
  package: artifacts/loader-pass/com.davghz.helix_0.4.0_iphoneos-arm64.deb
```

### Modular loader, transactions and live read-only checks

```text
PASS loader tests run on device as mobile
PASS missing plist reports an incomplete read separately from a bad filter
PASS OpenStep unbraced bundle filter matches com.apple.springboard
PASS XML executable filter matches SpringBoard
PASS binary bundle list matches its second identifier
PASS Bundles rejects executable basename SpringBoard
PASS Executables rejects bundle identifier com.apple.springboard
PASS Executables requires exact case and basename
PASS Bundles matches an already-loaded framework
PASS Classes matches a registered class
PASS Classes rejects an absent class
PASS absent class lookup leaves loaded image count unchanged
PASS all supplied targeting keys must match by default
PASS Mode Any accepts one matching target key
PASS CoreFoundationVersion includes the lower bound with an open upper bound
PASS CoreFoundationVersion excludes the upper bound even with Mode Any
PASS CoreFoundationVersion rejects a boolean bound
PASS matching entry cannot hide malformed array member
PASS empty target array gives a reason
PASS empty Filter gives a reason
PASS missing Filter gives a reason
PASS nondictionary Filter gives a reason
PASS unsupported restriction rejects an otherwise matching filter
PASS unknown Mode gives a reason
PASS malformed plist gives a reason
PASS vanished candidate fails whole preparation
PASS signed arm64 dylib has an install name and build identity
PASS four-byte Mach-O prefix rejected
PASS wrong CPU rejected
PASS unsupported arm64 subtype rejected
PASS arm64 executable rejected
PASS load command extending beyond slice rejected
PASS missing install name rejected
PASS out-of-bounds install name rejected
PASS UUID-less image gets a content digest
PASS bounded fat arm64 slice accepted
PASS truncated fat table rejected
PASS fat slice beyond end of file rejected
PASS two root spellings enumerate one plist
PASS distinct roots form a sorted union and hard-linked pairs collapse
PASS conflicting duplicate stem rejects both and names both plist paths
PASS in-root package alias records canonical partner
PASS path escape rejected
PASS dangling preferred partner cannot select fallback
PASS nonregular partner rejected
PASS writable parent rejected
PASS incomplete directory union yields zero candidates
PASS GUI event appended and sent to os_log
PASS GUI file line identifies process, loader, match, partner and result
PASS new shared log has mode 0666 under restrictive umask
PASS missing log directory created with shared traversal
PASS owner append repairs legacy mode 0644 on the open log
PASS non-GUI append denied to mobile falls back to os_log
PASS next append succeeds after a permission failure
PASS append retains first record and escapes embedded newlines
PASS size rotation preserves earlier log and appends to new file
PASS prepare durably publishes the launch
PASS shared sticky parent contains a private launch directory
PASS manifest freezes ordered accepts, skips and file/process identities
PASS manifest JSON round-trips quotes, backslashes, controls and UTF-8
PASS PREPARED wire record binds exact intent with SHA-256
PASS journal rejects skipped candidate and result before BEGIN
PASS BEGIN is published before candidate execution
PASS reader can identify the outstanding attempt
PASS FAILED is published after a loader failure
PASS acknowledged FAILED retains bounded raw dlerror detail for its sequence
PASS later publications preserve intent and prior sequence records
PASS PARTIAL ends the journal
PASS unusable flight root prevents preparation
PASS invalid UTF-8 prevents publishing a corrupt manifest
PASS all five gates allow only definite absence
PASS HX_DISABLE takes precedence even when empty
PASS DISABLE_TWEAKS precedes filesystem access
PASS bootstrap flag precedes manual and auto flags
PASS manual flag precedes auto flag
PASS auto flag checked last
PASS indeterminate stat at gate 3 stops immediately
PASS indeterminate stat at gate 4 stops immediately
PASS indeterminate stat at gate 5 stops immediately
PASS installed CustomCoverLS filter, pair and Mach-O header for SpringBoard
PASS installed PreferenceLoader filter, pair and Mach-O header for Preferences
PASS explicit disabled entry writes no log, flight or constructor marker
PASS bootstrap.safe blocks explicit and default entry before logging
PASS manual.safe blocks explicit and default entry before logging
PASS auto.safe blocks explicit and default entry before logging
PASS unmatched GUI gets an identity line and zero flights
PASS complete ordered intent with skips is readable inside the first constructor
PASS outstanding BEGIN names the constructor that is stopped
PASS recursive entry from inside dlopen returns EALREADY
PASS commit loads distinct accepted partners once and records both returns
PASS eight competing threads admit one transaction and publish one flight
PASS exit inside dlopen leaves the exact outstanding BEGIN readable after death
PASS dyld missing dependency persists FAILED and the actual dlerror text
PASS replacement of a later file before commit invokes zero constructors
PASS second commit of the same plan returns EALREADY
PASS disable raised in first constructor stops the second and records PARTIAL
PASS failed intent publication invokes zero constructors
PASS modular loader preserves and explains legacy pair quarantine
PASS armed constructor discovers aliased roots once and identifies its own image
PASS hx_state reads the live state and preserves its SHA-256
live state version=2 rows=30 sha256=da38d13a8ec677c3968ed14db470a55dd6f573ac74980a1ea292d62f8907b687
```

### Legacy state, checker and pane

```text
ld: warning: -undefined dynamic_lookup is deprecated on iOS
PASS running as mobile
PASS absent state can be listed without creating a directory
PASS v1 listing preserves source bytes and directory contents
PASS process history preserved and pair fields initialized
PASS unsupported genome rejected and preserved
PASS shipped checker runs as mobile
PASS first state writer migrates v1 on disk with strategy and generation
PASS one exact in-flight record exists inside dlopen
PASS live stopped process retained without a crash
PASS SIGKILL inside legacy dlopen archives unknown without incrementing crashes
PASS v2 listing leaves interrupted retirement for the writer
PASS interrupted archival replayed exactly once
PASS five-second legacy settlement clears flight and counts a success
PASS seeded historical v2 quarantine and reason survive reading
PASS legacy fixture respects historical quarantine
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
PASS invalid saved value still permits unknown flight retirement
PASS legacy threshold two applies to explicitly seeded history
PASS process-wide retry restores eligibility
PASS reset invalidates old flights and preserves active setting
PASS SIGKILL in second legacy constructor implicates neither tweak
PASS two returned tweaks share one process journal
PASS ambiguous post-return death is archived once by competing checkers
PASS previous-boot record stays unknown
PASS a backlog of uncorroborated deaths cannot create a quarantine
37/37 assertions passed
```

### Archive inspection

```text
PASS archive contains root-owned 0755 executable /var/jb/Library/Frameworks/Helix.framework/Helix
PASS archive contains root-owned 0755 executable /var/jb/usr/lib/TweakLoader.dylib
PASS archive contains root-owned 0755 executable /var/jb/Library/PreferenceBundles/HelixPrefs.bundle/HelixPrefs
PASS archive contains root-owned 0755 executable /var/jb/usr/bin/hx_state
PASS archive contains root-owned 0755 executable /var/jb/usr/bin/hx_attrib
PASS embedded ad hoc signature and CDHash for Helix
PASS arm64 MH_DYLIB install name /var/jb/Library/Frameworks/Helix.framework/Helix
PASS embedded ad hoc signature and CDHash for TweakLoader.dylib
PASS arm64 MH_DYLIB install name /var/jb/usr/lib/TweakLoader.dylib
PASS embedded ad hoc signature and CDHash for HelixPrefs
PASS embedded ad hoc signature and CDHash for hx_state
PASS embedded ad hoc signature and CDHash for hx_attrib
PASS Helix exports MSHookFunction, MSHookMessageEx, MSGetImageByName, MSFindSymbol
PASS TweakLoader.dylib exports HXLoaderRun, HXLoaderRunDefaults, HXLoaderVersion, HXLoaderPrepareV1, HXLoaderCommitV1, HXLoaderPlanFreeV1
PASS production loader has one initializer and the hx_loader_boot symbol
PASS production loader excludes legacy eligibility and evolution symbols
PASS loader and framework exclude inline patch helpers and page-protection calls
PASS package configuration has no activation or restart command
```
