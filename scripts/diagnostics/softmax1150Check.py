#!/usr/bin/env python3
"""Model-free checks for task 1150's result classifier."""
import importlib.util
import os
from pathlib import Path
import tempfile
import unittest


path = Path(__file__).with_name("softmax1150.py")
spec = importlib.util.spec_from_file_location("capture1150", path)
capture = importlib.util.module_from_spec(spec)
spec.loader.exec_module(capture)


class CaptureTest(unittest.TestCase):
    def testRejectsIncompleteCoverage(self):
        root = Path(os.environ.get("MM_TASK_DIR", "/tmp"))
        good_xml = ('<testsuites><testsuite><testcase classname="Suite" name="Case" '
                    'status="run" result="completed"/></testsuite></testsuites>')
        run = "[ RUN      ] Suite.Case\n"
        ok = "[       OK ] Suite.Case (1 ms)\n"
        scenarios = [
            ("complete", 0, False, 1, run + ok, good_xml, True),
            ("nonzero-with-xml", 134, False, 1, run + ok, good_xml, False),
            ("signal-with-xml", -6, False, 1, run + ok, good_xml, False),
            ("timeout-with-xml", 0, True, 1, run + ok, good_xml, False),
            ("missing-xml", 0, False, 1, run + ok, None, False),
            ("invalid-xml", 0, False, 1, run + ok, "<unfinished", False),
            ("zero-matches", 0, False, 1, "", "<testsuites/>", False),
            ("incomplete-stdout", 0, False, 1, run, good_xml, False),
            ("incomplete-repeat", 0, False, 3, run + ok, good_xml, False),
            ("complete-repeat", 0, False, 3, (run + ok) * 3, good_xml, True),
            ("skipped-earlier-repeat", 0, False, 2,
             run + "[  SKIPPED ] Suite.Case\n" + run + ok, good_xml, False),
            ("xml-skipped", 0, False, 1, run + ok,
             good_xml.replace("/>", "><skipped/></testcase>"), False),
            ("xml-failed", 0, False, 1, run + ok,
             good_xml.replace("/>", "><failure/></testcase>"), False),
            ("not-run", 0, False, 1, run + ok,
             good_xml.replace('status="run"', 'status="notrun"'), False),
        ]
        with tempfile.TemporaryDirectory(prefix="capture1150-check-", dir=root) as tmp:
            directory = Path(tmp)
            for label, code, timeout, repeat, stdout, xml, expected in scenarios:
                with self.subTest(case=label):
                    (directory / "stdout").write_text(stdout)
                    (directory / "stderr").write_text("")
                    (directory / "result.xml").unlink(missing_ok=True)
                    if xml is not None:
                        (directory / "result.xml").write_text(xml)
                    result = capture.summarize(directory, code, timeout, repeat)
                    self.assertEqual(expected, result["passing_coverage"], label)


if __name__ == "__main__":
    unittest.main()
