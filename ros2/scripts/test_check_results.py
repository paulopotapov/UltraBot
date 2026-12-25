#!/usr/bin/env python3
"""Tests check_results.py: a new failure must never pass as a known one. Needs only Python."""
import os
import pathlib
import subprocess
import sys
import tempfile
import unittest

import check_results

KNOWN = {'arm Reach.Far': ['first message', 'second message']}
FAR = ('arm', 'Reach.Far', ['x.cpp:1 first message', 'x.cpp:2 second message'], False)
NEAR = ('arm', 'Reach.Near', [], False)


class TestJudge(unittest.TestCase):
    def judge(self, *tests, expected=None):
        return check_results.judge(list(tests), KNOWN, {'arm': len(tests)} if expected is None else expected)

    def test_expected_number_can_differ_between_versions(self):
        text = '# comment\narm 3\nleg 2 jazzy\nleg 1 humble\n'
        self.assertEqual(check_results.read_expected(text, 'jazzy'), {'arm': 3, 'leg': 2})
        self.assertEqual(check_results.read_expected(text, 'humble'), {'arm': 3, 'leg': 1})

    def test_known_failure_is_expected_and_not_counted_as_passed(self):
        judged, problems = self.judge(FAR, NEAR)
        self.assertEqual(problems, [])
        self.assertEqual([kind for _, _, kind, _ in judged], ['known failure', 'passed'])

    def test_new_failure(self):
        _, problems = self.judge(FAR, ('arm', 'Reach.Near', ['broken'], False))
        self.assertEqual(problems, ['arm Reach.Near failed'])

    def test_same_name_in_another_package_is_new(self):
        _, problems = self.judge(FAR, ('leg', *FAR[1:]), expected={'arm': 1, 'leg': 1})
        self.assertEqual(problems, ['leg Reach.Far failed'])

    def test_known_failure_with_other_messages(self):
        for messages in (['first message'], ['first message', 'other'], ['first message'] * 2,
                         ['first message', 'second message', 'third message']):
            with self.subTest(messages):
                _, problems = self.judge(('arm', 'Reach.Far', messages, False))
                self.assertEqual(problems, ['arm Reach.Far failed, but not in the known way'])

    def test_known_failure_twice(self):
        _, problems = self.judge(FAR, FAR)
        self.assertEqual(len(problems), 1)

    def test_known_failure_that_passes_or_did_not_run(self):
        for tests in ([('arm', 'Reach.Far', [], False), NEAR], [NEAR]):
            _, problems = self.judge(*tests)
            self.assertIn('did not fail as known-failures.txt says', problems[0])

    def test_skipped(self):
        judged, problems = self.judge(FAR, ('arm', 'Reach.Near', [], True))
        self.assertEqual(judged[1][2], 'skipped')
        self.assertEqual(problems, ['arm Reach.Near was skipped'])

    def test_tests_that_disappear_or_appear(self):
        for tests, expected in (([FAR], {'arm': 2}), ([FAR, NEAR], {'arm': 1}), ([FAR], {'arm': 1, 'leg': 3})):
            _, problems = self.judge(*tests, expected=expected)
            self.assertEqual(len(problems), 1)


class TestFiles(unittest.TestCase):
    def read(self, text):
        with tempfile.TemporaryDirectory() as build:
            folder = pathlib.Path(build, 'arm/test_results/arm')
            folder.mkdir(parents=True)
            (folder / 'reach.xml').write_text(text)
            return check_results.read_results(build)

    def test_all_messages_are_read(self):
        self.assertEqual(self.read(
            '<testsuites><testsuite><testcase classname="Reach" name="Far" status="run">'
            '<failure message="a"/><error message="b"/></testcase>'
            '<testcase classname="Reach" name="Off" status="notrun"/></testsuite></testsuites>'),
            [('arm', 'Reach.Far', ['a', 'b'], False), ('arm', 'Reach.Off', [], True)])

    def test_results_that_cannot_be_read_are_failures(self):
        for text in ('<testsuite', '<testsuite/>'):
            (_, _, messages, _), = self.read(text)
            self.assertEqual(len(messages), 1)

    def test_every_known_failure_needs_its_messages(self):
        self.assertEqual(check_results.read_known('# x\na T.t\n  one\n  two\n'), {'a T.t': ['one', 'two']})
        for text in ('a T.t\n', 'a T.t\n  one\na T.t\n  two\n'):
            with self.assertRaises(ValueError):
                check_results.read_known(text)


class TestReport(unittest.TestCase):
    def test_counts(self):
        judged, problems = check_results.judge([FAR, NEAR], KNOWN, {'arm': 2})
        text = check_results.report('Title', judged, problems, {'arm': 3}, [('arm linters', 'style')])
        self.assertIn('Title: as expected', text)
        self.assertIn('2 tests ran: 1 passed, 1 known failures, 0 new failures, 0 skipped.', text)
        self.assertIn('| arm | 2 | 1 | 1 | 0 | 0 | 3 |', text)

    def test_exit_status_without_results(self):
        with tempfile.TemporaryDirectory() as folder:
            script = pathlib.Path(__file__).with_name('check_results.py')
            result = subprocess.run([sys.executable, script, folder, os.path.join(folder, 'report.md')],
                                    capture_output=True)
            self.assertEqual(result.returncode, 1)


if __name__ == '__main__':
    unittest.main()
