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
import sys
import tarfile
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from Tools.packaging import REPLACE_LINKS, SCRIPTS, check_exports, stage_variant
import Tools.packaging as packaging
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


def check_exported(binary):
    try:
        check_exports(binary)
        return True
    except ValueError as error:
        print(error)
        return False


def verify_replace_stage(work):
    """Stage the replace variant without its MSHookFunction gate (no deb is
    built) to check the ABI takeover layout, then check the gate refuses."""
    stage = work / "replace-stage"
    stage.mkdir()
    real_gate = packaging.replace_gate
    packaging.replace_gate = lambda framework: None
    try:
        fields = stage_variant(stage, "replace", None)
    finally:
        packaging.replace_gate = real_gate
    links = {rel: os.readlink(stage / rel) for rel in REPLACE_LINKS if (stage / rel).is_symlink()}
    check("replace stage links CydiaSubstrate, libsubstrate, libhooker, libblackjack to Helix "
          "and TweakInject.dylib to TweakLoader",
          links == REPLACE_LINKS and (stage / "var/jb/usr/lib/TweakInject").is_dir() and
          fields["Version"].endswith("+replace"))
    env = dict(os.environ)
    env.pop("HX_REPLACE_READY", None)
    gated = subprocess.run([sys.executable, str(ROOT / "build.py"), "--variant", "replace",
                            "--output-dir", str(work / "gated")], capture_output=True, text=True,
                           env=env, cwd=ROOT, timeout=600)
    if packaging.REPLACE_READY:
        check("replace variant builds only after its gate proves MSHookFunction hooks and calls through",
              gated.returncode == 0 and "replace gate: hook=ok" in gated.stdout + gated.stderr and
              bool(list(work.glob("gated/*.deb"))))
    else:
        check("replace variant refuses to build while MSHookFunction is unproven",
              gated.returncode != 0 and "replace variant is gated" in gated.stdout + gated.stderr and
              not list(work.glob("gated/*.deb")))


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
        (framework, ("MSHookFunction", "MSHookMemory", "MSHookMessage", "MSHookMessageEx", "MSHookClassPair",
                     "MSGetImageByName", "MSCloseImage", "MSFindSymbol", "LHStrError", "LHOpenImage", "LHCloseImage",
                     "LHFindSymbols", "LHHookFunctions", "LHPatchMemory", "LHExecMemory", "LBHookMessage",
                     "HXHookFunction", "HXHookMemoryRaw", "HXRebindSymbols", "hx_apply_interpose")),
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

    check("framework exports only the public ABI families (Sources/Helix.exports)",
          check_exported(framework))
    with archive(deb, "--ctrl-tarfile", work) as tar:
        control = member_map(tar)
        fields = {}
        for line in tar.extractfile(control["/control"]).read().decode().splitlines():
            name, _, value = line.partition(":")
            fields[name.strip()] = value.strip()
        scripts = {name: tar.extractfile(control["/" + name]).read().decode("ascii")
                   for name in SCRIPTS if "/" + name in control}
        modes = {name: control["/" + name].mode for name in scripts}
    variant = "replace" if "+replace" in fields.get("Version", "") else "coexist"
    check(f"{variant}: all four maintainer scripts are bash and executable",
          set(scripts) == set(SCRIPTS) and all(m == 0o755 for m in modes.values()) and
          all(text.startswith("#!/var/jb/usr/bin/bash\n") for text in scripts.values()))
    # Commands only: drop comments and quoted messages such as "next userspace reboot".
    body = "\n".join(re.sub(r'"[^"]*"', '""', line) for text in scripts.values()
                     for line in text.splitlines() if not line.lstrip().startswith("#"))
    check(f"{variant}: no maintainer script restarts SpringBoard or userspace",
          not re.search(r"\b(killall|sbreload|ldrestart|reboot|userspace|kickstart|uicache)\b", body))
    check(f"{variant}: postinst bootstraps the attribution job idempotently and never fails",
          f"launchctl bootstrap system" in scripts["postinst"] and "bootout" in scripts["postinst"] and
          scripts["postinst"].rstrip().endswith("exit 0") and "set -e" not in scripts["postinst"])
    check(f"{variant}: prerm boots the job out only on remove/deconfigure",
          "remove|deconfigure)" in scripts["prerm"] and "bootout" in scripts["prerm"])
    if variant == "coexist":
        check("coexist: depends on ellekit, never Replaces/Conflicts/Provides it",
              "ellekit" in fields["Depends"] and not {"Replaces", "Conflicts", "Provides"} & set(fields))
        check("coexist: TweakLoader.dylib is diverted in preinst and restored in postrm",
              "dpkg-divert --package \"$PKG\" --add" in scripts["preinst"] and
              "--remove" in scripts["postrm"] and "libinjector.dylib" in scripts["postrm"])
    else:
        check("replace: Provides mobilesubstrate (= 99) and org.coolstar.libhooker (= 1.6.9)",
              fields.get("Provides") == "mobilesubstrate (= 99), org.coolstar.libhooker (= 1.6.9)")
        check("replace: Conflicts and Replaces ellekit, no Depends on it",
              "ellekit" in fields["Conflicts"] and "ellekit" in fields["Replaces"] and
              "ellekit" not in fields["Depends"])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("deb", type=Path)
    parser.add_argument("--replace-stage", action="store_true",
                        help="also stage the replace variant and check its build gate")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(dir=ROOT) as temp:
        verify(args.deb.resolve(strict=True), Path(temp))
        if args.replace_stage:
            verify_replace_stage(Path(temp))
