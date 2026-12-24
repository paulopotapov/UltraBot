"""Runs the real main() of the three executables with every failure, built with both versions of 0002."""
import os
import pathlib
import re
import subprocess

import pytest
from ament_index_python.packages import get_package_prefix
from certificate import valid_prefix

MESSAGES = {'configure': 'Failed to configure', 'activate': 'Failed to activate',
            'deactivate': 'Error (while )?deactivating', 'cleanup': 'Error (while )?cleaning up'}
NAMES = ['supervisor', 'arbitrator', 'driver']


@pytest.fixture(scope='module')
def prefix(tmp_path_factory):
    return valid_prefix(pathlib.Path(get_package_prefix('somanet')), tmp_path_factory.mktemp('valid') / 'prefix')


def run(version, name, prefix, fault='', kind=''):
    """Return what main() reports, and its exit status."""
    result = subprocess.run(
        [os.path.join(os.environ['BUILD'], f'{name}_{version}'), '--autostart',
         '--ros-args', '-p', 'ethercat_interface:=mock'],
        env={**os.environ, 'FAULT': fault, 'KIND': kind, 'RCUTILS_LOGGING_USE_STDOUT': '1',
             'AMENT_PREFIX_PATH': f'{prefix}:{os.environ["AMENT_PREFIX_PATH"]}'},
        capture_output=True, text=True, timeout=30)
    assert result.returncode in (0, 1), result.stdout + result.stderr
    return [name for name, message in MESSAGES.items() if re.search(message, result.stdout)], result.returncode


@pytest.mark.parametrize('name', NAMES)
def test_without_a_failure_both_report_nothing(prefix, name):
    assert run('states_only', name, prefix) == run('both', name, prefix) == ([], 0)


@pytest.mark.parametrize('kind', ['FAILURE', 'ERROR', 'throws'])
@pytest.mark.parametrize('fault', MESSAGES)
@pytest.mark.parametrize('name', NAMES)
def test_failure(prefix, name, fault, kind):
    status = int(fault in ('configure', 'activate') or name == 'driver')
    assert run('both', name, prefix, fault, kind) == ([fault], status)
    # on_error() recovers in all three. The supervisor has none, and the one of ROS 2 returns SUCCESS
    missed = fault == 'cleanup' and kind != 'FAILURE'
    assert run('states_only', name, prefix, fault, kind) == (([], 0) if missed else ([fault], status))
