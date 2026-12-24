"""The safety chain of agv-platform with keys: what each process can do, and what nobody can.

The supervisor, the arbitrator and the driver node are the real ones, on a mock drive. Every attempt
runs in a process of its own. The same attempt works for the process that has the right, so a refusal
is a refusal and not a mistake in the test.
"""
import json
import os
import pathlib
import subprocess
import sys
import textwrap
import time

import pytest
from ament_index_python.packages import get_package_prefix
from certificate import valid_prefix
from ultrabot_safety.keystore import make_keystore
from ultrabot_safety.rights import PROCESSES, PROTECTED

HERE = pathlib.Path(__file__).parent
SOMANET = pathlib.Path(get_package_prefix('somanet'))
ON_A_ROBOT = [name for name, process in PROCESSES.items() if not process.simulation]
COMMANDS = [topic for topic in PROTECTED if 'cmd' in topic]
STRANGERS = ('ultrabotos', 'operator_panel', 'monitor', None)

HEAD = """
import json, sys, time, rclpy
from rclpy._rclpy_pybind11 import RCLError
from geometry_msgs.msg import Twist
from nav_msgs.msg import Odometry
from std_msgs.msg import Bool, String
from std_srvs.srv import Trigger
from lifecycle_msgs.srv import ChangeState
from rcl_interfaces.srv import SetParameters
from rcl_interfaces.msg import Parameter
rclpy.init(args=sys.argv)
node = rclpy.create_node(NAME)
def spin(seconds, until=lambda: False):
    end = time.monotonic() + seconds
    while time.monotonic() < end and not until():
        rclpy.spin_once(node, timeout_sec=0.02)
    return bool(until())
# Both say whether somebody took it. DDS lets no topic or client exist without the right to it
def call(kind, name, request):
    try:
        client = node.create_client(kind, name)
    except RCLError:
        return None
    if not client.wait_for_service(5):
        return None
    future = client.call_async(request)
    rclpy.spin_until_future_complete(node, future, timeout_sec=3)
    return future.result()
def publish(kind, topic, message, seconds):
    try:
        publisher = node.create_publisher(kind, topic, 10)
    except RCLError:
        return 'refused'
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        publisher.publish(message)
        spin(0.03)
    return 'sent'
def answer(value):
    print('ANSWER', json.dumps(value), flush=True)
"""


class Chain:
    def __init__(self, folder):
        self.folder, self.processes = folder, []
        self.keystore = folder / 'keystore'
        make_keystore(self.keystore)
        (self.keystore / 'private').rename(folder / 'private')  # nothing here needs it

    def start(self, command, enclave, stdout=None, **env):
        """Run `command` with the key of `enclave`, or as somebody without one."""
        environment = {**os.environ, 'RCUTILS_LOGGING_BUFFERED_STREAM': '0', **env}
        if enclave:
            environment.update(ROS_SECURITY_KEYSTORE=str(self.keystore), ROS_SECURITY_ENABLE='true',
                               ROS_SECURITY_STRATEGY='Enforce')
            command = [*command, '--ros-args', '--enclave', f'/ultrabot/{enclave}']
        return subprocess.Popen([str(part) for part in command], env=environment, text=True,
                                stdout=stdout, stderr=subprocess.STDOUT)

    def start_all(self):
        # A certificate of this test: the one in agv-platform expired
        config = valid_prefix(SOMANET, self.folder / 'config')
        path = f'{config}:{os.environ["AMENT_PREFIX_PATH"]}'
        nodes = SOMANET / 'lib/somanet'
        for command, enclave, env in (
            ([os.environ['MOCK_DRIVER'], '--ros-args', '-p', 'ethercat_interface:=mock'], 'driver', {}),
            ([sys.executable, HERE / 'virtual_operator.py'], 'operator', {}),
            ([nodes / 'safety_supervisor_node', '--autostart'], 'supervisor', {'AMENT_PREFIX_PATH': path}),
            ([nodes / 'command_arbitrator_node', '--autostart'], 'arbitrator', {}),
        ):
            log = open(self.folder / f'{enclave}.log', 'w')
            self.processes.append(self.start(command, enclave, log, **env))

    def begin(self, enclave, code):
        name = PROCESSES[enclave].node if enclave else 'stranger'
        program = f'NAME = {name!r}\n' + HEAD + textwrap.dedent(code)
        return self.start([sys.executable, '-c', program], enclave, subprocess.PIPE)

    def end(self, process):
        output = process.communicate(timeout=60)[0]
        answers = [line[7:] for line in output.splitlines() if line.startswith('ANSWER ')]
        assert len(answers) == 1, output
        return json.loads(answers[0])

    def run(self, enclave, code):
        return self.end(self.begin(enclave, code))

    def release(self):
        """The panel asks, the operator releases."""
        return self.run('operator_panel', """
            result = call(Trigger, 'operator/reset', Trigger.Request())
            answer(bool(result and result.success))
        """)

    def watch(self, seconds=8):
        """What the monitor, which may read all, sees until it ends."""
        return self.begin('monitor', f"""
            seen = dict(commands=[], events=[], speed=0.0, stop=None)
            for topic in {COMMANDS!r}:
                node.create_subscription(Twist, topic, lambda m: seen['commands'].append(m.linear.x), 100)
            node.create_subscription(String, 'safety/fault_events', lambda m: seen['events'].append(m.data), 100)
            node.create_subscription(Bool, 'safety_stop', lambda m: seen.update(stop=m.data), 100)
            node.create_subscription(
                Odometry, 'odom', lambda m: seen.update(speed=max(seen['speed'], abs(m.twist.twist.linear.x))), 100)
            spin({seconds})
            seen['commands'] = sorted({{round(c, 3) for c in seen['commands']}})
            answer(seen)
        """)


@pytest.fixture(scope='module')
def chain(tmp_path_factory):
    chain = Chain(tmp_path_factory.mktemp('chain'))
    chain.start_all()
    try:
        # The supervisor stops while the others still start. The first release is a person's too
        end = time.monotonic() + 60
        while not chain.release():
            assert time.monotonic() < end, 'the chain did not start'
        yield chain
    finally:
        for process in chain.processes:
            process.kill()
            process.wait()
        for log in chain.folder.glob('*.log'):
            print(f'--- {log.name}\n{log.read_text()[-3000:]}')


def send(topic, speed=0.077, seconds=4):
    return f"""
        message = Twist()
        message.linear.x = {speed}
        spin(1)
        answer(publish(Twist, {topic!r}, message, {seconds}))
    """


def test_the_chain_moves_for_navigation(chain):
    watch = chain.watch()
    assert chain.run('navigation', send('cmd_vel_auto')) == 'sent'
    seen = chain.end(watch)
    assert 0.077 in seen['commands'] and seen['speed'] > 0.03, seen
    assert not seen['stop']


@pytest.mark.parametrize('enclave, topic', [
    (enclave, topic) for enclave in (*STRANGERS, 'navigation', 'operator') for topic in COMMANDS
    if not enclave or topic not in PROCESSES[enclave].publishes])
def test_nobody_else_can_command(chain, enclave, topic):
    if enclave:  # a key without this right
        assert chain.run(enclave, send(topic)) == 'refused'
        return
    watch = chain.watch(6)
    assert chain.run(enclave, send(topic, 0.055, 2)) == 'sent'
    seen = chain.end(watch)
    assert seen['stop'] is not None or seen['commands'], 'the monitor saw nothing'
    assert 0.055 not in seen['commands'], seen


@pytest.mark.parametrize('enclave, name', [
    (enclave, name) for enclave in (*ON_A_ROBOT, None)
    for name in ('safety_supervisor', 'command_arbitrator', 'somanet_driver')
    if not enclave or PROCESSES[enclave].node != name])
def test_nobody_can_switch_the_nodes_or_change_their_parameters(chain, enclave, name):
    assert chain.run(enclave, f"""
        change = ChangeState.Request()
        change.transition.id = 4
        first = call(ChangeState, {name + '/change_state'!r}, change)
        second = call(SetParameters, {name + '/set_parameters'!r}, SetParameters.Request(parameters=[Parameter()]))
        answer([first is None, second is None])
    """) == [True, True]


def test_only_the_operator_releases_a_stop(chain):
    assert chain.run('operator', """
        answer(publish(String, 'safety/fault_events', String(data='FAULT: test'), 1))
    """) == 'sent'
    assert chain.end(chain.watch(3))['stop'] is True
    for enclave in (*STRANGERS, 'navigation'):
        watch = chain.watch(6)
        assert chain.run(enclave, """
            spin(1)
            answer(publish(String, 'safety/fault_events', String(data='CLEAR'), 2))
        """) == ('refused' if enclave else 'sent')
        seen = chain.end(watch)
        assert seen['stop'] is True and seen['events'] == [], (enclave, seen)
    for enclave in ('ultrabotos', 'monitor', 'navigation', None):
        assert chain.run(enclave, """
            answer(call(Trigger, 'operator/reset', Trigger.Request()) is None)
        """), enclave
    assert chain.release()
    assert not chain.end(chain.watch(3))['stop']


def test_ultrabotos_reads_only_its_own_topics(chain):
    assert chain.run('ultrabotos', """
        seen = set()
        node.create_subscription(Odometry, 'odom', lambda m: seen.add('odom'), 10)
        try:
            node.create_subscription(Twist, 'cmd_vel', lambda m: seen.add('cmd_vel'), 10)
        except RCLError:
            seen.add('refused')
        spin(4)
        answer(sorted(seen))
    """) == ['odom', 'refused']


def test_without_its_key_a_process_does_not_start(chain):
    process = chain.start([sys.executable, '-c', 'NAME = "x"\n' + HEAD + 'answer("started")'],
                          'an_enclave_that_does_not_exist', subprocess.PIPE)
    output = process.communicate(timeout=30)[0]
    assert process.returncode != 0 and 'ANSWER' not in output
