"""Checks what agv-platform does not check itself, before the real robot is started.

agv-platform falls back to published maintenance PINs when their file is missing, and only
warns. This reads files and prints findings. It changes nothing. Exit code 1 on any finding.
"""
import argparse
import os
import sys
from datetime import datetime, timezone

import yaml
from ament_index_python.packages import get_package_share_directory

DEFAULT_PINS = '/etc/ultrabot/maintenance_pins.yaml'
# Both are in the public source of agv-platform.
PUBLISHED_HASHES = {
    '03ac674216f3e15c761ee1a5e255f067953623c8b388b4459e13f978d7c846f4',
    'd0763edaa9d9bd2a9516280e9044d885b06d6d56e5e7b5e1f2c5af77a8c1c5d6',
}


def check_pins(path):
    if not os.path.isfile(path):
        return [f'{path} is missing: maintenance mode would accept the published PIN 1234']
    found = []
    if os.stat(path).st_mode & 0o077:
        found.append(f'{path} can be read or changed by other users')
    with open(path) as file:
        text = file.read().lower()
    if any(value in text for value in PUBLISHED_HASHES):
        found.append(f'{path} holds a PIN that is published in the source code')
    return found


def check_certificate(config, now=None):
    now = now or datetime.now(timezone.utc)
    found = []
    with open(os.path.join(config, 'certified_safety_params.yaml')) as file:
        info = yaml.safe_load(file)['certification']
    until = datetime.strptime(info['valid_until'], '%Y-%m-%dT%H:%M:%SZ').replace(tzinfo=timezone.utc)
    if until <= now:
        found.append(f'the safety certificate expired on {until:%Y-%m-%d}')
    if info['certificate_id'] == 'SIMULATION-ONLY':
        found.append('the safety certificate is the simulation one')
    key = os.path.join(config, 'cert.key')
    if not os.path.isfile(key):
        found.append(f'{key} is missing: the supervisor will not start')
    elif os.stat(key).st_mode & 0o077:
        found.append(f'{key} can be read or changed by other users')
    return found


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--pins', default=DEFAULT_PINS)
    parser.add_argument('--config', help="agv-platform's config directory")
    args = parser.parse_args()
    config = args.config or os.path.join(get_package_share_directory('somanet'), 'config')
    found = check_pins(args.pins) + check_certificate(config)
    for line in found:
        print('PROBLEM', line)
    print(f'{len(found)} problems')
    sys.exit(1 if found else 0)
