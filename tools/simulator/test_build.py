"""Regression checks for cache ownership and firmware change detection."""

import tempfile
import unittest
from pathlib import Path

import build


class SimulatorBuildTest(unittest.TestCase):
    def test_worktrees_do_not_share_build_graphs(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            one = root / "one" / "rodakos"
            two = root / "two" / "rodakos"
            one.mkdir(parents=True)
            two.mkdir(parents=True)
            self.assertNotEqual(build.cache_directory(one), build.cache_directory(two))
            self.assertEqual(
                build.cache_directory(one), build.cache_directory(one / ".." / "rodakos")
            )

    def test_explicit_output_must_belong_to_the_simulator(self):
        with tempfile.TemporaryDirectory() as temp:
            folder = Path(temp)
            cache = folder / "CMakeCache.txt"
            build.check_build_directory(folder)
            (folder / "build.ninja").touch()
            with self.assertRaisesRegex(RuntimeError, "--out"):
                build.check_build_directory(folder)
            for origin in (folder, build.HERE):
                cache.write_text(
                    f"CMAKE_HOME_DIRECTORY:INTERNAL={origin.as_posix()}\n",
                    encoding="utf-8",
                )
                if origin == folder:
                    with self.assertRaisesRegex(RuntimeError, "--out"):
                        build.check_build_directory(folder)
                else:
                    build.check_build_directory(folder)

    def test_calendar_table_is_watched_and_hashed(self):
        data = (
            build.ROOT
            / "rodakos_modules/rodakos_ui/phone_os/lunar_calendar_data.inc"
        )
        self.assertIn(data, build.sources())
        self.assertEqual(dict(build.timestamps())[data], data.stat().st_mtime_ns)


if __name__ == "__main__":
    unittest.main()
