"""Signs a copy of the safety limits with a key that only exists during a test."""
import hashlib
import hmac
import re
import secrets
from datetime import datetime, timedelta, timezone

import yaml


def signed(text, valid_for=timedelta(days=1)):
    """Return the certificate file with a new signature and date, and its key. Same limits."""
    limits = yaml.safe_load(text)['safety_limits']
    canonical = ''.join(f'{name}={limits[name]["value"]:.6f};' for name in sorted(limits)).encode()
    key = secrets.token_hex(32)
    changes = {
        'hash': hashlib.sha256(canonical).hexdigest(),
        'hmac': hmac.new(key.encode(), canonical, hashlib.sha256).hexdigest(),
        'valid_until': (datetime.now(timezone.utc) + valid_for).strftime('%Y-%m-%dT%H:%M:%SZ'),
        'certificate_id': 'TEST-ONLY',
        'certified_by': 'NOBODY - test only',
    }
    for name, value in changes.items():
        text, count = re.subn(rf'^(  {name}: )".*"', rf'\g<1>"{value}"', text, flags=re.M)
        assert count == 1, name
    return text, key
