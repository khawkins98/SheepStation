"""Package the host-approved catalogue as native Software Center resources."""

import hashlib
from . import APPS, macbinary, package_pngs
from .resources import suite
from .terminal import artwork


def shortcut(work, build, pin, repo, versions, library=None, documents=None):
    data = (build / "build/SoftwareCenter.bin").read_bytes()
    if data[69:73] != b"UcSc" or hashlib.sha256(data).hexdigest() != pin:
        raise ValueError("unexpected Software Center template")
    icons = []
    labels = b""
    for creator in (b"UcWb", b"UcCa"):
        _, package, paths = APPS[creator]
        icons.append(package_pngs(*repo, package, paths))
        version = versions[package].encode("ascii")
        if not 1 <= len(version) <= 31:
            raise ValueError("version too long")
        labels += bytes([len(version)]) + version
    icons.append(artwork())
    resources = {b"UVer": [(128, labels)]}
    if library is not None:
        resources[b"ULib"] = library[b"ULib"]
    if documents is not None:
        if library is None or len(documents) not in (4, 6):
            raise ValueError("missing document profiles")
        resources[b"UDsk"] = [(128, b"MAGR" if len(documents) == 4 else b"MAGRLP")]
        icons.extend(documents)
    for rid, images in enumerate(icons, 201):
        for kind, payload in suite(images).items():
            resources.setdefault(kind, []).append((rid, payload))
    target = work / "Software Center.bin"
    with target.open("xb") as out:
        out.write(
            macbinary(data, "Software Center", artwork(store=True), extra=resources)
        )
    return target
