#!/var/jb/usr/bin/python3
"""Inspect a staged Helix loader deb without installing or executing its payload."""
import argparse
import io
import os
from pathlib import Path
import plistlib
import re
import struct
import subprocess
import tarfile
import tempfile

ROOT = Path(__file__).resolve().parents[1]
LLVM = Path("/var/jb/usr/lib/llvm-16/bin")
FRAMEWORK = "/var/jb/Library/Frameworks/Helix.framework/Helix"
LOADER = "/var/jb/usr/lib/TweakLoader.dylib"
PANE = "/var/jb/Library/PreferenceBundles/HelixPrefs.bundle/HelixPrefs"
ATTRIB = "/var/jb/usr/bin/hx_attrib"
JOB_LABEL = "com.davghz.helix.attrib"
SIGNED = (FRAMEWORK, LOADER, PANE, "/var/jb/usr/bin/hx_state", ATTRIB)


def check(name, ok):
    print(("PASS " if ok else "FAIL ") + name, flush=True)
    if not ok:
        raise AssertionError(name)


def run(*args):
    return subprocess.check_output(args, text=True, stderr=subprocess.STDOUT)


def archive(deb, switch, work):
    data = subprocess.check_output(["/var/jb/usr/bin/dpkg-deb", switch, deb],
                                   env=dict(os.environ, TMPDIR=str(work)))
    return tarfile.open(fileobj=io.BytesIO(data), mode="r:")


def member_map(tar):
    return {"/" + entry.name.removeprefix("./"): entry for entry in tar}


def verify(deb, work):
    binaries = {}
    with archive(deb, "--fsys-tarfile", work) as tar:
        members = member_map(tar)
        for path in SIGNED:
            entry = members.get(path)
            check(f"archive contains root-owned 0755 executable {path}",
                  entry and entry.isfile() and (entry.mode, entry.uid, entry.gid) == (0o755, 0, 0))
            binary = work / Path(path).name
            binary.write_bytes(tar.extractfile(entry).read())
            binaries[path] = binary
        job_path = f"/var/jb/Library/LaunchDaemons/{JOB_LABEL}.plist"
        entry = members.get(job_path)
        check(f"archive contains root-owned 0644 launchd plist {job_path}",
              entry and entry.isfile() and (entry.mode, entry.uid, entry.gid) == (0o644, 0, 0))
        job = plistlib.loads(tar.extractfile(entry).read())
        check(f"{JOB_LABEL} runs packaged {ATTRIB} as mobile",
              job.get("Label") == JOB_LABEL and job.get("ProgramArguments") == [ATTRIB]
              and "Program" not in job and job.get("UserName") == "mobile" and ATTRIB in binaries)
        check("attribution job runs at load and every 60 seconds with HX_DISABLE=1",
              job.get("RunAtLoad") is True and job.get("StartInterval") == 60
              and job.get("EnvironmentVariables", {}).get("HX_DISABLE") == "1")

    for path, binary in binaries.items():
        signature = run("/var/jb/usr/bin/ldid", "-h", binary)
        check(f"embedded ad hoc signature and CDHash for {binary.name}",
              re.search(r"CodeDirectory .*\(adhoc\).*location=embedded", signature)
              and re.search(r"^CDHash=[0-9a-f]{40}$", signature, re.M))
        if path in (FRAMEWORK, LOADER):
            magic, cpu, _, kind = struct.unpack_from("<IiiI", binary.read_bytes())
            ids = run(LLVM / "llvm-objdump", "--macho", "--dylib-id", binary).splitlines()
            check(f"arm64 MH_DYLIB install name {path}",
                  (magic, cpu, kind) == (0xfeedfacf, 0x100000c, 6) and ids[1:] == [path])
    framework, loader = binaries[FRAMEWORK], binaries[LOADER]
    for binary, names in [
        (framework, ("MSHookFunction", "MSHookMemory", "MSHookMessageEx", "MSHookClassPair", "MSGetImageByName",
                     "MSCloseImage", "MSFindSymbol", "LHStrError", "LHOpenImage", "LHCloseImage", "LHFindSymbols",
                     "LHHookFunctions", "LHPatchMemory", "LHExecMemory", "HXHookFunction", "HXHookMemoryRaw",
                     "HXRebindSymbols", "hx_apply_interpose")),
        (loader, ("HXLoaderRun", "HXLoaderRunDefaults", "HXLoaderVersion",
                  "HXLoaderPrepareV1", "HXLoaderCommitV1", "HXLoaderPlanFreeV1")),
    ]:
        symbols = set(run(LLVM / "llvm-nm", "-gjU", binary).splitlines())
        check(f"{binary.name} exports " + ", ".join(names), all("_" + s in symbols for s in names))
    sections = run(LLVM / "llvm-objdump", "--macho", "--section-headers", loader)
    initializers = re.findall(r"^\s*\d+\s+(__mod_init_func|__init_offsets)\s+([0-9a-fA-F]+)\s",
                              sections, re.M)
    loader_symbols = set(run(LLVM / "llvm-nm", "-aj", loader).splitlines())
    check("production loader has one initializer and the hx_loader_boot symbol",
          len(initializers) == 1 and int(initializers[0][1], 16) ==
          (4 if initializers[0][0] == "__init_offsets" else 8)
          and "_hx_loader_boot" in loader_symbols and "_helix_boot" not in loader_symbols)
    policy = ("_hxGenomeShouldInject", "_hxGenomeEvolve")
    check("production loader excludes legacy eligibility and evolution symbols",
          not any(s.startswith(policy) for s in loader_symbols))
    # The loader never patches code. The framework does, but only through its
    # own raw mach_vm_protect trap: no libsystem protection wrappers, and the
    # engine's internals stay unexported.
    framework_symbols = set(run(LLVM / "llvm-nm", "-aj", framework).splitlines())
    framework_exports = set(run(LLVM / "llvm-nm", "-gjU", framework).splitlines())
    protect_calls = {"_vm_protect", "_mach_vm_protect", "_mprotect"}
    check("loader excludes inline patch helpers and page-protection calls",
          not (protect_calls | {"_hx_relocate", "_hx_patch_write", "_sys_icache_invalidate"}).intersection(loader_symbols))
    check("framework patches through its own trap and hides engine internals",
          not protect_calls.intersection(framework_symbols)
          and not {"_hx_relocate", "_hx_patch_write", "_hx_hook_function", "_hx_plan_hook"}.intersection(framework_exports))

    with archive(deb, "--ctrl-tarfile", work) as tar:
        postinst = member_map(tar).get("/postinst")
        lines = tar.extractfile(postinst).read().decode("ascii").splitlines() if postinst else []
        commands = [s for line in lines if (s := line.strip()) and not s.startswith("#")]
        check("package configuration has no activation or restart command",
              not postinst or (lines[:1] == ["#!/var/jb/usr/bin/bash"] and commands in ([], ["exit 0"])))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("deb", type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(dir=ROOT) as temp:
        verify(args.deb.resolve(strict=True), Path(temp))
