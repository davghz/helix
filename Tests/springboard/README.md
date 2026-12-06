# SpringBoard probe

Passthrough hooks of `getppid` (inline, via `MSHookFunction`) and `getpid` (via the tweak's own
`__interpose`, applied by TweakLoader after dlopen). Link against Helix.framework by path so the
hook is Helix's even while ElleKit is mapped. Results go to `/var/mobile/Library/Helix/sbprobe.log`.

Measured 2026-12-06, iPhone X 15.6.1 Dopamine, Helix 0.5.2 coexist:

    MSHookFunction ... hookErr=0 ppidHits=1 verdict_inline=OK
    +10s interposed getpid hits from other images=21 verdict_interpose=OK
    loader.log: stem=HXSBProbe interpose_bytes=16 applied=15; SpringBoard scanned=7 matched=5 loaded=5 failed=0
