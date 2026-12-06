#!/var/jb/usr/bin/python3
"""Run both packages' maintainer scripts against a private DPKG_ROOT.

The real dpkg-divert runs with DPKG_ROOT/DPKG_ADMINDIR pointing at a temporary
tree, and launchctl is a recording stub, so nothing on the device changes:
no install, no launchd call, no write outside the temporary directory.
"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
DEBIAN = ROOT / "Layout/DEBIAN"
PKG = "com.davghz.helix"
LOADER = "/var/jb/usr/lib/TweakLoader.dylib"
INJECTOR = "/var/jb/usr/lib/ellekit/libinjector.dylib"
FAKE_LAUNCHCTL = """#!/var/jb/usr/bin/bash
echo "$*" >> "$HX_FAKE_LAUNCHD/calls"
case "$1" in
print) [ -f "$HX_FAKE_LAUNCHD/loaded" ] ;;
bootstrap|load) [ -z "$HX_FAKE_FAIL" ] || exit 5; touch "$HX_FAKE_LAUNCHD/loaded" ;;
bootout|unload) rm -f "$HX_FAKE_LAUNCHD/loaded" ;;
esac
"""


def check(label, condition):
    print(("PASS " if condition else "FAIL ") + label, flush=True)
    if not condition:
        raise AssertionError(label)


class Sandbox:
    def __init__(self, work):
        self.root = work / "root"
        self.admin = work / "admin"
        self.launchd = work / "launchd"
        bindir = work / "bin"
        for d in (self.root / "var/jb/usr/lib/ellekit", self.admin / "updates", self.launchd, bindir,
                  self.root / "var/jb/Library/LaunchDaemons"):
            d.mkdir(parents=True)
        (self.admin / "diversions").touch()
        (self.admin / "status").touch()
        (self.root / INJECTOR.lstrip("/")).write_text("ellekit injector")
        (self.root / "var/jb/Library/LaunchDaemons/com.davghz.helix.attrib.plist").write_text("plist")
        launchctl = bindir / "launchctl"
        launchctl.write_text(FAKE_LAUNCHCTL)
        launchctl.chmod(0o755)
        self.env = dict(os.environ, DPKG_ROOT=str(self.root), DPKG_ADMINDIR=str(self.admin),
                        HX_FAKE_LAUNCHD=str(self.launchd), PATH=f"{bindir}:{os.environ['PATH']}")

    def path(self, absolute):
        return self.root / absolute.lstrip("/")

    def script(self, variant, name, *args, **extra):
        result = subprocess.run(["/var/jb/usr/bin/bash", str(DEBIAN / variant / name), *args],
                                env=dict(self.env, **extra), capture_output=True, text=True, timeout=60)
        return result

    def owner(self):
        return subprocess.run(["dpkg-divert", "--listpackage", LOADER], env=self.env,
                              capture_output=True, text=True).stdout.strip()

    def calls(self):
        log = self.launchd / "calls"
        calls = log.read_text().splitlines() if log.exists() else []
        log.unlink(missing_ok=True)
        return [c.split()[0] for c in calls]


def main(work):
    # Fresh coexist install over ElleKit's own link.
    box = Sandbox(work / "fresh")
    loader, diverted = box.path(LOADER), box.path(LOADER + ".ellekit")
    loader.symlink_to(INJECTOR)
    first = box.script("coexist", "preinst", "install")
    again = box.script("coexist", "preinst", "install")
    check("coexist preinst diverts ElleKit's TweakLoader link aside, idempotently",
          first.returncode == again.returncode == 0 and box.owner() == PKG and not os.path.lexists(loader)
          and os.readlink(diverted) == INJECTOR)
    loader.write_text("helix loader")  # dpkg unpacks Helix's file
    loader.unlink()                    # dpkg removes it on `remove`
    removed = box.script("coexist", "postrm", "remove")
    check("coexist postrm remove restores ElleKit's loader and drops the diversion",
          removed.returncode == 0 and box.owner() == "" and os.readlink(loader) == INJECTOR
          and not os.path.lexists(diverted))

    # Upgrade from 0.5.1, which took the path with Replaces (a real file, no ElleKit link).
    box = Sandbox(work / "upgrade")
    loader, diverted = box.path(LOADER), box.path(LOADER + ".ellekit")
    loader.write_text("helix 0.5.1 loader")
    upgraded = box.script("coexist", "preinst", "upgrade", "0.5.1")
    check("upgrade from 0.5.1 registers the diversion without moving Helix's own loader",
          upgraded.returncode == 0 and box.owner() == PKG and loader.read_text() == "helix 0.5.1 loader"
          and not os.path.lexists(diverted))
    loader.unlink()
    removed = box.script("coexist", "postrm", "remove")
    check("removing it later recreates ElleKit's loader link even though ElleKit no longer lists it",
          removed.returncode == 0 and box.owner() == "" and os.readlink(loader) == INJECTOR)

    # Coexist -> replace and a rolled-back replace upgrade.
    box = Sandbox(work / "replace")
    loader, diverted = box.path(LOADER), box.path(LOADER + ".ellekit")
    loader.symlink_to(INJECTOR)
    box.script("coexist", "preinst", "install")
    loader.write_text("helix loader")
    switched = box.script("replace", "preinst", "upgrade", "0.5.2")
    check("replace preinst removes the coexist diversion and ElleKit's diverted link",
          switched.returncode == 0 and box.owner() == "" and not os.path.lexists(diverted)
          and loader.read_text() == "helix loader")
    rolled = box.script("replace", "postrm", "abort-upgrade", "0.5.2")
    check("a rolled-back coexist -> replace upgrade restores the diversion",
          rolled.returncode == 0 and box.owner() == PKG)

    # Activation: idempotent, never fails the install.
    box = Sandbox(work / "launchd")
    for variant in ("coexist", "replace"):
        (box.launchd / "loaded").unlink(missing_ok=True)
        one = box.script(variant, "postinst", "configure")
        first_calls = box.calls()
        two = box.script(variant, "postinst", "configure", "0.5.2")
        second_calls = box.calls()
        check(f"{variant} postinst bootstraps once, then reloads with bootout + bootstrap",
              one.returncode == two.returncode == 0 and first_calls == ["print", "bootstrap"] and
              second_calls[:2] == ["print", "bootout"] and second_calls[-1] == "bootstrap" and
              (box.launchd / "loaded").exists())
        (box.launchd / "loaded").unlink()
        failed = box.script(variant, "postinst", "configure", HX_FAKE_FAIL="1")
        check(f"{variant} postinst survives launchctl failure with a notice",
              failed.returncode == 0 and "next userspace reboot" in failed.stdout and
              box.calls() == ["print", "bootstrap", "load"])
        upgrade = box.script(variant, "prerm", "upgrade", "0.5.3")
        upgrade_calls = box.calls()
        remove = box.script(variant, "prerm", "remove")
        check(f"{variant} prerm boots the job out on remove only",
              upgrade.returncode == remove.returncode == 0 and upgrade_calls == [] and
              box.calls() == ["bootout"])


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=ROOT) as tmp:
        main(Path(tmp))
