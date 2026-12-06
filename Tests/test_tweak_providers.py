"""Regression tests for the read-only installed tweak provider check."""

import ctypes
import os
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "Tools"))
import check_tweak_providers as check


class ProviderCheckTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.image = self.root / "Tweak.dylib"
        self.helix = self.root / "Helix"
        self.ellekit = self.root / "libellekit.dylib"
        self.loader = self.root / "TweakLoader.dylib"
        for path in (self.helix, self.ellekit, self.loader, self.image):
            path.touch()
        self.symbol = "_MSHookMessageEx"
        self.boot = "9550da41-340a-4b84-b70c-115255e95019"
        patcher = patch.multiple(check, HELIX=self.helix, ELLEKIT=self.ellekit, LOADER=self.loader)
        patcher.start()
        self.addCleanup(patcher.stop)

    def flight(self, phase="RETURNED", start=1, uuid="1234", image=None, loader=None):
        return {"manifest": {"loaderPath": str(loader or self.loader), "processStartUsec": start,
                             "pid": start, "bootUUID": self.boot, "executablePath": "/Applications/App",
                             "candidates": [{"accepted": True, "stem": self.image.stem,
                                             "uuid": uuid, "partnerPath": str(image or self.image),
                                             "identity": check.file_identity(self.image)}]},
                "acknowledgedEvents": [{"candidate": self.image.stem, "phase": phase}]}

    def audit(self, reports, deps=None, bindings=None, rpaths=None, live=None):
        headers = "cmd LC_UUID\ncmdsize 24\nuuid 1234\n"
        for name in [str(self.helix)] if deps is None else deps:
            headers += f"cmd LC_LOAD_DYLIB\ncmdsize 80\nname {name} (offset 24)\n"
        for path in rpaths or []:
            headers += f"cmd LC_RPATH\ncmdsize 24\npath {path} (offset 12)\n"
        if bindings is None:
            bindings = f"(undefined) external {self.symbol} (from Helix)"
        with patch.object(check, "llvm", side_effect=[headers, bindings]):
            return check.audit_image(self.image, reports, {self.symbol, "_MSHookFunction", "_MSFindSymbol"}, live)

    def test_direct_helix(self):
        passed, detail = self.audit([self.flight()])
        self.assertTrue(passed)
        self.assertIn("Helix (direct)", detail)

    @unittest.skipUnless(sys.platform in ("darwin", "ios"), "Darwin kernel process metadata")
    def test_start_time_from_kernel(self):
        lib = ctypes.CDLL(None)
        pid = os.getpid()
        start = check.process_start(lib, pid)
        self.assertIsNotNone(start)
        self.assertEqual(start, check.process_start(lib, pid))

    def test_live_exact_identity(self):
        live = {"/Applications/App": [(1, 1, self.boot)]}
        passed, detail = self.audit([self.flight()], live=live)
        self.assertTrue(passed, detail)
        self.assertIn("live PID 1 RETURNED", detail)

    def test_live_rejects_stale_or_incomplete_identities(self):
        for identity in ((1, 2, self.boot), (2, 1, self.boot), (1, 1, "another-boot"),
                         (None, 1, self.boot)):
            with self.subTest(identity=identity):
                passed, detail = self.audit([self.flight()], live={"/Applications/App": [identity]})
                self.assertFalse(passed)
                self.assertNotIn("RETURNED", detail)

    def test_live_rejects_unmatched_path_and_missing_instance(self):
        for live in ({"/Other/App": [(1, 1, self.boot)]}, {},
                     {"/Applications/App": [(1, 1, self.boot), (2, 2, self.boot)]}):
            with self.subTest(live=live):
                self.assertFalse(self.audit([self.flight()], live=live)[0])

    def test_wrong_image_identity_or_loader(self):
        for flight in (self.flight(uuid="wrong"), self.flight(image=self.root / "other"),
                       self.flight(loader=self.root / "other-loader")):
            with self.subTest(flight=flight):
                passed, detail = self.audit([flight])
                self.assertFalse(passed)
                self.assertIn("no matching load record", detail)

    def test_changed_file_with_unchanged_uuid(self):
        flight = self.flight()
        saved = flight["manifest"]["candidates"][0]["identity"]
        for field in saved:
            with self.subTest(field=field), patch.dict(saved, {field: saved[field] + 1}):
                self.assertFalse(self.audit([flight])[0])
        self.image.write_bytes(b"new contents")
        self.assertFalse(self.audit([flight])[0])

    def test_function_hook_passes_lookup_only_fails(self):
        # MSHookFunction is real since the hook engine landed.
        passed, detail = self.audit([self.flight()], bindings="(undefined) external _MSHookFunction (from Helix)")
        self.assertTrue(passed, detail)
        passed, detail = self.audit([self.flight()], bindings="(undefined) external _MSFindSymbol (from Helix)")
        self.assertFalse(passed)
        self.assertIn("no static hooking", detail)

    def test_recent_failure_or_incomplete_attempt(self):
        for phase in ("FAILED", "BEGIN"):
            self.assertFalse(self.audit([self.flight(phase, start=2), self.flight()])[0])

    def test_mixed_providers(self):
        alias = self.root / "libsubstrate.dylib"
        alias.symlink_to(self.ellekit)
        bindings = (f"(undefined) external {self.symbol} (from Helix)\n"
                    "(undefined) external _MSFindSymbol (from libsubstrate)")
        passed, detail = self.audit([self.flight()], [str(self.helix), "@rpath/libsubstrate.dylib"],
                                    bindings, [self.root])
        self.assertFalse(passed)
        self.assertIn("-> ElleKit", detail)
        self.assertIn("Helix (direct)", detail)

    def test_unresolved_imports_fail(self):
        for bindings in ("", "(undefined) external _MSHookMessageEx",
                         "(undefined) external _LHHookFunctions (from Helix)"):
            self.assertFalse(self.audit([self.flight()], bindings=bindings)[0])

    def test_transitive_helper_uses_different_provider(self):
        nested = self.root / "Nested"
        nested.mkdir()
        helper = nested / "helper.dylib"
        grandchild = nested / "grandchild.dylib"
        for library in (helper, grandchild):
            library.touch()
        (nested / "libsubstrate.dylib").symlink_to(self.ellekit)

        def dependency(name):
            return f"cmd LC_LOAD_DYLIB\ncmdsize 80\nname {name} (offset 24)\n"

        headers = {
            self.image: ("cmd LC_UUID\ncmdsize 24\nuuid 1234\n"
                         "cmd LC_RPATH\ncmdsize 24\npath @loader_path/Nested (offset 12)\n"
                         + dependency(str(self.helix)) + dependency("@rpath/helper.dylib")),
            helper: dependency(str(self.helix)) + dependency(str(self.image)) + dependency("@rpath/grandchild.dylib"),
            grandchild: dependency("@rpath/libsubstrate.dylib"),
        }
        providers = {self.image: "Helix", helper: "Helix", grandchild: "libsubstrate"}

        def inspect(program, options, path):
            if options == ["-l"]:
                return headers[path]
            return f"(undefined) external {self.symbol} (from {providers[path]})"

        with patch.object(check, "llvm", side_effect=inspect):
            passed, details = check.audit_image(self.image, [self.flight()], {self.symbol})
            self.assertFalse(passed)
            self.assertIn(f"Tweak.dylib: {self.symbol}", details)
            self.assertIn(f"helper.dylib: {self.symbol}", details)
            self.assertIn(f"grandchild.dylib: {self.symbol} via @rpath/libsubstrate.dylib -> ElleKit", details)
            self.assertEqual(details.count("Tweak.dylib:"), 1)

            (nested / "libsubstrate.dylib").unlink()
            (nested / "libsubstrate.dylib").symlink_to(self.helix)
            passed, details = check.audit_image(self.image, [self.flight()], {self.symbol})
            self.assertTrue(passed, details)

    def test_unresolved_required_dependency(self):
        passed, details = self.audit([self.flight()], [str(self.helix), "@rpath/missing-helper.dylib",
                                                       "/System/Library/Frameworks/UIKit.framework/UIKit"])
        self.assertFalse(passed)
        self.assertIn("unresolved required dependency @rpath/missing-helper.dylib", details)
        self.assertNotIn("UIKit", details)

    def test_ambiguous_rpath(self):
        for name, provider in (("first", self.helix), ("second", self.ellekit)):
            (self.root / name).mkdir()
            (self.root / name / "libsubstrate.dylib").symlink_to(provider)
        result = check.installed_target("@rpath/libsubstrate.dylib",
                                        [str(self.root / "first"), str(self.root / "second")], self.image)
        self.assertIsNone(result)


if __name__ == "__main__":
    unittest.main()
