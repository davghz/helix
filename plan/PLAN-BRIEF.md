# Helix 1.0 — architecture plan (for Codex Ultra)

You are producing an engineering plan, not code, for this task. Another agent will
implement it. Write the plan to `plan/PLAN.md` in this working copy.

## The directive

Keep the name Helix. Keep the R&D done so far. Ship something BETTER than ElleKit,
not a companion to it. No deliberation about whether to do it — plan it.

## Measured facts (I verified all of these on the device just now)

Device: iPhone10,6, iOS 15.6.1, Dopamine 3.0.13, rootless, bootstrap `/var/jb`.
SpringBoard is pid 334, up since 15:33:32, boot 15:32:49 — never respawned.

ElleKit 1.2 is installed. Components:

    usr/lib/libellekit.dylib          762,656 B   835 exported symbols
    usr/lib/ellekit/libinjector.dylib 136,448 B
    usr/lib/ellekit/MobileSafety.dylib 408,320 B
    usr/lib/ellekit/pspawn.dylib      889,008 B
    usr/libexec/ellekit/loader        739,984 B

`usr/lib/TweakLoader.dylib` is owned by **Helix 0.3.0** (53,296 B), and
`/var/jb/Library/Frameworks/CydiaSubstrate.framework/CydiaSubstrate` is a symlink
to `libellekit.dylib`. So today: ElleKit provides the ABI, Helix's loader occupies
the system loader slot, and they do not talk to each other.

What is actually mapped into SpringBoard right now (footprint, pid 334):

    basebin/systemhook.dylib
    basebin/rootlesshooks.dylib
    basebin/libjailbreak.dylib
    basebin/libchoma.dylib
    basebin/gen/dyld
    basebin/.fakelib/libobjc-trampolines.dylib
    usr/lib/libellekit.dylib
    usr/lib/libroot.dylib
    usr/lib/TweakInject/CustomCoverLS.dylib     <- a real tweak, working
    Library/Frameworks/Helix.framework/Helix

Not mapped, verified: `usr/lib/TweakLoader.dylib`. Zero mappings in SpringBoard,
MobileSafari (786), Music (417), Preferences (347). Yet Helix's own loader log
shows 2,373 scans in 75 minutes, all from shell utilities (`dash`, `clang-16`,
`rg`, `git`, `ls`, `ssh`, `head`, `llvm-*`), every one `matched=0 loaded=0`.
So Helix's loader is being loaded into processes that never see a tweak, and is
absent from the processes that matter.

`NO_DYLD_INSERT` is NOT set in the environment.

Helix's own ABI half IS working: `Helix.framework/Helix` is mapped in SpringBoard
with __TEXT/__DATA_CONST/__DATA/__LINKEDIT, and exports
`MSHookFunction MSHookMessageEx MSGetImageByName MSFindSymbol` — the exact four
symbols `basebin/rootlesshooks.dylib` imports.

Mutation capability, measured earlier: `vm_protect` cannot add write to a signed
page (SIGBUS). That is kernel code signing and no entitlement or ldid re-sign
changes it. **But** plain `mprotect` on __DATA works, which means:
  - ObjC method swizzling (MSHookMessageEx, method_setImplementation) WORKS
    in-process with zero privilege. ElleKit's own MSHookIvary does exactly this.
  - C function hooking (MSHookFunction, inline trampolines into __TEXT) is BLOCKED
    in-process and requires an out-of-process writer.
The existing HelixHook.c already hits this wall. Design around it, do not re-litigate it.

Toolchain on device: `/var/jb/usr/bin/clang-16 -isysroot
/var/jb/usr/share/SDKs/iPhoneOS.sdk -fuse-ld=/var/jb/usr/bin/ld64 -target
arm64-apple-ios15.0`, `ldid -S -Cadhoc`, `/var/jb/usr/lib/llvm-16/bin/llvm-*`.
No `/bin/sh` (use `/var/jb/usr/bin/bash`). Python 3 at `/var/jb/usr/bin/python3`.
`fishhook.h` is NOT present; the SDK does have `/usr/include/mach-o/dyld.h`.

Working copy: `/var/jb/tmp/helix-gaps`. Unplaced sources: `Sources/HelixCompat.c`,
`HelixStore.{c,h}`, `HelixFlight.{c,h}`, `HelixPreferences.{c,h}`, `HelixSettings.m`,
`HelixV1.h`, `Tools/`. Do not delete them; the plan must say where each one goes.

## What "better than ElleKit" has to mean, concretely

Not "rewritten in Rust" and not "faster". ElleKit's real weaknesses, each of which
you should beat with a specific mechanism:

1. **It has no idea which tweak broke a process.** A tweak that crashes SpringBoard
   on launch crashes it every time, forever, and the user has to find the culprit
   by uninstalling debs one at a time by hand. Beat this with out-of-process crash
   attribution: an in-flight record written before each dlopen, an external
   supervisor that proves death-after-injection, per-tweak quarantine with a
   visible reason, and a manual retry.
2. **It is unsafe-by-construction during injection.** All work happens inside the
   process being modified. Beat this with a two-phase commit: prepare the whole
   launch set (parse filters, resolve paths, validate each partner as a real
   Mach-O dylib) and log the intent BEFORE the first dlopen, so an aborted launch
   is always diagnosable from outside.
3. **It cannot hook C functions on a code-signed OS in-process.** Beat this with an
   explicit two-tier capability model: tier-1 ObjC swizzling in-process (always
   available, zero privilege), tier-2 C/inline hooking routed through one
   privileged writer daemon. ElleKit silently does the first and pretends about
   the second. Say which tier a hook got, per hook, and expose it.
4. **Its state is opaque.** Beat this with a documented, versioned, atomically
   written state store that any process can read and a CLI can explain, plus a
   settings pane that shows saved vs active and offers a scoped reset.
5. **It has no safety net.** Beat this with a real safe mode (env var + flag file
   + "died N times in M minutes at launch" auto-trigger) that is itself impossible
   to crash, because the safest loader is the one that can always be turned off.

Do not add a genetic/evolutionary scoring layer to the hot path. The previous
iteration measured 89 genes and 1 KB rewritten per shell command to score `ls`.
If you keep any adaptive element, it must be a 1 KB append-only record, off the
per-launch critical path, and it must never be the reason a tweak does not load.

## What the plan must contain

1. **Component map** — every artifact Helix 1.0 ships, with its install path, who
   loads it (dyld hook, SpringBoard constructor, launchd, user), and its owning
   package. Be explicit about the `/var/jb/usr/lib/TweakLoader.dylib` question:
   who owns that path in 1.0, and how the package coexists with or replaces
   ElleKit without dpkg file conflicts. Name the `Conflicts:`/`Replaces:`/
   `Provides:` lines exactly.
2. **Loader flow** — the ordered steps from dyld hook to tweak constructor, with
   the exact predicates for "load this tweak into this process", including the
   bundle-ID vs image-name trap (a filter naming `com.apple.springboard` must not
   be compared against `SpringBoard`). Mark which steps are pre-commit and which
   are post-commit.
3. **Crash attribution protocol** — record format (fields, sizes, endianness,
   version), where it lives, its atomicity story (temp+rename), how the supervisor
   proves "died after injection began" vs "unknown", and how it avoids blaming a
   tweak for an unrelated kill. Include the false-positive rules.
4. **Capability tiers** — the tier-1/tier-2 split, what each can do, what the
   user-visible difference is, and the privileged-writer design (LaunchDaemon,
   plist, launchd label, and how it is installed without breaking the deb).
5. **State store and preferences** — file format with version and migration, the
   domain name, the saved-vs-active model, the reset semantics, and the
   PreferenceLoader pane shape (this device uses specifier plists at
   `/var/jb/Library/PreferenceLoader/Preferences/<Name>/<Name>.plist`; there are
   no PreferenceBundles installed and Preferences.framework has no SDK headers).
6. **Build and packaging** — how `build.py` becomes a Theos project if that is
   better (owner prefers Theos), the deb layout, postinst, and the exact
   verification commands that prove a built deb is correct without installing it.
7. **Test plan** — separated into tests that run unprivileged today, tests that
   need a respring, and tests that need the privileged writer. For each, the
   command and the pass criterion. Prefer device-runnable over "would work".
8. **Staged milestones** — M1 through M4, each independently shippable and each
   with a one-line "how the owner knows it worked". M1 must be useful on its own
   without replacing ElleKit, so there is never a state where the phone has no
   working injector.
9. **Risk table** — for each step that could brick SpringBoard or lose tweaks,
   the exact rollback.
10. **What NOT to build** — call out the genetic scoring layer, any in-process
    inline hooking attempt, and anything else that already has a measured negative.

Write it as a real engineering document with concrete paths, symbol names, and
commands. No marketing language. Where you are uncertain, write "UNVERIFIED:" and
say what command would settle it.
