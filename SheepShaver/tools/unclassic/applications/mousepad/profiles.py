"""Reviewed single-process applications. No desktop entry is executable policy."""

# Each profile names an Alpine package and matching direct /usr/bin program.
# Wrappers, shell arguments, services and helpers that map another PID are
# intentionally outside this contract. The labels are Classic display text.
PROFILES = {
    "mousepad": "Mousepad",
    "abiword": "AbiWord",
    "gnumeric": "Gnumeric",
    "ristretto": "Ristretto",
}


def executable(package):
    if package not in PROFILES:
        raise ValueError("unapproved desktop application")
    # This package installs /usr/bin/gnumeric as a symlink. Pin its real
    # executable so /proc/PID/exe remains an exact comparison on both ends.
    if package == "gnumeric":
        return "/usr/bin/gnumeric-1.12.60"
    return "/usr/bin/" + package


if __name__ == "__main__":
    # Compile a closed table into the Linux worker. It receives only a key
    # via the private bootstrap archive, never a path or command from Mac OS.
    import re

    print("package main\nvar approved = map[string]string{")
    for package in PROFILES:
        if not re.fullmatch("[a-z][a-z0-9-]{0,30}", package):
            raise ValueError("unexpected package key")
        print(f'"{package}": "{executable(package)}",')
    print("}")
