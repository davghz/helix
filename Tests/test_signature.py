#!/var/jb/usr/bin/python3
"""Exercise the real dyld signature failure through the explicit loader API."""
import os
from pathlib import Path
import plistlib
import shutil
import struct
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from build import LOADER_LIBS, LOADER_SOURCES
from Tools.build_tools import CC, compile_signed
from test_loader import check


def test_signature(work):
    state = work / "state"
    tweaks = work / "tweaks"
    tweaks.mkdir()
    env = dict(os.environ, HX_DISABLE="1", TMPDIR=str(work), CLANG_MODULE_CACHE_PATH=str(work))
    settings = {"HX_STATE_DIR": state, "HX_LOG_DIR": state, "HX_LOG_PATH": state / "loader.log",
                "HX_SAFE_MODE_FLAG": work / "safe", "HX_MANUAL_SAFE_FLAG": work / "manual",
                "HX_AUTO_SAFE_FLAG": work / "auto", "HX_ELLEKIT_SAFE_FLAG": work / ".eksafemode"}
    flags = [f'-D{key}="{value}"' for key, value in settings.items()]
    host = work / "SignatureHost"
    compile_signed(host, ["-Werror", *flags, f"-DHX_PACKAGE_OWNER={os.getuid()}",
                          "Tests/HXTransactionHost.c", *LOADER_SOURCES, *LOADER_LIBS])
    phrase = "code signature in {}'/Package/Unsigned.dylib' not valid for use in process: "
    unsigned = "mapped file has no cdhash, completely unsigned? Code has to be at least ad-hoc signed."
    for uuid in ("", "<00112233-4455-6677-8899-AABBCCDDEEFF> "):
        why = subprocess.check_output([host, "diagnose", phrase.format(uuid) + unsigned], env=env, text=True)
        check("bare dyld diagnostic names Unsigned.dylib " + ("with" if uuid else "without") + " a build UUID",
              why.strip() == "Missing or invalid code signature. Ad-hoc sign Unsigned.dylib")
    policy = phrase.format("") + "mapping process and mapped file have different Team IDs"
    why = subprocess.check_output([host, "diagnose", policy], env=env, text=True)
    check("different Team IDs do not produce an ad-hoc signing instruction", why.strip() == "generic dlopen failure")
    passive = ["-dynamiclib", "-DHX_FIXTURE_PASSIVE", "Tests/FlightFixture.c"]
    fixture = tweaks / "Unsigned.dylib"
    filter_plist = plistlib.dumps({"Filter": {"Executables": [host.name]}})
    plist = fixture.with_suffix(".plist")
    plist.write_bytes(filter_plist)
    subprocess.run(CC + passive + ["-Wl,-no_adhoc_codesign", "-install_name",
                   "@loader_path/Unsigned.dylib", "-o", fixture], env=env, cwd=ROOT, check=True)
    headers = subprocess.check_output(["/var/jb/usr/lib/llvm-16/bin/llvm-objdump", "--macho",
                                      "--private-headers", fixture], env=env, text=True)
    check("fixture is MH_DYLIB and contains zero LC_CODE_SIGNATURE commands",
          "DYLIB" in headers and "LC_CODE_SIGNATURE" not in headers)

    def run():
        if state.exists():
            shutil.rmtree(state)
        result = subprocess.check_output([host, "run", tweaks, host.name], env=env, text=True)
        print(result, end="")
        launch, = (state / "v3/flights").iterdir()
        wire = (launch / "flight.bin").read_bytes()
        phase = struct.unpack_from("<I", wire, 16)[0]
        code = struct.unpack_from("<i", wire, 120)[0]
        raw, = launch.glob("*.error")
        return result, phase, code, raw.read_bytes(), (state / "loader.log").read_text()

    def verify_unsigned(candidate):
        result, phase, code, raw, log = run()
        check(f"{candidate}: dyld rejected the unsigned image with a missing cdhash", b"no cdhash" in raw)
        start = raw.index(b"no cdhash")
        print("dyld: " + raw[start:].split(b")", 1)[0].decode("utf-8", errors="replace"))
        check(f"{candidate}: FAILED retains the signature reason in the wire result",
              (phase, code) == (4, 9))
        explanation = "Missing or invalid code signature. Ad-hoc sign Unsigned.dylib"
        check(f"{candidate}: report and log name the unsigned image and the fix",
              "loaded=0 failed=1 code=9" in result and explanation in result and
              f"code=9 result={explanation}" in log)

    verify_unsigned(fixture.name)

    # A signed parent can also fail because its dependency lacks a signature.
    plist.unlink()
    parent = tweaks / "SignedParent.dylib"
    parent.with_suffix(".plist").write_bytes(filter_plist)
    compile_signed(parent, [*passive, "-Xlinker", "-needed_library", "-Xlinker", str(fixture)])
    verify_unsigned(parent.name)

    fixture.unlink()
    result, phase, code, raw, log = run()
    check("a missing dependency keeps generic dlopen code 4 and wire result -1",
          "loaded=0 failed=1 code=4" in result and (phase, code) == (4, -1) and
          b"Unsigned.dylib" in raw and "Ad-hoc sign" not in log)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=ROOT) as temp:
        test_signature(Path(temp))
