"""Check recorded GUI loads and installed arm64 hook bindings. Exit 0 only when all pass."""

import argparse
import ctypes
import os
import re
import struct
import subprocess
import sys
from pathlib import Path
from uuid import UUID

from read_gui_flights import describe, scan


HELIX = Path("/var/jb/Library/Frameworks/Helix.framework/Helix")
ELLEKIT = Path("/var/jb/usr/lib/libellekit.dylib")
LOADER = Path("/var/jb/usr/lib/TweakLoader.dylib")
TWEAK_DIRS = (Path("/var/jb/usr/lib/TweakInject"),
              Path("/var/jb/Library/MobileSubstrate/DynamicLibraries"))
STATE = Path("/var/mobile/Library/Helix")
SYSTEM_LIBRARY_ROOTS = ("/usr/lib/", "/System/Library/")


def llvm(program, options, path):
    return subprocess.check_output([program, "-arch", "arm64", *options, path], text=True)


def hook_imports(symbols):
    imports = set()
    for line in symbols.splitlines():
        symbol = re.search(r"\s(_(?:MS|LH|LB)[A-Z]\w*)\b", line)
        if symbol:
            provider = re.search(r"\(from ([^)]+)\)$", line)
            imports.add((symbol[1], provider[1] if provider else ""))
    return sorted(imports)


def expand_loader_path(path, image):
    if path == "@loader_path" or path.startswith("@loader_path/"):
        return str(image.parent) + path[len("@loader_path"):]
    return path


def installed_target(dependency, rpaths, image):
    if dependency.startswith("/"):
        choices = [Path(dependency)]
    elif dependency.startswith("@loader_path/"):
        choices = [image.parent / dependency[len("@loader_path/"):]]
    elif dependency.startswith("@rpath/"):
        choices = []
        for root in rpaths:
            root = expand_loader_path(root, image)
            if not Path(root).is_absolute():
                return None
            choices.append(Path(root) / dependency[len("@rpath/"):])
    else:
        return None
    targets = {p.resolve() for p in choices if p.is_file()}
    return targets.pop() if len(targets) == 1 else None


def file_identity(image):
    stat = image.stat()
    msec, mnano = divmod(stat.st_mtime_ns, 1_000_000_000)
    csec, cnano = divmod(stat.st_ctime_ns, 1_000_000_000)
    return {"device": stat.st_dev, "inode": stat.st_ino, "size": stat.st_size,
            "mtimeSeconds": msec, "mtimeNanos": mnano, "ctimeSeconds": csec, "ctimeNanos": cnano}


def recorded_attempts(reports, image, uuid, identity, loader):
    for report in reports:
        manifest = report["manifest"]
        if Path(manifest["loaderPath"]).resolve() != loader:
            continue
        named = [c for c in manifest["candidates"] if c["stem"] == image.stem]
        if len(named) != 1:
            continue
        candidate = named[0]
        if (not candidate["accepted"] or candidate.get("uuid", "").lower() != uuid
                or Path(candidate["partnerPath"]).resolve() != image
                or candidate.get("identity") != identity):
            continue
        phases = [e["phase"] for e in report["acknowledgedEvents"]
                  if e.get("candidate") == image.stem]
        phase = phases[-1] if phases else "no BEGIN"
        yield (manifest["executablePath"], manifest["processStartUsec"], manifest["pid"],
               manifest.get("bootUUID", "").lower(), phase)


def process_start(lib, pid):
    # Same KERN_PROC_PID query as HXJournal.c. On Darwin arm64 kinfo_proc
    # starts with kp_proc.p_starttime, a timeval with seconds and microseconds.
    if struct.calcsize("P") != 8:
        return None
    mib = (ctypes.c_int * 4)(1, 14, 1, pid)
    size = ctypes.c_size_t()
    if lib.sysctl(mib, 4, None, ctypes.byref(size), None, 0) or size.value < 16:
        return None
    buf = ctypes.create_string_buffer(size.value)
    if lib.sysctl(mib, 4, buf, ctypes.byref(size), None, 0) or not 16 <= size.value <= len(buf):
        return None
    seconds, micros = struct.unpack_from("=qi", buf)
    return seconds * 1_000_000 + micros if seconds > 0 and 0 <= micros < 1_000_000 else None


def live_processes(executables):
    # ps enumerates candidates. Verify each path and start time independently.
    # Re-read the start time around proc_pidpath to detect PID reuse.
    boot = str(UUID(subprocess.check_output(["sysctl", "-n", "kern.bootsessionuuid"], text=True).strip()))
    rows = subprocess.check_output(["ps", "-Aww", "-o", "pid=,comm="], text=True)
    lib = ctypes.CDLL(None)
    lib.sysctl.argtypes = [ctypes.POINTER(ctypes.c_int), ctypes.c_uint, ctypes.c_void_p,
                           ctypes.POINTER(ctypes.c_size_t), ctypes.c_void_p, ctypes.c_size_t]
    lib.proc_pidpath.argtypes = [ctypes.c_int, ctypes.c_void_p, ctypes.c_uint32]
    live = {path: [] for path in executables}
    for line in rows.splitlines():
        fields = line.split(None, 1)
        if len(fields) != 2 or fields[1] not in live:
            continue
        pid, exe = int(fields[0]), fields[1]
        path = ctypes.create_string_buffer(4096)
        start = process_start(lib, pid)
        if (lib.proc_pidpath(pid, path, len(path)) <= 0 or os.fsdecode(path.value) != exe
                or start != process_start(lib, pid)):
            start = None
        live[exe].append((start, pid, boot))
    return live


def load_summary(attempts, live):
    latest = {}
    phases = {}
    for exe, start, pid, boot, phase in attempts:
        if exe not in latest or (start, pid) > latest[exe][:2]:
            latest[exe] = (start, pid, phase)
        phases.setdefault((exe, start, pid, boot), set()).add(phase)
    if not latest:
        return False, ["no matching load record"]
    if live is None:
        rows = [(Path(exe).name, pid, phase) for exe, (_, pid, phase) in sorted(latest.items())]
        return all(phase == "RETURNED" for _, _, phase in rows), [
            f"{name} PID {pid} {phase}" for name, pid, phase in rows]

    details = []
    complete = True
    for exe in sorted(latest):
        if not live.get(exe):
            complete = False
            details.append(f"{exe}: no visible live process")
        for start, pid, boot in live.get(exe, []):
            outcomes = phases.get((exe, start, pid, boot), set())
            if not start or not boot:
                phase = "live identity unavailable"
            elif len(outcomes) == 1:
                phase = next(iter(outcomes))
            else:
                phase = "no unambiguous journal record for this live identity"
            complete &= phase == "RETURNED"
            details.append(f"{Path(exe).name} live PID {pid} {phase}")
    return complete, details


def audit_bindings(entry, entry_headers, exports):
    helix = HELIX.resolve()
    ellekit = ELLEKIT.resolve()
    passed = True
    has_hook = False
    has_imports = False
    details = []
    pending = [(entry, (), frozenset())]
    seen = set()
    while pending:
        image, inherited, ancestors = pending.pop()
        before = file_identity(image)
        headers = entry_headers if image == entry else llvm("llvm-otool-16", ["-l"], image)
        local = re.findall(r"\bcmd LC_RPATH\s+cmdsize \d+\s+path (.+?) \(offset", headers)
        # @loader_path belongs to the image which declares the search path.
        rpaths = tuple(dict.fromkeys([*(expand_loader_path(path, image) for path in local), *inherited]))
        if (image, rpaths) in seen:
            continue
        seen.add((image, rpaths))
        deps = re.findall(r"\bcmd LC_(LOAD|LOAD_WEAK|REEXPORT|LOAD_UPWARD|LAZY_LOAD)_DYLIB\s+"
                          r"cmdsize \d+\s+name (.+?) \(offset", headers)
        targets = {}
        for kind, name in deps:
            if name.startswith(SYSTEM_LIBRARY_ROOTS):
                continue  # Apple libraries in the dyld shared cache may have no file on disk.
            target = installed_target(name, rpaths, image)
            targets[name] = target
            if kind in ("LOAD_WEAK", "LAZY_LOAD"):
                continue
            if target is None:
                passed = False
                details.append(f"{image.name}: unresolved required dependency {name}")
            elif (not str(target).startswith(SYSTEM_LIBRARY_ROOTS)
                  and target not in (helix, ellekit, image) and target not in ancestors):
                pending.append((target, rpaths, ancestors | {image}))

        imports = hook_imports(llvm("llvm-nm-16", ["-um"], image))
        has_imports |= bool(imports)
        for symbol, family in imports:
            has_hook |= symbol.startswith(("_MSHook", "_LHHook", "_LBHook"))
            names = [name for _, name in deps if Path(name).name.removesuffix(".dylib") == family]
            target = targets.get(names[0]) if len(names) == 1 else None
            if target == helix and target != ellekit and symbol in exports:
                provider = "Helix (direct)" if names[0] == str(HELIX) else "Helix (installed alias)"
                if symbol == "_MSHookFunction":
                    passed = False
                    provider += " (unsupported in Helix 0.5)"
            else:
                passed = False
                provider = "ElleKit" if target == ellekit else "unverified"
            details.append(f"{image.name}: {symbol} via {', '.join(names) or 'unknown library'} -> {provider}")
        if file_identity(image) != before:
            passed = False
            details.append(f"{image.name}: installed image changed during inspection")

    if not has_hook:
        details.append("no static hooking function imported" if has_imports else
                       "no static hook import; dynamic provider unverified")
    return passed and has_hook, details


def audit_image(image, reports, exports, live=None):
    identity = file_identity(image)
    headers = llvm("llvm-otool-16", ["-l"], image)
    uuid = re.search(r"\bcmd LC_UUID\s+cmdsize \d+\s+uuid (\S+)", headers)
    if not uuid:
        return False, "missing arm64 image UUID"
    attempts = recorded_attempts(reports, image, uuid[1].lower(), identity, LOADER.resolve())
    passed, details = load_summary(attempts, live)
    bound, bindings = audit_bindings(image, headers, exports)
    if file_identity(image) != identity:
        return False, "installed image changed during inspection"
    return passed and bound, ", ".join([*details, *bindings])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--live", action="store_true",
                        help="require matching PID, executable, start time and boot for every visible target")
    args = parser.parse_args()
    # dpkg records rootless paths under /var/jb, even though that directory
    # itself is a symlink into Preboot. Check the final image's package owner.
    root = Path("/var/jb")
    installed = root / LOADER.resolve(strict=True).relative_to(root.resolve())
    owner = subprocess.check_output(["dpkg-query", "-S", installed], text=True).strip()
    if owner != f"com.davghz.helix: {installed}":
        raise ValueError(f"loader ownership unverified: {owner}")
    flights, rejected, skipped = scan(STATE)
    print("Checking recorded returns and installed arm64 hook imports in entries and their required dependencies.")
    print(f"GUI journal: {len(flights)} launches, {rejected} rejected, {skipped} unframed bytes")
    reports = [describe(f) for f in flights.values()]
    live = live_processes({r["manifest"]["executablePath"] for r in reports}) if args.live else None
    exports = set(llvm("llvm-nm-16", ["-gUj"], HELIX).splitlines())
    images = {p.resolve() for root in TWEAK_DIRS if root.is_dir()
              for p in root.iterdir() if p.suffix == ".dylib"}
    if not images:
        print("FAIL no installed tweak images found")
        return 1
    passed = not rejected and not skipped
    for image in sorted(images):
        ok, detail = audit_image(image, reports, exports, live)
        print(f"{'PASS' if ok else 'FAIL'} {image.name}: {detail}")
        passed = passed and ok
    return 0 if passed else 1


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, KeyError, AttributeError, RuntimeError, subprocess.CalledProcessError) as exc:
        sys.exit(f"FAIL provider evidence unavailable: {exc}")
