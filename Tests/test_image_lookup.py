#!/var/jb/usr/bin/python3
"""Check Helix's public export lookup against dyld in a local fixture process."""
import ctypes
import os
from pathlib import Path
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from Tools.build_tools import compile_signed, HOOK


class ImageLookupTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory(dir=ROOT)
        cls.addClassCleanup(temp.cleanup)
        cls.work = Path(temp.name)
        framework = cls.work / "TestHelix.dylib"
        compile_signed(framework, ["-dynamiclib", "Sources/HelixSubstrate.c", *HOOK, "-lobjc"])
        api = ctypes.CDLL(str(framework))
        cls.image = api.MSGetImageByName
        cls.image.argtypes = [ctypes.c_char_p]
        cls.image.restype = ctypes.c_void_p
        cls.close_image = api.MSCloseImage
        cls.close_image.argtypes = [ctypes.c_void_p]
        cls.close_image.restype = None
        cls.symbol = api.MSFindSymbol
        cls.symbol.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
        cls.symbol.restype = ctypes.c_void_p

        source = cls.work / "sample.c"
        source.write_text('int sampleValue = VALUE;\n'
                          '__attribute__((visibility("hidden"))) int privateValue = 7;\n')
        cls.images = []
        for i in range(3):
            directory = cls.work / str(i)
            directory.mkdir()
            name = "HXNotLoaded.dylib" if i == 2 else "HXSameName.dylib"
            path = directory / name
            compile_signed(path, ["-dynamiclib", source, f"-DVALUE={10 + i}",
                                  "-install_name", str(path)])
            if i < 2:
                cls.images.append((path, ctypes.CDLL(str(path))))
            else:
                cls.unloaded = path

    def test_relocated_exports_match_dyld(self):
        for path, library in self.images:
            header = self.image(os.fsencode(path))
            self.assertTrue(header)
            value = ctypes.c_int.in_dll(library, "sampleValue")
            for spelling in (b"sampleValue", b"_sampleValue"):
                self.assertEqual(self.symbol(header, spelling), ctypes.addressof(value))

    def test_alias_and_ambiguous_names(self):
        path, _ = self.images[0]
        alias = self.work / "Alias.dylib"
        alias.symlink_to(path)
        self.assertEqual(self.image(os.fsencode(alias)), self.image(os.fsencode(path)))
        self.assertIsNone(self.image(os.fsencode(path.name)))
        self.assertIsNone(self.image(b"SameName"))
        self.assertTrue(self.image(b"TestHelix.dylib"))

    def test_missing_image_is_not_loaded(self):
        self.assertIsNone(self.image(os.fsencode(self.unloaded)))
        self.assertIsNone(self.image(os.fsencode(self.unloaded.name)))
        with self.assertRaises(OSError):
            ctypes.CDLL(str(self.unloaded), mode=os.RTLD_NOLOAD)

    def test_private_missing_and_wrong_image_exports(self):
        path, _ = self.images[0]
        header = self.image(os.fsencode(path))
        self.assertTrue(header)
        # Private (hidden) symbols resolve through the image's own symtab.
        for spelling in (b"privateValue", b"_privateValue"):
            self.assertEqual(ctypes.c_int.from_address(self.symbol(header, spelling)).value, 7)
        # Undefined imports (malloc) and absent names do not.
        for name in (b"neverDefined", b"_malloc", b""):
            self.assertIsNone(self.symbol(header, name))
        self.assertIsNone(self.symbol(header + 1, b"sampleValue"))
        self.assertIsNone(self.symbol(None, b"neverDefined"))

    def test_close_and_explicit_global_lookup(self):
        path, library = self.images[0]
        self.close_image(self.image(os.fsencode(path)))
        self.close_image(None)
        self.assertEqual(ctypes.c_int.in_dll(library, "sampleValue").value, 10)
        expected = ctypes.cast(ctypes.CDLL(None).malloc, ctypes.c_void_p).value
        self.assertEqual(self.symbol(None, b"_malloc"), expected)


if __name__ == "__main__":
    unittest.main(verbosity=2)
