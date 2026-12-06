# Helix capability inventory (for diff against ElleKit)

Baseline: **Helix 0.5.1**, the version the device runs. Source: `/Users/davgz/tweakloader/helix-0.5.1`, which is the uncommitted working tree on top of commit `571beec` (0.5.0). Unless a reference says otherwise, every `file:line` is in the 0.5.1 tree. A reference prefixed `0.5.0:` is in `/Users/davgz/tweakloader/helix`. Both trees were read only.

Status words used below:
- **working**: the code exists, is linked into a shipped binary and does what it says.
- **partial**: shipped, but the semantics are narrower than Substrate, libhooker or ElleKit.
- **stub**: the symbol exists but does nothing useful.
- **doc-only**: claimed in the docs, not present in the code.
- **absent**: not present at all.

---

## 0. What changed from 0.5.0 to 0.5.1

| Area | 0.5.0 | 0.5.1 |
|---|---|---|
| Framework sources | `HelixSubstrate.c` + store (0.5.0:build.py:16) | adds `Sources/HelixLibhooker.c` (build.py:16) |
| Required exports checked at build | 4 MS symbols (0.5.0:build.py:18) | 10 symbols: MS* ×6, LH* ×4 (build.py:18-20) |
| `MSGetImageByName` | exact path, then **substring** `strstr` match, then **`dlopen(path, RTLD_LAZY)`** (0.5.0:Sources/HelixSubstrate.c:19-41) | exact path, or canonical-path match, or a **unique basename**. An ambiguous name returns NULL. It never loads anything (Sources/HelixSubstrate.c:13-43) |
| `MSFindSymbol` | walks `LC_SYMTAB` so it can find **private** symbols, plus an ObjC `Class.` hack and a `dlsym(RTLD_DEFAULT)` fallback (0.5.0:Sources/HelixSubstrate.c:43-108) | **exports only**, through `dlsym` on an `RTLD_NOLOAD\|RTLD_FIRST` handle, checked with `dladdr` to belong to the image. NULL image means a global lookup (Sources/HelixSubstrate.c:50-68) |
| `MSCloseImage` | absent | no-op (Sources/HelixSubstrate.c:45-48) |
| libhooker subset | absent | `LHStrError`, `LHOpenImage`, `LHCloseImage`, `LHFindSymbols` (Sources/HelixLibhooker.c:4-32) |
| Safe-mode gates | `HX_DISABLE`, `DISABLE_TWEAKS`, 3 flag files | adds env `_MSSafeMode=1` and `_SafeMode=1` (Sources/HXLoad.c:14-17), and the ElleKit marker `/var/mobile/.eksafemode` (Sources/HXLoad.h:21-23, Sources/HXLoad.c:24) |
| Tools | `read_gui_flights.py` | adds `--incident X.ips` correlation (Tools/read_gui_flights.py:234-252, Tools/ips_evidence.py) and `Tools/check_tweak_providers.py` |
| control | 0.5.0 | 0.5.1. `Depends` and `Replaces` are unchanged (control:3,9-10) |
| README | says postinst requests a respring (0.5.0:README.md:107-108, which was false) | corrected to "postinst exits without restarting" (README.md:107-108) |

The loader engine (`HelixLoader.c`, `HXDiscover.c`, `HXFilter.c`, `HXValidate.c`, `HXJournal.c`, `HXLog.c`) is byte-identical between the two versions. `HelixHook.c` is also unchanged.

---

## 1. Exported ABI

### 1.1 How exports are produced

- **Helix.framework/Helix** is built with **no** `-fvisibility=hidden` and no export list (build.py:55-57). Every non-static C symbol is therefore exported.
  - That includes the store, genome and compat internals: `hxGenome*V2`, `hxStore*`, `hxAtomicWrite`, `hxReadBlob`, `hxBootUUID`, `hxFlightName`, `hxExpandV1`, `hxGenomeInit`, `hxGenomePair`, `hxGenomeFindPair`, `hxGenomeOutcome`, `hxDispositions`.
  - The 0.3.0 compat names `_hxGenomeLoad`, `_hxGenomeSave`, `_hxGenomeObserve`, `_hxGenomeReport`, `_hxGenomeEvolve` and `_hxGenomeShouldInject` come from Sources/HelixCompat.c:9-14 (STORE list at Tools/build_tools.py:13).
  - This matches the coordinator's on-device `nm`: "MS*/LH* + hx* internals".
  - build.py only asserts that the 10 listed names are present (build.py:76-83). It does not reject extra exports.
- **TweakLoader.dylib** is built with `-fvisibility=hidden -Wl,-dead_strip` (build.py:37). The only exports are the six `__attribute__((visibility("default")))` entry points in Sources/HelixLoader.h:54-77, and the build checks for them (build.py:30-31,39-44):
  - `HXLoaderRun`, `HXLoaderPrepareV1`, `HXLoaderCommitV1`, `HXLoaderPlanFreeV1`, `HXLoaderRunDefaults`, `HXLoaderVersion`.
- **Install name**: `/var/jb/Library/Frameworks/Helix.framework/Helix` (build.py:15, verified at build.py:61-75).
  - **Nothing ships at `CydiaSubstrate.framework/CydiaSubstrate`, `libsubstrate.dylib` or `libhooker.dylib`** (see §6). A tweak linked against Substrate or libhooker therefore binds to **ElleKit**, not Helix.
  - Only a client that links `Helix.framework` directly, or `dlsym`s it, uses these implementations.

### 1.2 CydiaSubstrate symbols

| Symbol | Present | What it actually does | Status |
|---|---|---|---|
| `MSHookFunction(void*,void*,void**)` | yes | Sets `*result = NULL`, sets `errno = ENOTSUP`, patches nothing (Sources/HelixSubstrate.c:72-77). A tweak that calls the original through `*result` without a NULL check **jumps to address 0 and crashes**. | **stub** |
| `MSHookMessageEx(Class,SEL,IMP,IMP*)` | yes | Calls `class_getInstanceMethod`, then `class_replaceMethod`. If no instance method is found, it falls back to the class method on the metaclass. If no method exists at all, it calls `class_addMethod(..., "v@:")` with a NULL original (Sources/HelixSubstrate.c:81-105). Details in §3. | **partial** (works for the normal case) |
| `MSHookClassPair(Class,Class,Class)` | yes | Copies every **instance** method of `hook` onto `target` through `MSHookMessageEx(..., NULL)`. It ignores `base`, class methods and the originals (Sources/HelixSubstrate.c:107-118). | **partial** |
| `MSGetImageByName(const char*)` | yes | Searches loaded images only. Matches an exact path, the same canonical path, or a **unique** basename. Returns a `mach_header*`, or NULL if the image is not loaded or the name is ambiguous (Sources/HelixSubstrate.c:13-43). | **partial**: does not load the image (0.5.0 did) |
| `MSFindSymbol(void*,const char*)` | yes | Strips one leading `_` and calls `dlsym`, so it finds **exported symbols only**. `image == NULL` gives an `RTLD_DEFAULT` lookup. The result is rejected unless `dladdr` places it in that image (Sources/HelixSubstrate.c:50-68). **Private, non-exported symbol lookup is gone** (README.md:154 admits this). Callers that rely on Substrate's symtab lookup of statics get NULL. | **partial** |
| `MSCloseImage(void*)` | yes | No-op (Sources/HelixSubstrate.c:45-48) | working (trivial) |
| `MSImageRef` | header typedef only | `typedef struct MSImage { void *image; } *MSImageRef;` (Sources/HelixSubstrate.h:14). Not used by the API, which takes `void*`. | n/a |
| `MSHookMemory` | **absent** | none | absent |
| `MSHookIvar` | **absent** | none. In Substrate it is a C++ header template, but there is no header either. | absent |
| `MSImageAddress`, `MSMapImage`, `MSDebug`, `MSHookProcess`, `MSHookMessage` (non-Ex), `MSHookFunctionEx` | **absent** | none | absent |

### 1.3 libhooker symbols (0.5.1 only)

| Symbol | What it does | Status |
|---|---|---|
| `LHStrError(enum)` | Static strings for error codes 0-5 (Sources/HelixLibhooker.c:4-14) | working |
| `LHOpenImage(path)` | Calls `MSGetImageByName(path)`. The `mach_header*` is cast to `struct libhooker_image*` (Sources/HelixLibhooker.c:16-18). The handle is not libhooker's real struct layout, which is fine as long as callers treat it as opaque. Unloaded images return NULL. | partial |
| `LHCloseImage` | Calls `MSCloseImage`, a no-op (Sources/HelixLibhooker.c:20-22) | working (trivial) |
| `LHFindSymbols(img,names,results,count)` | Calls `MSFindSymbol` per name, writes NULL for a miss, and returns true only if every name resolved (Sources/HelixLibhooker.c:24-32). **Exports only**. A NULL image returns false with all results NULL (tested in Tests/test_libhooker_images.py:73). | partial |
| `LHHookFunctions`, `LHPatchMemory`, `LHExecMemory`, `LHMarkMemory` | none | **absent** |
| `LBHookMessage` (libblackjack) | none | **absent** |

### 1.4 Substitute symbols

`substitute_hook_functions`, `substitute_find_private_syms`, `substitute_open_image`, `substitute_close_image`, `substitute_hook_objc_message`, `substitute_interpose_imports`, `substitute_strerror`: **all absent**. grep finds no `substitute_` anywhere in Sources/.

### 1.5 Helix-specific exports

- Loader API (TweakLoader.dylib): see §1.1, with semantics in §4.
- Genome and store API (framework): Sources/HelixDNA.h:46-56 (V2, bound with `__asm__` labels) and the V1 shims in Sources/HelixCompat.c:9-117.

---

## 2. C function hooking

- **Shipped implementation: none.**
  - `MSHookFunction` in the shipped framework is the ENOTSUP stub (Sources/HelixSubstrate.c:70-77).
  - The comment calls it "Leave the original unavailable until a supported writer can perform the operation".
- **The planned out-of-process writer is doc-only.**
  - plan/PLAN.md:32 describes `com.davghz.helix.writer` / `hx_writerd`. plan/PLAN.md:119-125 describes it as a tier-2 writer daemon with `HXGetLastHookResult`.
  - None of these exist in Sources/, Tools/ or Layout. `HXGetLastHookResult` is not defined anywhere.
- **Historical inline hooker `Sources/HelixHook.c`** exists but is **not linked**. It is absent from `SOURCES` (build.py:16) and `LOADER_SOURCES` (build.py:23-25), and the archive test asserts that inline-patch helpers are excluded (Tests/test_loader_archive.py:100).
  - It also defines `MSHookFunction`, so it could not be linked beside HelixSubstrate.c without a duplicate symbol.
  - What it does:
    - Patch size is 1 word (`b`) when `replace` is within ±128 MB, otherwise 4 words: `ldr x16,#8; br x16; .quad` (Sources/HelixHook.c:152-155,137-142).
    - The trampoline is a fresh `mmap` RW page. It is `mprotect`ed to RX (158-179) and holds the relocated prologue plus an absolute jump back (173).
    - It calls `vm_protect(..., RW|COPY|X)` on the target page and then `memcpy`s the patch in (129-135,185-199).
- **Why it fails on signed pages:** iOS refuses to make a code-signed `__TEXT` page writable and keep it executable. The `vm_protect` fails, or the page loses its valid code-signature status and the process is killed on execution. The file's own comment says "an illegal vm_protect on a signed text page kills the process outright" (Sources/HelixHook.c:181-184), and the code still calls it. README.md:28-31 and README.md:80-83 state that this is blocked.
  - A second problem: making an anonymous `mmap` page executable (Sources/HelixHook.c:158,175) also needs dynamic-codesigning or a CS_DEBUGGED process. Nothing in the code obtains either.
- **Instruction relocation in HelixHook.c:** ADR, ADRP, B, BL, B.cond, CBZ/CBNZ, TBZ/TBNZ, LDR literal and "PRFM literal" (Sources/HelixHook.c:26-34,53-112).
  - Any other instruction is copied unchanged.
  - A relocation whose new offset does not fit aborts the hook cleanly (no veneers or branch islands). Because the trampoline is an arbitrary `mmap` page, nearly every PC-relative instruction in a prologue is out of range.
  - The relocator has several encoding bugs. They are moot because the file is not shipped:
    - ADR extracts imm19 from bits 5-23 and ignores immlo in bits 29-30. Its re-encode also drops immlo (56-63).
    - ADRP re-encoding writes `imm21>>2` into bits 29-30, then overwrites bits 5-6 with immlo (73-75). That corrupts immhi and immlo.
    - TBZ/TBNZ has a **14-bit** immediate in bits 5-18, but the code treats it as 19 bits (94-101). That corrupts the bit-number field b40.
    - The `IS_PRFM_LIT` mask `0x3B000000==0x38000000` (34) matches ordinary load/store register instructions such as `str x0,[x1,#-16]!` (0xF81F0C20). Their bits 5-23 would then be "relocated", which corrupts them silently.
    - The relocator does not handle a branch inside the copied prologue that targets the patched range.
    - There is no thread suspension while patching, and no icache flush of the trampoline.
  - `Tests/HookTest.c` targets this file, but no test runner builds or runs it (grep: only HookTest.c itself and the archive export check reference MSHook).

---

## 3. Objective-C hooking (`MSHookMessageEx`, Sources/HelixSubstrate.c:81-105)

- Mechanism: `class_getInstanceMethod` → `method_getImplementation` → `class_replaceMethod(cls, sel, imp, types)` (86-91).
  - **Inherited methods** work: the original is the superclass IMP, and `class_replaceMethod` adds an override on `cls`. This is standard Substrate behavior.
  - Reading the original and replacing it are **not atomic**. The two calls are separate, so concurrent hooks of one selector from two threads can lose one original. ElleKit and Substrate have the same window, so this is low risk.
- **Divergence: implicit class-method fallback** (93-100). If `cls` has no instance method `sel` but has a class method `sel`, Helix silently hooks the **class** method. Substrate requires the caller to pass the metaclass. A tweak that passes the class object for a selector that exists only as a class method gets a different method hooked than it would under Substrate or ElleKit.
- **Divergence: missing selector** (101-104). Helix adds the method with type `"v@:"` and reports a NULL original. Substrate and ElleKit log an error and add nothing. The wrong type encoding can break `NSInvocation` forwarding or KVO for that selector. Code that later calls `orig` crashes on NULL.
- `MSHookClassPair` (107-118): instance methods only, originals discarded, `base` ignored.
- No `LBHookMessage` or `substitute_hook_objc_message` (§1.3, §1.4).
- **Tests:** no test calls `MSHookMessageEx` or `MSHookClassPair` behaviorally. Tests/test_loader_archive.py and Tests/test_tweak_providers.py check only symbol presence and imports. README.md:82 says "works in-process", with no test in the tree.

---

## 4. Loader (TweakLoader.dylib)

**Entry.** The constructor is `hx_loader_boot` (Sources/HelixLoader.c:204-207, under `-DHX_WITH_CONSTRUCTOR` from build.py:37). It calls `hxLoaderRunFromAddress` (193-200), which does: gate → one claim per process → `prepare` over the two default roots → `HXLoaderCommitV1`.

Order of operations:

1. **Gate** (`hxLoadGateWith`, Sources/HXLoad.c:11-26), evaluated before identity lookup or any allocation:
   - env `HX_DISABLE` (any value), then env `DISABLE_TWEAKS` (any value);
   - `_MSSafeMode=1` and `_SafeMode=1` (`strtol(...)==1`);
   - `lstat` of `/var/jb/basebin/.safe_mode`, `/var/jb/var/lib/helix/manual.safe` and `/var/mobile/Library/Helix/auto.safe` (Sources/HXLoad.h:12-20). **Any errno other than ENOENT also disables loading** (Sources/HXLoad.c:21);
   - `/var/mobile/.eksafemode`, which disables only when it actually exists (24).
   - The gate is re-checked at commit (Sources/HXLoad.c:222) and before each `dlopen`, through `mayLoad` (105-113, called twice per candidate at 187/190).
   - Status: **working**.
   - **No code writes `auto.safe`.** The launch-loop safe mode that would write it (plan/PLAN.md:109) is **doc-only**.
   - Nothing writes `manual.safe` either. It is an operator `touch`.
   - The path differs from the plan: the plan says `.../Helix/v3/auto.safe` (plan/PLAN.md:71), the code uses `.../Helix/auto.safe`.
2. **Once per process**: an atomic CAS on the pid. A second entry returns EALREADY (Sources/HXLoad.c:35-43). **Working** (test: "eight competing threads admit one transaction", Tests/test_loader.py).
3. **Identity**: `_NSGetExecutablePath` basename plus `CFBundleGetIdentifier(CFBundleGetMainBundle())` (Sources/HelixLoader.c:16-43).
4. **Discovery** (Sources/HXDiscover.c):
   - Roots are `/var/jb/Library/MobileSubstrate/DynamicLibraries` and `/var/jb/usr/lib/TweakInject` (Sources/HXDiscover.h:8-13). Identical roots are deduplicated by dev/ino (229). An absent root is skipped (212-216).
   - Only `*.plist` entries not starting with `.` are scanned (147).
   - The partner is `<stem>.dylib`, or else an extensionless `<stem>` regular file (109-131).
   - Trust checks:
     - every root must be owned by root (or the package owner) and not group- or other-writable;
     - every ancestor of a system root must be root-owned and not group- or other-writable (28-46, 220-228);
     - every plist and dylib must `realpath` to a location inside one of the roots, with trusted parents (68-93).
     - A symlink pointing **outside** the roots is rejected: "package entry resolves outside tweak roots" (92).
   - If the directory's ctime changes during `readdir`, the whole discovery fails with ESTALE (152-157).
   - The cap is 4096 candidates; more gives E2BIG, which fails everything (15, 99).
   - **Ordering**: bytewise `strcmp` on the stem, then the canonical path, then the entry path (163-169). **Working.**
   - **Duplicate stems across the two roots** (when the roots are distinct directories): if both entries are the same inodes they collapse to one. Otherwise **both** are marked invalid with a "conflicting stem" reason (177-199).
5. **Filter** (Sources/HXFilter.c):
   - The plist is read through `open(O_NOFOLLOW)` and must be 1 byte to 1 MiB (12, 14-80). Parsing uses `CFPropertyListCreateWithData`, so binary, XML and OpenStep all work.
   - Requires a dictionary `Filter` (156-160).
   - Supported keys: `Bundles`, `Executables`, `Classes`, `Mode`, `CoreFoundationVersion` (161-198).
     - `Bundles` matches the exact main bundle ID, or any already-loaded `CFBundle` identifier (82-88, 137).
     - `Executables` matches the exact executable basename (138).
     - `Classes` uses `NSClassFromString` if Foundation is present, otherwise `objc_lookUpClass` (90-105).
     - `CoreFoundationVersion` takes `[min]` or `[min,max)` (107-121).
   - **Defaults**: all supplied keys must match. `Mode = "Any"` means any one key (207).
   - **Strictness divergences** (each makes the plist INVALID, so the tweak does not load and the reason is logged):
     - a missing `Filter` (157-159);
     - any `Mode` other than `"Any"` (162-165);
     - **any unknown key in Filter** (195-198);
     - an empty array, or a non-string or empty element (127-134).
   - ElleKit and Substrate are more permissive. Verify the exact ElleKit behavior during the diff.
6. **Mach-O validation** (Sources/HXValidate.c:186-227):
   - Fat or thin files are accepted. The slice preference is arm64e matching the host subtype, then arm64 v8, then arm64 ALL (51-59). The fat table is checked for bounds, overlap and duplicate architectures (64-111).
   - Must be `MH_MAGIC_64` and **`MH_DYLIB` only**, so `MH_BUNDLE` partners are rejected (157).
   - Load-command bounds are checked, up to 4 MiB of commands (118-148, 158-159).
   - **An `LC_ID_DYLIB` is required**: otherwise "missing install name" (147).
   - The UUID is recorded. A UUID-less image gets a SHA-256 digest instead (208-210).
   - The file is re-stat'ed to detect changes (211-218).
   - **Working.** This is stricter than ElleKit, which simply `dlopen`s.
7. **Quarantine check**: `hxGenomeFindPair(snapshot, image, stem)->quarantined` → `HX_RES_QUARANTINED` (Sources/HelixLoader.c:91-101), re-checked per load (Sources/HXLoad.c:97-103). Status: **partial / effectively inert**. See "crash attribution" below: nothing in production ever sets `quarantined`.
8. **Commit**:
   - Before any load, `checkAllFiles` re-stats every accepted pair. Any change aborts **all** loads (Sources/HXLoad.c:70-78, 234).
   - Per candidate: gate and policy checks → journal `BEGIN` → re-check → `dlopen(partner, RTLD_NOW | RTLD_LOCAL)` (184-219, dlopen at 193) → `RETURNED` or `FAILED` with the dlerror text.
   - Code-signature failures are classified as code 9, with an "Ad-hoc sign X" hint (115-174).
   - The first failure of a re-check aborts the rest of the transaction and records `PARTIAL` (237-256).
   - Handles are kept for the life of the process. There is no unload (264-273).
   - **`RTLD_LOCAL` diverges from Substrate**, which uses `RTLD_LAZY|RTLD_GLOBAL`. A tweak that resolves another tweak's symbols through `dlsym(RTLD_DEFAULT, ...)` or `MSFindSymbol(NULL, ...)` cannot see them.
9. **Blacklist / per-process exclusion**: **absent**.
   - There is no global blacklist of processes; ElleKit and Substrate skip some daemons.
   - The only per-process control is the legacy process "dormancy" gene. The loader **does not consult it**: it calls only `hxGenomeFindPair` and never `hxGenomeShouldInject`, and the archive test asserts that the "legacy eligibility and evolution symbols" are excluded from the loader (Tests/test_loader_archive.py:95).
   - A safe-mode env var disables everything at once.
10. **Journaling** (Sources/HXJournal.c):
    - **GUI processes** (a path containing `.app/` or `.appex/`, or the image SpringBoard or Preferences; Sources/HXLog.c:19-25) append fixed 160-byte frames to `/var/mobile/Library/Helix/gui-flight.spool`. The spool must already exist and be owned by uid 501 with mode 0600 (129-145, 152-191). The manifest is sent as `HXJD` chunks and the phases as `HXFL` frames (193-228).
    - **Non-GUI processes** create `/var/mobile/Library/Helix/v3/flights/<uuid>/` containing `intent.json`, `NNN.bin` per phase, an `.error` sidecar and a `flight.bin` link (75-89, 104-121, 220-227).
    - A journal failure never blocks a load (Sources/HXLoad.c:80-95, 176-182). **Working.**
11. **Crash attribution**: **partial, and doc claims exceed the code.**
    - The loader records only attempt windows.
    - The `hx_attrib` LaunchDaemon (60 s, user mobile; Layout/Library/LaunchDaemons/com.davghz.helix.attrib.plist) does two things:
      - it provisions and rotates the GUI spool (Tools/hx_attrib.c:42-78);
      - it sweeps **legacy** `flight-*` files in the state root (Sources/HelixFlight.c:190-230).
    - **Nothing in the shipped loader writes `flight-*` files.** `hxFlightBegin` and `hxFlightReturned` are called only by Tests/FlightHost.c:46-65.
    - Even for legacy flights, `finish()` calls `hxGenomeOutcome(..., crashed=false, ...)` (Sources/HelixFlight.c:124) and `checkOne` retires dead-pid flights as UNKNOWN (182-186). So `crashes`, `consecutiveCrashes` and `quarantined` are **never incremented in production**. The only setter is Sources/HelixGenome.c:84-88, reached through `hxGenomeReport` from test code and the V1 compat shim.
    - HANDOFF.md:84 concedes that the "supervisor is needed to originate corroborated new holds".
    - GAPS.md:19-24 and GAPS.md:49-55 (the 0.4.0 "five-second settle" and "three crashes quarantine") describe a design that 0.5.x no longer contains.
    - The GUI spool reader reports `crashDisposition: "not_assessed"` (Tools/read_gui_flights.py:230).
    - The 0.5.1 `--incident .ips` correlation (Tools/ips_evidence.py) is an **offline, manual** Python tool. It identifies a journaled tweak whose image contains the faulting PC and **does not feed quarantine**.
12. **Quarantine management**: `hx_state unquarantine PROCESS [TWEAK]` and `hx_state reset` (Tools/hx_state.m:40-57, 84-94) work on genome holds. The pane (Sources/HelixSettings.m) only edits `CrashThreshold`. **Working**, though it manages state nothing populates.
13. **Logging**:
    - Lines are appended to `/var/mobile/Library/Helix/loader.log`. A GUI process can fall back to `loader-mobile.log`, plus `os_log` (Sources/HXLog.c:122-164).
    - The log rotates at 256 KiB (71).
    - **The log is created with mode 0666, world-writable** (29, 41).
    - Every GUI launch logs a `prepare` line and a summary even when nothing matched (Sources/HelixLoader.c:138; Sources/HXLoad.c:255-257).

---

## 5. How Helix enters processes

- It relies entirely on **Dopamine's `basebin/systemhook.dylib`**, which `dlopen`s `/var/jb/usr/lib/TweakLoader.dylib` in every process.
  - The header says so: "This is the library Dopamine's systemhook.dylib inserts into every process" (Sources/HelixLoader.h:3).
  - So does build.py:33-34: "being inserted by the dyld hook is the trigger".
  - Helix ships its own file at that path (build.py:26-29, 106-108).
- **There is no launchd, posix_spawn, `DYLD_INSERT_LIBRARIES` or XPC hooking of Helix's own.** grep of Sources/ for `posix_spawn|DYLD_INSERT|xpc_` finds nothing.
- ElleKit's `pspawn.dylib` and `libinjector` (plan/PLAN-BRIEF.md:18-22) have no Helix counterpart.
- On palera1n (README.md:3 claims support), entry works only if that jailbreak also `dlopen`s `/var/jb/usr/lib/TweakLoader.dylib`. Nothing in the tree verifies this. The only device tested is Dopamine 3.0.13 on iOS 15.6.1 (README.md:7-8).
- `Sources/HelixLoader.m` is an alternate ObjC constructor and is not built (build.py:23-25).
- `HXLoaderRunDefaults` is an exported manual entry point (Sources/HelixLoader.c:202).

---

## 6. Packaging (control, DEBIAN, paths)

- **control** (control:1-10): `Package: com.davghz.helix`, `Version: 0.5.1`, `Depends: firmware (>= 15.0), ellekit, preferenceloader`, `Replaces: ellekit (<< 99)`. It has **no `Conflicts` and no `Provides`**.
  - The description says it "Provides a CydiaSubstrate-compatible ABI" (control:5). It does not own that ABI path.
- **postinst**: `exit 0` (layout/DEBIAN/postinst:1-3). There is no `launchctl bootstrap`, so the `hx_attrib` job starts only at the next boot or userspace reboot. Until then the GUI spool is never provisioned and GUI journaling is silently off.
- **Files the package owns** (build.py:97-121; Layout/ tree):
  - `/var/jb/Library/Frameworks/Helix.framework/{Helix,Info.plist}`
  - `/var/jb/usr/lib/TweakLoader.dylib`. This **takes over ElleKit's path** through `Replaces`; plan/PLAN.md:7 says ElleKit's deb ships it as a symlink.
  - `/var/jb/usr/bin/{hx_state,hx_attrib}`
  - `/var/jb/Library/LaunchDaemons/com.davghz.helix.attrib.plist`
  - `/var/jb/Library/PreferenceBundles/HelixPrefs.bundle/{Info.plist,HelixPrefs,Helix.plist}`
  - `/var/jb/Library/PreferenceLoader/Preferences/Helix/Helix.plist`
- **Not shipped**: `CydiaSubstrate.framework`, `libsubstrate.dylib`, `libhooker.dylib`, `libblackjack.dylib`, `libsubstitute.dylib`, `TweakInject.dylib`, any `DynamicLibraries` symlink.
  - README.md:25-27 confirms that ElleKit still supplies `CydiaSubstrate.framework/CydiaSubstrate`.
  - The planned `usr/lib/helix/current/...` selector, `hx_provider` and `hx_supervisord` (plan/PLAN.md:23-37) are **doc-only**.
- **Relationship with ellekit**: Helix *depends* on ellekit and *replaces* one of its files. Risks are listed in §9 (R1).
- **Build quirk**: build.py reads both `Layout/` (build.py:116,118) and `layout/` (build.py:104,127). On the device's case-sensitive filesystem these are two different directories. 0.5.1 also adds untracked duplicates under `layout/Library/{LaunchDaemons,PreferenceBundles,PreferenceLoader}` (git status), which the build ignores there. A build on case-insensitive macOS merges the two trees. Edits to one copy can therefore silently fail to ship.

---

## 7. `extension-host/`

- `HXExtensionHost` is a standalone ObjC class: `initWithDirectory:applicationBundleID:` and `loadExtensionNamed:error:` (extension-host/HelixExtensionHost.h:17-28).
  - It loads `<name>.plist` and `<name>.dylib` from a caller-owned directory into the **calling** process.
  - The filter must be exactly `{Filter:{Bundles:[...]}}` and contain the host's bundle ID (extension-host/HelixExtensionHost.m:46-62).
  - Load is `dlopen(RTLD_NOW|RTLD_LOCAL)`, protected against reentrancy with an `NSLock` and the opened/opening sets (64-100).
- An app has to opt in and link it. **Helix does not build or ship it**: no build.py reference, and it has its own Makefile using `xcrun` (extension-host/Makefile).
- Its README dates from 0.1.0: "Helix 0.1.0 does not install the system tweak loader entry" (extension-host/README.md:23-25).
- Tests: 12 checks in extension-host/Tests/ExtensionHostTests.m with a trivial fixture dylib.
- Status: **working as a fixture, irrelevant to system injection.**

---

## 8. Test suites

All suites run on the device as mobile with `HX_DISABLE=1` and redirected state paths (Tests/test_loader.py:38-43).

| Suite | Covers | Does not cover |
|---|---|---|
| Tests/test_loader.py (+ HXTransactionHost.c, HXFilterTests.m, HXFilesTests.c, HXEvidenceTests.m) | gates incl. `_MSSafeMode`, `_SafeMode` and `.eksafemode` (0.5.1); once-per-process and races; ordered intent; BEGIN visible inside a constructor; exit inside dlopen; missing dependency → FAILED; file replaced before commit → zero constructors; contended or missing evidence still loads; legacy quarantine honored; aliased roots; filter parsing; Mach-O validation; inspection of the installed PreferenceLoader and SpringBoard tweak plists | a real systemhook insertion; a sandboxed third-party app; real tweaks' hooks taking effect; RTLD_LOCAL interactions |
| Tests/test_gaps.py | v1→v2 genome migration; legacy flight sweep (stopped, SIGKILL, previous boot, ambiguous); seeded quarantine read; unquarantine and reset; pane saved vs active threshold | quarantine *origination* from a real crash ("a backlog of uncorroborated deaths cannot create a quarantine" asserts the opposite) |
| Tests/test_attrib_spool.py, test_gui_journal.py, test_gui_reader.py, gui_journal_contention.py | spool provisioning and rotation; torn, duplicate and missing frames; the reader | power-loss durability (HANDOFF-0.5.0.md:43) |
| Tests/test_signature.py | classification of unsigned and invalid-signature dyld errors | n/a |
| Tests/test_image_lookup.py (0.5.1) | `MSGetImageByName` path, alias and ambiguous basename; `MSFindSymbol` exports, private-miss, wrong image, NULL global | private symbol success (unsupported by design) |
| Tests/test_libhooker_images.py (0.5.1) | `LHOpenImage`, `LHFindSymbols` order, partial and NULL handling; `LHStrError` | any LH hooking call (absent) |
| Tests/test_ips_evidence.py (0.5.1) | correlation of an .ips report with the journal | an automatic feed into the genome |
| Tests/test_tweak_providers.py + Tools/check_tweak_providers.py (0.5.1) | which provider (Helix or ElleKit) each installed tweak's `MS*`/`LH*` imports bind to | n/a |
| Tests/test_loader_archive.py | deb paths, modes, signatures, exports, a single initializer, inline-patch helpers excluded, no restart in postinst | install or upgrade interaction with the ellekit package |
| Tests/HelixTest.c, HookTest.c, test_preflight.py | the genome evolve unit test; **HookTest targets the unlinked HelixHook.c and is not wired into any runner** | n/a |
| extension-host/Tests | the HXExtensionHost API | n/a |

**Not tested anywhere:** behavioral `MSHookMessageEx` or `MSHookClassPair`; `MSHookFunction` (the stub return is not asserted behaviorally); injection into a container-sandboxed App Store app; root daemons sharing the state directory with mobile; dpkg upgrade or removal of ellekit while Helix is installed; palera1n.

---

## 9. Bugs and risks (concrete)

- **R1. dpkg ownership trap** (control:9-10).
  - `Replaces: ellekit (<< 99)` without `Conflicts` moves `/var/jb/usr/lib/TweakLoader.dylib` to Helix's file list. There are two failure paths:
    1. Upgrading or reinstalling **ellekit** later makes dpkg fail with "trying to overwrite '/var/jb/usr/lib/TweakLoader.dylib', which is also in package com.davghz.helix", because ellekit does not `Replaces` Helix.
    2. **Removing Helix deletes TweakLoader.dylib.** ElleKit no longer lists the file, so the device is left with **no tweak loader** until ellekit is force-reinstalled.
  - plan/PLAN.md:65 itself warns against using `Replaces` to claim another package's files.
- **R2. One unreadable tweak file disables all tweaks in a process.**
  - `hxFilterMatch` returns `HX_FILTER_ERROR` when `open()` fails, for example EACCES on a root-owned plist with mode 0600 (Sources/HXFilter.c:16-19). `decide()` then returns -1 (Sources/HelixLoader.c:66). `prepare()` takes the failure path and **no tweak loads** in that process (148, 154-165).
  - The same happens for a dylib `open` EACCES, which sets `file.error` (Sources/HXValidate.c:194-196, 226) and fails at HelixLoader.c:114.
  - Scenario: any package that installs a plist or dylib with mode 0600 under TweakInject kills injection for every mobile-uid process (SpringBoard, apps). ElleKit skips only that tweak.
- **R3. Likely no injection in container-sandboxed apps.**
  - The gate treats any `lstat` errno other than ENOENT on `/var/mobile/Library/Helix/auto.safe` as safe mode (Sources/HXLoad.c:21).
  - `hxStoreReadSnapshot` returns -1 on any `open` errno other than ENOENT for `/var/mobile/Library/Helix` (Sources/HelixStore.c:199-201). On the first matched candidate, `decide()` then fails the whole prepare (Sources/HelixLoader.c:93).
  - The container sandbox normally denies access to `/var/mobile/Library/*` outside the container, with EPERM. Unless Dopamine issues an extension for that path, App Store apps load **zero** tweaks.
  - The 0.5.1 comment at Sources/HXLoad.c:22-23 acknowledges exactly this kind of denial for `.eksafemode`, but did not fix the `auto.safe` case. HANDOFF.md:83 and GAPS.md:257-259 list app behavior as untested.
- **R4. Fail-everything transactions.** Any of the following aborts **all** remaining or not-yet-run loads in that process, where ElleKit would just load the rest:
  - an unrelated tweak file changing between prepare and commit (Sources/HXLoad.c:234 via checkAllFiles at 70-78); for example dpkg upgrading one tweak while an app launches;
  - a directory ctime change during the scan (Sources/HXDiscover.c:155-156);
  - more than 4096 plists (Sources/HXDiscover.c:99);
  - an EIO or ENOMEM in discovery.
- **R5. State-directory ownership race.**
  - `HXLog.c` `logDirectory` does `mkdir("/var/mobile/Library/Helix", 0755)` as whichever process logs first (Sources/HXLog.c:51-65). Non-GUI processes log only when a filter matched (HelixLoader.c:150-152), so the trigger is a root daemon matched by some tweak's filter. The non-GUI journal path creates `v3/` the same way (Sources/HXJournal.c:76-83).
  - If a root process creates the directory first, it is root-owned. `hx_attrib` then refuses to provision the spool, because it requires `st_uid == geteuid()` (Tools/hx_attrib.c:73-76). The mobile `hx_state reset` and `unquarantine`, and the pane, cannot write `genome.bin` either.
  - GUI evidence then stays off permanently and silently.
- **R6. Unbounded disk growth.**
  - Every matched launch of a non-GUI process (daemons, CLI tools) creates `/var/mobile/Library/Helix/v3/flights/<uuid>/` with `intent.json` plus 2-4 phase files (Sources/HXJournal.c:75-89, 220-227).
  - **Nothing deletes them.** `hx_attrib` handles only the spool and legacy `flight-*` files (Tools/hx_attrib.c; Sources/HelixFlight.c:190-192).
- **R7. `MSHookFunction` returns a NULL original** (Sources/HelixSubstrate.c:72-77). A Helix-bound tweak that calls its `orig` without a NULL check crashes at PC 0. It also clobbers `errno`. Today ElleKit-bound tweaks are unaffected (§1.1). It becomes critical the moment Helix takes over the `CydiaSubstrate` path: `rootlesshooks.dylib` imports `MSHookFunction` (plan/PLAN.md:15, 121).
- **R8. `MSFindSymbol` regression in 0.5.1.**
  - Private (non-exported) symbols now return NULL (Sources/HelixSubstrate.c:50-68). In 0.5.0 they resolved through the symtab (0.5.0:Sources/HelixSubstrate.c:60-107). Substrate tweaks commonly look up statics this way.
  - `MSGetImageByName` no longer loads unloaded images, and it returns NULL for an ambiguous basename (Sources/HelixSubstrate.c:39).
- **R9. `MSHookMessageEx` semantics** (§3): the silent class-method fallback, and adding a `"v@:"` method for a missing selector.
- **R10. `RTLD_LOCAL`** (Sources/HXLoad.c:193): cross-tweak symbol visibility differs from Substrate and ElleKit.
- **R11. Strict filter rejection** (Sources/HXFilter.c:157-165, 195-198) and `MH_DYLIB` plus `LC_ID_DYLIB` required (Sources/HXValidate.c:147, 157). Tweaks with an extra Filter key, a non-"Any" `Mode`, no `Filter`, or a bundle-type or ID-less binary do not load where ElleKit would load them.
- **R12. Conflicting stems when the two roots are distinct directories.** Both copies are rejected (Sources/HXDiscover.c:183-189). This applies when `MobileSubstrate/DynamicLibraries` is a real directory rather than a symlink to `TweakInject`, and the copies differ, for example a stale copy.
- **R13. Root ownership required.** A tweak directory or file not owned by root, or group- or other-writable, is rejected or "untrusted" (Sources/HXDiscover.c:28-31, 83-88). If the *root* directory itself fails this check, discovery fails completely with EPERM (224-227). Debs built without `--root-owner-group` produce exactly this.
- **R14. World-writable log** created with mode 0666 (Sources/HXLog.c:29, 41). Any process can truncate it or forge lines in the evidence log. Control characters are masked (140-141), but whole forged lines are not.
- **R15. No `launchctl bootstrap` in postinst** (layout/DEBIAN/postinst). After install, the GUI spool does not exist until reboot, and GUI journaling is silently disabled (Sources/HXJournal.c:366-367; spool open fails, so the journal is dropped).
- **R16. Report truncation.** `HXLoaderReport.results` holds 256 entries (Sources/HelixLoader.h:14; Sources/HXLoad.c:46). Further candidates still load but are invisible in the report.
- **R17. Packaging case split** (`Layout/` vs `layout/`; §6): edits can silently fail to ship depending on the build host's filesystem.
- **R18. Docs and code disagree.**
  - README.md:85-87 implies Helix serves `rootlesshooks`' four imports. They actually bind to ElleKit, since Helix does not own the CydiaSubstrate path.
  - control:5 claims a Substrate ABI.
  - GAPS.md describes a 0.4.0 crash-quarantine pipeline that does not exist in 0.5.x (§4.11).
  - plan/PLAN.md describes a supervisor, writer, provider selector and `v3/state.json`, none of which exist.

---

## 10. Checklist

| Feature | Status | Location |
|---|---|---|
| Loader inserted via Dopamine systemhook (`/var/jb/usr/lib/TweakLoader.dylib`) | working | build.py:26-29,33-37; Sources/HelixLoader.c:204-207 |
| Own launchd/posix_spawn injection | absent | n/a |
| Discovery: TweakInject + MobileSubstrate/DynamicLibraries, dedup by inode | working | Sources/HXDiscover.c:201-246 |
| Alphabetical (bytewise) load order | working | Sources/HXDiscover.c:163-169 |
| Filter: Bundles / Executables / Classes | working | Sources/HXFilter.c:123-148 |
| Filter: Mode=Any, CoreFoundationVersion | working | Sources/HXFilter.c:107-121,161-210 |
| Filter: tolerance of unknown keys / other Mode values / missing Filter | absent (rejects) | Sources/HXFilter.c:157-165,195-198 |
| Mach-O pre-validation (slice, MH_DYLIB, LC bounds) | working (stricter than ElleKit) | Sources/HXValidate.c:186-227 |
| Trust/ownership checks on tweak files | working (strict, see R13) | Sources/HXDiscover.c:28-93 |
| Safe mode: env HX_DISABLE / DISABLE_TWEAKS / _MSSafeMode / _SafeMode | working | Sources/HXLoad.c:12-17 |
| Safe mode: flag files (.safe_mode, manual.safe, auto.safe, .eksafemode) | working | Sources/HXLoad.c:18-24; Sources/HXLoad.h:12-23 |
| Automatic launch-loop safe mode (writes auto.safe) | doc-only | plan/PLAN.md:109 |
| Process blacklist | absent | n/a |
| Per-process once-guard / reentrancy refusal | working | Sources/HXLoad.c:35-43 |
| Pre-dlopen journal (GUI spool / non-GUI dirs) | working | Sources/HXJournal.c:343-382 |
| Journal retention / cleanup for v3/flights | absent | R6 |
| Crash attribution to a tweak (automatic) | stub (attempt window only, never sets crashes) | Sources/HelixFlight.c:113-139,182-186 |
| Offline .ips correlation | working (manual tool) | Tools/ips_evidence.py; Tools/read_gui_flights.py:234-268 |
| Pair quarantine enforcement | partial (enforced, never originated) | Sources/HelixLoader.c:97-101; Sources/HXLoad.c:97-103 |
| hx_state list/json/unquarantine/reset | working | Tools/hx_state.m |
| Settings pane (CrashThreshold) | working | Sources/HelixSettings.m; Sources/HelixPreferences.c |
| Signature-failure diagnosis (code 9) | working | Sources/HXLoad.c:115-174 |
| MSHookFunction | stub (NULL original, ENOTSUP) | Sources/HelixSubstrate.c:72-77 |
| Inline hook / trampoline / instruction relocation | absent in build (buggy unlinked HelixHook.c) | Sources/HelixHook.c; build.py:16 |
| Out-of-process hook writer | doc-only | plan/PLAN.md:32,119-125 |
| MSHookMessageEx | partial (works; fallback/add divergences) | Sources/HelixSubstrate.c:81-105 |
| MSHookClassPair | partial | Sources/HelixSubstrate.c:107-118 |
| MSGetImageByName | partial (loaded images only, unique basename) | Sources/HelixSubstrate.c:13-43 |
| MSFindSymbol | partial (exports only) | Sources/HelixSubstrate.c:50-68 |
| MSCloseImage | working (no-op) | Sources/HelixSubstrate.c:45-48 |
| MSHookMemory / MSHookIvar / MSImageAddress | absent | n/a |
| LHStrError / LHOpenImage / LHCloseImage | working (thin) | Sources/HelixLibhooker.c:4-22 |
| LHFindSymbols | partial (exports only) | Sources/HelixLibhooker.c:24-32 |
| LHHookFunctions / LHPatchMemory / LHExecMemory | absent | n/a |
| LBHookMessage | absent | n/a |
| substitute_* | absent | n/a |
| Ships CydiaSubstrate.framework / libsubstrate / libhooker paths | absent (ElleKit owns them) | build.py:97-121; README.md:25-27 |
| control relationship to ellekit | Depends ellekit + Replaces ellekit (<<99), no Conflicts/Provides | control:9-10 |
| postinst activation (launchctl) | absent (exit 0) | layout/DEBIAN/postinst |
| extension-host opt-in loader | working fixture, not shipped | extension-host/HelixExtensionHost.m |
| Hidden visibility on framework (no internal exports) | absent | build.py:56 |
| Behavioral tests for ObjC hooking | absent | Tests/ (none) |
| Tests for sandboxed-app injection | absent | GAPS.md:257-259 |
