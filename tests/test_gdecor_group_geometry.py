"""Exercise the decor tree, GobGroup and GobBlueprint transforms together offline."""

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

if __package__:
    from .test_gob_transforms import compile_probe
else:
    from test_gob_transforms import compile_probe


@unittest.skipUnless(sys.platform.startswith("linux"), "Run the C++ probe on Linux or WSL")
class GroupGeometry(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        work = tempfile.TemporaryDirectory()
        cls.addClassCleanup(work.cleanup)
        cls.probe = compile_probe(Path(work.name), "gdecor_group_geometry.inc")

    def test_round_trip_with_rotation_tilt_and_scale(self):
        for version in ("legacy", "rigid"):
            with self.subTest(version=version):
                subprocess.run([self.probe, version, "4"], check=True)

    def test_maximum_includes_root_and_128_members(self):
        for count in (129, 130):
            with self.subTest(count=count):
                subprocess.run([self.probe, "rigid", str(count)], check=True)


if __name__ == "__main__":
    unittest.main()
