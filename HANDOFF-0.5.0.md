# Helix 0.5.0 handoff

SpringBoard PID 15538 received `EPERM` from `linkat`, syscall 471. Helix 0.5.0 removes that operation from the GUI journal. The signed [0.5.0 package](packages/com.davghz.helix_0.5.0_iphoneos-arm64.deb) built on-device. The loader passed 100/100 and the legacy suite passed 35/35. The device still runs 0.4.0. No installation, launchd activation, or respring was performed.

## The live denial

The 0.4 loader had already created its launch directory, written `intent.json`, and published the first immutable sequence file. Its next call was `linkat(j->dir, name, j->dir, ".latest", 0)`, the hard link used before renaming `.latest` to `flight.bin`. A retained iOS sandbox denial for the same PID identifies the syscall. The 160-byte record also matches the PID, launch UUID, and manifest hash. The work order's proposed directory-creation diagnosis does not fit these artifacts.

`Tests/inspect_springboard_journal.py` read the existing compressed unified log, the device SDK syscall table, and the existing Helix files. This output is from the real 0.4.0 SpringBoard launch.

```text
pid=15538 error=Operation not permitted - loading without flight evidence
Sandbox: SpringBoard(15538) deny(1) syscall-unix 471
syscall.h: SYS_linkat = 471
launch=b321a3f3-7438-461d-9be3-62ab323aed37 pid=15538 executable=/System/Library/CoreServices/SpringBoard.app/SpringBoard
files=00000000000000000001.bin,intent.json
magic=HXFL schema=2 bytes=160 sequence=1 phase=1
record PID, launch UUID and SHA-256 match the manifest
```

## GUI flight journal

`hx_attrib` creates `/var/mobile/Library/Helix/gui-flight.spool` as mobile, mode 0600. Before the observer's first run, a matched launch can proceed without a spool. For a matched GUI launch, `HXJournal.c` opens that existing regular file with `O_APPEND | O_WRONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK`. It checks ownership, mode and link count. The client appends each 160-byte frame with one `write`. It takes a nonblocking shared lock for each publication and releases it before returning to the loader. The GUI path requires no directory entry changes or client-side sync. The older private-directory format remains readable and is still produced by non-GUI clients.

The constructor and prepare entry expose no designated inherited journal descriptor. The implementation uses a pre-created file, so there is no dependency on an inherited-fd convention or a supervisor acknowledgement during launch. The mobile observer can be between runs when a process exits inside a constructor. The most recent complete `BEGIN` is already available to an external reader.

```text
Sources/HelixLoader.h:65:int HXLoaderPrepareV1(const char *dir, const char *image, const char *bundleID,
Sources/HelixLoader.c:168:int HXLoaderPrepareV1(const char *dir, const char *image, const char *bundleID,
Sources/HelixLoader.c:185:    if (HXLoaderPrepareV1(dir, image, bundleID, out, &plan)) return -1;
Sources/HelixLoader.c:193:void hxLoaderRunFromAddress(const void *initializer) {
Sources/HelixLoader.c:202:void HXLoaderRunDefaults(void) { hxLoaderRunFromAddress(&HXLoaderRunDefaults); }
Sources/HelixLoader.c:206:static void hx_loader_boot(void) { hxLoaderRunFromAddress(&hx_loader_boot); }
```

| Bytes | Contents |
| --- | --- |
| `HXFL`, 160 bytes | Original schema 2. Sequence, phase, candidate index and UUID, boot and process identities, result, and manifest SHA-256 keep their original offsets. Flag bit 0 marks an incomplete process identity if a kernel identity query fails. |
| `HXJD`, 160 bytes | Auxiliary version 1 frame. Little-endian size and sequence occupy offsets 6 and 8. Launch UUID, total length, and byte offset begin at 16, 32, and 36. Up to 120 payload bytes follow at 40. Sequence 1 carries the UTF-8 manifest. A FAILED sequence carries its bounded raw dyld detail. |

`HXLoad.c` now drops a failed journal for the rest of the transaction and logs the phase and errno. This applies to failures after preparation as well as a missing file at startup. Safe-mode flags, quarantine, and package-identity rechecks retain their own authority to stop a load. The regular-file writes are synchronous system calls. The tested guarantee is that an evidence error or a busy observer cannot veto a load or make the producer wait for the observer's lock.

`hx_attrib` alone compacts the stream. At 4 MiB it takes a nonblocking exclusive lock, copies the current bytes to a private temp file, syncs and renames the snapshot to `gui-flight.spool.1`, syncs the directory, then truncates the current inode. An existing producer descriptor still refers to the active file. There is one retained snapshot. Concurrent producers check the size before each frame. At the threshold each active producer can have one final write in progress. A full spool or lock contention can leave a launch with partial or missing evidence until the next runs. A process exit preserves bytes already visible to other processes. Power-loss durability of each GUI write is unverified.

The checkout reader runs as `python3 -B Tools/read_gui_flights.py STATE_DIRECTORY`. It snapshots both generations under a shared lock, validates the manifest SHA-256, process and candidate identities and phase order, and deduplicates identical sequences across rotation. It reports incomplete tails, discarded launches and unframed bytes. The spool is writable by mobile and has no authenticated peer or crash incident. The reader reports `crashDisposition=not_assessed`. An outstanding BEGIN is an attempt window and cannot establish which code caused a crash.

### Checkout-local simulation

The mobile helper runs the old publication path and marks the source sequence file user-immutable immediately before its real `linkat` call. This produces a real kernel `EPERM` in a simulated restriction. A second run uses the production GUI journal with a pre-existing spool in a directory whose entries are user-immutable. The helper restores the flags in the checkout. The reader verifies the schema, sequences, phases, PID and launch UUID. Neither run uses the live SpringBoard sandbox.

```text
simulated restriction: linkat(dir, "00000000000000000001.bin", dir, ".latest", 0) = -1 errno=1 (Operation not permitted)
legacy fixture files=00000000000000000001.bin,intent.json
GUI publication: pid=20939 linkat_calls=0
GUI fixture spool=1440 bytes record_size=160 phases=PREPARED,BEGIN,RETURNED directory_entries=1
```

### Observer and reader tests

```text
PASS mobile checker provisions an empty owner-only GUI spool on first run
PASS observer preserves directory mode, active inode and contents below 4 MiB
PASS observer defers rotation while a producer holds its shared lock
PASS failed snapshot publication preserves every active byte
PASS 4 MiB rotation publishes exact private snapshot and empties current inode
PASS descriptor opened before rotation appends to the current spool
PASS second rotation replaces the previous snapshot
PASS observer rejects a symlink at the active spool
PASS observer rejects hard-linked active spool
```

```text
PASS reader returns busy during an exclusive rotation
PASS reader merges identical frames across rotation and binds dyld detail to FAILED
PASS reader skips torn appends and recovers the following complete frames
PASS reader marks orphan detail without assigning a failure or crash
PASS reader marks torn detail without assigning a failure or crash
PASS reader rejects conflicting duplicate
PASS reader rejects missing manifest fragment
PASS reader rejects invalid manifest hash
PASS reader rejects missing transition
PASS reader rejects unbound dyld detail
PASS reader rejects unbound candidate
```

## Signature failures

`HX_RES_CODE_SIGNATURE` is result code 9. The loader recognizes unsigned, missing-cdhash and invalid-signature dyld diagnostics, names the rejected image, and gives the ad-hoc signing action in one line. The public report and log use the specific reason. The FAILED record stores 9 at offset 120 and retains the original dyld detail. Other dlopen failures keep public code 4 and wire result -1. The test builds a deliberately unsigned fixture and a signed parent with that unsigned dependency. HermesPresence was left in its installed state.

```text
PASS bare dyld diagnostic names Unsigned.dylib without a build UUID
PASS bare dyld diagnostic names Unsigned.dylib with a build UUID
PASS different Team IDs do not produce an ad-hoc signing instruction
PASS fixture is MH_DYLIB and contains zero LC_CODE_SIGNATURE commands
rc=0 safe=0 scanned=1 matched=1 loaded=0 failed=1 code=9
detail=Missing or invalid code signature. Ad-hoc sign Unsigned.dylib
PASS Unsigned.dylib: dyld rejected the unsigned image with a missing cdhash
dyld: no cdhash, completely unsigned? Code has to be at least ad-hoc signed.
PASS Unsigned.dylib: FAILED retains the signature reason in the wire result
PASS Unsigned.dylib: report and log name the unsigned image and the fix
rc=0 safe=0 scanned=1 matched=1 loaded=0 failed=1 code=9
detail=Missing or invalid code signature. Ad-hoc sign Unsigned.dylib
PASS SignedParent.dylib: dyld rejected the unsigned image with a missing cdhash
dyld: no cdhash, completely unsigned? Code has to be at least ad-hoc signed.
PASS SignedParent.dylib: FAILED retains the signature reason in the wire result
PASS SignedParent.dylib: report and log name the unsigned image and the fix
rc=0 safe=0 scanned=1 matched=1 loaded=0 failed=1 code=4
detail=dlopen(/private/preboot/20ADEC865CEE75611B564FC73E792275CDB1E88DCA19DB676C6401284BF46F7ECC1062ABFCC45EAD7C9BDA7869126EAF/dopamine-SS9xhY/procursus/tmp/helix-gaps/tmpzjolbsq5/tweaks/SignedPare
PASS a missing dependency keeps generic dlopen code 4 and wire result -1
```

## launchd and the package

The supplied checkout already contained `com.davghz.helix.attrib`. The 0.5.0 archive ships that job and its updated executable. The archive verifier reads the plist out of the deb, resolves `ProgramArguments[0]` in the same archive, and checks its mode and signature. `RunAtLoad` and `StartInterval=60` schedule the checker as `mobile`. `HX_DISABLE=1` reaches the loader's first gate. The checker provisions and rotates GUI evidence and continues its existing legacy flight checks.

The package control, loader and framework version macros, and the two bundle versions are 0.5.0. The pane linker flags allow runtime resolution of its two `PSListController` superclass symbols explicitly. The pane fixture exercises this binding. The final build emitted no linker warning.

```text
  install_name: /var/jb/Library/Frameworks/Helix.framework/Helix
  exported: _MSFindSymbol, _MSGetImageByName, _MSHookFunction, _MSHookMessageEx
  loader: usr/lib/TweakLoader.dylib (91424 bytes, constructor armed)
dpkg-deb: building package 'com.davghz.helix' in '/private/preboot/20ADEC865CEE75611B564FC73E792275CDB1E88DCA19DB676C6401284BF46F7ECC1062ABFCC45EAD7C9BDA7869126EAF/dopamine-SS9xhY/procursus/tmp/helix-gaps/tmp7ctu3d4f/com.davghz.helix_0.5.0_iphoneos-arm64.deb'.
  package: packages/com.davghz.helix_0.5.0_iphoneos-arm64.deb
```

```text
Package: com.davghz.helix
Version: 0.5.0
Architecture: iphoneos-arm64
sha256=296c55153e1c0a12e841e5964d51f5f397a040e62f6936723f251db7e7c10445 bytes=67126 packages/com.davghz.helix_0.5.0_iphoneos-arm64.deb
{"EnvironmentVariables": {"HX_DISABLE": "1"}, "Label": "com.davghz.helix.attrib", "ProcessType": "Background", "ProgramArguments": ["/var/jb/usr/bin/hx_attrib"], "RunAtLoad": true, "StartInterval": 60, "UserName": "mobile"}
archive program=/var/jb/usr/bin/hx_attrib mode=0755 uid=0 gid=0 bytes=71904
installed program=/var/jb/usr/bin/hx_attrib executable=True
Frameworks/Helix.framework 0.5.0 0.5.0
PreferenceBundles/HelixPrefs.bundle 0.5.0 0.5.0
launchd plist matches supplied 0.4.0 archive=True
```

```text
PASS archive contains root-owned 0755 executable /var/jb/Library/Frameworks/Helix.framework/Helix
PASS archive contains root-owned 0755 executable /var/jb/usr/lib/TweakLoader.dylib
PASS archive contains root-owned 0755 executable /var/jb/Library/PreferenceBundles/HelixPrefs.bundle/HelixPrefs
PASS archive contains root-owned 0755 executable /var/jb/usr/bin/hx_state
PASS archive contains root-owned 0755 executable /var/jb/usr/bin/hx_attrib
PASS archive contains root-owned 0644 launchd plist /var/jb/Library/LaunchDaemons/com.davghz.helix.attrib.plist
PASS com.davghz.helix.attrib runs packaged /var/jb/usr/bin/hx_attrib as mobile
PASS attribution job runs at load and every 60 seconds with HX_DISABLE=1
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

## Regression coverage

The 0.4 GUI transaction checks read a per-launch directory and `.error` file. Their 0.5 equivalents read the same manifests, transitions and raw error bytes through the shared spool, including while a constructor is stopped and after process death. The private-directory wire and immutable-file checks now use a CLI identity. The unmatched GUI check requires zero appended bytes. The old unwritable-root check tested loss of evidence only at preparation. It now also checks a missing spool and records actual outcomes under contention at BEGIN and RETURNED and capacity exhaustion at FAILED. In the FAILED case the fixture reaches the spool's size limit and returns `ENOSPC` without filling the device.

The supplied `test_gaps.py` ran 37 individual assertions. To report the requested 35 checks, two pairs now share a check for the same scenario. The v1 listing check also verifies preserved history and initialized pair fields. The stopped-constructor check also verifies the exact pending flight and zero crash count. All original predicates still run on a passing suite.

```text
loader 100/100 PASS, 0 FAIL
legacy 35/35 PASS, 0 FAIL
signature 11/11 PASS, 0 FAIL
reader 11/11 PASS, 0 FAIL
attrib-spool 9/9 PASS, 0 FAIL
archive 21/21 PASS, 0 FAIL
```

### Loader output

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
contention phase=BEGIN errno=35 last_published=1 elapsed=0.002s rc=2 safe=0 scanned=2 matched=2 loaded=2 failed=0 code=1
contention phase=RETURNED errno=35 last_published=2 elapsed=0.001s rc=2 safe=0 scanned=2 matched=2 loaded=2 failed=0 code=1
contention phase=FAILED errno=28 last_published=2 elapsed=0.002s rc=1 safe=0 scanned=2 matched=2 loaded=1 failed=1 code=4
PASS missing or contended evidence still loads eligible partners and logs the lost phase
PASS modular loader preserves and explains legacy pair quarantine
PASS armed constructor discovers aliased roots once and identifies its own image
PASS hx_state reads the live state and preserves its SHA-256
live state version=2 rows=30 sha256=da38d13a8ec677c3968ed14db470a55dd6f573ac74980a1ea292d62f8907b687
```

### Legacy output

```text
PASS running as mobile
PASS absent state can be listed without creating a directory
PASS v1 listing preserves source bytes, directory contents and process history, and initializes pair fields
PASS unsupported genome rejected and preserved
PASS shipped checker runs as mobile
PASS first state writer migrates v1 on disk with strategy and generation
PASS one exact in-flight record inside dlopen stays pending while its process is stopped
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
35/35 assertions passed
```

## Verification commands

These commands ran in the working copy as mobile, with the device clang-16, iPhoneOS SDK, ld64 and ad-hoc `ldid` signing configured by `Tools/build_tools.py`. Build and test temporaries were checkout-local. The archive tests inspect the payload without installing it.

```bash
export LC_ALL=C HX_DISABLE=1
/var/jb/usr/bin/python3 -B Tests/inspect_springboard_journal.py /var/db/diagnostics/Persist/00000000000003ef.tracev3 15538
/var/jb/usr/bin/python3 -B build.py --output-dir packages
/var/jb/usr/bin/python3 -B Tests/test_loader.py
/var/jb/usr/bin/python3 -B Tests/test_gaps.py
/var/jb/usr/bin/python3 -B Tests/test_gui_journal.py
/var/jb/usr/bin/python3 -B Tests/test_gui_reader.py
/var/jb/usr/bin/python3 -B Tests/test_signature.py
/var/jb/usr/bin/python3 -B Tests/test_attrib_spool.py
/var/jb/usr/bin/python3 -B Tests/test_loader_archive.py packages/com.davghz.helix_0.5.0_iphoneos-arm64.deb
```

## Live verification outstanding

The read-only device check still sees the installed 0.4.0 package and SpringBoard PID 15538.

```text
uid=501
ii  com.davghz.helix 0.4.0
15538 /System/Library/CoreServices/SpringBoard.app/SpringBoard
```

A fresh SpringBoard launch under 0.5.0 is needed to verify the new spool permissions and actual CustomCoverLS records under that sandbox. A live launchd tick is needed to verify scheduling and provisioning after operator activation. The checker does not authenticate GUI peers, watch GUI exits, correlate crash reports, or originate new quarantines from GUI records. Those are separate supervisor capabilities in the 1.0 plan.
