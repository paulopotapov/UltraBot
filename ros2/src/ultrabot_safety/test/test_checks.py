import os
import shutil
import subprocess
import time
from datetime import timedelta

import pytest
import yaml
from ament_index_python.packages import get_package_prefix, get_package_share_directory

from ultrabot_safety.preflight import check_certificate, check_pins
from ultrabot_safety.sim_certificate import FILE, make_overlay
from ultrabot_safety.topics import violations

SOURCE = os.path.join(get_package_share_directory('somanet'), 'config')


def supervisor_output(prefix):
    """Start the real supervisor on the certificate in `prefix`; return what it says."""
    env = dict(os.environ, RCUTILS_COLORIZED_OUTPUT='0')
    if prefix:
        env['AMENT_PREFIX_PATH'] = f'{prefix}{os.pathsep}{env["AMENT_PREFIX_PATH"]}'
    program = os.path.join(
        get_package_prefix('somanet'), 'lib', 'somanet', 'safety_supervisor_node')
    process = subprocess.Popen(
        [program, '--autostart'], env=env, text=True,
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    time.sleep(3)
    process.terminate()
    return process.communicate(timeout=10)[0]


def overlay_config(prefix):
    return os.path.join(prefix, 'share', 'somanet', 'config')


def replace(path, old, new):
    with open(path) as file:
        text = file.read()
    assert old in text
    with open(path, 'w') as file:
        file.write(text.replace(old, new, 1))


def test_simulation_certificate_keeps_the_limits(tmp_path):
    prefix = make_overlay(str(tmp_path / 'p'))
    with open(os.path.join(SOURCE, FILE)) as a, open(os.path.join(overlay_config(prefix), FILE)) as b:
        original, copy = yaml.safe_load(a), yaml.safe_load(b)
    assert copy['safety_limits'] == original['safety_limits']
    assert copy['certification']['certificate_id'] == 'SIMULATION-ONLY'
    assert os.stat(os.path.join(overlay_config(prefix), 'cert.key')).st_mode & 0o077 == 0


def test_supervisor_accepts_the_simulation_certificate(tmp_path):
    assert 'Safety Supervisor active' in supervisor_output(make_overlay(str(tmp_path / 'p')))


def test_supervisor_refuses_the_upstream_certificate():
    """No key and expired. If this fails, somebody has signed again: review it."""
    assert 'Safety Supervisor active' not in supervisor_output(None)


def test_supervisor_refuses_an_expired_certificate(tmp_path):
    output = supervisor_output(make_overlay(str(tmp_path / 'p'), valid_for=timedelta(days=-1)))
    assert 'EXPIRED' in output
    assert 'Safety Supervisor active' not in output


def test_supervisor_refuses_changed_limits(tmp_path):
    prefix = make_overlay(str(tmp_path / 'p'))
    replace(os.path.join(overlay_config(prefix), FILE), 'value: 1.0', 'value: 3.0')
    output = supervisor_output(prefix)
    assert 'TAMPERING' in output
    assert 'Safety Supervisor active' not in output


def test_supervisor_refuses_another_key(tmp_path):
    prefix = make_overlay(str(tmp_path / 'p'))
    with open(os.path.join(overlay_config(prefix), 'cert.key'), 'w') as file:
        file.write('another key')
    output = supervisor_output(prefix)
    assert 'AUTHENTICITY CHECK FAILED' in output
    assert 'Safety Supervisor active' not in output


def test_preflight_finds_missing_public_and_open_pin_files(tmp_path):
    pins = tmp_path / 'pins.yaml'
    assert 'missing' in check_pins(str(pins))[0]
    pins.write_text('03ac674216f3e15c761ee1a5e255f067953623c8b388b4459e13f978d7c846f4')
    pins.chmod(0o644)
    assert len(check_pins(str(pins))) == 2
    pins.write_text('0' * 64)
    pins.chmod(0o600)
    assert check_pins(str(pins)) == []


def test_preflight_never_accepts_the_simulation_certificate(tmp_path):
    prefix = make_overlay(str(tmp_path / 'p'))
    assert check_certificate(overlay_config(prefix)) == ['the safety certificate is the simulation one']


def test_preflight_finds_expired_certificate_and_missing_key(tmp_path):
    shutil.copytree(SOURCE, tmp_path / 'config')
    found = check_certificate(str(tmp_path / 'config'))
    assert any('expired' in line for line in found)
    assert any('missing' in line for line in found)


@pytest.mark.parametrize('topic, name, expected', [
    ('cmd_vel', 'command_arbitrator', []),
    ('cmd_vel', 'rogue', [('cmd_vel', 'rogue')]),
    ('safety/fault_events', 'ultrabotos', [('safety/fault_events', 'ultrabotos')]),
])
def test_graph_audit_rules(topic, name, expected):
    assert violations({topic: [name]}) == expected
