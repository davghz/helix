#!/var/jb/usr/bin/python3
"""Exercise the libhooker error and already-loaded public-image APIs on device."""
import ctypes
import os
from pathlib import Path
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from Tools.build_tools import compile_signed, HOOK


class LibhookerImageTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temporary = tempfile.TemporaryDirectory(dir=ROOT)
        cls.addClassCleanup(temporary.cleanup)
        work = Path(temporary.name)
        fixture = work / "values.c"
        fixture.write_text('int firstValue = 31; int secondValue = 47;\n'
                           '__attribute__((visibility("hidden"))) int privateValue = 12;\n')
        cls.path = work / "LHImageFixture.dylib"
        compile_signed(cls.path, ["-Werror", "-dynamiclib", "Sources/HelixLibhooker.c",
                                  "Sources/HelixSubstrate.c", *HOOK, fixture, "-lobjc"])
        cls.lib = ctypes.CDLL(str(cls.path))
        cls.lib.LHOpenImage.argtypes = [ctypes.c_char_p]
        cls.lib.LHOpenImage.restype = ctypes.c_void_p
        cls.lib.LHCloseImage.argtypes = [ctypes.c_void_p]
        cls.lib.LHCloseImage.restype = None
        cls.lib.LHFindSymbols.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_char_p),
                                          ctypes.POINTER(ctypes.c_void_p), ctypes.c_size_t]
        cls.lib.LHFindSymbols.restype = ctypes.c_bool
        cls.lib.LHStrError.argtypes = [ctypes.c_int]
        cls.lib.LHStrError.restype = ctypes.c_char_p

    def setUp(self):
        self.image = self.lib.LHOpenImage(os.fsencode(self.path))
        self.assertTrue(self.image)
        self.addCleanup(self.lib.LHCloseImage, self.image)

    def lookup(self, image, names):
        args = (ctypes.c_char_p * len(names))(*names)
        results = (ctypes.c_void_p * len(names))(*([1] * len(names)))
        found = self.lib.LHFindSymbols(image, args, results, len(names))
        return found, list(results)

    def address(self, name):
        return ctypes.addressof(ctypes.c_int.in_dll(self.lib, name))

    def test_order_and_repeated_matches(self):
        first = self.address("firstValue")
        second = self.address("secondValue")
        self.assertEqual(self.lookup(self.image, [b"_secondValue", b"_firstValue", b"_secondValue"]),
                         (True, [second, first, second]))

    def test_missing_symbols_preserve_other_matches(self):
        names = [b"_privateValue", b"_firstValue", b"_malloc", b"_missing"]
        found, results = self.lookup(self.image, names)
        self.assertFalse(found)
        # Private (hidden) symbols resolve through the image's symtab.
        self.assertEqual(ctypes.c_int.from_address(results[0]).value, 12)
        self.assertEqual(results[1:], [self.address("firstValue"), None, None])

    def test_borrowed_image(self):
        alias = self.lib.LHOpenImage(os.fsencode(self.path.name))
        self.assertEqual(alias, self.image)
        self.lib.LHCloseImage(alias)
        self.assertTrue(self.lookup(self.image, [b"_firstValue"])[0])
        self.assertIsNone(self.lib.LHOpenImage(b"/no/such/image"))

    def test_empty_batch_and_invalid_arguments(self):
        self.assertTrue(self.lib.LHFindSymbols(self.image, None, None, 0))
        self.assertFalse(self.lib.LHFindSymbols(self.image, None, None, 1))
        self.assertEqual(self.lookup(None, [b"_malloc"]), (False, [None]))
        self.assertEqual(self.lookup(self.image, [None, b""]), (False, [None, None]))
        result = (ctypes.c_void_p * 1)(1)
        self.assertFalse(self.lib.LHFindSymbols(self.image, None, result, 1))
        self.assertIsNone(result[0])

    def test_error_descriptions(self):
        expected = [b"error", b"selector", b"short", b"instruction", b"memory", b"symbol"]
        for code, keyword in enumerate(expected):
            self.assertIn(keyword, self.lib.LHStrError(code).lower())
        for unknown in (-1, 6, 2 ** 31 - 1):
            self.assertEqual(self.lib.LHStrError(unknown), b"Unknown error")


if __name__ == "__main__":
    unittest.main(verbosity=2)
