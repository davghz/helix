#!/var/jb/usr/bin/python3
"""Shared on-device build settings for the tools, package and fixture host."""
from pathlib import Path
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / "Tools"
CC = ["/var/jb/usr/bin/clang-16", "-isysroot", "/var/jb/usr/share/SDKs/iPhoneOS.sdk",
      "-fuse-ld=/var/jb/usr/bin/ld64", "-target", "arm64-apple-ios15.0",
      "-O2", "-Wall", "-ISources"]
STORE = ["Sources/HelixCompat.c", "Sources/HelixGenome.c", "Sources/HelixStore.c"]
# Inline hooking engine linked into Helix.framework (and the API test fixtures).
HOOK = ["Sources/HXHookArm64.c", "Sources/HXHookPatch.c", "Sources/HXHook.c",
        "Sources/HXHookSymbols.c", "Sources/HXHookRebind.c"]
FLIGHT = STORE + ["Sources/HelixFlight.c"]
PREFS = ["Sources/HelixPreferences.c", "-framework", "CoreFoundation"]
# hx_attrib: legacy flight sweep plus v3 journal crash attribution.
ATTRIB = ["Tools/hx_attrib.c", "Sources/HXAttribute.m", *FLIGHT, *PREFS, "-framework", "Foundation"]
# PreferenceLoader (or the fixture host) supplies the pane's superclass.
PANE_HOST_SYMBOLS = ["-Wl,-U,_OBJC_CLASS_$_PSListController",
                     "-Wl,-U,_OBJC_METACLASS_$_PSListController"]


def compile_signed(output, args):
    # Keep intermediate objects and module caches in the working copy.
    with tempfile.TemporaryDirectory(dir=ROOT) as temp:
        env = dict(os.environ, TMPDIR=temp, CLANG_MODULE_CACHE_PATH=temp)
        subprocess.run(CC + args + ["-o", str(output)], cwd=ROOT, env=env, check=True)
        subprocess.run(["/var/jb/usr/bin/ldid", "-S", "-Cadhoc", str(output)], env=env, check=True)


def build_tools():
    compile_signed(TOOLS / "hx_attrib", ATTRIB)
    compile_signed(TOOLS / "hx_state", ["Tools/hx_state.m", *STORE, "-framework", "Foundation"])


if __name__ == "__main__":
    build_tools()
