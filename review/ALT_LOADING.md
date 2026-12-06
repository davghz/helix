# Alternative tweak loading / hooking methods that need agents to maintain them

Target: Helix 0.5.1 on Dopamine 2.x (basebin has launchdhook, systemhook, hookd, opainject), iOS 15.6.1 19G82, iPhone X (iPhone10,6, A11, arm64, not arm64e), bootstrap `/var/jb`.
Date: 2026-12-06. All probes ran as `mobile` on the device under `/var/jb/tmp/hxalt/`. They used only test binaries I wrote, or copies of system binaries placed in that directory. Full probe sources are in `review/alt_probes/`; the outputs below are copied from the runs.

"Agent-only" means the method is technically known but needs per-binary or per-build artifacts. Those artifacts have to be regenerated, re-verified and re-tested on every app update or iOS build. That is too much toil for one human maintainer, but cheap for an agent pipeline.

---

## 0. What the device already gives us (context that changes several verdicts)

| Fact | Evidence |
|---|---|
| Dopamine's **launchdhook** already hooks `posix_spawn` in launchd and xpcproxy. It inserts `DYLD_INSERT_LIBRARIES=/usr/lib/systemhook.dylib` (a redirected path) and issues sandbox extensions per process. | `llvm-strings launchdhook.dylib`: `___posix_spawn_hook`, `DYLD_INSERT_LIBRARIES`, `/usr/libexec/xpcproxy`, `/usr/lib/systemhook.dylib`, `_sandbox_extension_issue_file_to_process`, `_jb_trustcache_add_cdhashes`, `_SafeMode`, `_MSSafeMode` |
| **systemhook** is a launch-time insert. It consumes the extensions (`_sandbox_extension_consume`, `consume_tokenized_sandbox_extensions`, hooks `sandbox_apply`) and then **dlopens** `/var/jb/usr/lib/TweakLoader.dylib`. | strings of systemhook.dylib; `env` in a child prints `DYLD_INSERT_LIBRARIES=/usr/lib/systemhook.dylib:<user value>` |
| systemhook names **`EKHookMemoryRaw`**. Dopamine overrides ElleKit's text-write function pointer and can route writes to **hookd**. hookd is an out-of-process patcher with `task_for_pid-allow`, `com.apple.private.cs.debugger` and `platform-application`, and it imports `task_for_pid`, `vm_protect` and `vm_write`. | strings and `ldid -e` of `basebin/hookd`; systemhook imports `_jbclient_mach_hookd_send_msg` |
| Ad-hoc `ldid -S` binaries run, and **self-signed entitlements are honored**. This is the Dopamine trustcache path. | Probes 1 and 5 below |
| In-process `vm_protect(RW\|VM_PROT_COPY)` text writes already work for the executable and for shared-cache pages. | `review/finding_c_hook_feasible.md`, and probe 4(d) below |
| Every installed hooking tweak uses only `MSHookMessageEx`. HermesPresence uses only `dlsym`. | `llvm-nm -u` over TweakInject (§3) |

Consequence: on this device, "launchd spawn hook vs systemhook" and "per-process sandbox extensions for /var/jb" are **already solved by Dopamine**. Helix should not build a second pspawn layer. The interesting alternatives are about **how hooks get applied**, plus a few **non-jailbreak delivery** paths.

---

## 1. Static binary rewriting at install time (LC_LOAD_DYLIB + re-sign)

**Mechanism.** An agent copies the target Mach-O and appends an `LC_LOAD_DYLIB` into the header padding (the bytes before the first section's file offset). It then re-signs with `ldid -S<original entitlements>`, so dyld loads the tweak (or a Helix micro-loader) at launch. No runtime injector is involved. The patched binary is regenerated after every app update.

**Probe 1** (`alt_probes/hxinsert.c`, `tgt.c`, `inj.c`). Core of hxinsert:
```c
uint32_t end = sizeof(*h) + h->sizeofcmds, sz = (sizeof(struct dylib_command) + strlen(v[3]) + 1 + 7) & ~7;
if (end + sz > minoff) { fprintf(stderr, "no room\n"); return 1; }        // minoff = lowest section fileoff
struct dylib_command *d = (void *)(b + end); d->cmd = LC_LOAD_DYLIB; d->cmdsize = sz; d->dylib.name.offset = sizeof(*d);
strcpy((char *)(d + 1), v[3]); h->ncmds++; h->sizeofcmds += sz;
```
Output:
```
tgt: main pid=36179
ncmds=18 sizeofcmds=1080 padding=31472 need=56
ok
--- unsigned-after-edit:
rc=137                                  <- SIGKILL: stale code signature after the edit
--- resigned:
inj: constructor ran in .../procursus/basebin/systemhook.dylib   (image 0 = systemhook; the injected ctor ran)
tgt: main pid=36185
rc=0
tgt_resigned:
	/usr/lib/libSystem.B.dylib (compatibility version 1.0.0, current version 1319.0.0)
	/var/jb/tmp/hxalt/inj.dylib (compatibility version 1.0.0, current version 1.0.0)
```
Re-signing a **copy of an Apple binary with restricted entitlements** (`/usr/bin/footprint`, which has `com.apple.system-task-ports.read`). The entitlements were dumped with `ldid -e` and re-applied with `ldid -S<ents>`:
```
ncmds=26 sizeofcmds=3872 padding=4308 need=56
inj: constructor ran in ...systemhook.dylib
zsh [36506]: 64-bit	Footprint: 1104 KB (16384 bytes per page)    <- restricted entitlement still honored
CodeDirectory v=20400 size=1770 flags=0x0(none) hashes=45+7 location=embedded
CDHash=2fd7da37c2232a6e63bb7d3dd0ffc436eb22f046
```
(`vm_stat` has no entitlements, and `ldid -S<empty file>` fails with `mmap: Invalid argument`. The pipeline must branch on an empty entitlement dump. That is the kind of edge case an agent handles.)

A static `LC_LOAD_DYLIB` is a **launch-time** image, so `__interpose` in it takes effect (probe 3, `ipt_static`: `open=16 getpid=4` at `main`).

**Needs.** A code-signing trust primitive: Dopamine's trustcache on this jailbreak, or the CoreTrust bypass under TrollStore. iOS 15.6.1 is in TrollStore's supported range (believed, not tested here). It also needs write access to the bundle. The source binary must be **unencrypted**.

**Feasibility on 15.6.1 Dopamine.**
- Works for anything we can copy and launch: our own and TrollStore-installed apps, Procursus binaries, and copies of Apple binaries run from `/var/jb`.
- Does **not** work in place for `/System`, `/usr` or `/Applications` binaries. They are on the sealed read-only system volume, and the device rules forbid it anyway. Using a patched copy would mean pointing launchd at a different path, which requires plist and `launchctl` changes.
- App Store apps: `Phantom`, `BLU` and `YouTube` show `cryptid 1`. Re-signing a FairPlay-encrypted binary is expected to break decryption at launch. This is **not tested** here, because it would mean running a third-party app binary outside its bundle. Practical use therefore needs decrypted IPAs, which is what TrollStore already requires in practice.

**Risk.** Each update of the app silently reverts the patch, which fails safe (no tweak loads). Entitlement loss or mistakes in the dump can break the app. Re-signing removes the App Store signature, so iCloud, push and App Groups entitlements may stop validating. Signature-bound features such as Keychain access groups follow the new signer.

**Why agent-only.** Each app update needs: detect the update, then decrypt, then `hxinsert`, then diff entitlements, then re-sign, then a launch smoke test, then roll back on failure. That is per app and per version, forever.

**Verdict.** **Proven** on device. It is useful for **TrollStore / no-jailbreak delivery** and for "bake a tweak into a sideloaded app". It is **not** a replacement for systemhook on this jailbreak, because systemhook already covers every process. **Next experiment:** run the same pipeline on a TrollStore-installed copy of a decrypted test app. Check that the patched app launches from SpringBoard, which exercises the installd and trustcache path rather than the ssh shell. Then point the inserted load at a Helix micro-loader that reads filters, rather than at a single tweak.

---

## 2. Precompiled patch sets vs runtime relocation

**Mechanism.** Ahead of time, an agent takes each hooked symbol on a specific build, keyed by **cache UUID plus image UUID**. It disassembles the function and emits a verified "patch record":
- expected prologue bytes (the signature);
- the patch bytes (`ldr x16,#8; br x16; .quad repl`, or a 1-instruction `b` or `brk` when the function is too small);
- a **precompiled orig stub**: the overwritten instructions already relocated by the agent, plus a jump to `target+N`.

The stub is assembled into the tweak or Helix `__TEXT`, so it is signed code. It needs no runtime code generation and no runtime instruction relocator. The only runtime fixup is `cache_slide + offset`, which is pure data. At hook time the runtime compares bytes. On mismatch it fails closed, or optionally falls back to the runtime relocator.

**Probe 2: prologue census** (`alt_probes/pro.c`, 30 commonly hooked functions on this build):
```
cache uuid 70B9774ADFD53E04BC5404CFDA890604
MGCopyAnswer                         libMobileGestalt.dylib d2800001 17fffea6 d100c3ff a9014ff4  B
CFPreferencesCopyAppValue            CoreFoundation         d2800002 d2800003 17ffec73 a9be4ff4  B
SecTrustEvaluate                     Security               17fcc910 d10103ff a9024ff4 a9037bfd  B
dlopen                               libdyld.dylib          aa0103e2 aa0003e1 f03acb68 f9406500  ADRP
open                                 libsystem_kernel.dylib d10083ff a9017bfd 910043fd 37480061  TBZ
stat                                 libsystem_kernel.dylib d2802a50 d4001001 540000e3 a9bf7bfd  B.cond
CFURLCreateWithString                CoreFoundation         b4000081 aa0203e3 52800022 17fe7257  CBZ B
objc_msgSend                         libobjc.A.dylib        f100001f 5400054d f940000d 927d81b0  B.cond
ptrace                               libsystem_kernel.dylib d01d6ea9 91116129 b900013f d2800350  ADRP
sysctlbyname / getenv / SecItemCopyMatching / posix_spawn / ...   plain stack-frame prologues (no PC-relative)
summary: 30 fns, 14 need relocation of PC-relative insns in first 16B, 0 end within 16B (tiny), 0 have branches back into the window
```
Findings:
- **47% (14/30)** of the 16-byte windows contain PC-relative instructions, including **TBZ** (`open`), which ElleKit does not relocate (GAP_MATRIX "ElleKit bugs").
- Many are **tail-call thunks**, for example `MGCopyAnswer = mov x1,#0; b MGCopyAnswer_internal`. An agent with a disassembler does what a runtime relocator cannot: it hooks the *callee*, which has a normal prologue, or emits an exact orig.
- The branch-into-window scan is only a 256-instruction heuristic. A real generator must use the function bounds from the cache's `LC_FUNCTION_STARTS` and unwind info.

**Probe 4(b) also exercises a precompiled orig plus a signature check** (see §4). The agent-written stub for `getppid` (first instruction `mov x16,#39` = `0xd28004f0`):
```asm
_getppid_orig:  mov x16, #39 ; adrp x17, _getppid_cont@PAGE ; ldr x17, [x17, _getppid_cont@PAGEOFF] ; br x17   // cont = getppid+4 (slide fixup only)
```
On the first run I pointed it at `getpid` by mistake. The signature check refused, which is the intended fail-closed behavior: `getpid` on this build is libsystem_c's cached wrapper (`b01d7009 91102129 ...`), not a syscall stub:
```
getpid@0x1baf6c15c insns b01d7009 91102129 b9400120 7100001f
getpid signature mismatch -> skip
```

**Needs.** Nothing beyond what G1 already needs: the COPY write (proven) or hookd. Plus an offline toolchain on the agent side: extract the cache (`dyld_shared_cache_util` or `ipsw dyld extract`), `llvm-objdump`/`llvm-mc`, and a device test harness.

**Feasibility.** High. Dopamine supports iOS 15.0 through 16.x, which is a bounded set of caches. The patch-set database is (build × device class × symbol) and is small.

**Risk.** A stale or wrong record leads to a crash, so the byte signature plus the cache UUID key are mandatory. The window can be 32 bytes, so the signature should be 32 or more bytes. Records do not cover functions resolved only at runtime (e.g. `MSFindSymbol` private symbols). Those still need the runtime relocator, or need the agent to precompute private-symbol offsets per build, which also fixes G4.

**Why agent-only.** Disassembling, relocating, assembling and device-testing every (symbol × build) by hand is exactly the toil humans avoid. That is why every human-maintained hooker uses a generic runtime relocator, and those relocators carry the known ADR/TBZ/LDR-literal bugs (G2).

**Verdict.** **Recommended as the primary design for Helix G1**, with a hybrid shape:
- precompiled records for known targets (fail closed on mismatch);
- a *small* runtime relocator that covers the full set (ADR/ADRP/B/BL/B.cond/CB/TB/LDR-lit), used only for unknown targets and *differential-tested by agents against the precompiled records*.

**Next experiment:** build a generator for 10 symbols on 19G82 (MGCopyAnswer_internal, sysctlbyname, stat, open, SecTrustEvaluateWithError, …). Emit records plus orig stubs into a test dylib. Apply them with the COPY writer in a test binary. Assert call-through results and a `brk`-free icache.

---

## 3. Data-only / ObjC-runtime-only / interposition-only tweaks

**Mechanism.** An agent translates C-function hooks into one of:
- (a) ObjC method swizzles (`MSHookMessageEx` → `method_setImplementation` or `class_replaceMethod`);
- (b) dyld `__interpose`;
- (c) fishhook-style rewriting of `__got` / `__la_symbol_ptr` / cache GOT slots.

None of these writes to `__TEXT`.

**Probe 3** (`alt_probes/ip.c`, `ipt.m`, `fh.c`). `ip.dylib` interposes `open` and `getpid`. `fh.c` is a ~40-line fishhook: an indirect-symtab walk over every loaded image, writing with `vm_protect(RW|COPY)`. `ipt` then counts hits along call paths:
```
[dlopen] start            open=0 getpid=0          <- __interpose in a dlopen'd image: IGNORED
[dlopen] exe->getpid       open=0 getpid=0
[dlopen] exe->open         open=0 getpid=0
[dlopen] Foundation read   open=0 getpid=0

rebind open: 28 slots
rebind getpid: 30 slots
[fishhook] exe->getpid       open=0 getpid=1        <- main exe GOT
[fishhook] exe->open         open=1 getpid=1
[fishhook] libc fopen->open  open=1 getpid=1        <- fopen uses an internal entry, not the exported `open`
[fishhook] Foundation read   open=2 getpid=1        <- shared-cache image (Foundation) GOT slot rebound: caught
[fishhook] NSProcessInfo pid open=2 getpid=1        <- value cached; no call to intercept

=== launch-time DYLD_INSERT  (identical result with ip.dylib as static LC_LOAD_DYLIB, probe 1)
[insert] start            open=16 getpid=4          <- dyld applies interposing to all images, including the cache
[insert] exe->getpid       open=16 getpid=5
[insert] exe->open         open=17 getpid=5
[insert] libc fopen->open  open=17 getpid=5
[insert] Foundation read   open=18 getpid=5
```
`bl.c` confirms that cross-image calls in the 19G82 cache still go through stub islands (`adrp x16; ldr; br`) that read GOT slots. That is why cache-side rebinding works.

Findings:
1. **`__interpose` is dead for every Helix tweak.** TweakLoader is `dlopen`ed, and dyld4 on 15.6.1 ignores `__interpose` in dlopened images. Only systemhook, being launch-time, gets interposing. An agent-addable fix is to have Helix read each loaded tweak's `__DATA,__interpose` tuples and apply them with the fishhook walker. That is exactly `substitute_interpose_imports` semantics, which is absent in both Helix and ElleKit.
2. fishhook-style rebinding reaches the **main executable and every cache image's GOT**. It does not reach **intra-image calls** (static functions; `MGCopyAnswer` → `MGCopyAnswer_internal` inside libMobileGestalt; CF internals), **cached values**, or **inlined code**. The cost is COW pages of cache `__DATA_CONST` per process.
3. **Expressibility of real tweaks.**
   - The installed set is 100% expressible already: 4/4 hooking tweaks use only `MSHookMessageEx`.
   - Typical C-hook targets split three ways:
     - jailbreak-detection bypass (`stat`, `access`, `open`, `sysctlbyname`, `dlsym`, `getenv`, `_dyld_get_image_name`) is called *from the app* and is **rebind-expressible**;
     - `SecTrustEvaluate*` / `SecItemCopyMatching` is cross-image and **rebind-expressible**, but misses Security's own internal callers;
     - `MGCopyAnswer` keys, CoreFoundation preferences internals and SpringBoard C helpers are intra-image and **not** expressible. They need inline patching or breakpoints (§2, §4).

     My estimate: roughly half of C hooks in the wild are pure "lie to the app" hooks, which rebinding handles. The rest need §2. This is an estimate, not a measurement.

**Needs.** Only the RW|COPY data write. It works as `mobile` and needs no code-signing changes.
**Risk.** Low. Data writes cannot produce invalid code. The semantic risk is *silently missing callers*, so the agent's translation must come with a caller-coverage proof (which images import the symbol and which call it internally).
**Why agent-only.** The translation is per hook and per build: deciding which callers matter and proving that no intra-image path is relied on.
**Verdict.** **Adopt.** Export a public `HXRebindSymbols` / `substitute_interpose_imports` API, and auto-apply each tweak's `__interpose` section after its dlopen. Agents translate C-hook tweaks to rebinds where the coverage proof passes. **Next experiment:** apply `ip.dylib`'s `__interpose` tuples through the `fh.c` walker after `dlopen`, and confirm the counts match the launch-time row.

---

## 4. Exception / breakpoint-based hooking (no-write fallback)

**Mechanism.**
- A task-wide `EXC_BREAKPOINT` port (`EXCEPTION_STATE_IDENTITY|MACH_EXCEPTION_CODES`, `ARM_THREAD_STATE64`).
- A handler thread rewrites `pc` to the replacement. `lr` is untouched, so the replacement returns directly to the caller.
- Triggers are A11 **hardware breakpoints** (`ARM_DEBUG_STATE64` `bvr/bcr=0x1e5`, 6 slots) for zero writes, or a 1-instruction `brk #1` written via COPY.
- Orig is a precompiled stub (§2), so this is fully JIT-less.

**Probe 4** (`alt_probes/hb.c`). Handler core:
```c
exc_seen++; arm_thread_state64_t *s = (void *)rq.state; uint64_t pc = s->__pc; int hit = 0;
for (int i = 0; i < nhooks; i++) if (hooks[i].at == pc) { s->__pc = hooks[i].to; hit = 1; }
rp.ret = hit ? KERN_SUCCESS : KERN_FAILURE;    // unknown brk falls through to host/ReportCrash (ElleKit exit(1)s instead)
```
Output:
```
task_set_exception_ports kr=0
getppid@0x1baf72a40 insns d28004f0 d4001001 540000e3 a9bf7bfd
before: victim(1)=2 getppid=36670
task_set_state(DEBUG) kr=0
thread_set_state slot0 kr=0 slot1 kr=0
(a) HW bp own fn: victim(1)=1002 (expect 1002)                  <- HW breakpoint, own __TEXT, no write
(b) HW bp cache getppid: getppid=36670 hits=1                    <- HW breakpoint on shared-cache fn + precompiled orig
(c) new thread: victim(1)=1002 getppid=36670 hits=2              <- task_set_state debug state IS inherited by new threads
(d) brk via COPY write kr=0: vict2(2)=-7 (expect -7)             <- software brk + same handler
exceptions seen=5 unknown=0
rc=0
```
(The first `(d)` attempt died with SIGBUS, rc=138, because `vict2` shared a page with the running `main`. That confirms the existing caveat: never COPY-protect the page you are executing on. The victim was then moved to its own 16 KiB-aligned section.)

**Needs.** Nothing privileged. Self `task_set_exception_ports`, `task_set_state`/`thread_set_state(ARM_DEBUG_STATE64)` all work as `mobile` in an unsandboxed process. **Unverified** inside a container-sandboxed app and inside SpringBoard.

**Risk and limits.**
- Only 6 hardware breakpoints, process-wide.
- Every hit costs a Mach round trip (not measured; expect microseconds), so this is unsuitable for hot functions.
- It takes over the task's breakpoint exception port. That conflicts with debuggers, and possibly with Swift-trap crash reporting; KERN_FAILURE fall-through is used but its crash-report outcome was not verified.
- Existing threads need `thread_set_state` individually. New ones inherit (shown in (c)).
- Never hook anything the handler thread itself calls.

**Why agent-only.** Choosing *which* ≤6 hooks get breakpoints, generating exact orig stubs per build, and proving that the handler's own call graph avoids them all need per-build analysis.

**Verdict.** **Proven, keep as a fallback tier.** Uses:
- hooks where the window can't be patched (tiny functions, branch-into-window);
- processes where text writes are refused (and hookd isn't available);
- a "debug mode" that hooks without modifying any code page.

It is not a general mechanism. **Next experiment:** a SpringBoard-hosted variant gated behind a Helix pref. Measure the per-hit latency, and confirm a deliberate `__builtin_trap` in the same process still produces a crash report.

---

## 5. Out-of-process injection (task_for_pid + remote dlopen), and the spawn layer

**Probe 5** (`alt_probes/sleeper.c`, `tfp.c`). Every target was my own child process:
```
task_for_pid(36702) kr=0  (child signed with get-task-allow, caller with no entitlements)
--- opainject as mobile:
inj: constructor ran in ...                  <- printed by the sleeper process
[injectDylibViaRop] dlopen: 0x180400234, dlerror: 0x180401788
[arbCall] Set thread state for arbitary call
[injectDylibViaRop] dlopen succeeded, library handle: 0x20058d800
--- child WITHOUT get-task-allow:
task_for_pid(36716) kr=5 ((os/kern) failure)      <- plain caller
task_for_pid(36716) kr=0 ((os/kern) successful)   <- caller ad-hoc signed with task_for_pid-allow + platform-application
```
Dopamine's `basebin/opainject` injects with a **ROP-style remote call**: it reuses existing `dlopen` code and sets thread state. It allocates no remote executable memory, so it is JIT-less.

**Assessment.**
- *Remote injection* works. Self-signed `task_for_pid-allow` is honored, thanks to Dopamine's trust. It is the right tool for **hot-loading a newly installed tweak into an already-running process without a respring**. It is the wrong tool for normal loading: it misses early-launch hooks, is racy with constructors, and needs `com.apple.system-task-ports` for platform processes. That last part was not tested, per the rules.
- *launchd spawn hook vs systemhook*: on Dopamine these are the **same layer**. launchdhook hooks spawn and adds systemhook plus sandbox extensions (§0). An ElleKit-style pspawn on top is redundant, and it risks double insertion.
- *Sandbox extensions for /var/jb*: already issued by launchdhook (`_sandbox_extension_issue_file_to_process`) and consumed by systemhook. Helix's real sandbox problem is its **state directory under `/var/mobile/Library/Helix`** (GAP L2), not `/var/jb`. Either move state reads under `/var/jb`, or treat it as best-effort.
- **hookd** (Dopamine) is the credible out-of-process *patching* service. Clients send a message and hookd does `task_for_pid` + `vm_protect` + `vm_write` on their behalf. systemhook already plugs it into `EKHookMemoryRaw`.

**Verdict.** Do **not** build a Helix injector. **Do** make Helix's text-write primitive pluggable, mirroring the `EKHookMemoryRaw` function-pointer contract, so Dopamine's systemhook can route Helix writes through hookd the way it does for ElleKit. That needs the agent to reverse-engineer the `jbclient_mach_hookd_send_msg` protocol, which is a maintenance item that tracks Dopamine releases. Optional: a `helixctl inject <pid>` that wraps opainject for hot-load. **Next experiment:** disassemble systemhook's `EKHookMemoryRaw` override to learn the hookd message format, then call it from a test binary against its own `__TEXT`.

---

## 6. Agent-generated per-tweak ABI verification and compat shims

**Mechanism.** At install time, resolve every import of every tweak against the provider dyld will actually bind it to, using two-level namespace, re-exports and rpaths. Then:
- block or quarantine tweaks with unresolved required symbols, before they take a process down (complements GAP L1);
- generate a **shim dylib** for each missing symbol that we can implement (`MSHookFunction` → the §2 patch-set engine; `LHHookFunctions`, `MSHookMemory`; `substitute_*` → Helix equivalents) and link the tweak against it with an inserted `LC_LOAD_DYLIB` (§1).

`Tools/check_tweak_providers.py` already does the hook-family audit, but only for `_MS*`, `_LH*` and `_LB*` imports.

**Probe 6** (`alt_probes/abi.py`, a read-only prototype for all imports):
```
HermesPresence.dylib: deps=[libobjc, Foundation, CoreFoundation, libSystem] imports=17 unresolved=1 ['dyld_stub_binder<-libSystem']
PreferenceLoader.dylib: deps=[libprefs, Preferences, UIKit, ..., Helix, libc++, libSystem] imports=25 unresolved=1 ['_PLFilterKey<-libprefs']
SatinLock.dylib: imports=84 unresolved=0
SnowCover15.dylib: deps=[..., MediaRemote, Celestial, Helix, ...] imports=110 unresolved=1 ['___NSDictionary0__<-CoreFoundation']
YTAdFree.dylib: imports=37 unresolved=0
```
All three "unresolved" results are **prototype false positives**:
- `dyld_stub_binder` is not `dlsym`-visible;
- `__NSDictionary0__` is a data symbol that my ctypes path mishandles;
- `libprefs` is an `@rpath` dependency that my naive rpath expansion got wrong.

Building a verifier that does not cry wolf requires emulating dyld's resolution exactly. That emulation is precisely the agent-maintained part: it tracks dyld and the jailbreak's path layout.

**Verdict.** **Adopt, cheap.** Extend `check_tweak_providers.py` from "hook imports" to "all imports, dyld-exact", run it at dpkg trigger time, and record the verdict in Helix's journal. Shim generation is phase 2, after §2 provides a real `MSHookFunction`. **Next experiment:** fix the three false-positive classes, then run against a corpus of 50 popular rootless tweaks (offline, on the Mac) to measure the real unresolved rate.

---

## 7. Other candidates

| Idea | Assessment | Verdict |
|---|---|---|
| `EnvironmentVariables` / `DYLD_INSERT_LIBRARIES` in launchd plists for daemons | The plists live on the SSV (read-only), so this needs `launchctl` and plist overrides. launchdhook already inserts into every spawn. It would honor DYLD on entitled platform binaries (shown: `DYLD_INSERT_LIBRARIES=ip.dylib ./footprint_copy` loaded ip.dylib into an Apple-signed binary with restricted entitlements, because Dopamine's dyldhook relaxes AMFI's DYLD stripping). | Redundant on Dopamine. Useful only as a per-daemon debugging hook. |
| dyld closures / PrebuiltLoaderSets | dyld4 builds these for launch. Forging one would mean patching dyld or cache data, which is the dyldhook_merge territory Dopamine owns. | Not credible for Helix. |
| JIT-less hooks via hardware breakpoints | Covered in §4. Proven with a precompiled orig. | Fallback tier. |
| Interposing via the extension host | `HXExtensionHost` is an opt-in in-app dlopen, so `__interpose` in extensions is ignored (probe 3). It could expose the §3 rebind API to extensions. It also suits the §1 static-rewrite path: `LC_LOAD_DYLIB` a tiny host that loads approved extensions. | Pair with §1 for TrollStore delivery. |
| ObjC "data-only" tweaks via method-list / `class_addMethod` at load | This is `MSHookMessageEx` and is already what installed tweaks use. Agents can additionally convert inherited-method hooks to dynamic super-calls (fixes the ElleKit snapshot-orig bug). | Keep; low effort. |

---

## Ranked recommendation

1. **Precompiled, signature-checked patch sets (§2)** as the backbone of Helix `MSHookFunction` (G1). Pair with a minimal runtime relocator (full PC-relative coverage) for unknown targets, and a **pluggable writer** (COPY in-process today, hookd via the EKHookMemoryRaw-style hook, §5). Highest value: it closes P0 G1/G2/G4, and it is agent-maintained per build.
2. **Rebind / interpose engine (§3)**: export `HXRebindSymbols` / `substitute_interpose_imports`, and auto-apply each tweak's `__interpose` after dlopen. This fixes a silent incompatibility (dlopened `__interpose` is ignored) at near-zero risk. Agents translate C hooks where a coverage proof passes.
3. **Install-time dyld-exact ABI verifier (§6)**: cheap, prevents load-time failures, and feeds shim generation later.
4. **Breakpoint hooking (§4)**: proven; ship as a gated fallback tier for ≤6 un-patchable or no-write hooks, with fall-through for unknown traps.
5. **Static Mach-O rewriting (§1)**: proven; not needed on Dopamine, but the only route to non-jailbroken / TrollStore delivery. Build the agent pipeline only if that product goal exists.
6. **opainject hot-load (§5)**: optional convenience for "apply without respring". Do not build a Helix injector or pspawn layer; Dopamine owns that layer.
7. **launchd plist env / dyld closures (§7)**: skip.

## Probe inventory
Sources: `review/alt_probes/` (`hxinsert.c tgt.c inj.c ip.c ipt.m fh.c hb.c pro.c bl.c sleeper.c tfp.c gta.xml tfpent.xml abi.py cc.sh`). Device copies and binaries are in `/var/jb/tmp/hxalt/`. Nothing outside that directory was modified. There was no dpkg, respring or launchctl, and `task_for_pid` and opainject were used only on my own `sleeper` children.
