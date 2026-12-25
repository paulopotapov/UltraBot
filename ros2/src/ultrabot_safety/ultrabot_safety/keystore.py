"""Writes the keys and rights of each process of rights.py, for SROS2.

    ros2 run ultrabot_safety make_keystore DIRECTORY

The keys are secret and belong to one robot: never commit them. The directory `private` holds the key
that makes new rights. Take it off the robot; nothing needs it to run. Give each process its own key:

    export ROS_SECURITY_KEYSTORE=DIRECTORY ROS_SECURITY_ENABLE=true ROS_SECURITY_STRATEGY=Enforce
    ros2 run PACKAGE EXECUTABLE --ros-args --enclave /ultrabot/NAME

--simulation adds the processes that only exist without hardware. Never use such a keystore on a robot.

All three variables are needed. Without Enforce, a process without a key starts without protection.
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

from ultrabot_safety.rights import PROCESSES

PREFIX = '/ultrabot/'
EVERY_NODE = ('rosout', 'parameter_events')


def names(simulation=False):
    return [name for name, process in PROCESSES.items() if simulation or not process.simulation]


def _group(kind, right, items):
    if not items:
        return ''
    inner = ''.join(f'<{kind}>{escape(item)}</{kind}>' for item in sorted(items))
    return f'<{kind}s {right}="ALLOW">{inner}</{kind}s>'


def policy(simulation=False):
    """Return the rights in the format of SROS2. Only what is allowed is written.

    There are no DENY rules on purpose. Cyclone DDS applies one that is meant for publishers to
    subscribers too, so the supervisor could not have read `cmd_vel`.
    """
    parts = ['<?xml version="1.0" encoding="UTF-8"?>\n<policy version="0.2.0"><enclaves>']
    for name in names(simulation):
        process = PROCESSES[name]
        node = process.node
        parts.append(
            f'<enclave path="{PREFIX}{name}"><profiles><profile ns="/" node="{node}">'
            + _group('topic', 'publish', {*EVERY_NODE, f'{node}/transition_event', *process.publishes})
            + _group('topic', 'subscribe', process.reads)
            # Its own parameters and lifecycle: it offers them, and nobody has the right to call them
            + _group('service', 'reply', {f'{node}/*', *process.serves})
            + _group('service', 'request', process.calls)
            + _group('action', 'execute', process.acts)
            + _group('action', 'call', process.asks)
            + '</profile></profiles></enclave>')
    parts.append('</enclaves></policy>\n')
    return ''.join(parts)


def make_keystore(directory, simulation=False):
    root = pathlib.Path(directory)
    if root.exists() and any(root.iterdir()):
        raise SystemExit(f'{root} is not empty; keys are never overwritten')
    root.mkdir(mode=0o700, parents=True, exist_ok=True)
    root.chmod(0o700)
    old = os.umask(0o077)
    try:
        with tempfile.NamedTemporaryFile('w', suffix='.xml') as file, _new_cryptography():
            file.write(policy(simulation))
            file.flush()
            sros2.keystore.create_keystore(root)
            for name in names(simulation):
                sros2.keystore.create_enclave(root, PREFIX + name)
                sros2.keystore.create_permission(root, PREFIX + name, pathlib.Path(file.name))
    finally:
        os.umask(old)


@contextlib.contextmanager
def _new_cryptography():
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
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('directory')
    parser.add_argument('--simulation', action='store_true')
    args = parser.parse_args()
    make_keystore(args.directory, args.simulation)
