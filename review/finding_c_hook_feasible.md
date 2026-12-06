# Finding: in-process __TEXT patching WORKS on Dopamine 15.6.1 (iPhone X)

Probe: review/textwrite.c, built on-device (clang-16, ldid -S adhoc, run as mobile, 2026-12-06).

| Method | exe __TEXT page | shared-cache page (CoreFoundation) |
|---|---|---|
| mprotect(PROT_READ|PROT_WRITE) | -1 EACCES | -1 EACCES |
| vm_protect(RW|VM_PROT_COPY) -> write -> vm_protect(RX) + icache flush | kr=0, patched code executes (returns 2) | kr=0, patched code executes (returns 2) |

csflags unchanged (0x26803809) before/after; no CS_DEBUGGED needed.
Helix README claim "MSHookFunction blocked by kernel policy" is wrong: it tested mprotect only.
Caveats: (1) never vm_protect the page you are executing from / the page holding the vm_protect stub;
(2) still to verify inside a sandboxed GUI process (SpringBoard) via a tweak.
