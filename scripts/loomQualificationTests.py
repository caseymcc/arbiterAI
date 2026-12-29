#!/usr/bin/env python3
"""CPU-only tests of the qualification runner's fail-closed XML contract."""

from pathlib import Path
import contextlib
import io
import os
import subprocess
import tempfile
import unittest
from unittest.mock import patch
import xml.etree.ElementTree as ET

from runLoomQualification import ASSETS, CASES, main, verify_result


class LoomQualificationRunnerTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.path = Path(self.directory.name) / "result.xml"

    def result(self, row="Text", **attributes):
        root = ET.Element("testsuites")
        suite = ET.SubElement(root, "testsuite")
        case = ET.SubElement(suite, "testcase", {
            "classname": f"LoomNative{row}Qualification", "name": CASES[row],
            "status": "run", "result": "completed", **attributes,
        })
        return root, case

    def write(self, root):
        ET.ElementTree(root).write(self.path)

    def test_accepts_all_nine_exact_completed_rows(self):
        self.assertEqual(len(CASES), 9)
        for row in CASES:
            with self.subTest(row=row):
                self.write(self.result(row)[0])
                self.assertEqual(verify_result(self.path, row, 0)["result"], "passed")

    def test_rejects_nonzero_process_exit_even_with_passing_xml(self):
        self.write(self.result()[0])
        with self.assertRaisesRegex(ValueError, "process exited 7"):
            verify_result(self.path, "Text", 7)

    def test_rejects_absent_duplicate_or_wrong_test(self):
        root, case = self.result()
        suite = root[0]
        suite.remove(case)
        self.write(root)
        with self.assertRaisesRegex(ValueError, "exactly one case, found 0"):
            verify_result(self.path, "Text", 0)
        suite.extend([case, case])
        self.write(root)
        with self.assertRaisesRegex(ValueError, "exactly one case, found 2"):
            verify_result(self.path, "Text", 0)
        for attributes in [{"classname": "OtherSuite"}, {"name": "OtherTest"}]:
            self.write(self.result(**attributes)[0])
            with self.assertRaisesRegex(ValueError, "wrong"):
                verify_result(self.path, "Text", 0)

    def test_rejects_skip_failure_and_unexecuted_cases(self):
        for attributes in [{"status": "notrun"}, {"result": "skipped"}]:
            self.write(self.result(**attributes)[0])
            with self.assertRaisesRegex(ValueError, "skipped"):
                verify_result(self.path, "Text", 0)
        for tag in ["skipped", "failure"]:
            root, case = self.result()
            ET.SubElement(case, tag)
            self.write(root)
            with self.assertRaisesRegex(ValueError, "failed"):
                verify_result(self.path, "Text", 0)

    def test_creates_audio_and_image_directories_before_native_execution(self):
        root = Path(self.directory.name)
        environment = {}
        for name, directory in ASSETS.items():
            path = root / name
            if directory:
                path.mkdir()
            else:
                path.write_text("{}")
            environment["ARBITERAI_LOOM_" + name] = str(path)
        binary = root / "test-binary"
        binary.touch()
        binary.chmod(0o700)

        def execute(command, *, env, **unused):
            for modality in ("SYNTHESIS", "IMAGE"):
                self.assertTrue(Path(env[f"ARBITERAI_LOOM_{modality}_OUTPUT"]).is_dir(),
                                f"{modality} evidence directory must exist before native execution")
            row = next(value for value in CASES
                       if f"--gtest_filter=LoomNative{value}Qualification.*" in command)
            xml = Path(next(value.removeprefix("--gtest_output=xml:") for value in command
                            if value.startswith("--gtest_output=xml:")))
            ET.ElementTree(self.result(row)[0]).write(xml)
            return subprocess.CompletedProcess(command, 0)

        arguments = ["runLoomQualification.py", "--binary", str(binary),
                     "--output", str(root / "evidence")]
        with patch("sys.argv", arguments), patch.dict(os.environ, environment), \
                patch("runLoomQualification.subprocess.run", side_effect=execute), \
                contextlib.redirect_stdout(io.StringIO()):
            main()


if __name__ == "__main__":
    unittest.main()
