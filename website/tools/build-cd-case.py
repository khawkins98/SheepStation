#!/usr/bin/env python3
"""Compose editable CD inserts from lossless source images; never resample screenshots.

All perspective belongs to cd-case.js, once, at the physical face level. Keeping
the printed design flat prevents a GUI update from inventing a new camera angle.
"""
import base64
import json
from pathlib import Path
from xml.sax.saxutils import escape

ROOT = Path(__file__).resolve().parents[1]
ASSETS = ROOT / 'assets'
OUT = ASSETS / 'cd-case'


def image(name, x, y, width, height, extra=''):
    source = ASSETS / name
    encoded = base64.b64encode(source.read_bytes()).decode('ascii')
    return (f'<image x="{x}" y="{y}" width="{width}" height="{height}" '
            f'href="data:image/{source.suffix.lstrip(chr(46))};base64,{encoded}" preserveAspectRatio="xMidYMid meet" {extra}/>')


def text(x, y, value, size=28, extra=''):
    return f'<text x="{x}" y="{y}" font-size="{size}" {extra}>{escape(value)}</text>'


def svg(body, title, width=1400, height=1250):
    return f'''<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="{height}" viewBox="0 0 {width} {height}">
<title>{escape(title)}</title>
<style>text{{font-family:Georgia,'Times New Roman',serif;fill:#111}}.sans{{font-family:Arial,Helvetica,sans-serif}}</style>
<rect width="100%" height="100%" fill="#fff"/>{body}</svg>
'''


def front(design):
    source = 'copland-studies/silicon/art.webp'
    # Enlarge the original square art without stretching it. This fixed crop
    # keeps the processor intact while filling the front above the title.
    art = '<defs><clipPath id="cover-art"><rect x="65" y="105" width="1270" height="730"/></clipPath></defs>'
    art += '<g clip-path="url(#cover-art)">' + image(source, 65, -105, 1270, 1270) + '</g>'
    title = text(60, 65, 'SheepStation', 40)
    title += '<rect x="1040" y="28" width="290" height="43" fill="none" stroke="#111" stroke-width="2"/>'
    title += text(1185, 58, 'PRE-RELEASE', 24, 'text-anchor="middle" class="sans" letter-spacing="2"')
    title += text(60, 1020, 'SheepStation', 185, 'textLength="1270" lengthAdjust="spacingAndGlyphs"')
    title += text(65, 1085, 'Mac OS 9.2.2 on Apple silicon', 44)
    title += '<path d="M65 1120H1335" stroke="#ed430c" stroke-width="3"/>'
    title += text(65, 1160, 'PowerPC to ARM64 · JIT + AltiVec · Sound · Accelerated graphics', 25, 'class="sans"')
    title += text(65, 1206, 'Requires your own Mac OS installer. Mac OS and Apple ROMs are not included.', 20, 'class="sans"')
    title += text(1335, 1206, 'SheepShaver lineage', 24, 'text-anchor="end" font-style="italic"')
    return svg(title + art, f'SheepStation pre-release CD front: {design}')


def build_back():
    back = text(65, 100, 'SheepStation Pre-release', 58)
    back += text(65, 155, 'A classic Mac. With rocket boots.', 36)
    back += '<path d="M65 188H1335" stroke="#ed430c" stroke-width="4"/>'
    for y, heading, body in [
        (260, 'PowerPC to ARM64', ['SheepStation carries SheepShaver’s thin design forward', 'with an Apple silicon JIT and NEON-accelerated AltiVec.']),
        (420, 'Creature comforts', ['Guided setup, a Library, and native macOS windows,', 'with sound, accelerated graphics, files, and outbound networking.']),
        (580, 'One deliberate focus', ['Mac OS 9.2.2 on an Apple silicon Mac.', 'Other Classic Mac OS releases remain best effort.']),
    ]:
        back += text(65, y, heading, 34, 'class="sans" font-weight="bold"')
        for n, line in enumerate(body):
            back += text(65, y+49+n*35, line, 26)
    back += image('ie5-sheepssl.webp', 825, 250, 510, 383)
    back += text(1080, 675, 'Internet Explorer 5 over HTTPS via SheepSSL', 20, 'class="sans" text-anchor="middle"')
    back += '<path d="M65 810H1335" stroke="#bbb" stroke-width="2"/>'
    back += text(65, 870, 'System requirements', 35, 'class="sans" font-weight="bold"')
    for n, line in enumerate(['Apple silicon · macOS Tahoe 26.2+ (packaged builds)', 'Your own universal Mac OS 9.2.2 installer', 'Space for your system disk and software']):
        back += text(65, 925+n*44, '• ' + line, 29)
    back += text(65, 1110, 'A hard fork of SheepShaver.', 27)
    back += text(65, 1160, 'Concept CD packaging, not a physical product offering. No Apple ROMs or Mac OS media included.', 22, 'class="sans"')
    back += text(65, 1200, 'Independent of Apple and the upstream SheepShaver project.', 22, 'class="sans"')
    return svg(back, 'SheepStation CD back cover')


def build_spine():
    spine = '<path d="M18 30H82" stroke="#ed430c" stroke-width="7"/>'
    spine += '<g transform="translate(52 100) rotate(90)">'
    spine += text(0, 0, 'SheepStation', 44)
    spine += text(620, 0, 'Pre-release', 27) + '</g>'
    spine += '<path d="M18 1200H82" stroke="#ed430c" stroke-width="7"/>'
    return svg(spine, 'SheepStation CD spine', 100, 1250)


def disc(design, underside=False):
    # The annular clip cuts a real transparent hub hole through every layer.
    # The artwork remains separate from case geometry, just like the inserts.
    definitions = '''<defs>
<radialGradient id="silver"><stop stop-color="#a6acb5"/><stop offset=".25" stop-color="#eff5f7"/><stop offset=".54" stop-color="#afb7c3"/><stop offset=".73" stop-color="#e5f7f5"/><stop offset=".88" stop-color="#d6cee4"/><stop offset="1" stop-color="#eaf0f3"/></radialGradient>
<clipPath id="disc"><path clip-rule="evenodd" d="M600 10a590 590 0 1 1 0 1180a590 590 0 1 1 0-1180M600 535a65 65 0 1 0 0 130a65 65 0 1 0 0-130"/></clipPath>
<path id="topline" d="M130 600a470 470 0 0 1 940 0"/>
</defs>'''
    body = '<g clip-path="url(#disc)"><circle cx="600" cy="600" r="590" fill="url(#silver)"/>'
    if not underside:
        body += image('copland-studies/silicon/art.webp', 30, 30, 1140, 1140)
        body += '<path d="M0 885H1200V1200H0Z" fill="#fff" fill-opacity=".96"/>'
        body += '<text font-family="Arial,Helvetica,sans-serif" font-size="38" letter-spacing="3" fill="#111" stroke="#fff" stroke-width="7" paint-order="stroke"><textPath href="#topline" startOffset="50%" text-anchor="middle">SHEEPSTATION</textPath></text>'
        body += text(600, 985, 'SheepStation', 88, 'text-anchor="middle"')
        body += text(600, 1040, 'Mac OS 9.2.2 on Apple silicon', 32, 'text-anchor="middle"')
        body += text(600, 1090, 'A hard fork of SheepShaver', 25, 'text-anchor="middle" class="sans"')
    else:
        body += '<path d="M110 220L1090 980M130 1010L1040 165" stroke="#fff" stroke-opacity=".28" stroke-width="100"/>'
    body += '<circle cx="600" cy="600" r="145" fill="url(#silver)" stroke="#c4c9d1" stroke-width="3"/><circle cx="600" cy="600" r="109" fill="none" stroke="#fff" stroke-width="7"/><circle cx="600" cy="600" r="70" fill="none" stroke="#929aa5" stroke-width="4"/><circle cx="600" cy="600" r="585" fill="none" stroke="#a9adb6" stroke-width="6"/></g>'
    return f'<svg xmlns="http://www.w3.org/2000/svg" width="1200" height="1200" viewBox="0 0 1200 1200"><title>SheepStation CD {"underside" if underside else "label: " + design}</title><style>text{{font-family:Georgia,serif;fill:#111}}.sans{{font-family:Arial,sans-serif}}</style>{definitions}{body}</svg>\n'


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    for design in ['silicon']:
        (OUT / f'front-{design}.svg').write_text(front(design))
        (OUT / f'disc-{design}.svg').write_text(disc(design))
    (OUT / 'back.svg').write_text(build_back())
    (OUT / 'spine.svg').write_text(build_spine())
    (OUT / 'disc-back.svg').write_text(disc('silicon', underside=True))
    (OUT / 'sources.json').write_text(json.dumps({
        'builder': 'tools/build-cd-case.py',
        'packagingInspiration': {'title': 'Copland Developer Release: Tools Edition', 'sharedBy': 'u/MrFahrenheit_451', 'community': 'r/VintageApple', 'url': 'https://www.reddit.com/r/VintageApple/comments/1g08bni/we_dreamed_about_this_os_for_years_in_the_90s/'},
        'screenshots': ['ie5-sheepssl.webp'],
        'artPanels': ['copland-studies/silicon/art.webp'],
        'note': 'Losslessly encoded WebP pixels embedded unchanged. SVG type and layout remain editable. All 3-D transforms belong to cd-case.js.'
    }, indent=2) + '\n')
    print('Built:', ', '.join(f.name for f in sorted(OUT.glob('*.svg'))))


if __name__ == '__main__':
    main()
