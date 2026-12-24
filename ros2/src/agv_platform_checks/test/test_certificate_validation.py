"""Patch 0003 adds a field to the struct of the certificate check. Does the check still decide the same?

The unmodified check compiles on its own, so both can be run on the same files.
"""
import os
import pathlib
import re
import subprocess
from datetime import timedelta

import pytest
from certificate import signed

ORIGINAL = (pathlib.Path(os.environ['UNMODIFIED']) / 'config/certified_safety_params.yaml').read_text()


def change_a_limit(text):
    changed, count = re.subn(r'(max_linear_velocity:\s*\n\s*value: )[\d.]+', r'\g<1>9.9', text)
    assert count == 1
    return changed


def without(text, field):
    changed, count = re.subn(rf'^  {field}: .*\n', '', text, flags=re.M)
    assert count == 1
    return changed


def case(name):
    good, key = signed(ORIGINAL)
    return {
        'good': (good, key, True),
        'as shipped, any key': (ORIGINAL, key, False),
        'expired': (*signed(ORIGINAL, timedelta(days=-1)), False),
        'limit changed': (change_a_limit(good), key, False),
        'limit changed, hash made again': (signed(change_a_limit(good))[0], key, False),
        'wrong key': (good, 'x' * 64, False),
        'empty key': (good, '', False),
        'no key file': (good, None, False),
        'no hmac': (without(good, 'hmac'), key, False),
        'no hash': (without(good, 'hash'), key, False),
        'not yaml': ('{', key, False),
    }[name]


@pytest.mark.parametrize('name', [
    'good', 'as shipped, any key', 'expired', 'limit changed', 'limit changed, hash made again',
    'wrong key', 'empty key', 'no key file', 'no hmac', 'no hash', 'not yaml'])
def test_both_copies_decide_the_same(tmp_path, name):
    text, key, accepted = case(name)
    (tmp_path / 'limits.yaml').write_text(text)
    if key is not None:
        (tmp_path / 'key').write_text(key)
    unmodified, patched = (subprocess.run(
        [os.path.join(os.environ['BUILD'], program), tmp_path / 'limits.yaml', tmp_path / 'key'],
        capture_output=True, text=True, timeout=20)
        for program in ('validate_unmodified', 'validate_patched'))
    assert unmodified.returncode == 0
    assert (patched.returncode, patched.stdout, patched.stderr) == (0, unmodified.stdout, unmodified.stderr)
    assert f'accepted {int(accepted)}\n' in patched.stdout
