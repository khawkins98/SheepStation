#!/usr/bin/env python3
"""Check the static site's local dependency graph and stage only publishable files.

This validates local links/anchors, case-exact paths, SVG XML well-formedness, and
declared runtime assets; it does not fetch external URLs or establish release
availability, browser layout, or product support.
"""
import argparse
from html.parser import HTMLParser
import json
from pathlib import Path
import re
import shutil
from urllib.parse import unquote, urlsplit
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
REPO = ROOT.parent


def has_exact_case(target: Path, base: Path) -> bool:
    """Verify exact directory-entry casing so macOS APFS does not hide Linux 404s."""
    cur = base
    for part in target.relative_to(base).parts:
        try:
            entries = {entry.name for entry in cur.iterdir()}
        except OSError:
            return False
        if part not in entries:
            return False
        cur = cur / part
    return True


class Page(HTMLParser):
    def __init__(self, text):
        super().__init__(convert_charrefs=True)
        self.ids = set()
        self.duplicates = set()
        self.refs = []
        self.json_errors = []
        self._in_json_script = False
        self._json_buf = []
        self.feed(text)

    def handle_starttag(self, tag, attrs):
        attrs = dict(attrs)
        if 'id' in attrs:
            if attrs['id'] in self.ids:
                self.duplicates.add(attrs['id'])
            self.ids.add(attrs['id'])
        if tag == 'script' and attrs.get('type') == 'application/json':
            self._in_json_script = True
            self._json_buf = []
        key = {'a': 'href', 'link': 'href', 'script': 'src', 'img': 'src',
               'image': 'href'}.get(tag)
        if key and attrs.get(key):
            self.refs.append(attrs[key])

    def handle_data(self, data):
        if self._in_json_script:
            self._json_buf.append(data)

    def handle_endtag(self, tag):
        if tag == 'script' and self._in_json_script:
            self._in_json_script = False
            raw = ''.join(self._json_buf).strip()
            if not raw:
                return
            try:
                payload = json.loads(raw)
            except json.JSONDecodeError as exc:
                self.json_errors.append(f'invalid inline JSON: {exc}')
                return
            if isinstance(payload, list):
                for item in payload:
                    if isinstance(item, dict) and isinstance(item.get('url'), str):
                        self.refs.append(item['url'])


def check():
    pages = {p: Page(p.read_text(encoding='utf-8')) for p in ROOT.glob('*.html')}
    errors = []
    published = set(pages)
    pending = list(pages)
    seen = set()
    for path, page in pages.items():
        errors.extend(f'{path.name}: duplicate id #{value}' for value in page.duplicates)
        errors.extend(f'{path.name}: {err}' for err in page.json_errors)
    while pending:
        path = pending.pop()
        if path in seen:
            continue
        seen.add(path)
        text = path.read_text(encoding='utf-8') if path.suffix in {'.html', '.css', '.js', '.svg'} else ''
        refs = list(pages[path].refs) if path in pages else []
        if path.suffix == '.css':
            refs += re.findall(r'url\([\'"]?([^\)\'"\s]+)', text)
        if path.name == 'site.js':
            refs += ['assets/' + value for value in re.findall(r"src:'([^']+)'", text)]
        if path.name == 'cd-case.js':
            # These names are assembled at runtime by the single Silicon design.
            refs += ['assets/cd-case/' + name for name in
                     ['front-silicon.svg', 'back.svg', 'spine.svg',
                      'disc-silicon.svg', 'disc-back.svg']]
        if path.suffix == '.svg':
            try:
                ET.fromstring(text)
            except ET.ParseError as exc:
                errors.append(f'{path.name}: invalid SVG XML: {exc}')
            refs += re.findall(r'(?:href|xlink:href)="([^"]+)"', text)
        for ref in refs:
            parts = urlsplit(ref)
            if parts.scheme or parts.netloc:
                continue
            if parts.path.startswith('/'):
                errors.append(f'{path.name}: root-relative URL breaks project Pages: {ref}')
                continue
            target = (path.parent / unquote(parts.path)).resolve() if parts.path else path
            if not target.is_relative_to(ROOT):
                errors.append(f'{path.name}: URL escapes website: {ref}')
            elif not target.is_file() or not has_exact_case(target, ROOT):
                errors.append(f'{path.name}: missing or mis-cased local file: {ref}')
            else:
                if parts.fragment and target in pages and unquote(parts.fragment) not in pages[target].ids:
                    errors.append(f'{path.name}: missing anchor: {ref}')
                if target not in published:
                    published.add(target)
                    pending.append(target)
        if path.suffix in {'.html', '.css', '.js', '.svg'} and re.search(
            r'file://|/Users/|output/concepts/|khawkins98/NewSheep', text, re.IGNORECASE
        ):
            errors.append(f'{path.name}: local workstation, study, or private-repo URL in published source')
        # Standing website style rule: avoid em dashes in HTML pages and JS UI copy;
        # use colons, semicolons, periods, commas, or parentheses instead.
        if path.suffix in {'.html', '.js'} and re.search(r'\u2014|&mdash;|&#8212;|&#x2014;', text, re.IGNORECASE):
            errors.append(f'{path.name}: em dash found (use colons, semicolons, periods, or parentheses instead)')
    if errors:
        raise SystemExit('\n'.join(errors))
    total = sum(path.stat().st_size for path in published)
    print(f'SITE CHECK: PASS ({len(pages)} pages, {len(published)} publication files, {total / 1024 / 1024:.1f} MiB)')
    return published


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, help='stage a new or empty publication directory')
    args = parser.parse_args()
    files = check()
    if args.output:
        output = args.output.resolve()
        # Never erase an existing directory, nor stage into the website source or repository.
        if output == REPO or REPO.is_relative_to(output) or output.is_relative_to(REPO):
            parser.error('--output must be outside the repository')
        if output.exists() and not output.is_dir():
            parser.error('--output exists and is not a directory')
        if output.exists() and any(output.iterdir()):
            parser.error('--output must be new or empty')
        output.mkdir(parents=True, exist_ok=True)
        for path in files:
            target = output / path.relative_to(ROOT)
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(path, target)
        (output / '.nojekyll').touch()
        print(f'Staged website: {output}')


if __name__ == '__main__':
    main()
