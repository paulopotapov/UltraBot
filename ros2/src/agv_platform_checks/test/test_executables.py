"""Runs the patched main() of the three executables: what happens when a start succeeds and fails.

No hardware: the driver gets the name of a network interface that does not exist.
"""
import os
import pathlib
import shutil
import signal
import subprocess
import time

import pytest
import rclpy
from ament_index_python.packages import get_package_prefix
from certificate import signed
from lifecycle_msgs.srv import GetState

PREFIX = pathlib.Path(get_package_prefix('somanet'))


@pytest.fixture
def start(tmp_path):
    processes = []

    def run(name, *arguments, prefix=None):
        env = dict(os.environ, RCUTILS_LOGGING_USE_STDOUT='1', RCUTILS_LOGGING_BUFFERED_STREAM='0')
        if prefix:
            env['AMENT_PREFIX_PATH'] = f'{prefix}:{env["AMENT_PREFIX_PATH"]}'
        log = open(tmp_path / 'log', 'w+')
        process = subprocess.Popen([PREFIX / 'lib/somanet' / name, *arguments], env=env,
                                   stdout=log, stderr=subprocess.STDOUT)
        process.log = lambda: (tmp_path / 'log').read_text()
        processes.append(process)
        return process
    yield run
    for process in processes:
        if process.poll() is None:
            process.kill()
            process.wait()


def state_of(name, seconds=20):
    rclpy.init()
    try:
        node = rclpy.create_node('state_reader')
        client = node.create_client(GetState, f'/{name}/get_state')
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            if client.wait_for_service(1.0):
                future = client.call_async(GetState.Request())
                rclpy.spin_until_future_complete(node, future, timeout_sec=2.0)
                if future.result():
                    return future.result().current_state.label
        return None
    finally:
        rclpy.shutdown()


def valid_prefix(tmp_path):
    """Make a copy of the configuration with a certificate that this test signed."""
    prefix = tmp_path / 'prefix'
    config = prefix / 'share/somanet/config'
    shutil.copytree(PREFIX / 'share/somanet/config', config)
    index = prefix / 'share/ament_index/resource_index/packages'
    index.mkdir(parents=True)
    (index / 'somanet').touch()
    file = config / 'certified_safety_params.yaml'
    text, key = signed(file.read_text())
    file.write_text(text)
    (config / 'cert.key').write_text(key)
    return prefix


def test_supervisor_does_not_start_with_the_expired_certificate(start):
    process = start('safety_supervisor_node', '--autostart')
    assert process.wait(20) == 1
    assert 'Failed to configure SafetySupervisor lifecycle node' in process.log()


def test_supervisor_starts_with_a_valid_certificate(start, tmp_path):
    process = start('safety_supervisor_node', '--autostart', prefix=valid_prefix(tmp_path))
    assert state_of('safety_supervisor') == 'active', process.log()
    process.send_signal(signal.SIGINT)
    assert process.wait(20) == 0


def test_supervisor_waits_without_autostart(start, tmp_path):
    process = start('safety_supervisor_node', prefix=valid_prefix(tmp_path))
    assert state_of('safety_supervisor') == 'unconfigured', process.log()


def test_arbitrator_starts(start):
    process = start('command_arbitrator_node', '--autostart')
    assert state_of('command_arbitrator') == 'active', process.log()
    process.send_signal(signal.SIGINT)
    assert process.wait(20) == 0


def test_driver_does_not_start_without_its_interface(start):
    process = start('main', '--autostart', '--ros-args', '-p', 'ethercat_interface:=does_not_exist')
    assert process.wait(20) == 1
    assert 'Failed to activate Somanet lifecycle node' in process.log()
