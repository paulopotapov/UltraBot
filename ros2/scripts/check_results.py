#!/usr/bin/env python3
"""Compares the failed tests below a colcon build directory with known-failures.txt."""
import pathlib
import sys
import xml.etree.ElementTree as ElementTree


def results(build):
    total, failed = 0, {}
    for path in sorted(pathlib.Path(build).glob('*/test_results/**/*.xml')):
        package = path.relative_to(build).parts[0]
        for case in ElementTree.parse(path).iter('testcase'):
            total += 1
            problems = [child for child in case if child.tag in ('failure', 'error')]
            if problems:
                name = f'{package} {case.get("classname", "").split(".")[-1]}.{case.get("name")}'
                failed[name] = problems[0].get('message') or problems[0].text or ''
    return total, failed


def main():
    build, known_file = sys.argv[1:]
    lines = pathlib.Path(known_file).read_text().splitlines()
    known = {line for line in lines if line and not line.startswith('#')}
    total, failed = results(build)
    if not total:
        sys.exit('no test results')
    for name in sorted(failed):
        print('KNOWN FAILURE' if name in known else 'FAILED', name)
        if name not in known:
            print('   ', failed[name][:2000].replace('\n', '\n    '))
    packages = {path.name for path in pathlib.Path(build).iterdir()}
    missing = {name for name in known - set(failed) if name.split()[0] in packages}
    for name in sorted(missing):
        print('NO LONGER FAILS, or did not run:', name)
    print(f'{total} tests, {len(failed)} failed, {len(set(failed) & known)} of them known')
    sys.exit(bool(set(failed) - known or missing))


main()
