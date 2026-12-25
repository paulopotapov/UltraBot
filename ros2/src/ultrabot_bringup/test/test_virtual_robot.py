"""The whole chain without hardware, with keys: it moves, it stops, and devices fail."""
import pathlib

import pytest
from ament_index_python.packages import get_package_prefix
from std_srvs.srv import SetBool
from ultrabot_bringup.simulation_certificate import make_overlay
from ultrabot_bringup.testing import end, launch, running
from ultrabot_safety.preflight import check_certificate


@pytest.fixture(scope='module')
def started(tmp_path_factory):
    with running(tmp_path_factory.mktemp('robot'), 'ultrabot_bringup', 'virtual_robot.launch.py') as robot:
        yield robot


@pytest.fixture
def robot(started):
    started.ready()
    return started


def test_it_moves_and_the_sensors_agree(robot):
    assert robot.silent() == []
    start, wall = robot.place, robot.latest['scan'].ranges[180]  # straight ahead
    wheel = robot.latest['joint_states'].position[0]
    robot.drive(0.12, 4)
    robot.drive(0.0, 1)
    robot.spin(0.3)
    moved = robot.place[0] - start[0]
    assert moved > 0.3 and not robot.stop
    assert wall - robot.latest['scan'].ranges[180] == pytest.approx(moved, abs=0.06)
    assert (robot.latest['joint_states'].position[0] - wheel) * 0.085 == pytest.approx(moved, abs=0.03)


def test_letting_go_of_the_button_stops_until_a_reset(robot):
    robot.drive(0.12, 1.5)
    assert robot.speed > 0.05
    assert robot.call('operator/hold_button', SetBool.Request(data=False)).success
    assert robot.spin(1, lambda: robot.stop)
    assert robot.stands_still()
    assert not robot.reset(), 'reset without the button'
    assert robot.call('operator/hold_button', SetBool.Request(data=True)).success
    assert robot.stands_still()


def test_a_lost_drive_stops_the_robot(robot):
    robot.drive(0.12, 1.5)
    robot.stop = None
    assert robot.fault('drive', 'lost_connection')
    assert robot.spin(1, lambda: robot.stop)
    assert robot.stands_still()
    assert robot.silent() == ['joint_states'], 'only the encoders are gone'


@pytest.mark.parametrize('device, topic', [('lidar', 'scan'), ('imu', 'imu')])
def test_a_lost_sensor_is_silent_and_comes_back(robot, device, topic):
    assert robot.fault(device, 'unavailable')
    assert robot.silent() == [topic]
    assert robot.fault(device, 'none')
    assert robot.silent() == []


def test_a_stuck_wheel_turns_the_robot(robot):
    before = robot.place
    assert robot.fault('drive', 'left_wheel_stuck')
    robot.drive(0.08, 1.5)
    assert robot.place[2] - before[2] > 0.05
    assert robot.latest['joint_states'].velocity[0] == 0


def test_unknown_faults_are_refused(robot):
    assert not robot.fault('drive', 'nothing_like_this')
    assert not robot.fault('lamp', 'none')


def test_a_drive_that_does_not_start_ends_everything(tmp_path):
    with open(tmp_path / 'log', 'w') as log:
        process = launch(log, 'ultrabot_bringup', 'virtual_robot.launch.py', 'drive_fault_at_start:=refuse_initialize')
    try:
        process.wait(40)
    finally:
        end(process)
    text = (tmp_path / 'log').read_text()
    assert 'The drive did not start' in text
    assert 'exit code 1' in text, text


@pytest.mark.parametrize('robot_program', ['virtual_robot', 'gazebo_robot'])
def test_no_ethercat_in_the_simulated_robots(robot_program):
    """The name of a function of SOEM is in the driver for the real drives, and not in this one."""
    def has_soem(package, program):
        return b'ecx_config_init' in pathlib.Path(get_package_prefix(package), 'lib', package, program).read_bytes()
    assert has_soem('somanet', 'main')
    assert not has_soem('ultrabot_drivers', robot_program)


def test_preflight_refuses_the_simulation_certificate(tmp_path):
    config = pathlib.Path(make_overlay(str(tmp_path / 'p'))) / 'share/somanet/config'
    assert any('SIMULATION-ONLY' in line for line in check_certificate(config))
