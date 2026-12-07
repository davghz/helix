#!/var/jb/usr/bin/python3
"""Build and sign the private Helix framework, then package it for rootless iOS."""
from pathlib import Path
import argparse
import os
import shutil
import struct
import subprocess
import tempfile
from Tools.build_tools import compile_signed, build_tools, STORE, HOOK, PREFS, PANE_HOST_SYMBOLS
from Tools.packaging import (EXPORTS_LINK, SCRIPTS, VARIANTS, check_exports, control_fields,
                             stage_variant)


ROOT = Path(__file__).resolve().parent
FRAMEWORK = Path("Library/Frameworks/Helix.framework")
INSTALL_NAME = f"/var/jb/{FRAMEWORK}/Helix"
SOURCES = ["Sources/HelixSubstrate.c", "Sources/HelixLibhooker.c", *HOOK, *STORE]
DEVICE_SDK = Path("/var/jb/usr/share/SDKs/iPhoneOS.sdk")
EXPORTS = {"_MSHookFunction", "_MSHookMemory", "_MSHookMessage", "_MSHookMessageEx",
           "_MSHookClassPair", "_MSGetImageByName", "_MSCloseImage", "_MSFindSymbol",
           "_LHStrError", "_LHOpenImage", "_LHCloseImage", "_LHFindSymbols",
           "_LHHookFunctions", "_LHPatchMemory", "_LHExecMemory", "_LBHookMessage",
           "_HXHookFunction", "_HXHookSetThreadSafety", "_HXHookLastError",
           "_HXHookMemoryRaw", "_HXHookMemoryRawFallback", "_HXRebindSymbols", "_hx_apply_interpose"}
# The hooking engine's internals (hx_*) are hidden; only the listed ones may be exported.
HIDDEN_PREFIX = "_hx_"

# Both the package and the constructorless test host use the same runtime.
LOADER_SOURCES = ["Sources/HelixLoader.c", "Sources/HXFilter.c", "Sources/HXValidate.c",
                  "Sources/HXDiscover.c", "Sources/HXLoad.c", "Sources/HXJournal.c",
                  "Sources/HXLog.c", "Sources/HelixStore.c", "Sources/HelixGenome.c"]
LOADER_LIBS = ["-framework", "CoreFoundation", "-lobjc"]
LOADER_NAME = "TweakLoader.dylib"
LOADER_PATH = Path("usr/lib") / LOADER_NAME
LOADER_INSTALL_NAME = f"/var/jb/{LOADER_PATH}"
LOADER_EXPORTS = {"_HXLoaderRun", "_HXLoaderRunDefaults", "_HXLoaderVersion",
                  "_HXLoaderPrepareV1", "_HXLoaderCommitV1", "_HXLoaderPlanFreeV1"}


def build_loader(dylib):
    """Compile the loader as its own dylib. -DHX_WITH_CONSTRUCTOR arms it: being
    inserted by the dyld hook is the trigger, nothing calls it."""
    compile_signed(dylib, ["-dynamiclib", "-fvisibility=hidden", "-Wl,-dead_strip", "-DHX_WITH_CONSTRUCTOR",
                           *LOADER_SOURCES, *LOADER_LIBS,
                           "-install_name", LOADER_INSTALL_NAME])
    output = subprocess.check_output(
        ["/var/jb/usr/lib/llvm-16/bin/llvm-nm", "-gjU", dylib], text=True)
    missing = LOADER_EXPORTS.difference(output.splitlines())
    if missing:
        raise ValueError(f"loader missing exports: {', '.join(sorted(missing))}")
    # A loader without an init section never runs. This is the exact defect that
    # made HermesPresence inert, so assert it instead of assuming it.
    sections = subprocess.check_output(
        ["/var/jb/usr/lib/llvm-16/bin/llvm-objdump", "--macho", "--section-headers",
         dylib], text=True)
    if "init_offsets" not in sections and "mod_init" not in sections:
        raise ValueError("loader has no initializer section - it would never run")
    print(f"  loader: {LOADER_PATH} ({dylib.stat().st_size} bytes, constructor armed)")


def build(dylib):
    compile_signed(dylib, ["-dynamiclib", *SOURCES, "-framework", "Foundation", "-lobjc",
                           "-install_name", INSTALL_NAME, *EXPORTS_LINK])
    verify(dylib)
    check_exports(dylib)


def verify(dylib):
    data = dylib.read_bytes()
    magic, cpu, _, kind, count = struct.unpack_from("<IiiII", data)
    if (magic, cpu, kind) != (0xFEEDFACF, 0x0100000C, 6):
        raise ValueError("expected an arm64 dylib")
    offset = 32
    names = []
    for _ in range(count):
        command, size = struct.unpack_from("<II", data, offset)
        if command == 0xD:  # LC_ID_DYLIB
            name_offset, = struct.unpack_from("<I", data, offset + 8)
            names.append(data[offset + name_offset:offset + size].split(b"\0", 1)[0].decode())
        offset += size
    if names != [INSTALL_NAME]:
        raise ValueError(f"unexpected install name: {names}")
    print(f"  install_name: {INSTALL_NAME}")

    output = subprocess.check_output(["/var/jb/usr/lib/llvm-16/bin/llvm-nm", "-gjU", dylib],
                                     text=True)
    missing = EXPORTS.difference(output.splitlines())
    if missing:
        raise ValueError(f"missing exported symbols: {', '.join(sorted(missing))}")
    leaked = [s for s in output.splitlines() if s.startswith(HIDDEN_PREFIX) and s not in EXPORTS]
    if leaked:
        raise ValueError(f"hook engine internals exported: {', '.join(leaked)}")
    print(f"  exported: {', '.join(sorted(EXPORTS))}")


def package(output_dir=None, variant="coexist"):
    fields = control_fields(variant)
    deb_name = "{Package}_{Version}_{Architecture}.deb".format(**fields)
    packages = output_dir or ROOT / "packages"
    packages.mkdir(exist_ok=True, parents=True)
    with tempfile.TemporaryDirectory(dir=ROOT) as work:
        work = Path(work)
        stage = work / "stage"
        framework = stage / "var/jb" / FRAMEWORK
        framework.mkdir(parents=True)
        dylib = framework / "Helix"
        build(dylib)

        shutil.copyfile(ROOT / "Layout" / FRAMEWORK / "Info.plist", framework / "Info.plist")

        loader = stage / "var/jb" / LOADER_PATH
        loader.parent.mkdir(parents=True, exist_ok=True)
        build_loader(loader)

        build_tools()
        bindir = stage / "var/jb/usr/bin"
        bindir.mkdir(parents=True)
        tools = [bindir / name for name in ("hx_state", "hx_attrib")]
        for tool in tools:
            shutil.copy2(ROOT / "Tools" / tool.name, tool)
        shutil.copytree(ROOT / "Layout/Library", stage / "var/jb/Library", dirs_exist_ok=True)
        bundle = stage / "var/jb/Library/PreferenceBundles/HelixPrefs.bundle"
        plist = ROOT / "Layout/Library/PreferenceLoader/Preferences/Helix/Helix.plist"
        shutil.copy2(plist, bundle / "Helix.plist")
        pane = bundle / "HelixPrefs"
        compile_signed(pane, ["-bundle", "-fobjc-arc", "Sources/HelixSettings.m", *STORE, *PREFS,
                              "-framework", "UIKit", "-framework", "Foundation",
                              *PANE_HOST_SYMBOLS])

        stage_variant(stage, variant, dylib)
        for directory, _, files in os.walk(stage):
            os.chmod(directory, 0o755)
            for name in files:
                path = Path(directory) / name
                if path.is_symlink():  # chmod would follow it to the build host's file
                    continue
                if path.parent.name == "DEBIAN":
                    path.chmod(0o755 if path.name in SCRIPTS else 0o644)
                    continue
                path.chmod(0o755 if path in (dylib, loader, pane, *tools) else 0o644)
        deb = work / deb_name
        subprocess.run(["dpkg-deb", "--root-owner-group", "-Zgzip", "--build", stage, deb],
                       env=dict(os.environ, TMPDIR=str(work)), check=True)
        if output_dir is None:
            mirror = work / "mirror.deb"
            shutil.copy2(deb, mirror)
            mirror.replace(ROOT / deb_name)
        deb.replace(packages / deb_name)
    print(f"  package: {packages / deb_name}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--output-dir", type=Path, help="write a single package in this directory")
    parser.add_argument("--variant", choices=VARIANTS, default="coexist",
                        help="coexist with ElleKit (default) or replace it (gated, see Tools/packaging.py)")
    args = parser.parse_args()
    package(args.output_dir, args.variant)
