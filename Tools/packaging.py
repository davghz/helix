#!/var/jb/usr/bin/python3
"""Package variants, ABI-path takeover and export policy for build.py.

coexist (default): Helix owns the system tweak loader only. ElleKit keeps
    CydiaSubstrate/libsubstrate/libhooker/libblackjack. TweakLoader.dylib is
    taken with dpkg-divert (preinst/postrm), not Replaces, so ElleKit upgrades
    keep working and removing Helix puts ElleKit's loader back.
replace: Helix provides every substrate ABI path, Provides mobilesubstrate and
    org.coolstar.libhooker, and Conflicts/Replaces ellekit. Dopamine's
    rootlesshooks.dylib binds MSHookFunction through CydiaSubstrate, so this
    variant refuses to build unless MSHookFunction really hooks, gated by the
    explicit REPLACE_READY/HX_REPLACE_READY=1 switch.
"""
from fnmatch import fnmatchcase
import os
from pathlib import Path
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[1]
VARIANTS = ("coexist", "replace")
EXPORTS_FILE = "Sources/Helix.exports"
EXPORTS_LINK = [f"-Wl,-exported_symbols_list,{EXPORTS_FILE}"]
SCRIPTS = ("preinst", "postinst", "prerm", "postrm")
NM = "/var/jb/usr/lib/llvm-16/bin/llvm-nm"

# The hooking engine ships a real MSHookFunction (G1), so the replace variant
# is allowed to take over the substrate ABI paths.
REPLACE_READY = True

FRAMEWORK_BINARY = "/var/jb/Library/Frameworks/Helix.framework/Helix"
LOADER_BINARY = "/var/jb/usr/lib/TweakLoader.dylib"
# Paths the replace variant owns, as symlinks to the Helix binaries.
REPLACE_LINKS = {
    "var/jb/Library/Frameworks/CydiaSubstrate.framework/CydiaSubstrate": FRAMEWORK_BINARY,
    "var/jb/usr/lib/libsubstrate.dylib": FRAMEWORK_BINARY,
    "var/jb/usr/lib/libhooker.dylib": FRAMEWORK_BINARY,
    "var/jb/usr/lib/libblackjack.dylib": FRAMEWORK_BINARY,
    "var/jb/usr/lib/TweakInject.dylib": LOADER_BINARY,
    "var/jb/Library/MobileSubstrate/DynamicLibraries": "/var/jb/usr/lib/TweakInject",
}
REPLACE_DIRS = ("var/jb/usr/lib/TweakInject",)


def export_patterns():
    lines = (ROOT / EXPORTS_FILE).read_text().splitlines()
    return [s for line in lines if (s := line.strip()) and not s.startswith("#")]


def check_exports(dylib):
    """The framework may export only the public ABI families."""
    symbols = subprocess.check_output([NM, "-gjU", str(dylib)], text=True).split()
    patterns = export_patterns()
    extra = sorted(s for s in symbols if not any(fnmatchcase(s, p) for p in patterns))
    if extra:
        raise ValueError(f"framework exports internal symbols: {', '.join(extra[:20])}")
    print(f"  exports: {len(symbols)} public symbols, no internals")


def control_for(variant):
    return ROOT / "Layout/DEBIAN" / variant / "control"


def control_fields(variant):
    fields = {}
    for line in control_for(variant).read_text().splitlines():
        name, marker, value = line.partition(":")
        if marker:
            fields[name.strip()] = value.strip()
    return fields


def replace_gate():
    """Refuse the replace variant unless the readiness switch is set. Helix owns
    CydiaSubstrate here (rootlesshooks binds MSHookFunction through it), so this
    only builds once MSHookFunction is real - which it is (G1 shipped)."""
    if not (REPLACE_READY or os.environ.get("HX_REPLACE_READY") == "1"):
        raise SystemExit("replace variant is gated: set REPLACE_READY in "
                         "Tools/packaging.py or HX_REPLACE_READY=1.")


def stage_variant(stage, variant, framework):
    if variant not in VARIANTS:
        raise ValueError(f"unknown variant {variant}")
    if variant == "replace":
        replace_gate()
        for relative in REPLACE_DIRS:
            (stage / relative).mkdir(parents=True, exist_ok=True)
        for relative, target in REPLACE_LINKS.items():
            link = stage / relative
            link.parent.mkdir(parents=True, exist_ok=True)
            link.symlink_to(target)
    debian = stage / "DEBIAN"
    debian.mkdir(exist_ok=True)
    shutil.copyfile(control_for(variant), debian / "control")
    (debian / "control").chmod(0o644)
    for name in SCRIPTS:
        source = ROOT / "Layout/DEBIAN" / variant / name
        if source.exists():
            shutil.copyfile(source, debian / name)
            (debian / name).chmod(0o755)
    return control_fields(variant)
