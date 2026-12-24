"""Checks the files of the safety chain before a robot is started.

    ros2 run ultrabot_safety preflight --keystore DIRECTORY [--params FILE ...]

Reads and prints, changes nothing. Exit code 1 on any problem. No problem found does not make the
robot safe: see docs/security.md.
"""
import argparse
import pathlib
import sys
from datetime import datetime, timezone

import yaml
from ament_index_python.packages import get_package_share_directory

from ultrabot_safety.rights import PROCESSES

# In the public source of agv-platform, which uses them when the file is missing
PUBLISHED_PINS = ('03ac674216f3e15c761ee1a5e255f067953623c8b388b4459e13f978d7c846f4',
                  'd0763edaa9d9bd2a9516280e9044d885b06d6d56e5e7b5e1f2c5af77a8c1c5d6')
PROTECTIONS = ('require_deadman', 'enable_plausibility_check', 'enable_rate_limiting',
               'require_deadman_for_manual')


def _private(path):
    return [f'{path} can be read or changed by other users'] if path.stat().st_mode & 0o077 else []


def check_pins(config):
    path = config / 'maintenance_pins.yaml'
    if not path.is_file():
        return [f'{path} is missing: agv-platform would accept its published PINs']
    text = path.read_text().lower()
    return _private(path) + [f'{path} holds a published PIN' for pin in PUBLISHED_PINS if pin in text]


def check_certificate(config, now=None):
    found = []
    path, key = config / 'certified_safety_params.yaml', config / 'cert.key'
    try:
        info = yaml.safe_load(path.read_text())['certification']
        until = datetime.strptime(info['valid_until'], '%Y-%m-%dT%H:%M:%SZ')
    except (OSError, yaml.YAMLError, KeyError, TypeError, ValueError) as error:
        return [f'{path} cannot be read: {error}']
    if until.replace(tzinfo=timezone.utc) <= (now or datetime.now(timezone.utc)):
        found.append(f'the safety certificate expired on {until:%Y-%m-%d}')
    if str(info.get('certificate_id')).endswith('-ONLY'):
        found.append(f'the safety certificate is {info["certificate_id"]}')
    if path.stat().st_mode & 0o022:
        found.append(f'{path} can be changed by other users')
    return found + (_private(key) if key.is_file() else [f'{key} is missing'])


def check_keystore(keystore):
    if keystore is None:
        return ['no keystore: every node on the network can command the robot']
    found = []
    enclaves = keystore / 'enclaves/ultrabot'
    if (keystore / 'private').exists():
        found.append(f'{keystore / "private"} can make new rights: take it off the robot')
    for name, process in PROCESSES.items():
        if process.simulation:
            if (enclaves / name).exists():
                found.append(f'{enclaves / name} is a key for simulation')
            continue
        files = [enclaves / name / file for file in ('key.pem', 'cert.pem', 'permissions.p7s', 'governance.p7s')]
        missing = [str(file) for file in files if not file.is_file()]
        found += [f'{file} is missing' for file in missing]
        if not missing:
            found += _private(files[0])
    return found


def check_params(path):
    """agv-platform reads these switches from ordinary parameters, outside of the certificate."""
    def off(value, key=''):
        if isinstance(value, dict):
            return [name for key, inner in value.items() for name in off(inner, key)]
        return [key] if key.split('.')[-1] in PROTECTIONS and value is not True else []
    try:
        return [f'{path} switches {name} off' for name in off(yaml.safe_load(path.read_text()))]
    except (OSError, yaml.YAMLError) as error:
        return [f'{path} cannot be read: {error}']


def main():
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--config', type=pathlib.Path, help='configuration of agv-platform')
    parser.add_argument('--keystore', type=pathlib.Path)
    parser.add_argument('--params', type=pathlib.Path, nargs='*', default=[])
    args = parser.parse_args()
    config = args.config or pathlib.Path(get_package_share_directory('somanet')) / 'config'
    found = check_pins(config) + check_certificate(config) + check_keystore(args.keystore)
    for path in args.params:
        found += check_params(path)
    for line in found:
        print('PROBLEM', line)
    print(f'{len(found)} problems')
    sys.exit(1 if found else 0)
