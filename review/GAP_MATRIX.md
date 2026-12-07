# Helix 0.5.1 vs ElleKit 1.2 — verified gap matrix

Sources: review/helix_inventory.md, review/ellekit_inventory.md, review/finding_c_hook_feasible.md.
"Verified" = re-checked by the orchestrator against code or the device, not just the inventory agent.

## P0 — blocks "tweaks use Helix" / ElleKit removal

| # | Gap | Helix 0.5.1 | ElleKit | Verified |
|---|---|---|---|---|
| G1 | Inline C hooking `MSHookFunction` | stub: `*result=NULL; errno=ENOTSUP` (HelixSubstrate.c:72) | vm_protect RW\|COPY writer, branch patch, relocated orig stub | stub: yes (read code). Feasibility: **device probe proves vm_protect COPY write+exec works in-process as mobile, exe and shared cache** |
| G2 | Unbuilt hooker HelixHook.c has wrong ADR/ADRP encodings, TBZ imm width, PRFM mask overmatch | dead code | relocates ADR/ADRP/B/BL/B.cond/CBZ (not TBZ/literal) | per inventory; rewrite rather than fix |
| G3 | `MSHookMemory`, `LHPatchMemory`, `LHExecMemory`, `LHHookFunctions`, `LBHookMessage`, C `MSHookIvar` | absent | present (MSHookIvar is Swift-only) | nm on device: absent |
| G4 | `MSFindSymbol` private (non-exported) symbols | regressed in 0.5.1 to exported-only | symtab walk | per inventory |
| G5 | Owns the ABI paths: CydiaSubstrate.framework/CydiaSubstrate, libsubstrate, libhooker, libblackjack, TweakInject.dylib; Provides mobilesubstrate/org.coolstar.libhooker | none; all symlink to libellekit (device ls) | owns them | device ls: yes |
| G6 | Packaging: Depends+Replaces ellekit, takes TweakLoader.dylib without Conflicts; postinst `exit 0` | broken upgrade/remove paths | n/a | read control/postinst: yes |

## P1 — loader robustness (Helix-specific bugs)

| # | Gap | Verified |
|---|---|---|
| L1 | One unopenable filter plist/dylib aborts all loads in the process (HXFilter.c:16 → HelixLoader.c:66) | yes (code) |
| L2 | Sandboxed apps: denied `auto.safe` read → safe mode; denied state dir → run aborts (HXLoad.c:21, HelixStore.c:199) | code read; needs device test in an App Store app |
| L3 | Any file identity change mid-launch (ESTALE) aborts remaining loads | yes (HelixLoader.c:67-70) |
| L4 | Quarantine never set by shipping code → crash protection inert | per inventory |
| L5 | ~~No SpringBoard safe-mode UX (volume-up / crash → safe mode)~~ **CLOSED.** Crash→safe mode (HXLoad.c crashHandler) plus Volume-Up-at-boot trigger via IOHIDEventSystemClient and a UIAlertController safe-mode indicator (HXLoad.c hxSafeVolumeTrigger/hxSafeResident), honoring `.eksafemode`. | code + host test (Tests/hostile/safemode_driver.c); on-device alert/button needs install+respring |
| L6 | Framework exports all internal `hx*` symbols | nm on device: yes |
| L7 | Unbounded v3/flights growth; log 0666; Layout vs layout dirs | per inventory |

## Where Helix is already ahead of ElleKit (keep)
Mode / CoreFoundationVersion done right; missing Filter rejected instead of crashing; Mach-O validation; journaling/attempt windows; both tweak dirs unioned.

## ElleKit bugs Helix must NOT copy
LHHookFunctions returns 0 on partial failure; CFVersion two-element bug; no range check on `b` for small far targets on 17.4+; TBZ/LDR-literal not relocated; threads stopped inside patched bytes not fixed up.
