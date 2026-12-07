"""sheeplib — the shared library behind the `sheep` CLI (#355).

Modules:
  assets    — resolve the proprietary inputs a boot needs (assets.toml + precedence rules)
  hfs       — narrow read-only classic-HFS catalog and fork reader
  profiles  — read boot profiles via ss-slot-boot.sh --print-resolved (one parser, no drift)
  preflight — decide whether a boot can succeed BEFORE launching it
  dumps     — the developer dumps root ($NS_DUMPS_DIR / config / per-user default; #3646)

Stdlib only, on purpose: this has to run on a fresh clone with no venv, alongside the other
plain-python tools in this directory (fleet-boot.py, apm-tool, jit-analyze.py).
"""

__all__ = ["assets", "hfs", "profiles", "preflight"]
