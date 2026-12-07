#!/usr/bin/env python3
"""Check the static site's local dependency graph and stage only publishable files.

This validates local links/anchors and declared runtime assets; it does not fetch
external URLs or establish release availability, browser layout, or product support.
"""
import argparse
from html.parser import HTMLParser
from pathlib import Path
import re
import shutil
from urllib.parse import unquote, urlsplit

ROOT = Path(__file__).resolve().parents[1]


class Page(HTMLParser):
    def __init__(self, text):
        super().__init__(convert_charrefs=True)
        self.ids = set()
        self.duplicates = set()
        self.refs = []
        self.feed(text)

    def handle_starttag(self, tag, attrs):
        attrs = dict(attrs)
        if 'id' in attrs:
            if attrs['id'] in self.ids:
                self.duplicates.add(attrs['id'])
            self.ids.add(attrs['id'])
        key = {'a': 'href', 'link': 'href', 'script': 'src', 'img': 'src',
               'image': 'href'}.get(tag)
        if key and attrs.get(key):
            self.refs.append(attrs[key])


def check():
    pages = {p: Page(p.read_text()) for p in ROOT.glob('*.html')}
    errors = []
    published = set(pages)
    pending = list(pages)
    seen = set()
    for path, page in pages.items():
        errors.extend(f'{path.name}: duplicate id #{value}' for value in page.duplicates)
    while pending:
        path = pending.pop()
        if path in seen:
            continue
        seen.add(path)
        text = path.read_text() if path.suffix in {'.html', '.css', '.js', '.svg'} else ''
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
            elif not target.is_file():
                errors.append(f'{path.name}: missing local file: {ref}')
            else:
                if parts.fragment and target in pages and unquote(parts.fragment) not in pages[target].ids:
                    errors.append(f'{path.name}: missing anchor: {ref}')
                if target not in published:
                    published.add(target)
                    pending.append(target)
        if path.suffix in {'.html', '.css', '.js'} and re.search(r'file://|/Users/|output/concepts/', text):
            errors.append(f'{path.name}: local workstation or study URL in published source')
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
        # Never erase an existing directory, nor stage into the source or repo.
        if output == ROOT or ROOT.is_relative_to(output) or output.is_relative_to(ROOT):
            parser.error('--output must be outside the website source')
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
