import pathlib
import shutil

import pytest
import yaml
from ament_index_python.packages import get_package_share_directory
from ultrabot_safety.keystore import make_keystore, policy
from ultrabot_safety.preflight import (PUBLISHED_PINS, check_certificate, check_keystore, check_params,
                                       check_pins)
from ultrabot_safety.rights import PROCESSES, PROTECTED, publishers, violations

SOURCE = pathlib.Path(get_package_share_directory('somanet')) / 'config'


def test_one_process_at_most_for_each_step_of_the_chain():
    for topic in PROTECTED:
        expected = 2 if topic == 'safety/fault_events' else 1  # the operator, and the driver's faults
        assert len(publishers(topic)) <= expected, topic
    for closed in ('cmd_vel_semi_auto', 'cmd_vel_emergency', 'cmd_vel_test'):
        assert publishers(closed) == set()


def test_ultrabotos_can_only_ask_for_missions():
    rights = PROCESSES['ultrabotos']
    assert rights.publishes == () and rights.serves == ()
    assert set(rights.calls) == {'request_mission', 'control_mission'}


def test_no_process_may_call_a_service_of_a_safety_node():
    nodes = ('somanet_driver', 'safety_supervisor', 'command_arbitrator')
    assert not [call for process in PROCESSES.values() for call in process.calls if call.startswith(nodes)]
    assert 'DENY' not in policy(simulation=True)


@pytest.mark.parametrize('topic, node, expected', [
    ('cmd_vel', 'command_arbitrator', []),
    ('cmd_vel', 'other', [('cmd_vel', 'other')]),
    ('cmd_vel_test', 'command_arbitrator', [('cmd_vel_test', 'command_arbitrator')]),
])
def test_audit(topic, node, expected):
    assert violations({topic: [node]}) == expected


def test_keystore_is_private_and_never_overwritten(tmp_path):
    keystore = tmp_path / 'keys'
    make_keystore(keystore)
    assert [line for line in check_keystore(keystore)] == [
        f'{keystore / "private"} can make new rights: take it off the robot']
    open_files = [path for path in keystore.rglob('*') if not path.is_symlink() and path.stat().st_mode & 0o077]
    assert open_files == []
    with pytest.raises(SystemExit):
        make_keystore(keystore)
    shutil.rmtree(keystore / 'private')
    assert check_keystore(keystore) == []
    (keystore / 'enclaves/ultrabot/driver/key.pem').chmod(0o644)
    (keystore / 'enclaves/ultrabot/operator/key.pem').unlink()
    assert len(check_keystore(keystore)) == 2
    assert check_keystore(None)


def test_simulation_rights_are_only_made_on_request_and_refused_before_a_start(tmp_path):
    virtual = [name for name, process in PROCESSES.items() if process.simulation]
    assert virtual and not any(f'/ultrabot/{name}"' in policy() for name in virtual)
    assert all(f'/ultrabot/{name}"' in policy(simulation=True) for name in virtual)
    make_keystore(tmp_path / 'keys', simulation=True)
    assert sum('key for simulation' in line for line in check_keystore(tmp_path / 'keys')) == len(virtual)


def test_pins(tmp_path):
    pins = tmp_path / 'maintenance_pins.yaml'
    assert 'missing' in check_pins(tmp_path)[0]
    pins.write_text(PUBLISHED_PINS[0])
    pins.chmod(0o644)
    assert len(check_pins(tmp_path)) == 2
    pins.write_text('0' * 64)
    pins.chmod(0o600)
    assert check_pins(tmp_path) == []


def test_certificate(tmp_path):
    config = tmp_path / 'config'
    shutil.copytree(SOURCE, config)
    path, key = config / 'certified_safety_params.yaml', config / 'cert.key'
    path.chmod(0o644)
    found = check_certificate(config)
    assert any('expired' in line for line in found) and any('missing' in line for line in found)
    document = yaml.safe_load(path.read_text())
    document['certification'].update(valid_until='2999-01-01T00:00:00Z', certificate_id='X')
    path.write_text(yaml.safe_dump(document))
    key.write_text('key')
    key.chmod(0o600)
    assert check_certificate(config) == []
    document['certification']['certificate_id'] = 'TEST-ONLY'
    path.write_text(yaml.safe_dump(document))
    assert len(check_certificate(config)) == 1
    document['certification']['valid_until'] = 'soon'
    path.write_text(yaml.safe_dump(document))
    assert 'cannot be read' in check_certificate(config)[0]


@pytest.mark.parametrize('text, expected', [
    ('safety_supervisor: {ros__parameters: {require_deadman: true}}', 0),
    ('safety_supervisor: {ros__parameters: {require_deadman: false}}', 1),
    ('/**: {ros__parameters: {enable_plausibility_check: false, enable_rate_limiting: 0}}', 2),
    ('', 0), ('{', 1),
])
def test_params(tmp_path, text, expected):
    path = tmp_path / 'params.yaml'
    path.write_text(text)
    assert len(check_params(path)) == expected
