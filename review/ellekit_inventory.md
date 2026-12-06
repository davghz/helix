# ElleKit capability inventory (for diff against Helix)

Source: `/Users/davgz/tweakloader/ElleKit` @ `1017a0d` (Merge PR #71 "swiftpm-fixes"). Read-only review.
All `file:line` references are relative to that repo root. CI builds with `RELEASE=1` (`.github/workflows/build.yml:32`), so `#if DEBUG` paths are **off** in shipped packages.

Build products (Xcode targets, `ellekit.xcodeproj/project.pbxproj:607-731`):

| Target | Product | Installed as (iOS) | Role |
|---|---|---|---|
| `ellekit` | `libellekit.dylib` | `$PREFIX/usr/lib/libellekit.dylib` (`Makefile:71`) | Hooking library + Substrate/libhooker ABI |
| `injector` | `libinjector.dylib` | `$PREFIX/usr/lib/ellekit/libinjector.dylib` (`Makefile:72`) | Per-process tweak loader (C) |
| `launchd` | `pspawn.dylib` (`pbxproj:1141`) | `$PREFIX/usr/lib/ellekit/pspawn.dylib` (`Makefile:73`) | posix_spawn hook in launchd/xpcproxy |
| `safemode-ui` | `libsafemode-ui.dylib` | `$PREFIX/usr/lib/ellekit/MobileSafety.dylib` (`Makefile:74`) | SpringBoard safe-mode UI ("sb/" sources) |
| `loader` | `loader` | `$PREFIX/usr/libexec/ellekit/loader` (`Makefile:75`), signed with `loader/taskforpid.xml` (`Makefile:78`) | Injects pspawn.dylib into running launchd |
| `ptrauth-shim` | tool | not packaged | Empty Sources phase (`pbxproj` phase `9E96A5BE…`, no files) |
| `test` | tool | not packaged | Test harness (`test/main.swift`) |

`$PREFIX` = `""` (rootful, `iphoneos-arm`) or `/var/jb` (rootless, `iphoneos-arm64`) (`Makefile:57-61`).
Also a SwiftPM package exposing `ellekit` + `ellekitc` as a library only (`Package.swift:7-29`).

---

## 1. Exported ABI

### 1.1 CydiaSubstrate family (`ellekit/API/MobileSubstrate.swift`)

| Symbol | Exact signature (as implemented) | Semantics / return | Ref |
|---|---|---|---|
| `MSGetImageByName` | `const void *MSGetImageByName(const char *name)` | Walks `_dyld_image_count()`, returns `mach_header*` of the **first image whose path *contains* `name`** (substring, not exact). Does **not** dlopen; returns NULL if not already loaded. | `MobileSubstrate.swift:8-14`, `Mach-O/Image.swift:8-22` |
| `MSCloseImage` | `void MSCloseImage(const void *image)` | No-op. | `MobileSubstrate.swift:16-19` |
| `MSFindSymbol` | `void *MSFindSymbol(const void *image, const char *name)` | `name==NULL`→NULL. **With image:** (a) if name starts with `_`, `dlsym((void*)mach_header, name+1)` (passes a mach_header as a dlsym handle); (b) LC_SYMTAB nlist walk of the in-memory image (exact match incl. leading `_`, skips `n_type` 115/17, result PAC-signed); (c) iOS: if image is in the dyld shared cache, scan the on-disk `dyld_shared_cache_*.symbols` local-symbol table (result **not** PAC-signed). **image==NULL:** for every loaded image, tries dlsym → shared-cache local symbols → nlist, returns first hit. Fat-binary headers handled for nlist path. | `MobileSubstrate.swift:21-73`, `Mach-O/Symbols.swift:19-151`, `Mach-O/Dyld.swift:113-208` |
| `MSHookFunction` | `void MSHookFunction(void *symbol, void *replace, void **result)` | Calls internal `hook()` (§2). `*result` written **only if** `result!=NULL` **and** an orig was produced; on failure `*result` is left untouched. `result` may be NULL. | `MobileSubstrate.swift:75-81` |
| `MSHookMessageEx` | `void MSHookMessageEx(Class cls, SEL sel, IMP imp, IMP *result)` | `messageHook()` (§6). | `MobileSubstrate.swift:88-91` |
| `MSHookClassPair` | `void MSHookClassPair(Class target, Class hook, Class base)` | `hookClassPair()` (§6). | `MobileSubstrate.swift:83-86` |
| `MSHookMemory` | `void MSHookMemory(void *target, const void *code, size_t size)` | `rawHook()` → `EKHookMemoryRaw` (§2.1). No return value; failure silent. | `MobileSubstrate.swift:93-96` |
| `MSHookIvar` | `@_cdecl` with a **Swift `String`** 2nd parameter: `void *MSHookIvar(Class, <Swift String>)` | Not C-ABI-compatible for the name argument. Looks up ivar on `object_getClass(cls)` (the metaclass) and returns `cls + ivar_offset`, i.e. not an instance-ivar accessor. (Real Substrate's MSHookIvar is a header-only C++ template, not an exported symbol.) | `MobileSubstrate.swift:98-106`, `Languages/Objective-C.swift:32-40` |

Not exported (absent): `MSHookMessage` (old non-Ex), `MSHookProcess`, `MSDebug`/`MSDebugLog`, `MSImageAddress`, `MSFindAddress`, `MSHookFunctionEx`. (grep of all `@_cdecl` in `ellekit/` lists only the above.)

### 1.2 libhooker / libblackjack family (`ellekit/API/Libhooker.swift`, structs in `ellekitc/include/ellekit.h:33-64`)

Structs (match libhooker headers): `struct LHFunctionHook { void *function; void *replacement; void *oldptr; struct LHFunctionHookOptions *options; }` (`ellekit.h:33-38`); `enum LHOptions { LHOptionsNone, LHOptionsSetJumpReg }`, `struct LHFunctionHookOptions { enum LHOptions options; int jmp_reg; }` (`ellekit.h:40-48`); `enum LIBHOOKER_ERR {OK=0, SELECTOR_NOT_FOUND=1, SHORT_FUNC=2, BAD_INSN_AT_START=3, VM=4, NO_SYMBOL=5}` (`ellekit.h:50-57`); `struct LHMemoryPatch { void *destination; const void *data; size_t size; void *options; }` (`ellekit.h:59-64`).

| Symbol | Signature (as implemented) | Semantics / return | Ref |
|---|---|---|---|
| `LHHookFunctions` | `int LHHookFunctions(const struct LHFunctionHook *hooks, long count)` | For each: if `function` or `replacement` NULL → **returns 5 (NO_SYMBOL) immediately** (earlier entries already applied, later skipped). Else `hook()`; `*oldptr` is written unconditionally when `oldptr!=NULL` (NULL on failure). **Returns 0 (LIBHOOKER_OK) even if individual hooks failed.** `options`/`jmp_reg` **ignored**. (Real libhooker documents the return as the number of successful hooks — verify against the libhooker header before relying on either convention.) | `Libhooker.swift:77-101` |
| `LHPatchMemory` | `int LHPatchMemory(const struct LHMemoryPatch *patches, long count)` | `rawHook()` each; returns 1 on first entry with NULL dest/data, else 0. Write failures ignored. `options` ignored. | `Libhooker.swift:41-52` |
| `LHExecMemory` | `int LHExecMemory(void **page, void *data, size_t size)` | `mach_vm_allocate` one page, RW, memcpy, RX; `*page`=addr; returns 1 success / 0 failure. **No size>page check.** Result not PAC-signed. | `Libhooker.swift:54-75` |
| `LHOpenImage` | `const struct mach_header *LHOpenImage(const char *path)` | Same substring image match as MSGetImageByName (no dlopen). | `Libhooker.swift:103-106` |
| `LHCloseImage` | `void LHCloseImage(const struct mach_header *)` | No-op. | `Libhooker.swift:108-111` |
| `LHFindSymbols` | `bool LHFindSymbols(const struct mach_header_64 *image, const char **names, void **outSyms, size_t count)` | `MSFindSymbol` per name, fills `outSyms[i]` (NULL if missing); returns true iff all found. | `Libhooker.swift:113-126` |
| `LHStrError` | `const char *LHStrError(enum LIBHOOKER_ERR)` | Returns a **strdup'd (leaked)** message for codes 0-5, "Unknown error" otherwise. | `Libhooker.swift:23-39` |
| `LBHookMessage` | `void LBHookMessage(Class, SEL, IMP, IMP *oldptr)` | Same as MSHookMessageEx. **Returns void** — libblackjack's prototype returns `enum LIBHOOKER_ERR`; callers that check the return read stale x0. | `Libhooker.swift:16-19` |

Absent from libhooker surface: `LHMarkHookedMemory`/`LHHookFunctionsEx`-style extras, `LBHookMessage` error returns, any use of `LHOptionsSetJumpReg`.

### 1.3 Substitute family

**Not implemented.** No `substitute_hook_functions`, `substitute_hook_objc_message`, `substitute_find_private_syms`, `substitute_open_image`, `substitute_close_image`, `substitute_interpose_imports`, `substitute_strerror` anywhere (grep for `substitute` hits only LICENSE and `packaging/control:7`). No `libsubstitute.dylib` symlink is installed (`Makefile:80-94`). Package `Replaces: com.ex.libsubstitute` but does not `Provides` it (`packaging/control:6-8`).

### 1.4 ElleKit-native C exports (`EK*`)

| Symbol | Signature | Semantics | Ref |
|---|---|---|---|
| `EKHookFunction` | `void *EKHookFunction(void *target, void *replacement, bool internalSkipChecks)` | The core `hook()`. It is a **3-argument** C function (Swift default arg does not exist in C); a C caller passing two args leaves w2 garbage, which if non-zero skips re-hook chaining and the trampoline path. Returns PAC-signed orig or NULL. | `Languages/C/Hook.swift:27-158` |
| `EKHookMemoryRaw` | **data symbol**: `kern_return_t (*EKHookMemoryRaw)(void *target, const void *data, size_t size)` | Exported, writable **function pointer**, default = `EKHookMemoryRaw_impl`. A jailbreak (or anything) can overwrite it to substitute its own text-patching primitive; every hook/patch funnels through it. | `ellekitc/ellekitc.c:104-145`, `ellekit.h:95` |
| `EKEnableThreadSafety` | `void EKEnableThreadSafety(int on)` | `on==1` → suspend all other threads around every write (default **on**). | `Globals.swift:13-18` |
| `EKPrecisionHook` | `void *EKPrecisionHook(void *insn, void *replacement)` | "Beta, WIP" single-instruction hook: writes `brk #1` at `insn`, registers in exception table. Orig stub = copied insn (not relocated) + `assembleJump(insn+4, pc:0, link:true)` which, with `size=5,big=false`, emits a raw `bl` whose imm is the absolute byte address unmasked → orig stub is malformed. Recursion branch for already-hooked target doesn't return. | `Languages/ARM/SVC.swift:8-58`, `Assembler/Branches.swift:174-205` |
| `EKJITLessHook` | `void EKJITLessHook(void *target, void *replacement, void **orig)` | Hardware-breakpoint hook (§3). Max 6. | `ellekitc/JITLess.c:153-280` |
| `EKLaunchExceptionHandler` | `mach_port_t EKLaunchExceptionHandler(void)` | Lazily creates the EXC_BREAKPOINT handler, returns its port. | `Languages/JITLess.swift:7-14` |
| `EKAddHookToRegistry` | `void EKAddHookToRegistry(void *target, void *replacement)` | Inserts into global `hooks` dict used by the exception handler. | `Languages/JITLess.swift:16-19` |

### 1.5 Other globally-visible C symbols in libellekit (incidental, non-static)

`sign_pointer`, `sign_pc`, `strip_pointer` (`ellekitc.c:18-40`); `hook_sandbox_check` (`ellekitc.c:53-77`); `custom_mach_vm_protect` (`ellekitc.c:83-95`); `manual_memcpy` (`ellekitc.c:97-102`); `EKHookMemoryRaw_impl` (`ellekitc.c:104`); `shared_region_check`, `dmb_sy`, `test_weirdfunc` (`ellekitc/routines.s:14-36`); `orig1`, `hookCount`, `hook1..hook6`, `hook1rep..hook6rep`, `globalDebugState` (`JITLess.c:34-151`). Swift `public` functions (`hook(_:_:in:)`, `findSymbol`, `findPrivateSymbol`, `openImage`, `patchFunction`, `hookFunctions`, `isDebugged`, `asm{}` assembler DSL, `Trampoline`, `ExceptionHandler`, etc.) are exported only under Swift-mangled names.

### 1.6 fishhook-style rebinding

Not exported by libellekit. fishhook (`rebind_symbols`, `rebind_symbols_image`) is compiled **only into pspawn.dylib** with hidden visibility unless `FISHHOOK_EXPORT` is defined (`launchd/fishhook/fishhook.h:29-33`), and used internally for launchd/xpcproxy hooks (§5).

---

## 2. C function hooking on code-signed iOS

### 2.1 Making `__TEXT` writable — `EKHookMemoryRaw_impl` (`ellekitc/ellekitc.c:104-143`)
1. `vm_region_recurse_64` on the target to read current `protection`/`max_protection` (`:110-119`).
2. If not currently writable: new prot = `VM_PROT_READ|VM_PROT_WRITE`, plus **`VM_PROT_COPY`** if `max_protection` lacks write (`:121-127`) — i.e. force a private COW copy of the (shared-cache / signed) page.
3. Protect via **`custom_mach_vm_protect`** — a naked stub doing `mov x16,#-14; svc #0x80; ret`, i.e. the raw Mach trap `_kernelrpc_mach_vm_protect_trap`, bypassing any userland `mach_vm_protect` interposer/hook (`ellekitc.c:83-95`).
4. Copy with a byte-wise `volatile` loop `manual_memcpy` (avoids calling a possibly-hooked memcpy) (`ellekitc.c:97-102,134`).
5. Restore original `protection` (R-X) with the same trap (`:136-139`).
6. `sys_icache_invalidate(target, size)` (`:141`).

No `mach_vm_remap`, no JIT/MAP_JIT, no RWX — the page is **RW (not executable) during the write window**, which is why threads are suspended (§2.6). Executing the COW'd page afterwards relies on the jailbreak's code-signing bypass (the page is no longer backed by its signed original). `mach_vm_remap` is declared but unused (`ellekit.h:91-92`).

### 2.2 Orig/trampoline memory
Each orig stub gets its **own fresh page**: `mach_vm_allocate(VM_FLAGS_ANYWHERE)` → `mach_vm_protect RW` → memcpy → `mach_vm_protect R|X` → `sys_icache_invalidate` (`Languages/C/Orig.swift:66-102`; 1-insn path `:30-63`). Anonymous RX also depends on the jailbreak's CS policy. `hookFunctions()`'s "shared orig page" (`Languages/C/Batch.swift:18-45`) allocates a page but never uses it — each hook still allocates its own (README claim of one page for LHHookFunctions, `README.md:66`, is not true; LHHookFunctions doesn't even call `hookFunctions`). Copy-size quirk: `codesize = MemoryLayout<[UInt8]>.size * code.count` = 8× the real byte count, so memcpy over-reads the source array (`Orig.swift:30,53,96-98`, `SVC.swift:44-46`).

### 2.3 Patch selection in `hook()` (`Languages/C/Hook.swift:28-158`)
Pre-steps: strip PAC from target & replacement (`:38-39`); if `hooks[target]` already exists and `!internalSkipChecks`, **re-hook the previous replacement instead of the target** (`:41-43`) — chained hooks patch the earlier tweak's replacement function. "Function size" = index+1 of the first `B imm` or `RET` within the first 5 instructions (BL/BR/B.cond not counted), defaulting to 6 (`Languages/C/Sizing.swift:40-72`, `Hook.swift:55`). Scratch reg via `findSafeRegister` (§2.5).

Then, in order:
| # | Condition | Patch written at target | Size | Ref |
|---|---|---|---|---|
| 1 | size≥3 **and** 0 < (repl−target) < 4 GiB | `adrp xS, page(repl)` ; `movk xS, #lo16(repl)` ; `br xS` (xS = safe reg). Uses 16 KiB page math, movk overwrites low 16 bits. **Taken even when within ±128 MB** if replacement is above target. | 3 insns | `Hook.swift:75-87`, `Branches.swift:178-189` |
| 2 | size≥4 and \|offset\| > 128 MiB | `ldr x16, #8 ; br x16 ; .quad repl` (always x16) | 4 insns (16 B) | `Hook.swift:89-102` |
| 3 | `Trampoline(...)` succeeds | Dead on iOS release: `init?` returns nil in non-DEBUG (`Trampoline.swift:19-22`) and requires `#available(iOS 9999.0, macOS 11.0)` (`:27-35`). macOS DEBUG only: scans forward from target+256 for a `pacibsp` function with >8 insns, overwrites its first 32 B with two literal jumps, hooks target with a short `b` to it. | — | `Hook.swift:104-110`, `Trampoline/Trampoline.swift`, `Trampoline+Location.swift:8-39` |
| 4 | \|offset\| > 128 MiB and iOS < 17.4 | `brk #1` + EXC_BREAKPOINT handler (§3) | 1 insn | `Hook.swift:69-73,111-118` |
| 5 | otherwise | `b <rel>` — **no range check**; on iOS ≥ 17.4 a tiny (<3/<4 insn) far-away target falls here and gets a truncated branch | 1 insn | `Hook.swift:119-128` |

Write goes through `rawHook` → `EKHookMemoryRaw` (`Hook.swift:141-151,171-187`). Failure → returns NULL (Release prints; DEBUG asserts).

### 2.4 Orig stub construction and instruction relocation
`getOriginal(target, size, desiredRebindSize = patchSize*4, shouldBranchAfter = (size != patchSize), jmpReg = safe reg)` (`Orig.swift:12-103`):
- **size==1 path** (first insn is B or RET): if it is a branch, emit absolute jump to its decoded target (`redirectBranch`); else relocate one insn (`Orig.swift:26-63`). `disassembleBranchImm` sign-extension test is `(opcode & 0x2000000) == 1` (never true) so backward branches decode wrong, and RET is fed through the same decoder (`Branches.swift:5-22`).
- **General path:** relocated copy of the overwritten insns, then `movk xJ ×4 = target ; add xJ, xJ, #patchBytes ; br xJ` (the `br` dropped when the whole function fit inside the patch) (`Orig.swift:75-94`). Orig pointer returned via `makeCallable()` (PAC-signed) (`Hook.swift:157`).

Relocation (`Assembler/Rebind.swift:30-148`), per 4-byte insn at offset `index`:
| Insn | Rewritten as | Scratch | Ref |
|---|---|---|---|
| `PACIBSP` | copied verbatim | — | `Rebind.swift:36-38` |
| `ADR Xd` | `movk Xd ×4` (absolute) | Xd | `:44-51` |
| `ADRP Xd` | `movk Xd ×4` (absolute page) | Xd | `:53-62` |
| `B.cond` | `b.cond +8 ; b over ; movk x16×4 ; br x16` | **x16** | `:66-75` |
| `CBZ/CBNZ` (X and W) | `cbz/cbnz +8 ; b over ; movk x16×4 ; br x16` | **x16** | `:79-123` |
| `B` / `BL` | `movk x17×4 ; br/blr x17` | **x17** | `:127-144` |
| **Not handled** (copied raw → wrong if PC-relative): `TBZ/TBNZ`, `LDR (literal)` X/W/SIMD, `LDRSW (literal)`, `PRFM (literal)` | — | — | absent from `Rebind.swift` |

Absolute-address loads use **only MOVK** (no MOVZ) but write all four halfwords, so the result is correct. Assembler encoders: `Assembler/General.swift`, `Branches.swift`, `Math.swift`, `ptrauth.swift` (paciza/pacia). Known encoder bug: `adrp` puts immlo at `>>29` instead of `<<29` (`General.swift:234`) — harmless only because callers pass 16 KiB-aligned page deltas.

### 2.5 Scratch register choice (`Languages/C/Clobber.swift:7-97`)
Scans first 5 insns for writes to Rd by MOVZ, LDR (unsigned-imm), ADRP, ORR, and a BIC-like pattern; returns x16, else x17, else x15, else x16. The range guard `reg <= 20 || reg >= 10` is a tautology. Only used for the ADRP patch and the orig tail-jump; relocated branches hardcode x16/x17.

### 2.6 Thread safety
`rawHook` suspends **every other thread** in the task (`task_threads` + `thread_suspend`) before the write and resumes after, when `enforceThreadSafety` (default `true`) (`Hook.swift:176-186`, `Threading/Global.swift:7-29`, `Globals.swift:13`). No PC check / relocation of threads stopped inside the patched range. Thread port lists are leaked (never deallocated). The global `hooks` dictionary has **no lock** (`Globals.swift:9`).

### 2.7 PAC / arm64e
- Inputs stripped with `ptrauth_strip(…, IA)` (`makeReadable`, `PAC/PAC.swift:18-21`, `ellekitc.c:34-40`).
- Returned orig and symbol addresses signed with `ptrauth_sign_unauthenticated(…, IA, 0)` (`makeCallable`, `ellekitc.c:18-24`).
- Exception-handler PC rewrite signs with `ptrauth_key_process_independent_code`, discriminator `0x7481` ("pc") into `__opaque_pc` (`ellekitc.c:26-32`, `Exception.swift:139-157`).
- Patches use plain `br`/`blr` (unauthenticated) — no `braaz`. `PACIBSP` at function start is passed through into the orig stub (`Rebind.swift:36`).
- MSHookMessageEx re-signs the replacement IMP (`Objective-C.swift:16`).

### 2.8 icache
`sys_icache_invalidate` after text write (`ellekitc.c:141`) and after building orig page (`Orig.swift:100`, `SVC.swift:48`). The 1-insn orig path does not invalidate (`Orig.swift:53-63`) (fresh page, so benign).

### 2.9 Unhooking
None. `#warning("TODO: Unhook API")` (`Languages/Objective-C.swift:7`); no C unhook either.

---

## 3. Exception / breakpoint-based hooking

### 3.1 Software breakpoint (`brk #1`) — `ExceptionHandler` (`ExceptionHandler/Exception.swift:20-175`)
- One task-wide receive port; `task_set_exception_ports(self, EXC_MASK_BREAKPOINT, port, EXCEPTION_DEFAULT, ARM_THREAD_STATE64)` (`:25-46`).
- Serviced on a concurrent `DispatchQueue` ("ellekit_exc_port"): `mach_msg` receive → `thread_get_state` → `hooks[pc]` lookup → set PC to replacement (PAC-signed on arm64e) → `thread_set_state` → reply `KERN_SUCCESS` (`:53-175`).
- **Any EXC_BREAKPOINT whose PC is not in `hooks` calls `exit(1)`** (`:171-173`) — takes over all `brk`/`__builtin_trap` in the process (crash reporting for traps is lost).
- Loop re-arms by recursing from a `defer` (`:98-120`) → stack grows per exception.
- **When chosen:** automatically only by `hook()` case 4 (far target, too small for an inline absolute jump, iOS < 17.4 — disabled on ≥17.4 "according to opa334") (`Hook.swift:69-73,111-118`); and by `EKPrecisionHook` (`SVC.swift:51-55`, no version gate). Orig for brk hooks = relocated first insn + jump to target+4 (normal `getOriginal`).

### 3.2 Hardware breakpoints — `EKJITLessHook` (`ellekitc/JITLess.c:153-280`)
- Uses `ARM_DEBUG_STATE64` breakpoint slots `bvr[0..5]` with `bcr = 0x1e5` (enabled, EL0, all byte lanes); `task_set_state` plus `thread_set_state` on every existing thread (`:175-279`). Same EXC_BREAKPOINT handler redirects (`EKLaunchExceptionHandler`, `EKAddHookToRegistry` at `:155-160`).
- **Max 6 hooks** (`:166-168`, silently ignored after, though still added to registry).
- Orig provided **only if the target's first insn is `PACIBSP`**: fixed stubs `origN` = load target, `+4`, execute `pacibsp`, `br x16` (`JITLess.c:39-136`, `:178-180`). Otherwise `*orig` untouched.
- **Never chosen automatically** — the `isDebugged()`-gated call in `hook()` is commented out (`Hook.swift:30-36`). `isDebugged()` checks `csops CS_DEBUGGED` or the `swh_is_debugged` global exported by Dopamine's systemhook (`Languages/C/Debugged.swift:11-22`) but has no live caller.

---

## 4. Tweak loader (`injector/injector.c` → `libinjector.dylib`)

Entry: `__attribute__((constructor)) injection_init` (`injector.c:307-345`).

### 4.1 Order of checks in the constructor
1. `getenv("_MSSafeMode")=="1"` → return; `getenv("_SafeMode")=="1"` → return (`:308-316`).
2. iOS: rootless iff `access("/var/jb/usr/lib/ellekit/libinjector.dylib")==0` (`:320-322`).
3. If main bundle id == `com.apple.springboard` → `dlopen(MobileSafety.dylib, RTLD_NOW)` **always** (before safe-mode check) (`:324-332`).
4. If `/var/mobile/.eksafemode` exists → return (no tweaks in **any** process) (`:334-336`).
5. `sandbox_extension_consume(getenv("SANDBOX_EXTENSION"))` (`:339-342`).
6. `tweaks_iterate()` (`:344`).

### 4.2 Discovery (`injector.c:236-305`)
- Directory: rootful `/usr/lib/TweakInject/`, rootless `/var/jb/usr/lib/TweakInject/`, macOS `/Library/TweakInject/` (`:28-37`). `/Library/MobileSubstrate/DynamicLibraries` (and `/var/jb/Library/MobileSubstrate/DynamicLibraries`) is **not scanned directly** — it is a symlink to TweakInject created by packaging (`Makefile:93-94`; `packaging/preinst:8-34` migrates an existing real directory's contents into TweakInject then symlinks).
- `scandir` with `*.dylib` filter, comparator = reversed `strcoll`, then iterated `while(n--)` → **ascending `strcoll` (alphabetical) load order** (`:236-252`).
- Plist = `<same basename>.plist`; missing plist → skip (`:71-76`).
- `dlopen(path, RTLD_LAZY)`; failure ignored (`dlerror()` discarded) (`:292-294`).
- **No** deferred loading on later bundle loads (no `_dyld_register_func_for_add_image`); filter is evaluated once in the constructor.

### 4.3 Filter plist semantics (`tweak_needinject`, `injector.c:66-234`)
- Root key `Filter` is fetched with **no NULL check**; a plist without `Filter` passes NULL to `CFDictionaryGetValue` → crash in the host process (`:102,110`).
- `CoreFoundationVersion` (gate, evaluated first): 1 element → skip if `min > kCFCoreFoundationVersionNumber`; 2 elements → **bug: both values read from index 0** (`:125-126`), condition `v > cur || v <= cur` is always true → **any 2-element CoreFoundationVersion filter never injects**.
- `Bundles`: match if `CFBundleGetBundleWithIdentifier(id)` or its lowercase finds a **loaded** bundle (main bundle or any loaded framework) (`:140-159`).
- `Classes`: match if `objc_getClass(name)` (`:161-181`).
- `Executables`: case-**sensitive** compare to last path component of `_NSGetExecutablePath`; fallback to main bundle executable name case-insensitive only if `_NSGetExecutablePath` fails (`:183-226`).
- Bundles/Classes/Executables are OR'ed; empty filter → no inject.
- **`Mode` (e.g. `Mode = Any`) is not supported** (no reference anywhere).
- Extra key `IsTweakManager` (top-level bool) (`:104-108`): manager dylibs are recorded (max 20) and `dlopen`ed before **each subsequent** non-manager tweak; managers sorted after the last matching normal tweak never load; hitting 20 aborts the whole iteration (`return`) (`:262-278`).
- `OldABI.dylib` (`/usr/lib/ellekit/OldABI.dylib` or `/var/jb/...`) is dlopened before each tweak if present (separate package; arm64e old-ABI shim) (`:35-36,280-290`).

### 4.4 Injection blacklists (in pspawn, §5)
Binary substring blacklist (case-insensitive, on spawn path): `BlastDoor`, `mobile_assertion_agent`, `watchdog`, `webkit`, `jailbreakd`, `loader`, `GSSCred` (`launchd/Implementations.swift:74-92`). iOS ≥16 xpcproxy service blacklist (argv[1]): `com.apple.logd`, `com.apple.notifyd`, `com.apple.mobile.usermanagerd` (`:44-48,84-101`). libinjector itself has no blacklist.

### 4.5 Safe mode
- Flag file: `/var/mobile/.eksafemode` (content = timestamped reason) (`sb/tweak.swift:190-196`).
- Triggers: (a) **volume-up held** when SpringBoard's MobileSafety initialises — IOHIDEventSystemClient query of consumer page 0x0C usage 0xE9 → write flag, `exit(0)` (`sb/tweak.swift:213-217`, `sb/button.swift:130-186`); (b) **SpringBoard crash signals** SIGQUIT/ILL/TRAP/ABRT/EMT/FPE/BUS/SEGV/SYS → write flag, restore SIG_DFL, re-raise (`sb/tweak.swift:156-204,220`); (c) `posix_spawn` of SpringBoard returning non-zero (`launchd/Implementations.swift:322-325`).
- Exit: SIGINT/SIGTERM in SpringBoard removes the flag (so a normal respring/ldrestart exits safe mode) (`sb/tweak.swift:168-188,219`); alert button "Exit Safe Mode" removes flag + `exit(0)` (`:59-63`).
- In safe mode: pspawn injects only MobileSafety into SpringBoard and nothing else (`Implementations.swift:138-146`); libinjector bails in every process (`injector.c:334-336`). UI: alert on `applicationDidFinishLaunching:`, tap on status bar (`UIStatusBarWindow initWithFrame:` + gesture) re-shows it, `_UIStatusBar layoutSubviews` painted red (`sb/tweak.swift:78-154`).
- Env: `_MSSafeMode=1` / `_SafeMode=1` disable loading per-process (`injector.c:308-316`). No volume-down, no `/var/tmp/.substrated_disable_loader`-style files.
- Disabled: exception-port crash catcher for SpringBoard (`launchd/safe mode/handler.swift:5` `#if false`; `Implementations.swift:276-295` `#if false`).
- macOS: loader refuses if boot-args contain `-x` (`loader/pac.c:40-47`, `loader/main.swift:7-10`).
- Signal handlers call non-async-signal-safe code (DateFormatter/FileManager) (`sb/tweak.swift:190-204`).

---

## 5. Getting into processes (launchd / pspawn / loader)

### 5.1 How pspawn.dylib reaches launchd (iOS)
`packaging/postinst:28-51`:
- checkra1n-family (`/dev/rmd0`) or **unrecognised jailbreak** → run `loader` immediately; `/etc/rc.d/ellekit-loader` symlink makes it run at boot via rc.d (`Makefile:86-87`). Then `finish usreboot` (userspace reboot) (`postinst:53`).
- Dopamine / Fugu15 Max / meowbrek2 / xia0o0o0o (`/var/jb/.installed_*`): **no ElleKit launchd component** — the jailbreak's own systemhook loads `/var/jb/usr/lib/TweakLoader.dylib` (symlink → libinjector) (`postinst:40-44`, `Makefile:80`).
- Taurine / Odyssey: their injector loads `/usr/lib/TweakInject.dylib` (symlink → libinjector) (`postinst:45-47`, `Makefile:81`).

### 5.2 `loader` — remote dlopen into launchd (`loader/main.swift`, `loader/launchd.swift`)
Entitlements: `task_for_pid-allow`, `com.apple.system-task-ports`, `platform-application`, `get-task-allow`, `no-container` (`loader/taskforpid.xml`). Steps: root check → `task_for_pid(1)` (`main.swift:12-24`) → allocate string page in launchd (RW|**VM_PROT_COPY**) and `mach_vm_write` pspawn path (`:28-56`) → build two code blobs with the in-house assembler: thread routine `dlopen(path, RTLD_NOW)` (`:66-88`) and starter calling `pthread_create_from_mach_thread(&t, NULL, routine, NULL)` (`paciza` on routine for arm64e) (`:97-115`) → `allocateFunction` = remote allocate RW|COPY, `mach_vm_write`, then **R-X** (`launchd.swift:7-20`) → 64 KiB stack (`:22-27`) → arm64e: `thread_create` + `thread_convert_thread_state(FROM_SELF)` + `thread_set_state`; arm64: `thread_create_running` (`main.swift:133-197`) → resume, sleep 3 s, suspend+terminate raw thread, exit (`:199-208`). `launchd_lock/unlock` helpers exist but unused (`launchd.swift:39-47`).

### 5.3 pspawn.dylib constructor (`launchd/load.s:6-7` → `launchd_entry`, `launchd/entry.swift:47-60`)
- Resolves its own path via `dladdr(launchd_entry)`; derives sibling `MobileSafety.dylib`, `libinjector.dylib`; `rootless=false` iff path starts with `/usr/lib` (`entry.swift:13-43`).
- `loadTweaks()` parses TweakInject (`/var/jb/usr/lib/TweakInject/` else `/Library/MobileSubstrate/DynamicLibraries/`) filters (`Bundles`, `Executables` only, lowercased) — **only consumed on macOS** (`launchd/Tweak.swift:7-63`, `Implementations.swift:169-244`).
- `Rebinds.performHooks()`: **iOS uses fishhook** to rebind `posix_spawn`, `posix_spawnp`, `sandbox_check_by_audit_token` in the **main executable image** (image whose path contains the process name, default index 1) (`launchd/Rebinds.swift:38-63,80-87`); macOS uses ElleKit inline `hook()` with fishhook fallback (`:65-78`).

### 5.4 `spawn_replacement` (`launchd/Implementations.swift:51-329`)
- Spawn path contains `/launchd` → prepend `DYLD_INSERT_LIBRARIES=pspawn.dylib` (re-injects on userspace reboot) (`:129-132`).
- Path contains `/xpcproxy` and service not blacklisted → inject pspawn.dylib (so xpcproxy also gets the hook, and its exec'd daemon inherits via xpcproxy's own posix_spawn) (`:133-137`).
- Safe mode file present → only SpringBoard gets MobileSafety.dylib (`:138-146`).
- Else not blacklisted → iOS: inject `libinjector.dylib` into **every** spawned process; filtering happens in-process (§4) (`:147-152`). Jetsam memlimit bump is commented out (`:154-168`).
- `DYLD_INSERT_LIBRARIES` merge: prepends to an existing value, else appends a new var (`:110-122`).
- SpringBoard spawn triggers `loadTweaks()` refresh (`:124-127`); SpringBoard spawn failure → create safe-mode flag (`:322-325`).
- **Sandbox extension:** for every spawn, `sandbox_extension_issue_file(APP_SANDBOX_READ, realpath("/var/jb"), 0)` (iOS; even on rootful) or `APP_SANDBOX_READ_WRITE` on `/Library/TweakInject` (macOS), appended as `SANDBOX_EXTENSION=<token>` (`:249-266`); consumed by libinjector (`injector.c:339-342`).
- Calls original via fishhook-resolved `posix_spawn`/`posix_spawnp` (iOS) or the inline-hook orig (macOS) (`:297-320`).
- **Sandbox mach-lookup bypass** (the "sb_check" hook, in launchd): `hook_sandbox_check` returns 0 (allow) for `mach-lookup` of names prefixed `cy:` or `lh:` (Substrate/libhooker IPC namespaces), otherwise forwards ≤10 varargs to the real `sandbox_check_by_audit_token` (`ellekitc/ellekitc.c:49-77`, rebound at `Rebinds.swift:25,44`).

### 5.5 The "sb" component
`sb/` = SpringBoard safe-mode UI built as `libsafemode-ui.dylib` → installed as `MobileSafety.dylib` (`Makefile:74`); entry `tweak_entry` via `mod_init_func` (`sb/load.s:5-6`, `sb/tweak.swift:206-221`). Uses ElleKit's `messageHook` compiled in (`pbxproj` safemode-ui Sources incl. `Objective-C.swift`). Details in §4.5. It is not a sandbox component.

### 5.6 "launcher"
Only `launcher/README.md` ("launch tweaked apps without terminal and with SIP enabled" — macOS) and an empty SwiftUI `Preview Content/Preview Assets.xcassets`. **No source, no target, not built or packaged.**

### 5.7 macOS-only bits
`Installation.md` (SIP off, `-arm64e_preview_abi`, `launchctl setenv DYLD_INSERT_LIBRARIES`), `launchd-plist/com.evln.ellekit.startup.plist` (LaunchDaemon running `sudo /usr/local/bin/loader` at boot), macOS spawn path injects tweak dylibs directly by bundle-id/executable with UIKit/Foundation/Security/AppKit-filtered tweaks injected everywhere (`Implementations.swift:169-243`).

---

## 6. Objective-C hooking (`ellekit/Languages/Objective-C.swift`)

### 6.1 `messageHook` (MSHookMessageEx / LBHookMessage) (`:9-30`)
- Looks up `class_getInstanceMethod(cls, sel) ?? class_getClassMethod(cls, sel)`; not found → **silent return**, `*result` untouched (`:12-14`).
- `class_replaceMethod(cls, sel, makeCallable(imp), method_getTypeEncoding(m))` (`:16`). Operates on `cls` as given — class methods require passing the metaclass (if a non-meta class is passed and only a class method exists, an instance method is added to `cls`).
- Orig: if the method was defined directly on `cls`, the returned old IMP; **if inherited**, `class_replaceMethod` adds a new method and orig = `class_getMethodImplementation(superclass, sel)` captured **at hook time** (static snapshot; later swizzles of the superclass are not followed; no dynamic super-call trampoline) (`:18-28`).
- No `method_setImplementation`, no locking, no unhook.

### 6.2 `hookClassPair` (MSHookClassPair) (`:44-69`)
For every **instance** method in `hookClass` (`class_copyMethodList`): if both `baseClass` and `targetClass` respond (`class_getInstanceMethod`, inheritance-aware) → `class_addMethod(baseClass, sel, hookIMP)` then `method_exchangeImplementations(targetMethod, baseMethod)`; else `class_addMethod(targetClass, sel, hookIMP)`. No metaclass/class methods, ivars, properties, or protocols. Semantics are ElleKit's own ("thanks to faptain kink"), not a reimplementation of Substrate's logic.

### 6.3 Ivar
`MSHookIvar` — see §1.1 (non-C ABI, metaclass lookup).

---

## 7. Misc

### 7.1 Logging (`logger/Logger.swift`)
- `print()` is shadowed module-wide; it goes to `os_log` (subsystem `red.charlotte.ellekit`, category `all`) **only in DEBUG builds** and never inside `logd` (`:13-14,98-151`). Release builds: hooking-path `print`s are no-ops.
- `tprint()` appends to `/var/mobile/log.txt` (rootless: realpath `/var/jb/var/mobile/log.txt`; macOS `/Users/charlotte/log.txt`) **only if `/private/var/mobile/.ekenablelogging` exists** (macOS: `/Library/TweakInject/.ekenablelogging`) (`:30-91`). Used by pspawn/MobileSafety. postinst deletes old log files (`packaging/postinst:21-26`).

### 7.2 ellekitc (C module)
PAC helpers, raw `mach_vm_protect` trap, `manual_memcpy`, `EKHookMemoryRaw` (`ellekitc/ellekitc.c`); hardware-breakpoint hooks (`JITLess.c`); `shared_region_check_np` syscall 294 + `dmb sy` + a test function (`routines.s`); headers: libhooker structs, exception message structs, CS flags + `csops` (`include/ellekit.h`), sandbox SPI (`include/sandbox.h`), dyld shared-cache structs (`include/dyld.h`), xpc fallback (`include/xpc.h`).

### 7.3 Other library helpers
Swift arm64 assembler DSL + `asm{}` JIT executor (alloc page RW→RX and call) (`Assembler/Execute.swift:12-94`); `hook(_:_:in:)` slide helper (`Languages/C/Slide.swift:8-30`); Mach-O LC_LOAD_DYLIB reader `getLinkedPaths`/`getLinkedBundleIDs` (`Mach-O/Load Commands.swift:36-130`, unused in live paths).

### 7.4 Packaging (`Makefile:57-111`, `packaging/*`)
Symlinks created (all under `$PREFIX`):
| Link | → Target | Ref |
|---|---|---|
| `/usr/lib/TweakLoader.dylib` | `usr/lib/ellekit/libinjector.dylib` | `Makefile:80` |
| `/usr/lib/TweakInject.dylib` | `usr/lib/ellekit/libinjector.dylib` | `Makefile:81` |
| `/usr/lib/libsubstrate.dylib` | `usr/lib/libellekit.dylib` | `Makefile:82` |
| `/usr/lib/libhooker.dylib` | `usr/lib/libellekit.dylib` | `Makefile:83` |
| `/usr/lib/libblackjack.dylib` | `usr/lib/libellekit.dylib` | `Makefile:84` |
| `/Library/Frameworks/CydiaSubstrate.framework/CydiaSubstrate` | `usr/lib/libellekit.dylib` | `Makefile:91-92` |
| `/Library/MobileSubstrate/DynamicLibraries` | `usr/lib/TweakInject` (dir) | `Makefile:93-94`, `preinst:8-34` |
| `/etc/rc.d/ellekit-loader` | `usr/libexec/ellekit/loader` | `Makefile:86-87` |
| macOS: `/usr/local/lib/libsubstrate.dylib`, `/Library/Frameworks/libsubstrate.dylib`, `/Library/Frameworks/ellekit.dylib` | `/Library/TweakInject/ellekit.dylib` | `Makefile:131-133` |

**Not provided:** `libsubstitute.dylib`, `libsubstitute.0.dylib`, `CydiaSubstrate.framework/Info.plist`, `/usr/lib/substrate` dir, `SubstrateLoader.dylib`, `libsubstrate.dylib` inside `/Library/MobileSubstrate/`, `MobileSubstrate.dylib`.
Debian control: `Provides: mobilesubstrate (= 99), org.coolstar.libhooker (= 1.6.9)`; `Conflicts: com.ex.substitute, org.coolstar.libhooker, science.xnu.substitute, mobilesubstrate, com.saurik.substrate.safemode`; `Replaces: com.ex.libsubstitute, org.coolstar.libhooker, mobilesubstrate` (`packaging/control:6-8`). All Mach-Os ad-hoc signed with `ldid -S` (`Makefile:77-78`). postrm only signals usreboot (`packaging/postrm`).

---

## 8. Checklist

| Feature | ElleKit has it (Y/N) | Location |
|---|---|---|
| MSHookFunction | Y | `ellekit/API/MobileSubstrate.swift:75` |
| MSHookMessageEx | Y | `MobileSubstrate.swift:88` |
| MSHookMessage (legacy) | N | — |
| MSHookClassPair | Y (own semantics) | `MobileSubstrate.swift:83`, `Objective-C.swift:44` |
| MSFindSymbol (incl. NULL image, private/cache-local syms) | Y | `MobileSubstrate.swift:21`, `Mach-O/Dyld.swift:113` |
| MSGetImageByName (substring, no dlopen) | Y | `MobileSubstrate.swift:8` |
| MSCloseImage (no-op) | Y | `MobileSubstrate.swift:16` |
| MSHookMemory | Y | `MobileSubstrate.swift:93` |
| MSHookIvar exported (non-C ABI) | Y (broken ABI) | `MobileSubstrate.swift:98` |
| MSHookProcess / MSDebug / MSImageAddress | N | — |
| LHHookFunctions (options ignored, returns 0) | Y | `API/Libhooker.swift:77` |
| LHPatchMemory | Y | `Libhooker.swift:41` |
| LHExecMemory | Y | `Libhooker.swift:54` |
| LHFindSymbols | Y | `Libhooker.swift:113` |
| LHOpenImage / LHCloseImage | Y | `Libhooker.swift:103,108` |
| LHStrError | Y | `Libhooker.swift:23` |
| LBHookMessage (returns void) | Y | `Libhooker.swift:16` |
| LHOptionsSetJumpReg honoured | N | struct only, `ellekit.h:40-48` |
| substitute_hook_functions | N | — |
| substitute_hook_objc_message | N | — |
| substitute_find_private_syms | N | — |
| substitute_open_image / close_image | N | — |
| substitute_interpose_imports | N | — |
| Exported fishhook/rebind API | N | fishhook hidden in pspawn only, `launchd/fishhook/fishhook.h:29` |
| EKHookFunction (3-arg C ABI) | Y | `Languages/C/Hook.swift:27` |
| Overridable write primitive (EKHookMemoryRaw fn-ptr) | Y | `ellekitc/ellekitc.c:145` |
| EKEnableThreadSafety | Y | `Globals.swift:15` |
| Unhook API | N | `Objective-C.swift:7` TODO |
| __TEXT write via mach_vm_protect + VM_PROT_COPY | Y | `ellekitc.c:121-139` |
| Raw Mach trap for vm_protect (bypass userland hooks) | Y | `ellekitc.c:83-95` |
| mach_vm_remap / JIT / RWX path | N | declared only, `ellekit.h:91` |
| Suspend all threads during write | Y (default on) | `Hook.swift:176-186`, `Threading/Global.swift:19-29` |
| PC fix-up for suspended threads in patched range | N | — |
| icache flush | Y | `ellekitc.c:141`, `Orig.swift:100` |
| Short `b` patch (1 insn) | Y (no range check) | `Hook.swift:119-128` |
| ADRP+MOVK+BR patch (3 insn, ±4 GiB fwd) | Y | `Hook.swift:75-87` |
| LDR x16 literal + BR (16 B absolute) | Y | `Hook.swift:89-102` |
| Scratch-register selection | Y (x16/x17/x15) | `Clobber.swift:7-97` |
| Relocate ADR/ADRP | Y | `Rebind.swift:44-62` |
| Relocate B/BL | Y (x17) | `Rebind.swift:127-144` |
| Relocate B.cond | Y (x16) | `Rebind.swift:66-75` |
| Relocate CBZ/CBNZ (W/X) | Y (x16) | `Rebind.swift:79-123` |
| Relocate TBZ/TBNZ | N | — |
| Relocate LDR/LDRSW/PRFM literal | N | — |
| PAC strip inputs / sign orig (IA, 0) | Y | `PAC.swift:13-21`, `ellekitc.c:18-40` |
| Re-hook chaining (hooks replacement of previous hook) | Y | `Hook.swift:41-43` |
| Hook registry thread-safe | N | `Globals.swift:9` |
| Trampoline/near-island for far targets | N on iOS (DEBUG+macOS only) | `Trampoline.swift:19-35` |
| `brk #1` + EXC_BREAKPOINT handler | Y (iOS < 17.4; auto for tiny far targets) | `Hook.swift:69-118`, `Exception.swift` |
| Unknown-brk → exit(1) | Y (side effect) | `Exception.swift:171-173` |
| Hardware-breakpoint hooks (6 max, manual only) | Y | `ellekitc/JITLess.c:153-280` |
| Single-instruction hook (EKPrecisionHook, WIP) | Y (orig stub malformed) | `Languages/ARM/SVC.swift:18-58` |
| Orig stubs in separate RX page per hook | Y | `Orig.swift:66-102` |
| ObjC: class_replaceMethod-based message hook | Y | `Objective-C.swift:16` |
| ObjC: inherited-method orig (superclass IMP snapshot) | Y | `Objective-C.swift:23-28` |
| ObjC: dynamic super-call orig | N | — |
| Tweak dir rootful `/usr/lib/TweakInject` | Y | `injector.c:31` |
| Tweak dir rootless `/var/jb/usr/lib/TweakInject` | Y | `injector.c:32` |
| `/Library/MobileSubstrate/DynamicLibraries` (rootful & `/var/jb`) | Y via symlink only | `Makefile:94`, `preinst:8-34` |
| Alphabetical load order | Y | `injector.c:236-252` |
| Filter: Bundles | Y (loaded bundles, case-folded retry) | `injector.c:140-159` |
| Filter: Executables | Y (case-sensitive) | `injector.c:183-226` |
| Filter: Classes | Y | `injector.c:161-181` |
| Filter: CoreFoundationVersion 1-elem | Y | `injector.c:112-122` |
| Filter: CoreFoundationVersion 2-elem | N (bug: never injects) | `injector.c:124-137` |
| Filter: Mode (Any/All) | N | — |
| Missing `Filter` key handled | N (NULL deref) | `injector.c:102-110` |
| IsTweakManager ordering | Y | `injector.c:104-108,262-278` |
| OldABI.dylib preload | Y | `injector.c:280-290` |
| Lazy injection on later bundle load | N | — |
| Safe mode: volume-up | Y | `sb/tweak.swift:213-217`, `sb/button.swift:130` |
| Safe mode: volume-down | N | — |
| Safe mode: SpringBoard crash signal → flag | Y | `sb/tweak.swift:156-204` |
| Safe mode: SB spawn failure → flag | Y | `launchd/Implementations.swift:322-325` |
| Safe mode: `_MSSafeMode` / `_SafeMode` env | Y | `injector.c:308-316` |
| Safe mode flag file `/var/mobile/.eksafemode` | Y | `injector.c:334`, `Implementations.swift:108` |
| Safe mode UI (alert, red status bar, tap) | Y | `sb/tweak.swift:35-154` |
| Exit safe mode on SIGTERM/SIGINT | Y | `sb/tweak.swift:168-188` |
| launchd injection via task_for_pid remote thread | Y (`loader`) | `loader/main.swift` |
| loader at boot via `/etc/rc.d` | Y | `Makefile:86-87` |
| posix_spawn/posix_spawnp hook in launchd | Y (fishhook on iOS) | `launchd/Rebinds.swift:38-87` |
| xpcproxy hook propagation | Y | `Implementations.swift:133-137` |
| DYLD_INSERT_LIBRARIES injection of libinjector | Y (all non-blacklisted) | `Implementations.swift:147-152` |
| Binary blacklist | Y | `Implementations.swift:74-82` |
| XPC service blacklist (iOS 16+) | Y | `Implementations.swift:44-48` |
| Jetsam memlimit adjustment | N (commented) | `Implementations.swift:154-168` |
| Sandbox file extension issue+consume (`SANDBOX_EXTENSION`) | Y | `Implementations.swift:249-266`, `injector.c:339-342` |
| launchd `sandbox_check_by_audit_token` hook (allow `cy:`/`lh:` mach-lookup) | Y | `ellekitc.c:53-77`, `Rebinds.swift:44` |
| Relies on jailbreak systemhook (Dopamine etc.) instead of own launchd hook | Y | `packaging/postinst:40-47` |
| "launcher" app | N (README only) | `launcher/README.md` |
| File logging gated by `.ekenablelogging` | Y | `logger/Logger.swift:37-65` |
| os_log logging | DEBUG only | `logger/Logger.swift:144-150` |
| Symlink libsubstrate.dylib | Y | `Makefile:82` |
| Symlink libhooker.dylib / libblackjack.dylib | Y | `Makefile:83-84` |
| Symlink CydiaSubstrate.framework/CydiaSubstrate | Y | `Makefile:92` |
| Symlink TweakInject.dylib / TweakLoader.dylib | Y | `Makefile:80-81` |
| Symlink libsubstitute.dylib | N | — |
| Debian Provides mobilesubstrate / libhooker | Y | `packaging/control:8` |
| SwiftPM library | Y | `Package.swift` |
| macOS support (loader, LaunchDaemon) | Y | `launchd-plist/`, `Makefile:113-140` |
