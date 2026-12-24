"""Makes a safety certificate that is only good for simulation.

The certificate in agv-platform expired on 2026-10-31 and its signing key is not in the
repository. The supervisor therefore refuses to start, and it should. This makes a separate copy of
the package's configuration, signed with a throw-away key, that the simulation launch files put in
front of the real one for the supervisor process only. The limits themselves are not changed.
"""
import hashlib
import hmac
import os
import re
import secrets
import shutil
from datetime import datetime, timedelta, timezone

import yaml
from ament_index_python.packages import get_package_share_directory

FILE = 'certified_safety_params.yaml'


def canonical(limits):
    return ''.join(f'{name}={limits[name]["value"]:.6f};' for name in sorted(limits))


def make_overlay(prefix, valid_for=timedelta(days=1), key=None):
    """Return `prefix`, now an ament prefix holding only somanet's configuration."""
    source = os.path.join(get_package_share_directory('somanet'), 'config')
    config = os.path.join(prefix, 'share', 'somanet', 'config')
    shutil.copytree(source, config)
    index = os.path.join(prefix, 'share', 'ament_index', 'resource_index', 'packages')
    os.makedirs(index)
    open(os.path.join(index, 'somanet'), 'w').close()

    path = os.path.join(config, FILE)
    with open(path) as file:
        text = file.read()
    document = yaml.safe_load(text)
    signed = canonical(document['safety_limits']).encode()
    if hashlib.sha256(signed).hexdigest() != document['certification']['hash']:
        raise ValueError('the limits in agv-platform do not match their own hash')

    key = key or secrets.token_hex(32)
    until = (datetime.now(timezone.utc) + valid_for).strftime('%Y-%m-%dT%H:%M:%SZ')
    changes = {
        'hmac': hmac.new(key.encode(), signed, hashlib.sha256).hexdigest(),
        'valid_until': until,
        'certified_by': 'NOBODY - simulation only',
        'certificate_id': 'SIMULATION-ONLY',
    }
    for name, value in changes.items():
        text, count = re.subn(rf'^(  {name}: )".*"', rf'\g<1>"{value}"', text, flags=re.M)
        if count != 1:
            raise ValueError(f'{name} not found in {FILE}')
    with open(path, 'w') as file:
        file.write(text)
    with open(os.path.join(config, 'cert.key'), 'w', opener=_private) as file:
        file.write(key)
    return prefix


def _private(path, flags):
    return os.open(path, flags, 0o600)
