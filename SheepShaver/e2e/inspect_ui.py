#!/usr/bin/env python3
"""Lightweight read-only live/offline Mac OS 9 UI inspection CLI."""
from __future__ import annotations

import sys

from sse2e.inspect_ui import main

if __name__ == "__main__":
    sys.exit(main())
