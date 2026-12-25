import tempfile
import unittest
from pathlib import Path

from firmware_cache_stats import tree_stat_fingerprint


class TreeStatFingerprintTests(unittest.TestCase):
    def test_symlinked_directory_root_is_uncacheable(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            target = root / "target"
            target.mkdir()
            (target / "toolchain.bin").write_bytes(b"toolchain")
            alias = root / "alias"
            alias.symlink_to(target, target_is_directory=True)

            self.assertIsNone(tree_stat_fingerprint((("packages", alias),)))

    def test_nested_symlinked_directory_is_uncacheable(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            tree = root / "tree"
            tree.mkdir()
            target = root / "target"
            target.mkdir()
            (target / "framework.a").write_bytes(b"framework")
            (tree / "linked").symlink_to(target, target_is_directory=True)

            self.assertIsNone(tree_stat_fingerprint((("packages", tree),)))


if __name__ == "__main__":
    unittest.main()
