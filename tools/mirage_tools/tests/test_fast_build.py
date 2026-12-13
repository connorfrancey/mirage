import os
import unittest

from tools.mirage_tools.build import is_verbose, safe_max_jobs


class FastBuildTests(unittest.TestCase):
    def test_high_core_high_ram_leaves_headroom(self) -> None:
        jobs, note = safe_max_jobs(cpu_count=16, ram_gb=32.0)
        self.assertEqual(jobs, 14)
        self.assertIn("14 jobs", note)

    def test_ram_caps_jobs_before_oom(self) -> None:
        jobs, note = safe_max_jobs(cpu_count=16, ram_gb=8.0)
        # 8 GB - 2 GB reserve = 6 GB / 1.25 = 4 jobs
        self.assertEqual(jobs, 4)
        self.assertIn("RAM-capped", note)

    def test_small_cpu_count(self) -> None:
        jobs, _ = safe_max_jobs(cpu_count=2, ram_gb=16.0)
        self.assertEqual(jobs, 2)
        jobs8, _ = safe_max_jobs(cpu_count=8, ram_gb=32.0)
        self.assertEqual(jobs8, 7)

    def test_is_verbose_flag_and_env(self) -> None:
        prev = os.environ.pop("MIRAGE_VERBOSE", None)
        try:
            self.assertFalse(is_verbose(False))
            self.assertTrue(is_verbose(True))
            os.environ["MIRAGE_VERBOSE"] = "1"
            self.assertTrue(is_verbose(False))
        finally:
            if prev is not None:
                os.environ["MIRAGE_VERBOSE"] = prev
            else:
                os.environ.pop("MIRAGE_VERBOSE", None)


if __name__ == "__main__":
    unittest.main()
