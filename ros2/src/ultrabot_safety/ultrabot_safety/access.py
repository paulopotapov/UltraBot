"""Access control for the topics and services that move the robot or release a stop (SROS2).

agv-platform accepts a wheel command, or a CLEAR that releases a safety stop, from any node on
the network. This closes that from the outside, without a change in agv-platform. Every process
gets a key and a closed list of what it may publish and call. UltraBotOS can ask for a mission and
read some topics, nothing else.

make_keystore DIRECTORY writes the keys. They are secret and belong to one robot: never commit them.
Turn it on with ROS_SECURITY_KEYSTORE, ROS_SECURITY_ENABLE=true, ROS_SECURITY_STRATEGY=Enforce and
one --ros-args --enclave per process (stack.launch.py does it with keystore:=DIRECTORY).
"""
import argparse
import contextlib
import os
import pathlib
import tempfile
import types
from xml.sax.saxutils import escape

import sros2._utilities
import sros2.keystore
from cryptography.hazmat.primitives import hashes
from cryptography.hazmat.primitives.serialization import Encoding, pkcs7

PREFIX = '/ultrabot/'
SAFETY_NODES = ('somanet_driver', 'safety_supervisor', 'command_arbitrator')
COMMON = ('rosout', 'parameter_events', 'diagnostics')


class Enclave:
    """What a process may do. Everybody but UltraBotOS may also read every topic."""

    def __init__(self, publish=(), calls=(), nodes=(), serves=(), reads=('*',)):
        self.publish = {*COMMON, *publish}
        self.calls = set(calls)
        self.serves = {*serves, *(f'{node}/*' for node in nodes)}
        self.reads = set(reads)


ENCLAVES = {
    'driver': Enclave(
        nodes=('somanet_driver', 'virtual_sensors', 'joint_drive'), serves=('sim/inject_fault',),
        publish=('odom', 'safety/fault_events', 'somanet_driver/transition_event', 'joint_states',
                 'scan', 'imu', 'tf', 'sim/ground_truth', 'sim/left_wheel_velocity',
                 'sim/right_wheel_velocity')),
    'odometry': Enclave(nodes=('wheel_odometry',), publish=('odometry', 'tf')),
    'supervisor': Enclave(
        nodes=('safety_supervisor',),
        publish=('wheel_cmd_safe', 'safety_stop', 'safety_supervisor/transition_event')),
    'arbitrator': Enclave(
        nodes=('command_arbitrator',),
        publish=('cmd_vel', 'active_command_source', 'command_arbitrator/transition_event')),
    'operator': Enclave(
        nodes=('virtual_operator',), publish=('deadman_status', 'safety/fault_events'),
        calls=('request_mission', 'control_mission')),
    'operator_panel': Enclave(  # where a person asks for a reset or a mission from
        calls=('virtual_operator/reset', 'virtual_operator/hold_deadman', 'request_mission',
               'control_mission')),
    'manager': Enclave(
        nodes=('bringup_manager',), publish=('stack_ready',),
        calls=[f'{node}/{name}' for node in SAFETY_NODES for name in ('change_state', 'get_state')]),
    'monitor': Enclave(nodes=('graph_audit',)),
    'ultrabotos': Enclave(
        reads=('mission_status', 'safety_stop', 'odometry', 'diagnostics', 'map'),
        calls=('request_mission', 'control_mission')),
}


def _group(kind, item, names, *rights):
    if not names:
        return ''
    attributes = ''.join(f' {right}="ALLOW"' for right in rights)
    items = ''.join(f'<{item}>{escape(name)}</{item}>' for name in sorted(names))
    return f'<{kind}{attributes}>{items}</{kind}>'


def policy():
    """Only what is allowed is written: the rest is refused.

    There are no DENY rules on purpose. Cyclone DDS applies one that is meant for publishers to
    subscribers too, so the supervisor could not have read `cmd_vel`.
    """
    parts = ['<?xml version="1.0" encoding="UTF-8"?>\n<policy version="0.2.0"><enclaves>']
    for name, enclave in ENCLAVES.items():
        # Every node offers its own parameter services
        serves = enclave.serves | {f'{name}/*'}
        parts.append(
            f'<enclave path="{PREFIX}{name}"><profiles><profile ns="/" node="{name}">'
            + _group('topics', 'topic', enclave.publish, 'publish')
            + _group('topics', 'topic', enclave.reads, 'subscribe')
            + _group('services', 'service', serves, 'reply')
            + _group('services', 'service', enclave.calls, 'request')
            + '</profile></profiles></enclave>')
    parts.append('</enclaves></policy>\n')
    return ''.join(parts)


def make_keystore(directory):
    if os.path.exists(directory) and os.listdir(directory):
        raise SystemExit(f'{directory} is not empty; keys are never overwritten')
    os.makedirs(directory, mode=0o700, exist_ok=True)

    root = pathlib.Path(directory)
    with tempfile.NamedTemporaryFile('w', suffix='.xml') as file, _sros2_with_new_cryptography():
        file.write(policy())
        file.flush()
        sros2.keystore.create_keystore(root)
        for name in ENCLAVES:
            sros2.keystore.create_enclave(root, PREFIX + name)
            sros2.keystore.create_permission(root, PREFIX + name, pathlib.Path(file.name))


@contextlib.contextmanager
def _sros2_with_new_cryptography():
    """Let sros2 work with newer releases of cryptography than it was written for."""
    utilities = sros2._utilities
    ec, sign = utilities.ec, utilities._sign_bytes
    # It passes the curve as a class; now an instance is wanted
    utilities.ec = types.SimpleNamespace(
        SECP256R1=ec.SECP256R1(),
        generate_private_key=lambda curve, _=None: ec.generate_private_key(curve))
    # On Humble it signs through functions of OpenSSL that are no longer offered
    utilities._sign_bytes = lambda certificate, key, content: (
        pkcs7.PKCS7SignatureBuilder().set_data(content)
        .add_signer(certificate, key, hashes.SHA256())
        .sign(Encoding.SMIME, [pkcs7.PKCS7Options.Text, pkcs7.PKCS7Options.DetachedSignature]))
    try:
        yield
    finally:
        utilities.ec, utilities._sign_bytes = ec, sign


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('directory')
    make_keystore(parser.parse_args().directory)
