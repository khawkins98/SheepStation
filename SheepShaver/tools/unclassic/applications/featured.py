"""Featured application identities and the shared active.json format.

Offline setup must validate the same records as the package manager
without importing the guest launcher or package installation machinery.
"""

import json
import re

import catalog

# Package -> slot, expected desktop identity. Neither Exec
# nor Icon ever supplies a command, argument or pathname.
APPS = {
    "firefox": ("W", "Firefox", "/usr/lib/firefox/firefox %u"),
    "galculator": ("C", "Galculator", "galculator"),
}


def current(root):
    file = root / "active.json"
    if not file.exists():
        return {}, None
    return decode(catalog._read(file, 4096))


def decode(raw):
    data = json.loads(raw)
    apps, digest = data["apps"], data["sha256"]
    if (
        not isinstance(apps, dict)
        or not apps.keys() <= APPS.keys()
        or not re.fullmatch("[a-f0-9]{64}", digest)
    ):
        raise ValueError("invalid package catalogue")
    for version in apps.values():
        if not re.fullmatch(r"[0-9][A-Za-z0-9._+-]{0,80}-r[0-9]+", version):
            raise ValueError("invalid package version")
    return apps, digest


def encode(apps, digest):
    return json.dumps(dict(apps=apps, sha256=digest), sort_keys=True).encode()


def publish(root, apps, digest):
    catalog._replace(root / "active.json", encode(apps, digest), 0o600)
