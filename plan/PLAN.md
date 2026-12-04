# Helix 1.0 architecture and release plan

## 1. Starting point and release boundary

Target iPhone10,6, arm64, iOS 15.6.1, Dopamine 3.0.13, bootstrap `/var/jb`.

The device has **Helix 0.3.0** installed. The checkout and both local build artifacts are **0.4.0**. `com.davghz.helix` owns `/var/jb/usr/lib/TweakLoader.dylib`, a 53,296-byte regular file. ElleKit 1.2 owns `/var/jb/Library/Frameworks/CydiaSubstrate.framework/CydiaSubstrate`, which resolves to `/var/jb/usr/lib/libellekit.dylib`. Its cached deb also contains a `TweakLoader.dylib` symlink. The archive manifest and installed ownership database therefore give different answers to the loader ownership question.

I reproduced the `__TEXT` mappings for `systemhook.dylib`, `libellekit.dylib`, `Helix.framework/Helix`, and `CustomCoverLS.dylib` in SpringBoard PID 334. The same inspection found no `TweakLoader.dylib` mapping. The brief records 2,373 Helix scans in shell utilities with zero matches. A constructor section, a successful package install, and a shell scan are each insufficient evidence of SpringBoard activation.

Two actual consumers determine the minimum compatibility contract:

| Consumer | Binding observed with `llvm-nm -um` | Acceptance test |
|---|---|---|
| `basebin/rootlesshooks.dylib` | `MSHookFunction`, `MSHookMessageEx`, `MSGetImageByName`, `MSFindSymbol` from `CydiaSubstrate` | All four resolve through the intended provider and perform their required operations at startup |
| `CustomCoverLS.dylib` | `MSHookMessageEx` from `CydiaSubstrate` | SpringBoard loads it once and its lock-screen behavior works |
| `PreferenceLoader.dylib` | `MSHookMessageEx` from `libsubstrate` | Preferences loads its OpenStep filter, opens the Helix pane, and still opens CustomCover |

**Release decision.** M1–M3 ship under separate package IDs and leave the installed provider in service. M4 transfers the public paths only after proving target-process activation, ABI behavior, and rollback. Helix 1.0 has no runtime dependency on ElleKit. The supported release scope is this device configuration and the audited client set. Four exported names do not establish compatibility with ElleKit’s 835 exports.

## 2. Components and ownership

All install paths in the table are relative to `/var/jb/`. Braces denote individual files. The `current` symlink selects a complete, prevalidated provider directory with one atomic rename.

| Owning package | Installed artifacts | Consumer and role |
|---|---|---|
| `com.davghz.helix.tools` | `usr/bin/hx_state`, `usr/bin/hx_attrib`, `usr/share/helix/{state-v3.schema.json,flight-v2.md}` | User, tests, and support tooling. Read state, explain decisions, inspect evidence, request a scoped retry |
| Same | `Library/PreferenceLoader/Preferences/Helix/Helix.plist`, `Library/PreferenceBundles/HelixPrefs.bundle/{Info.plist,Helix.plist,HelixPrefs}` | PreferenceLoader discovers the nested entry. Preferences instantiates `HXSettingsController` |
| Same, from M2 | `usr/libexec/helix/hx_supervisord`, `Library/LaunchDaemons/com.davghz.helix.supervisor.plist` | launchd runs the observer as `mobile`. It owns flight finalization, quarantine policy, the active snapshot, and the filter index |
| `com.davghz.helix.runtime` | `usr/lib/helix/v1/{Helix,TweakLoader.dylib}`, `usr/lib/helix/v1/Substrate -> Helix`, `usr/lib/helix/v1/TweakInject.dylib -> TweakLoader.dylib` | An explicit fixture loads the private runtime in M2. The verified bootstrap loader entry reaches it in M4 |
| Same | `usr/sbin/hx_provider` | Standalone administrator recovery tool linked against system libraries. Prepares, verifies, and selects the fixed `baseline` and `v1` directories |
| `com.davghz.helix.writer` | `usr/libexec/helix/hx_writerd`, `Library/LaunchDaemons/com.davghz.helix.writer.plist` | launchd hosts the single tier-2 service. The framework is its client |
| `com.davghz.helix` at handoff and 1.0 | `usr/lib/TweakLoader.dylib -> helix/current/TweakLoader.dylib`, `usr/lib/TweakInject.dylib -> helix/current/TweakInject.dylib`, `usr/lib/libsubstrate.dylib -> helix/current/Substrate` | Bootstrap loader entry, alternate installed spelling, and PreferenceLoader’s ABI path |
| Same | `Library/Frameworks/Helix.framework/{Info.plist,Helix}`, `Library/Frameworks/CydiaSubstrate.framework/CydiaSubstrate` | The two executable entries resolve through `/var/jb/usr/lib/helix/current/{Helix,Substrate}`. In the v1 profile both reach the same binary |
| Same | `Library/MobileSubstrate/DynamicLibraries -> /var/jb/usr/lib/TweakInject` | Preserves the path through which dpkg records CustomCover and PreferenceLoader. The tweaks retain ownership of their files |

`hx_provider prepare` creates the root-owned selector and baseline directory as deployment state. It extracts the verified 0.3.0 loader and framework from the recovery archive and records their hashes. The baseline `Substrate` and alternate injector entries point to the installed ElleKit 1.2 ABI and injector. It validates every target before changing the selector. A profile selectable by a non-root user is a release failure.

Inventory `libhooker.dylib`, `libblackjack.dylib`, `libellekit.dylib`, `ellekit/{libinjector,MobileSafety,pspawn}.dylib`, `usr/libexec/ellekit/loader`, and `etc/rc.d/ellekit-loader` before cutover. These are ElleKit-owned. M4 retires them after the import, launch, and reverse-dependency inventory accounts for each consumer. An installed client requiring one of those contracts blocks this release until Helix implements and tests it. Keep `basebin` entirely outside the deb.

### Package relationships

M1–M3 private packages omit `Conflicts`, `Replaces`, and `Provides`. M1 does not upgrade `com.davghz.helix`. Check for a locally installed 0.4.0 before unpacking tools, since that archive already contains `hx_state`, `hx_attrib`, and the pane.

Build a transition revision of `com.davghz.helix`, version `1.0.0~handoff1`, for the measured ElleKit version. Its control contains the following relationship, with `Conflicts` and `Provides` omitted:

```debcontrol
Replaces: ellekit (= 1.2)
```

The handoff revision depends on the private Helix packages and leaves ElleKit installed. It takes ownership of the listed public entries while `current` still selects the validated baseline. The selector and both provider implementations must exist before unpack. Check ownership after unpack, including ownership of the directory symlink. This intermediate revision is also the recovery package.

Final `com.davghz.helix` control for the audited device:

```debcontrol
Package: com.davghz.helix
Version: 1.0.0
Architecture: iphoneos-arm64
Depends: firmware (>= 15.0), com.davghz.helix.runtime (= 1.0.0), com.davghz.helix.tools (= 1.0.0), com.davghz.helix.writer (= 1.0.0)
Conflicts: ellekit, mobilesubstrate, org.coolstar.libhooker, com.ex.substitute, science.xnu.substitute, com.saurik.substrate.safemode
Replaces: ellekit
Provides: mobilesubstrate
```

The observed CustomCover and PreferenceLoader dependency is unversioned `mobilesubstrate`. Helix need not require PreferenceLoader to start. Keep the pane optional when it is absent. Do not advertise `ellekit`, `org.coolstar.libhooker (= 1.6.9)`, or `mobilesubstrate (= 99)` on the strength of ElleKit’s metadata. Nor should `Replaces` be used to claim another tweak’s files. [Debian package relationship semantics](https://www.debian.org/doc/debian-policy/ch-relationships.html)

## 3. Loader flow and commit boundary

Keep `HXLoaderRun`, `HXLoaderRunDefaults`, `HXLoaderVersion`, and the existing caller-sized `HXLoaderReport`. Introduce `HXLoaderPrepareV1` and `HXLoaderCommitV1` for the new contract. The legacy report projects the first 256 results and retains its existing numeric codes. The full intent records all decisions within explicit limits. Resource exhaustion aborts preparation instead of silently accepting a partial directory listing.

1. **Entry, pre-commit.** The supported bootstrap loads the public loader entry. Build `Sources/HelixLoader.c` with `HX_WITH_CONSTRUCTOR` so `hx_loader_boot` is its sole initializer. Retain `Sources/HelixLoader.m` as the alternate `helix_boot` source for historical builds. Never link both initializers. The production shim checks the presence of `HX_DISABLE` or `DISABLE_TWEAKS`, `/var/jb/basebin/.safe_mode`, the Helix manual flag `/var/jb/var/lib/helix/manual.safe`, and `/var/mobile/Library/Helix/v3/auto.safe` before CoreFoundation, logging, allocation, or IPC. A flag check returning an indeterminate error disables this launch. Apply the same gates to the explicit production entry. Keep the shim small enough to inspect independently. A malformed loader can still fail during dyld mapping, so the external provider selector remains necessary.
2. **Identity, pre-commit.** Take the executable basename from `_NSGetExecutablePath`, and the main bundle identifier from `CFBundleGetIdentifier(CFBundleGetMainBundle())` when available. Keep the two fields distinct. Read the supervisor’s immutable filter index. An executable with no applicable filter returns without opening tweak directories, creating a record, or logging a summary. The index must retain framework-bundle and class-only candidates that cannot be eliminated using the executable alone. The supervisor builds it at activation and refreshes it after package or directory changes. A missing or invalid index produces an externally visible degraded state.
3. **Discovery, pre-commit.** Index both `/var/jb/Library/MobileSubstrate/DynamicLibraries` and `/var/jb/usr/lib/TweakInject`. Here the first is a symlink to the second. Deduplicate directories by device and inode before enumeration. When roots differ, take their union. Sort candidates bytewise by stem and canonical path. Collapse identical files by identity. Reject conflicting duplicate stems with both paths in the diagnostic. The current alternate-directory test, `report.scanned == 0`, misses candidates when both roots contain files.
4. **Filters, pre-commit.** Parse binary, XML, and OpenStep property lists through CoreFoundation. `CustomCoverLS.plist` is binary; `PreferenceLoader.plist` is OpenStep. Require a dictionary-valued `Filter`. `Bundles` compares exact bundle identifiers against the main bundle and already-loaded bundle identities. `Executables` compares an exact executable basename. `Classes` queries an already registered Objective-C class without loading an image. Match any element within one key, all supplied standard keys by default, and any supplied standard key for `Mode = Any`. Apply `CoreFoundationVersion` as a numeric lower-inclusive, upper-exclusive gate, with an optional upper bound. Reject malformed arrays, unknown modes, unsupported restrictions, and an empty targeting policy with a visible reason. A `Bundles` entry of `com.apple.springboard` matches the SpringBoard bundle ID. An `Executables` entry with the same string does not match `SpringBoard`. Today `hx_plist_wants_us` passes both identities to both keys. [Substrate’s filter specification](https://www.cydiasubstrate.com/inject/darwin/)
5. **Partners and policy, pre-commit.** Resolve `<stem>.dylib` in the trusted package roots. Retain the existing extensionless fallback only for a verified regular file. Reject dangling links, path escape, untrusted writable parents, truncated names, and nonregular files. Follow legitimate package aliases and record the resolved identity. Replace `hx_has_macho_magic` with bounded validation of the thin or fat header, slice range, CPU/subtype, `MH_DYLIB`, load-command boundaries, install name, UUID or content digest, and required dependencies. A four-byte magic prefix or an arm64 executable is insufficient. Apply explicit safe-mode, pair quarantine, and required-hook-capability decisions. Preserve a reason for every rejected candidate.
6. **Intent, pre-commit.** Freeze the ordered list, skips, identities, and policy generation in a launch manifest. The supervisor registers its process watch and acknowledges durable publication of the complete manifest. If the manifest cannot be published, the watch cannot be armed, or any accepted file changes during preparation, invoke zero constructors. An independently invalid candidate can be excluded with a recorded reason. An incomplete enumeration invalidates the whole manifest.
7. **Commit, per candidate.** Recheck the disable flags, policy epoch, and immutable package-file identity. Publish and acknowledge `BEGIN(i)` before `dlopen(path, RTLD_NOW | RTLD_LOCAL)`. Hold no process mutex, directory lock, or supervisor transaction across a tweak constructor. Record `RETURNED(i)` or `FAILED(i)` with `dlerror()`. Retain successful handles for the process lifetime. Serialize one loader transaction per process and refuse recursive entry from a constructor. If a file changes or recording fails after an earlier constructor ran, stop the remainder and record `PARTIAL` with its last acknowledged sequence.
8. **Settle, post-commit.** After the final returned constructor and five seconds of observed process survival, the supervisor records `SETTLED`. The diagnostic distinguishes a prepared plan, an attempted constructor, a returned `dlopen`, and a settled launch. Arbitrary constructor side effects have no general undo operation. Recovery affects the next launch.

**UNVERIFIED:** The measured SpringBoard has never respawned, so its mappings cannot establish what a fresh launch will do. During the authorized M4 window, use `/usr/bin/footprint -v -w -p SpringBoard`, the new PID and start cookie, and `hx_state explain-launch --latest SpringBoard`. Require the v1 loader’s resolved image identity, an acknowledged intent for that process, and exactly one returned `CustomCoverLS` entry. Stop at the handoff revision if any of the three is missing.

## 4. Flight records, crash attribution, and safe mode

Replace the existing native struct dump with two versioned records under `/var/mobile/Library/Helix/v3/flights/<launch-uuid>/`. The supervisor persists both. An injected app does not need direct write access to shared state.

`intent.json` is immutable UTF-8 JSON, schema 1. It contains launch, boot, and policy-epoch UUIDs, PID, process start cookie, executable path, basename, bundle ID, policy and index generations, ordered candidates, resolved file identities, tweak build identities, and skip reasons. Record the original manifest SHA-256 in the flight record.

`flight.bin` schema 2 is **160 bytes**, in the following order. Integers are little-endian. UUIDs are the 16 raw RFC 4122 bytes. Encode fields explicitly without compiler alignment.

| Offset | Field |
|---|---|
| 0–7 | `HXFL` magic, `u16 version = 2`, `u16 size = 160` |
| 8–31 | `u64 sequence`, `u32 phase`, `u32 candidateIndex`, `u32 pid`, `u32 flags` |
| 32–55 | `u64 processStartUsec`, `u64 eventMonotonicNs`, `u64 constructorThreadID` |
| 56–119 | Boot UUID, launch UUID, policy-epoch UUID, candidate Mach-O UUID |
| 120–127 | `i32 result`, `u32 reserved = 0` |
| 128–159 | SHA-256 of the immutable manifest |

Use phase values `1 PREPARED`, `2 BEGIN`, `3 RETURNED`, `4 FAILED`, `5 PARTIAL`, `6 SETTLED`. Use `UINT32_MAX` for no candidate. A missing Mach-O UUID is represented by zeros and a required manifest content digest. Preserve acknowledged transitions as immutable sequence files alongside the atomically replaced `flight.bin` so a later transition cannot erase the evidence needed to diagnose a partial launch.

Build on `hxAtomicWrite`: same-directory exclusive temp creation, complete writes with `EINTR` handling, file sync, checked close, `renameat`, and parent-directory sync where supported. Validate directory handles, record length, version, digest, sequence, and identity on every replay. Acknowledgment follows successful publication. A sync failure leaves the launch uncommitted. `hxStoreRetire` already journals retirement intent. Carry the same principle into v3 by committing disposition and the consumed launch/incident IDs together before archive cleanup. Replaying after a supervisor crash must not increment a counter twice.

**Attribution rules**

- Authenticate the loader connection and derive its PID from peer credentials. Read the kernel start cookie before and after registering `EVFILT_PROC/NOTE_EXIT`. Require the same boot, PID, and start cookie. A failed registration prevents commit. On this SDK, `NOTE_EXITSTATUS` has permission restrictions. Missing exit detail is an ordinary evidence outcome.
- An acknowledged `BEGIN` and a subsequent exit of the watched process establish **death during the attempt window**. They do not establish the failing instruction. Correlate the OS crash incident to that process instance and time window. Require a qualifying fatal exception, one outstanding constructor, and evidence tying the faulting thread and frame to the recorded tweak image and build. Normalize time bases before comparing them. Ambiguous constructor dependencies remain unattributed.
- Classify ordinary exit, `_exit`, `SIGKILL`, jetsam, watchdog termination, code-signing termination, user-requested respring, prior boot, reused PID, missing crash report, uncorroborated abort, and a crash after `RETURNED` as **unknown for pair attribution**. Record the reason. A stale file, `ESRCH`, or the absence of an `atexit` marker cannot identify a culprit. Allow a bounded grace period for delayed crash reports, then finalize unknown.
- Key quarantine by process identity and tweak package/path/build identity. Three consecutive corroborated constructor crashes quarantine that pair by default. A settled success clears its streak. An ambiguous intervening attempt breaks the consecutive sequence. Persist evidence IDs, timestamps, build identity, threshold, and reason `repeated_constructor_crash`. A scoped retry clears the hold and streak, retains history, and advances a retry watermark so delayed evidence cannot reapply the old hold.
- Separately, trigger **process launch-loop safe mode** after three distinct fatal SpringBoard launches in five minutes on the same boot, each observed after commit began and before settlement. Count distinct process instances once. Exclude administrative restarts, ordinary exits, external kills, and memory pressure. This circuit breaker can stop all Helix tweak loading without naming a culprit. Write `auto.safe` atomically and expose the three launch IDs. Re-enable only after an explicit owner action.
- The manual flag is root-controlled. The supervisor can set the auto flag while running as `mobile`. Both flags only reduce capability. Neither can authorize tier 2. A missing supervisor makes the loader skip an unrecordable launch, and the independently executable provider selector remains available.

Today `hxFlightCheck` in `Sources/HelixFlight.c` can count a vanished PID with a single `RETURNED` candidate as a crash. `Tests/test_gaps.py` makes a positive case by sending `SIGKILL` to a stopped child. Change that case to expect `unknown`; use an owned fixture with an actual constructor fault and a matching incident for the positive case.

## 5. Hook capabilities

| Tier | Implementation and contract | Evidence exposed by `hx_state hooks` |
|---|---|---|
| 1, Objective-C runtime | `MSHookMessageEx` uses Objective-C runtime operations in the caller. Preserve inherited dispatch, correct class/metaclass, method encoding, chaining, and the previous `IMP`. Reject an unknown signature instead of installing the current guessed `"v@:"` method | Process, tweak, class, selector, requested tier, granted tier, result, available original |
| 2, C function | `MSHookFunction` is a client of `com.davghz.helix.writer`. The service can delegate only to an explicitly supported platform facility for the requesting process. A missing facility returns `backend_unavailable`. Production excludes the in-process signed-text implementation in `HelixHook.c` | Process, tweak, image/build, symbol identity, request ID, authorized backend, denial or confirmed application, original-call availability |

Preserve the legacy void ABI. Initialize the original-output pointer to `NULL` on failure and add `HXGetLastHookResult` for synchronous callers. Persist bounded per-hook receipts without recording raw addresses in the public snapshot. Never report success before the original-call contract is usable. During prepare, mark a tweak that requires tier 2 ineligible when the service cannot supply it. `rootlesshooks.dylib` itself imports `MSHookFunction`, so a tier-1-only build cannot pass the M4 startup gate.

Use label and Mach service `com.davghz.helix.writer`, executable `/var/jb/usr/libexec/helix/hx_writerd`, an absolute `ProgramArguments` array, bounded requests, peer authentication, and a separate diagnostic `probe` operation. Accept only a platform-authorized operation for the authenticated caller. The service exposes neither arbitrary process selection nor a general memory-writing interface. Configure its own launch environment with `HX_DISABLE=1` to avoid recursive startup. The supervisor and the tier-1 framework must remain usable when the service is offline.

**UNVERIFIED:** The repository establishes the in-process signed-page failure. It supplies no verified supported out-of-process backend. Root identity, ad hoc signing, and successful launchd registration do not settle this. M3 must run `hx_state writer probe --json` and the signed, owned-fixture `make test-writer-authorized` described below. Without a successful backend and original-call test, publish the capability diagnostic and keep M4 closed.

Retain `MSHookClassPair` and test its actual contract. Audit `MSGetImageByName` and `MSFindSymbol` before provider takeover. The current implementation uses a substring fallback, applies file offsets directly to a mapped header, returns an unslid `n_value`, and can resolve globally. Add tests with same-basename images, ASLR, stripped images, missing symbols, and provider-specific bindings.

## 6. State, preferences, and source placement

**Store.** Use `/var/mobile/Library/Helix/v3/state.json`, schema 3, and publish a sanitized read-only snapshot atomically. `/var/mobile` and `/var/jb/var/mobile` are distinct on this device. Include generation, epoch, saved and active settings status, active threshold, per-pair history, quarantine reason/evidence, last launch disposition, hook capability summaries, and safe-mode reason. Store full crash material separately with restricted access. Public state should be readable by ordinary permitted processes without locks or side effects. Sandbox-denied clients can use the authorized read-only service. A missing snapshot displays `not active`.

`hxStoreOpen` currently takes an exclusive lock and may create a directory, migrate `genome.bin`, or retire a flight even for `hx_state --json`. Introduce `hxStoreReadSnapshot` for readers. Make the supervisor the sole v3 writer. Send production retry and reset requests through it. Use an isolated `--state-dir` for stand-alone fixtures.

**Migration.** The installed `/var/mobile/Library/Helix/genome.bin` is 106,528 bytes, the frozen `V1Genome` size. Decode v1 and the checkout’s `HX_FORMAT=2` using separate validated readers. Check lengths, counts, strings, and numeric bounds. Copy history into a new v3 generation and record the source hash. Preserve v2 quarantines as explicitly labeled legacy holds with manual retry. Do not count their historical incidents as corroborated v3 evidence. Keep legacy fitness as historical data. Preserve the original bytes and unknown future versions. An interrupted migration can be repeated from the same hash. M1 inspection never initiates migration.

**Preferences.** Keep domain `com.davghz.helix`, key `CrashThreshold`, integers 1–5, default 3. `hxWriteThreshold` writes the saved mobile-user value. The supervisor reads it with `hxSavedThreshold`, validates with `hxParseThreshold`, atomically publishes the active generation, then posts `com.davghz.helix.active`. Reject booleans, floats, strings, and out-of-range values. Preserve the last active value after a failed save or activation.

Use the measured nested specifier entry. The small packaged `HelixPrefs.bundle` provides `HXSettingsController`, its existing `saved:`, `save:specifier:`, `active:`, and `confirmReset:` selectors, plus quarantine reason and scoped retry. Keep the hand-declared `PSListController` interface and runtime binding to Preferences.framework. The pane’s confirmed “Restore threshold to 3” removes only `CrashThreshold`. `hx_state unquarantine PROCESS TWEAK` clears exactly one pair. A process-wide retry requires explicit scope. Keep the historical CLI `reset` as a separately confirmed history reset with epoch rotation. It must never be the implementation of the pane button.

| Existing source | 1.0 destination |
|---|---|
| `Sources/HelixCompat.c`, `HelixV1.h`, `HelixDNA.h`, `HelixGenome.c` | Framework legacy ABI and offline migration. Preserve the six unsuffixed `hxGenome*` entry points for caller-allocated v1 structures and the six `*V2` bindings. Exclude evolution from the production loader |
| `Sources/HelixStore.{c,h}` | Split explicit legacy decoding, pure snapshot reads, and supervisor-only atomic writes |
| `Sources/HelixFlight.{c,h}` | Retain begin/returned/settle concepts. Replace native wire structs and polling attribution with the versioned protocol and external watcher |
| `Sources/HelixLoader.{c,h}`, `HelixLoader.m` | C loader, public compatibility report, and optional alternate initializer as described in §3 |
| `Sources/HelixSubstrate.{c,h}`, `HelixHook.c` | Framework ABI, tier-1 implementation, and historical inline R&D. Preserve the latter source outside production link inputs |
| `Sources/HelixPreferences.{c,h}`, `HelixSettings.m` | Shared validation for pane and supervisor, and the small Preferences bundle |
| `Tools/hx_state.m`, `Tools/hx_attrib.c`, `Tools/build_tools.py` | CLI sources and fixture toolchain. Keep `hx_attrib` as a one-shot evidence inspector/replay test entry. Regenerate `Tools/hx_state` and `Tools/hx_attrib` as build outputs |
| `extension-host/` | Keep the explicit, owned-host fixture as an independent loader test, including its reentrancy and exact bundle-ID cases |

## 7. Build, packaging, and verification

Use a Theos aggregate with separate `tools`, `runtime`, `writer`, and `provider` package targets. `/var/mobile/theos/makefiles/common.mk` exists. Set `THEOS_PACKAGE_SCHEME=rootless`, `ARCHS=arm64`, and deployment target 15.0. Layout source paths start at `Library/` or `usr/`; Theos supplies `/var/jb` once. Consolidate the current `Layout/Library` and `layout/Library` inputs explicitly. Today the uppercase tree supplies the pane and the lowercase tree supplies the framework plist and `postinst`. Preserve both during conversion. [Theos rootless packaging](https://theos.dev/docs/rootless)

Retain `build.py` as a compatibility entry for `make package` and archive verification during the transition. Remove its second independent source list when Theos parity passes. Preserve the working compiler invocation from `Tools/build_tools.py`:

```sh
/var/jb/usr/bin/clang-16 -isysroot /var/jb/usr/share/SDKs/iPhoneOS.sdk \
  -fuse-ld=/var/jb/usr/bin/ld64 -target arm64-apple-ios15.0
/var/jb/usr/bin/ldid -S -Cadhoc "$built_binary"
```

Preserve the measured canonical install names `/var/jb/Library/Frameworks/Helix.framework/Helix` and `/var/jb/usr/lib/TweakLoader.dylib`. Confirm actual two-level binding through the public aliases in a fresh process. The private staged files can have the canonical IDs. Recovery utilities must not depend on the selected framework.

Maintainer scripts use `#!/var/jb/usr/bin/bash`. Stage plist files as root-owned `0644`, directories and executables `0755`. Package the LaunchDaemons and their signed executables in the same deb with absolute paths. The observer may start after validation. The writer is on demand and capability-gated. Provide explicit owner activation using `/var/jb/usr/bin/launchctl bootstrap system <plist>` following a `launchctl print system/<label>` check. Handle an already loaded job idempotently. Remove the current `postinst` calls to `uicache -a` and `sbreload`. Package configuration must never restart SpringBoard, change the provider selector, or load a tweak.

**Archive-only verification.** Implement `Tests/verify_release.py` and release manifests as M1 build deliverables. Run the following from the checkout in a writable build environment. These commands build and inspect archives without installing them.

```sh
export THEOS=/var/mobile/theos
export THEOS_PACKAGE_SCHEME=rootless
make SHELL=/var/jb/usr/bin/bash FINALPACKAGE=1 package

PY=/var/jb/usr/bin/python3
LLVM=/var/jb/usr/lib/llvm-16/bin
for deb in packages/*_1.0.0_iphoneos-arm64.deb; do
    dpkg-deb -f "$deb" Package Version Architecture Depends Conflicts Replaces Provides
    dpkg-deb -c "$deb"
    "$PY" -B Tests/verify_release.py --deb "$deb" --manifest-dir Packaging/manifests
done

runtime=packages/com.davghz.helix.runtime_1.0.0_iphoneos-arm64.deb
stage=$(mktemp -d)
dpkg-deb -R "$runtime" "$stage"
fw="$stage/var/jb/usr/lib/helix/v1/Helix"
loader="$stage/var/jb/usr/lib/helix/v1/TweakLoader.dylib"
"$LLVM/llvm-objdump" --macho --private-header --dylib-id "$fw" "$loader"
"$LLVM/llvm-nm" -gjU "$fw"
"$LLVM/llvm-nm" -gjU "$loader"
"$LLVM/llvm-objdump" --macho --section-headers "$loader"
ldid -h "$fw"
ldid -h "$loader"
```

The verifier exits nonzero on an absent **package** as well as an absent member. Check the exact full release set, control fields, archive ownership, modes, symlink targets inside the assembled staging root, Mach-O architecture/type, initializer, install names, required symbol manifests, signature data, pane principal class, daemon label/program agreement, and rootless prefix. Reject unlisted payloads, missing legacy exports, executable data files, `/var/jb/var/jb`, production linkage of `HelixHook.c`, and maintainer-script restarts. Compare imported symbols **and their providers** using `llvm-nm -um` on actual clients. `ldid -h` and a code directory establish signature presence; fresh process loading is a separate test.

**UNVERIFIED:** The checkout’s root `Makefile` currently only calls `python3 build.py`. Prove the proposed Theos build with `make messages=yes SHELL=/var/jb/usr/bin/bash FINALPACKAGE=1 package` and the complete archive checks. `Tests/test_preflight.py` references an absent `helix_preflight.py` and asserts obsolete live ownership. Restore the checker and make its expected owners fixture-driven before using that test as a gate.

## 8. Tests and milestones

The `make test-*` commands below are **targets to implement**. Existing commands are identified separately.

| Environment | Command | Pass criterion |
|---|---|---|
| Mobile, today, read-only | `dpkg-query -S /var/jb/usr/lib/TweakLoader.dylib /var/jb/usr/lib/libsubstrate.dylib /var/jb/Library/Frameworks/CydiaSubstrate.framework/CydiaSubstrate` | Helix owns the first path. ElleKit owns both ABI aliases |
| Mobile, today, read-only | `/usr/bin/footprint -v -w -p SpringBoard` | Record PID and resolved paths of loader, framework, ABI, and real tweak. Treat a failed inspection as missing evidence |
| Mobile, existing baseline suite, writable checkout | `/var/jb/usr/bin/python3 -B Tests/test_gaps.py` | Reproduce legacy migration, pane probe, state output, and flight lifecycle. Label its `SIGKILL` attribution assertion a known 0.4 defect |
| Mobile, M1 | `make test-state test-pane test-archives` | Read-only listing preserves hashes and directory contents. Migration is repeatable. An unknown schema is preserved. Pane shows saved 2/active 3, then 2/2 after apply. Threshold reset retains pair evidence |
| Mobile, M2 | `make test-filters test-prepare test-safe-mode` | Positive and negative bundle/executable tests, OpenStep/binary/XML, distinct and aliased roots, class-only filter, malformed and wrong-CPU files, truncated fat header, reentry, changed file, and interrupted preparation. Manifest exists before constructor 1. Disabled and unmatched launches produce zero flight writes |
| Mobile, M2 | `make test-attribution test-replay` | Watch a live stopped child, kill a child, fault an owned constructor, run an ordinary exit, simulate PID reuse and reboot, interrupt each publication boundary. Only corroborated faults count. Three qualifying faults quarantine one pair. Replays count once. A stale event cannot undo a retry |
| Mobile, M2 | `make test-hook-objc test-legacy-abi` | Instance, metaclass, inherited method, chain, and original `IMP` tests pass. Old caller-sized structures keep their canaries. Loader report size and legacy codes remain compatible |
| Authorized writer, M3 | `hx_state writer probe --json` and `make test-writer-authorized test-writer-denials` | An authorized, instrumentable owned fixture reports tier 2, calls its original, and observes the replacement. Denied, offline, replayed, and timed-out requests return an explicit failure and leave the fixture functional. The existing `Tests/HookTest.c` supplies expected values 500, 49, and 1108. Adapt its hard-coded framework path to the staged candidate |
| Authorized restart, M4 | `/var/jb/usr/bin/sbreload`, then `/usr/bin/footprint -v -w -p SpringBoard` and `hx_state explain-launch --latest SpringBoard` | New process identity, v1 image, exactly one real `CustomCoverLS` load, working lock screen, settled launch, and no competing injector |
| Fresh app launches, M4 | Open Preferences and Music, then run `hx_state explain-launch --latest Preferences` and `hx_state explain-launch --latest Music` | PreferenceLoader and `CustomCoverApp` reach their intended processes. The pane opens. Unrelated processes get no matching tweak |
| Recovery rehearsal, M4 | `make test-handoff test-rollback` on a disposable equivalent bootstrap | Verify each unpack/configure boundary, interrupted transition, symlink and file owner, fresh-client ABI, and both provider selections. The tweak directory and its package-owned contents survive byte-for-byte |

The current fixture sets `HX_DISABLE=1` and calls `HXLoaderRun` explicitly. Split the future disabled-entry test from the enabled, constructorless owned-host test when both production entries begin honoring the same gate.

| Milestone | Independently shippable result | How the owner knows it worked |
|---|---|---|
| **M1 — Inspection and recovery inventory** | Tools, schema, nested pane, legacy-state reader, archive verifier, and recovery hash checks. No public-path ownership transfer | `hx_state --json` explains the installed state while the legacy file hash, provider ownership, SpringBoard PID, and CustomCover behavior remain intact |
| **M2 — Transactional loader and supervisor** | Private runtime with complete launch intent, external crash evidence, quarantine, retry, safe mode, and tier-1 ABI in the owned host | The fixture can reproduce a bad constructor, quarantine only its pair, explain the evidence, retry it, and survive an unrelated external kill without blaming it |
| **M3 — Capability reporting and writer** | Signed daemon package, capability probe, per-hook receipts, denial handling, and authorized-fixture backend qualification | The owner can distinguish a working tier-1 hook, a confirmed tier-2 hook, and an unavailable backend by inspecting individual hook results |
| **M4 — Provider replacement** | Handoff revision first, then final 1.0 control transition after live acceptance. Stable Helix-owned public paths remain in place during ElleKit removal | A fresh SpringBoard and Preferences load their real tweaks through Helix with ElleKit removed. The owner has rehearsed returning to the baseline through an independent shell |

## 9. Cutover and rollback

Use a root recovery shell independent of SpringBoard. All commands in this section are for a future authorized maintenance window. The following recovery archives and hashes were verified on the device:

```sh
OLD_E=/var/jb/var/cache/apt/archives/ellekit_1.2_iphoneos-arm64.deb
OLD_H=/var/jb/var/mobile/hermes/work/helix/com.davghz.helix_0.3.0_iphoneos-arm64.deb
HANDOFF="$PWD/packages/com.davghz.helix_1.0.0~handoff1_iphoneos-arm64.deb"
FINAL="$PWD/packages/com.davghz.helix_1.0.0_iphoneos-arm64.deb"
PROVIDER=/var/jb/usr/sbin/hx_provider

printf '%s  %s\n' \
  e21dc91bdc1be193dc915daecfff45256239b4fe583a36861e662ab1f43906dc "$OLD_E" \
  999f7f4c46532f7988f794b2f8c5afa2d58612b729b437bf3c2ca95eb58853d6 "$OLD_H" \
  | sha256sum -c -
```

Before the handoff, record `dpkg-query -L` for both providers and all tweaks, `readlink` for the public entries, file hashes under both tweak-directory spellings, package reverse dependencies, state hashes, and the known-good process mappings. Verify the `DynamicLibraries` symlink explicitly. ElleKit’s archived `preinst` can move files if that path is a real directory. Its maintainer scripts can request a userspace reboot. **The archived Helix 0.3.0 `postinst` runs `sbreload` unconditionally.** Keep its unpack and configuration steps distinct during recovery.

The proposed `hx_provider` CLI supports `prepare`, `verify`, and `select`. It accepts only the two fixed profiles, validates every required target, records the prior selection, and uses same-directory rename. Rehearse with the actual dpkg version and archive contents. `apt-get -s` checks the resolver; it cannot establish continuity between individual unpack operations.

1. Install and test the private packages with the working provider present. Run `"$PROVIDER" prepare --helix-deb "$OLD_H" --ellekit-deb "$OLD_E"` and `"$PROVIDER" verify baseline`.
2. Simulate `apt-get -s install "$HANDOFF"`, then install the handoff revision in the approved window. Require `current=baseline`, the named public entries owned by `com.davghz.helix`, a working real tweak, and the original tweak-directory target. Stop on any unexpected removal.
3. Run `"$PROVIDER" verify v1` and `"$PROVIDER" select v1`. Start a fresh test app first. Then run the authorized SpringBoard and Preferences gates. Existing processes keep their mapped images, so record the new identities. Keep ElleKit installed throughout this test.
4. Only after the handoff owns all required paths and the v1 profile passes, run `apt-get -s install "$FINAL" ellekit-`. Require the sole intended provider removal to be ElleKit and both dependent tweak packages to remain configured. Perform that same transaction in the approved window and repeat fresh-launch tests. Distribute the final deb through this qualified upgrade sequence.

| Failure | Rollback |
|---|---|
| M1 misreads legacy state or pane fails | Remove only `com.davghz.helix.tools` at M1. Read the preserved `genome.bin` with the legacy client. Its pre/post hash must match |
| Corrupt v3 migration, stale index, or supervisor failure | Set the manual flag with `touch /var/jb/var/lib/helix/manual.safe`. Preserve the failing v3 generation. Use `hx_state restore-generation GENERATION` to republish the last verified generation; verify with `hx_state --json` before clearing the flag |
| False quarantine | `hx_state unquarantine SpringBoard CustomCoverLS` after inspecting its build and evidence. Verify the retry watermark and eligibility with `hx_state explain SpringBoard CustomCoverLS` |
| Writer fails or cannot satisfy an early basebin request | During handoff, run `"$PROVIDER" select baseline` before any restart. Boot out the writer using `/var/jb/usr/bin/launchctl bootout system/com.davghz.helix.writer`. Repeat the baseline fresh-client test |
| Tweak constructor loops or SpringBoard becomes unusable | From the independent shell, `touch /var/jb/var/lib/helix/manual.safe`. If Helix itself cannot map or initialize, select the validated baseline. Restart only in the approved window. Keep the manual flag until a clean launch is observed |
| Handoff loses an alias, pane, or real tweak while ElleKit remains installed | `"$PROVIDER" verify baseline` then `"$PROVIDER" select baseline`. Check the public provider paths, `readlink /var/jb/Library/MobileSubstrate/DynamicLibraries`, and the tweak hashes before restarting |
| Failure after ElleKit removal | Keep v1 selected while restoring dependencies. In the rehearsed recovery shell run `dpkg --unpack "$HANDOFF"`, `dpkg --unpack "$OLD_E"`, then `dpkg --configure ellekit com.davghz.helix`. Verify actual files and ownership, run `"$PROVIDER" verify baseline`, and only then `"$PROVIDER" select baseline`. This restores baseline behavior with the transition package retaining the public paths |
| Exact original package versions required | During a separately approved recovery window, restore `"$OLD_H"` and `"$OLD_E"` from the verified archives and reconcile public-file ownership on the rehearsed recovery bootstrap. Reinstall ElleKit’s payload after the transition package relinquishes its extra aliases. Configure old Helix last, with its automatic respring accounted for. Require the original 0.3.0 regular loader, ElleKit-owned ABI symlink, intact tweak directory, and working CustomCover |

**UNVERIFIED:** Handoff and reverse-unpack behavior have not been exercised on this phone. `make test-handoff test-rollback` must reproduce the measured split ownership, actual archived symlinks, and interrupted transactions on a disposable bootstrap. In particular, prove that a fresh process can resolve the selected loader and ABI between package steps. A successful final `dpkg-query` is insufficient. If this rehearsal fails, keep M1–M3 deployed and the working provider installed.

## 10. Exclusions

- Remove `hxGenomeShouldInject`, `hxGenomeEvolve`, fitness, mutation, and dormancy from production launch eligibility. The 89-gene workload and per-shell-command rewrites have no place in the loader. Retain the historical ABI and migration data only.
- Exclude all in-process inline text patching from the shipped framework. Do not retry `vm_protect` against signed pages or use re-signing as a capability test.
- Do not introduce a fishhook dependency or count import rebinding as successful `MSHookFunction` compatibility.
- Do not publish a generic privileged memory writer, install an alternate bootstrap injection mechanism, or modify Dopamine’s `basebin`.
- Do not claim a tweak caused a crash from PID disappearance, a missing completion marker, shell scan counts, or the last successful `dlopen`.
- Do not write per-utility launch summaries, take a state lock across constructors, run two loader constructors, delete third-party tweak directories, force dpkg overwrites, or respring from Helix maintainer scripts.
