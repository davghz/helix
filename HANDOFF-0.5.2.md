# Helix 0.5.2 handoff — ElleKit replaced on the device

iPhone X (iPhone10,6), iOS 15.6.1, Dopamine, `/var/jb`. 2026-12-06.

**Installed now:** `com.davghz.helix 0.5.2+replace`. ElleKit is removed (dpkg state `rc`).
`CydiaSubstrate.framework/CydiaSubstrate`, `libsubstrate.dylib`, `libhooker.dylib`, `libblackjack.dylib`
→ `Helix.framework/Helix`; `TweakInject.dylib` → `TweakLoader.dylib`; `MobileSubstrate/DynamicLibraries` → `TweakInject`.

## Evidence that tweaks use Helix (device, after respring)

| Check | Result |
|---|---|
| Images in SpringBoard matching ellekit/helix/substrate/libhooker | only `basebin/rootlesshooks.dylib` and `Helix.framework/Helix`; no ElleKit |
| `dladdr(dlsym(RTLD_DEFAULT,"MSHookMessageEx"))` in SpringBoard | `…/Library/Frameworks/Helix.framework/Helix` |
| SpringBoard tweak load | `scanned=7 matched=5 loaded=5 failed=0`, no safe-mode flag |
| Inline `MSHookFunction(getppid)` inside SpringBoard | `hookErr=0 ppidHits=1 verdict_inline=OK` |
| Tweak `__interpose` (ignored by dyld for dlopen) | loader `applied=15` slots; 21 calls from other images caught in 10 s |
| Dopamine `rootlesshooks` (imports MSHookFunction/MSFindSymbol/MSGetImageByName/MSHookMessageEx) in a fresh cfprefsd | rootless pref redirect works: `com.davghz.hermes.presence.tweak` 7/7 keys, `com.chewitt.customcover` 2/2, file only under `/var/jb` |

Probe source: `Tests/springboard/`. Probe was removed from TweakInject afterwards.

## Gap matrix vs ElleKit — status

| # | Gap | Status |
|---|---|---|
| G1 | Real inline `MSHookFunction` | **done** — in-process `VM_PROT_COPY` writer via raw mach trap; verified exe, shared cache, SpringBoard, daemons |
| G2 | Instruction relocation | **done, better than ElleKit** — adds TBZ/TBNZ and all literal loads; thread PC/LR fixup; 284 host + 33 device checks |
| G3 | MSHookMemory, LHHookFunctions/PatchMemory/ExecMemory, LBHookMessage | **done** |
| G4 | MSFindSymbol private symbols | **done** — symtab + shared-cache local symbols |
| G5 | Owns ABI paths / Provides | **done** (replace variant, installed) |
| G6 | Packaging/postinst | **done** — coexist (dpkg-divert) and replace variants; postinst bootstraps hx_attrib |
| L1–L7 | Loader robustness, sandbox denial, quarantine, safe mode, exports, retention | **done** (see commit 7431483) |
| new | `__interpose` in dlopened tweaks | **done** — ElleKit does not do this |

## Still open
- No MobileSafety-style UI (alert / tap-to-exit / volume-up trigger); safe mode is flag-based.
- Not tested inside a third-party sandboxed App Store app (denial paths are simulated with chmod 000).
- `__interpose` is applied after the tweak's constructor (constructors run inside dlopen).
- Hook failures go to os_log only (no `log` tool on device); consider mirroring to loader.log.
- `Tests/test_preflight.py` depends on `helix_preflight.py`, which is not in the repo.

## Rollback
```sh
sudo apt-get install /var/jb/var/cache/apt/archives/ellekit_1.2_iphoneos-arm64.deb \
                     /var/jb/var/mobile/hermes/work/helix-v1/packages/com.davghz.helix_0.5.2_iphoneos-arm64.deb
sudo killall SpringBoard
```
(the coexist variant depends on ellekit and diverts ElleKit's TweakLoader.dylib back under Helix.)

## Alternative loading methods
See `review/ALT_LOADING.md`. Ranked next steps: precompiled
signature-checked patch sets → rebind/interpose API (shipped) → install-time import checker → breakpoint
fallback → static LC_LOAD_DYLIB rewriting (TrollStore only) → opainject hot-load.
