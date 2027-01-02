"""Verify `scripts/lib/vfs_presets.luau` matches `sdk/luau/vfs_presets.d.luau.frag`."""

from __future__ import annotations

import importlib.util
import sys
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
CHECK_TYPES = ROOT / "sdk" / "luau" / "check_types.py"
LIB_FILE = ROOT / "scripts" / "lib" / "vfs_presets.luau"
FRAG_FILE = ROOT / "sdk" / "luau" / "vfs_presets.d.luau.frag"


def load_check_types():
    spec = importlib.util.spec_from_file_location("vise_check_types_test", CHECK_TYPES)
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    spec.loader.exec_module(mod)
    return mod


class VfsPresetsContractTests(unittest.TestCase):
    def test_luau_exports_match_type_fragment(self) -> None:
        mod = load_check_types()
        self.assertTrue(LIB_FILE.is_file(), LIB_FILE)
        self.assertTrue(FRAG_FILE.is_file(), FRAG_FILE)

        exports = mod._extract_module_exports(LIB_FILE.read_text(encoding="utf-8"))
        blocks = mod._parse_type_blocks(FRAG_FILE.read_text(encoding="utf-8"))
        self.assertIn("VfsPresetsModule", blocks)
        declared = set(blocks["VfsPresetsModule"].keys())

        missing = sorted(exports - declared)
        self.assertEqual(missing, [], f"vfs_presets.d.luau.frag missing exports: {missing}")
        self.assertGreaterEqual(len(exports), 15)


if __name__ == "__main__":
    unittest.main()
