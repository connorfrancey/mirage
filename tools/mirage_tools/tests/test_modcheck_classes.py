import subprocess
import unittest
from pathlib import Path
from unittest.mock import patch

from mirage_tools import modcheck


def _ran(stdout: str, code: int):
    return subprocess.CompletedProcess(args=[], returncode=code, stdout=stdout)


class ClassCompileTests(unittest.TestCase):
    """`mirage mod check` compiles a mod's .uc classes through mirage_assets: its output becomes line diagnostics."""

    def setUp(self):
        modcheck._class_compiler.cache_clear()
        self.uc = Path("classes/MirageCar.uc")

    def test_errors_and_warnings_keep_their_lines(self):
        out = ("MirageCar.uc: warning: line 7: unused local\n"
               "MirageCar.uc: error: line 43: no property NoSuchField to give a default value\n")
        with patch.object(modcheck, "_class_compiler", return_value=(Path("tool"), Path("cooked"))), \
                patch.object(modcheck.subprocess, "run", return_value=_ran(out, 1)):
            self.assertEqual(modcheck._class_issues(self.uc),
                             [(7, "warning", "unused local"),
                              (43, "error", "no property NoSuchField to give a default value")])

    def test_a_built_class_has_no_issues(self):
        with patch.object(modcheck, "_class_compiler", return_value=(Path("tool"), Path("cooked"))), \
                patch.object(modcheck.subprocess, "run", return_value=_ran("MirageCar.uc: built (14147 bytes)\n", 0)):
            self.assertEqual(modcheck._class_issues(self.uc), [])

    def test_a_failure_without_lines_is_still_an_error(self):
        with patch.object(modcheck, "_class_compiler", return_value=(Path("tool"), Path("cooked"))), \
                patch.object(modcheck.subprocess, "run", return_value=_ran("", 1)):
            self.assertEqual(modcheck._class_issues(self.uc), [(1, "error", "it didn't build")])

    def test_no_compiler_says_why_instead_of_passing(self):
        with patch.object(modcheck, "_class_compiler", return_value="build mirage_assets"):
            self.assertEqual(modcheck._class_issues(self.uc), "build mirage_assets")


if __name__ == "__main__":
    unittest.main()
