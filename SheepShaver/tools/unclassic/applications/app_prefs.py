"""Host-owned, schema-validated per-workspace preferences for UnClassic apps.

All Linux guest homes and application profiles remain disposable. Only this
bounded host-side record survives across boots, and only closed values from
static render tables reach Linux configuration files.
"""

from copy import deepcopy
import json
from pathlib import Path

import catalog

FILENAME = "app-prefs-v1.json"
MAX_BYTES = 4096
VERSION = 1

DEFAULTS = {
    "desktop": {"ui_scale": "normal"},
    "galculator": {"show_menu_bar": False},
    "firefox": {"text_scale": "normal"},
}

ENUMS = {
    ("desktop", "ui_scale"): ("compact", "normal", "large"),
    ("firefox", "text_scale"): ("normal", "large", "xlarge"),
}

BOOLS = frozenset({("galculator", "show_menu_bar")})

_PLATINUM_SCALE_CSS = {
    "compact": (
        b'\nmenubar > menuitem, menu > menuitem { font: bold 11px "DejaVu Sans"; padding: 2px 5px; }\n'
        b"button { font-size: 11px; padding: 1px 4px; min-height: 16px; }\n"
    ),
    "normal": b"",
    "large": (
        b'\nmenubar > menuitem, menu > menuitem { font: bold 14px "DejaVu Sans"; padding: 4px 8px; }\n'
        b"button { font-size: 14px; padding: 3px 7px; min-height: 22px; }\n"
    ),
}

_GALCULATOR_CONF = {
    False: b"[general]\nshow_menu_bar=FALSE\n",
    True: b"[general]\nshow_menu_bar=TRUE\n",
}

_FIREFOX_USER_JS = {
    "normal": b"",
    "large": b'user_pref("font.minimum-size.x-western", 14);\n',
    "xlarge": b'user_pref("font.minimum-size.x-western", 16);\n',
}


def defaults():
    return deepcopy(DEFAULTS)


def _no_duplicate_keys(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError("duplicate preference key")
        result[key] = value
    return result


def validate_value(app, key, value):
    pair = (app, key)
    if pair in ENUMS:
        if type(value) is not str or value not in ENUMS[pair]:
            raise ValueError("invalid preference value")
        return value
    if pair in BOOLS:
        if type(value) is not bool:
            raise ValueError("invalid preference boolean")
        return value
    raise ValueError("unknown preference setting")


def parse_value(app, key, text):
    pair = (app, key)
    if pair in ENUMS:
        return validate_value(app, key, text)
    if pair in BOOLS:
        if text == "true":
            return True
        if text == "false":
            return False
        raise ValueError("expected true or false")
    raise ValueError("unknown preference setting")


def validate(data):
    if type(data) is not dict or set(data) != {"version", "apps"}:
        raise ValueError("invalid preferences document")
    if type(data["version"]) is not int or data["version"] != VERSION:
        raise ValueError("unsupported preferences version")
    apps = data["apps"]
    if type(apps) is not dict or not apps.keys() <= DEFAULTS.keys():
        raise ValueError("unknown preference application")
    result = defaults()
    for app, entries in apps.items():
        if type(entries) is not dict or not entries.keys() <= DEFAULTS[app].keys():
            raise ValueError("unknown preference key")
        for key, value in entries.items():
            result[app][key] = validate_value(app, key, value)
    return result


def load(root: Path):
    path = root / FILENAME
    try:
        raw = catalog._read(path, MAX_BYTES)
    except FileNotFoundError:
        return defaults()
    try:
        data = json.loads(
            raw.decode("utf-8"), object_pairs_hook=_no_duplicate_keys
        )
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise ValueError("malformed preferences document") from exc
    return validate(data)


def _save(root: Path, prefs: dict):
    validated = validate({"version": VERSION, "apps": prefs})
    encoded = json.dumps(
        {"version": VERSION, "apps": validated}, sort_keys=True, separators=(",", ":")
    ).encode("utf-8")
    if len(encoded) > MAX_BYTES:
        raise ValueError("oversized preferences document")
    catalog._replace(root / FILENAME, encoded, 0o600)
    return validated


def update(root: Path, app: str, key: str, value):
    prefs = load(root)
    prefs[app][key] = validate_value(app, key, value)
    return _save(root, prefs)


def reset(root: Path, app: str | None = None):
    if app is None:
        path = root / FILENAME
        try:
            if path.is_symlink():
                raise ValueError("refusing preference symlink")
            path.unlink()
        except FileNotFoundError:
            pass
        return defaults()
    if app not in DEFAULTS:
        raise ValueError("unknown preference application")
    prefs = load(root)
    prefs[app] = deepcopy(DEFAULTS[app])
    return _save(root, prefs)


def render_platinum_css(base_css: bytes, prefs: dict) -> bytes:
    validated = validate({"version": VERSION, "apps": prefs})
    scale = validated["desktop"]["ui_scale"]
    return base_css + _PLATINUM_SCALE_CSS[scale]


def render_galculator_conf(prefs: dict) -> bytes:
    validated = validate({"version": VERSION, "apps": prefs})
    return _GALCULATOR_CONF[validated["galculator"]["show_menu_bar"]]


def render_firefox_user_js(prefs: dict) -> bytes:
    validated = validate({"version": VERSION, "apps": prefs})
    return _FIREFOX_USER_JS[validated["firefox"]["text_scale"]]
