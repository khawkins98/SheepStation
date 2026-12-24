"""Generate private build data from the same clean-room driver used by sheep."""
import hashlib
import os
import sys

_CORE = os.path.dirname(os.path.realpath(__file__))
if _CORE not in sys.path:
    sys.path.insert(0, _CORE)

import apm
import ata_driver


def emit():
    driver = ata_driver.padded_driver_image()
    ledger = ata_driver.PADDED_IDENTITIES
    if len(set(ledger)) != len(ledger) or hashlib.sha256(driver).hexdigest() != ledger[-1]:
        raise ValueError("append the new padded ATA driver identity to PADDED_IDENTITIES")
    if not ata_driver.COPY_ONLY_IDENTITIES.issubset(ledger[:-1]):
        raise ValueError("only historical ATA driver identities can be copy-only")
    active = [h for h in ledger[:-1] if h not in ata_driver.COPY_ONLY_IDENTITIES]
    # Keep disk-specific block counts and HFS names out of the compiled template.
    prefix = apm.synthetic_apm_prefix(3, driver)
    print("static const char *const stale_hashes[] = {")
    # C++ forbids empty arrays. An empty string cannot match a SHA-256.
    for identity in active or [""]:
        print(f'    "{identity}",')
    print("};")
    for name, data in (("mapping", prefix[:6*512]),
                       ("payload", driver)):
        print(f"static const uint8_t {name}[] = {{")
        for i in range(0, len(data), 24):
            print(",".join(map(str, data[i:i+24])) + ",")
        print("};")


if __name__ == "__main__":
    emit()
