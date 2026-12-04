#!/var/jb/usr/bin/python3
"""Preflight regression tests — no installs, no respring, no /var/jb writes.

Asserts both directions: the checker must FAIL on real ownership conflicts and
must PASS on the things that only look like conflicts (directories, a package's
own files, unrelated paths). Also asserts the checker is genuinely read-only by
hashing the substrate framework file before and after a full run.
"""
from __future__ import annotations

import hashlib
import json
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
HELIX = os.path.dirname(HERE)
CHECK = os.path.join(HELIX, "helix_preflight.py")
FIX = os.path.join(HERE, "fixtures")
CACHE = "/var/jb/var/cache/apt/archives/ellekit_1.2_iphoneos-arm64.deb"
SUBSTRATE = "/var/jb/Library/Frameworks/CydiaSubstrate.framework/CydiaSubstrate"

results = []


def run(*args):
    r = subprocess.run([sys.executable, CHECK, *args, "--json"],
                       capture_output=True, text=True, timeout=120)
    try:
        data = json.loads(r.stdout)
    except Exception:
        data = None
    return r.returncode, data, r.stdout, r.stderr


def check(name, cond, detail=""):
    results.append((name, bool(cond), detail))
    print(("  ok   " if cond else "  FAIL ") + name + (f" — {detail}" if detail else ""))


def sha(path):
    h = hashlib.sha256()
    with open(path, "rb") as fh:
        for chunk in iter(lambda: fh.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def main():
    print("preflight tests")

    # ── installed-state report works and names the real owner
    rc, rep, out, err = run("--installed")
    check("--installed exits 0", rc == 0, f"rc={rc} {err.strip()[:80]}")
    check("--installed names helix as substrate owner",
          "com.davghz.helix" in out)
    check("--installed reports loader missing (truth on this device)",
          "MISSING" in out)

    # ── the real Stella case: ElleKit 1.2 vs installed Helix
    if os.path.isfile(CACHE):
        before = sha(SUBSTRATE) if os.path.exists(SUBSTRATE) else None
        rc, rep, out, err = run(CACHE)
        check("ellekit 1.2 -> FAIL (blocking collision)", rc == 1, f"rc={rc}")
        check("ellekit 1.2 collision is the substrate path",
              rep and rep["blocking_collisions"] and
              rep["blocking_collisions"][0]["path"].endswith(
                  "CydiaSubstrate.framework/CydiaSubstrate"))
        check("ellekit 1.2 collision names installed owner",
              rep and "com.davghz.helix" in
              rep["blocking_collisions"][0]["installed_owners"])
        check("ellekit 1.2 flagged as symlink-vs-file type clash",
              rep and len(rep["type_clashes"]) == 1,
              json.dumps(rep["type_clashes"][0]["candidate_kind"]) if rep and rep["type_clashes"] else "none")
        check("ellekit 1.2 candidate is symlink to libellekit",
              rep and rep["blocking_collisions"][0]["candidate_target"] ==
              "/var/jb/usr/lib/libellekit.dylib")
        after = sha(SUBSTRATE) if os.path.exists(SUBSTRATE) else None
        check("substrate framework file unchanged by the check",
              before == after, "sha256 identical" if before == after else "CHANGED")
    else:
        check("ellekit 1.2 in apt cache", False, "missing " + CACHE)

    # ── own package: must not conflict with itself
    own = [p for p in os.listdir(HELIX) if p.startswith("com.davghz.helix")
           and p.endswith(".deb")]
    if own:
        rc, rep, out, err = run(os.path.join(HELIX, own[0]))
        check("helix's own deb -> PASS (no self-conflict)", rc == 0, f"rc={rc}")
        check("helix's own deb paths counted as same-package",
              rep and len(rep["same_package_paths"]) == 2,
              str(len(rep["same_package_paths"])) if rep else "?")
    else:
        check("helix deb present", False)

    # ── fixture: unrelated path must pass
    rc, rep, out, err = run(os.path.join(FIX, "test.clean_0.0.1_iphoneos-arm64.deb"))
    check("unrelated fixture -> PASS", rc == 0, f"rc={rc}")
    check("unrelated fixture has zero collisions",
          rep and rep["blocking_collisions"] == [])

    # ── fixture: regular file on the substrate path must fail as type clash
    rc, rep, out, err = run(os.path.join(FIX, "test.fileclaim_0.0.1_iphoneos-arm64.deb"))
    check("file-claim fixture -> FAIL", rc == 1, f"rc={rc}")

    # ── fixture: symlink on the substrate path = ElleKit shape must fail
    rc, rep, out, err = run(os.path.join(FIX, "test.symlinkclaim_0.0.1_iphoneos-arm64.deb"))
    check("symlink-claim fixture -> FAIL", rc == 1, f"rc={rc}")
    check("symlink-claim fixture matches ellekit semantics",
          rep and rep["blocking_collisions"][0]["candidate_kind"] == "symlink")

    # ── directories are shared, never a conflict
    rc, rep, out, err = run(os.path.join(FIX, "test.loader_0.0.1_iphoneos-arm64.deb"))
    check("fixture sharing many parent dirs adds no dir collisions", rc == 0, f"rc={rc}")
    check("candidate dirs excluded from collision scan",
          rep and rep["candidate"]["dir_count"] > 0 and rep["blocking_collisions"] == [])

    # ── warnings are warnings, not failures
    check("missing loader is a warning not a failure",
          rep is not None and any("loader" in w for w in rep["warnings"]))

    # ── usage error path
    r = subprocess.run([sys.executable, CHECK], capture_output=True, text=True)
    check("no args -> exit 2 (usage)", r.returncode == 2, f"rc={r.returncode}")

    r = subprocess.run([sys.executable, CHECK, "/nope/missing.deb"],
                       capture_output=True, text=True)
    check("missing candidate -> exit 2", r.returncode == 2, f"rc={r.returncode}")

    passed = sum(1 for _, ok, _ in results if ok)
    total = len(results)
    print(f"\n{passed}/{total} assertions passed")
    failed = [n for n, ok, _ in results if not ok]
    if failed:
        print("FAILED: " + "; ".join(failed))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
