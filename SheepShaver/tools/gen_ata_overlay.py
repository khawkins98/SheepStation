"""Generate private build data from the same clean-room driver used by sheep."""
import hashlib

import apm
import ata_driver


def emit():
    driver = ata_driver.padded_driver_image()
    ledger = ata_driver.PADDED_IDENTITIES
    if len(set(ledger)) != len(ledger) or hashlib.sha256(driver).hexdigest() != ledger[-1]:
        raise ValueError("append the new padded ATA driver identity to PADDED_IDENTITIES")
    # Keep disk-specific block counts and HFS names out of the compiled template.
    prefix = apm.synthetic_apm_prefix(3, driver)
    print("static const char *const stale_hashes[] = {")
    for identity in ledger[:-1]:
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
