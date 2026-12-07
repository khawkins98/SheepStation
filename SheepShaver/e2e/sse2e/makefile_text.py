"""Read SheepShaver/Makefile together with literal `include mk/*.mk` fragments."""

from __future__ import annotations

import re
from pathlib import Path

_INCLUDE_RE = re.compile(r"^(-?)include\s+(.+)$")


def read_makefile_text(entry: Path) -> str:
    """Return *entry* concatenated with literal ``include mk/...`` files it references.

    Resolves included fragments relative to ``entry.parent``, guards against
    include cycles via resolved paths, and fails closed if a non-optional
    ``include`` target is missing or escapes ``entry.parent``.
    """
    base = entry.resolve().parent
    seen: set[Path] = set()
    texts: list[str] = []

    def _walk(path: Path) -> None:
        real = path.resolve()
        if real in seen:
            return
        seen.add(real)
        text = path.read_text()
        texts.append(text)
        for line in text.splitlines():
            match = _INCLUDE_RE.match(line.strip())
            if not match:
                continue
            optional = match.group(1) == "-"
            for token in match.group(2).split():
                if not token.startswith("mk/") or "$" in token or any(ch in token for ch in "*?["):
                    continue
                inc = (base / token).resolve()
                try:
                    inc.relative_to(base)
                except ValueError as exc:
                    raise ValueError(f"include escapes Makefile directory: {token}") from exc
                if not inc.exists():
                    if optional:
                        continue
                    raise FileNotFoundError(inc)
                _walk(inc)

    _walk(entry)
    return "\n".join(texts)
