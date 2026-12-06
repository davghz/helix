# abi.py: per-tweak import verifier prototype. For each installed tweak, resolve every undefined symbol against the
# library dyld would bind it to (two-level namespace "from X"). Apple deps are dlopen'd RTLD_LAZY into this python
# process (cache images); jailbreak deps (/var/jb, @rpath) are only nm'd, never loaded. Read-only.
import ctypes, re, subprocess, sys, os
TW = "/var/jb/usr/lib/TweakInject"
def sh(*a): return subprocess.run(a, capture_output=True, text=True).stdout
def exports(path):
    return {l.split()[-1] for l in sh("llvm-nm-16", "-gUj", "-arch", "arm64", path).split() and sh("llvm-nm-16", "-gU", "-arch", "arm64", path).splitlines() if l.strip()}
for f in sorted(os.listdir(TW)):
    if not f.endswith(".dylib"): continue
    p = os.path.join(TW, f); deps = re.findall(r"name (\S+) \(offset", sh("llvm-otool-16", "-l", p))
    deps = [d for d in deps if d != deps[0]] if deps and "LC_ID_DYLIB" in sh("llvm-otool-16", "-l", p) else deps
    handles, jb = {}, {}
    for d in deps:
        if d.startswith(("/System/", "/usr/lib/")):
            try: handles[os.path.basename(d).split(".")[0]] = ctypes.CDLL(d, mode=os.RTLD_LAZY)
            except OSError as e: handles[os.path.basename(d).split(".")[0]] = None
        else:
            real = d.replace("@rpath/", "/var/jb/Library/Frameworks/").replace("@executable_path", "?")
            jb[os.path.basename(d).split(".")[0]] = (d, real, exports(real) if os.path.exists(real) else None)
    miss, n, weak = [], 0, 0
    for l in sh("llvm-nm-16", "-um", "-arch", "arm64", p).splitlines():
        m = re.search(r"external (\S+)(?: \(weak[^)]*\))? \(from (\S+)\)", l)
        if not m: continue
        sym, lib = m.group(1), m.group(2); n += 1
        if "weak" in l: weak += 1
        if lib in jb:
            ok = jb[lib][2] is not None and sym in jb[lib][2]
        else:
            h = handles.get(lib)
            try: ok = h is not None and bool(ctypes.cast(getattr(h, sym[1:]) if not sym.startswith("_OBJC_") else 1, ctypes.c_void_p).value) if not sym.startswith("_OBJC_") else ctypes.c_void_p.in_dll(h, sym[1:]) is not None
            except (AttributeError, ValueError): ok = False
        if not ok: miss.append(f"{sym}<-{lib}")
    print(f"{f}: deps={[os.path.basename(d) for d in deps]} imports={n} weak={weak} unresolved={len(miss)} {miss[:8]}")
