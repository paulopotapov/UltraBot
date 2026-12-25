#!/usr/bin/env python3
"""Reads the results of colcon test, writes a report and fails on anything that is not expected.

    check_results.py BUILD_DIRECTORY REPORT.md

Known failures are counted apart and never as passed. See known-failures.txt for what counts as one.
"""
import collections
import os
import pathlib
import re
import sys
import xml.etree.ElementTree as ElementTree

HERE = pathlib.Path(__file__).resolve().parent.parent
KINDS = ('passed', 'known failure', 'NEW FAILURE', 'skipped')


def read_known(text):
    """Return {test: [messages]}."""
    known = {}
    for line in text.splitlines():
        if line.startswith('  '):
            known[name].append(line.strip())
        elif line.strip() and not line.startswith('#'):
            name = line.strip()
            if name in known:
                raise ValueError(f'{name} is listed twice')
            known[name] = []
    for name, messages in known.items():
        if not messages:
            raise ValueError(f'{name} is listed without the messages it fails with')
    return known


def read_expected(text, distro):
    """Return {package: number of tests}. A line can be for one version: `package number distro`."""
    rows = [line.split() for line in text.splitlines() if line and not line.startswith('#')]
    return {package: int(number) for package, number, *only in rows if not only or only == [distro]}


def is_known(messages, expected):
    """Every message matches a different expected one, and none is left over."""
    left = list(expected)
    for message in messages:
        match = next((text for text in left if text in message), None)
        if match is None:
            return False
        left.remove(match)
    return not left


def read_results(build):
    """Return a list of (package, test, messages of failures, skipped)."""
    tests = []
    for path in sorted(pathlib.Path(build).glob('*/test_results/**/*.xml')):
        package = path.relative_to(build).parts[0]
        try:
            cases = list(ElementTree.parse(path).iter('testcase'))
        except ElementTree.ParseError as error:
            tests.append((package, path.name, [f'unreadable result: {error}'], False))
            continue
        if not cases:
            tests.append((package, path.name, ['the file holds no tests'], False))
        for case in cases:
            name = f'{case.get("classname", "").split(".")[-1]}.{case.get("name")}'
            messages = [child.get('message') or child.text or child.tag
                        for child in case if child.tag in ('failure', 'error')]
            skipped = case.find('skipped') is not None or case.get('status') in ('notrun', 'disabled')
            tests.append((package, name, messages, skipped))
    return tests


def judge(tests, known, expected):
    """Return ([(package, test, kind, messages)], [problems])."""
    judged, problems, seen = [], [], collections.Counter()
    for package, name, messages, skipped in tests:
        full = f'{package} {name}'
        if messages and full in known and not seen[full] and is_known(messages, known[full]):
            kind = 'known failure'
            seen[full] += 1
        elif messages:
            kind = 'NEW FAILURE'
            problems.append(f'{full} failed' + (', but not in the known way' if full in known else ''))
        elif skipped:
            kind = 'skipped'
            problems.append(f'{full} was skipped')
        else:
            kind = 'passed'
        judged.append((package, name, kind, messages))
    for full in known:
        if not seen[full] and not any(f'{package} {name}' == full and kind == 'NEW FAILURE'
                                      for package, name, kind, _ in judged):
            problems.append(f'{full} did not fail as known-failures.txt says: it passed or did not run')
    counts = collections.Counter(package for package, *_ in judged)
    for package in sorted(set(expected) | set(counts)):
        if counts[package] != expected.get(package, 0):
            problems.append(f'{package} ran {counts[package]} tests, expected-tests.txt says '
                            f'{expected.get(package, 0)}')
    return judged, problems


def count_linters(build):
    return {path.parent.name: len(re.findall(r'^set_tests_properties\(.*LABELS "[^"]*linter', path.read_text(), re.M))
            for path in sorted(pathlib.Path(build).glob('*/CTestTestfile.cmake'))}


def cell(text):
    text = re.sub(r'/\S*/ws/src/', '', text)
    return ' '.join(text.split()).replace('|', '\\|').replace('<', '&lt;')


def report(title, judged, problems, linters, excluded):
    total = collections.Counter(kind for _, _, kind, _ in judged)
    files = sum(not what.endswith(' linters') for what, _ in excluded)
    lines = [f'## {title}: {"FAILED" if problems else "as expected"}', '',
             f'**{len(judged)} tests ran: {total["passed"]} passed, {total["known failure"]} known failures, '
             f'{total["NEW FAILURE"]} new failures, {total["skipped"]} skipped.** '
             f'Not run: {sum(linters.values())} linters, {files} test file(s).', '']
    if problems:
        lines += ['### Not expected', '', *(f'- {cell(problem)}' for problem in problems), '']
    lines += ['| Package | Ran | Passed | Known failures | New failures | Skipped | Linters not run |',
              '| --- | --- | --- | --- | --- | --- | --- |']
    for package in sorted({package for package, *_ in judged}):
        kinds = collections.Counter(kind for name, _, kind, _ in judged if name == package)
        lines.append(f'| {package} | {sum(kinds.values())} | ' + ' | '.join(str(kinds[kind]) for kind in KINDS)
                     + f' | {linters.get(package, 0)} |')
    for kind, heading in (('NEW FAILURE', 'New failures'), ('known failure', 'Known failures, not corrected')):
        failed = [(package, name, messages) for package, name, found, messages in judged if found == kind]
        if failed:
            lines += ['', f'### {heading}', '', '| Test | Message |', '| --- | --- |']
            lines += [f'| {package} {cell(name)} | {cell(" // ".join(messages))[:1500]} |'
                      for package, name, messages in failed]
    if excluded:
        lines += ['', '### Not run', '', '| What | Why |', '| --- | --- |']
        lines += [f'| {cell(what)} | {cell(why)} |' for what, why in excluded]
    lines += ['', '<details><summary>Every test</summary>', '', '| Test | Result |', '| --- | --- |',
              *(f'| {package} {cell(name)} | {kind} |' for package, name, kind, _ in judged), '', '</details>', '']
    return '\n'.join(lines)


def main():
    build, target = sys.argv[1:]
    known = read_known((HERE / 'known-failures.txt').read_text())
    expected = read_expected((HERE / 'expected-tests.txt').read_text(), os.environ.get('ROS_DISTRO'))
    excluded = [tuple(part.strip() for part in line.split('|', 1))
                for line in (HERE / 'excluded-tests.txt').read_text().splitlines()
                if line and not line.startswith('#')]
    linters = count_linters(build)
    judged, problems = judge(read_results(build), known, expected)
    text = report(f'ROS 2 {os.environ.get("ROS_DISTRO", "")}', judged, problems, linters, excluded)
    pathlib.Path(target).write_text(text)
    print(text.split('<details>')[0])
    if os.environ.get('GITHUB_ACTIONS'):
        for package, name, kind, messages in judged:
            if kind == 'known failure':
                print(f'::warning title=Known failure::{package} {name}: {" ".join(messages[0].split())}')
        for problem in problems:
            print(f'::error title=Not expected::{problem}')
    sys.exit(bool(problems))


if __name__ == '__main__':
    main()
