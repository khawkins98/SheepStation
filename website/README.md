# SheepStation website

The selected site is ordinary HTML and CSS, with no package manager or framework. Text and
navigation are available without JavaScript. `site.js` adds the landing-page setup gallery,
declarative `[data-deck]` slideshows and `<dialog>` lightbox, and download-page scroll sequence;
`cd-case.js` owns the interactive CD geometry. Relative URLs work at either a GitHub Pages project
path or a custom-domain root.

From the repository root:

```sh
python3 website/tools/check_site.py
python3 -m http.server 8000 --directory website
```

Open `http://localhost:8000/`. Edit the HTML directly for copy and navigation. `styles.css` owns
shared page styles, `landing.css` the magazine-style landing page and closing moon illustration,
`magazine.css` the Features 9-feature spread and live gallery (`product.html`), `setup-booklet.css`
the illustrated setup guide, and `brand.css` the brand lookbook. Keep shared navigation and footer
links consistent across the pages.

All pages describe the `v1.0.0-rc.4` release candidate and current `main` builds.
Hero pages wrap live native SDL3 Console captures inside a reusable CSS `.macbook-frame` so
screenshots can be refreshed without regenerating mockup artwork.

**Copy style (standing rule):** Do not use em dashes (`—`, `&mdash;`, `&#8212;`) in website HTML
pages or UI copy. Use colons, semicolons, periods, commas, or parentheses instead (and `·` or `:`
in page titles). `website/tools/check_site.py` enforces this rule in CI.

## Artwork

See [ARTWORK.md](ARTWORK.md) for sources, credits, and screenshot limits. Only selected publication
artwork is staged by `check_site.py` (earlier source studies remain under `assets/` for reference).
Screenshot WebPs use lossless encoding and preserve the original decoded pixels. Campaign
illustrations have compressed web exports. The pixel sheep retains its PNG. Prompts for selected
generated images remain beside the assets.

New interface captures and clips can be served from the maintainer's media host and referenced
by absolute URL. `check_site.py` doesn't validate those URLs, and `site.js` gallery entries must
stay local; see [media host](../CONTRIBUTING.md#media-host-for-images-and-clips).

The CD face layouts contain editable SVG text and embedded artwork. To rebuild them:

```sh
python3 website/tools/build-cd-case.py
```

The shallow case is a CSS 3D object. Scroll maps deterministically to front → back → front,
with a reflective underside and a printed disc extended beyond halfway at the end. Reduced
motion shows a static front with the disc extended. The standalone artwork page retains
pointer and keyboard rotation.

## Review and deployment

`.github/workflows/website.yml` validates local links, assets, JavaScript syntax, and the
publication file set on pull requests. It uploads a review artifact; it never deploys a PR.
`website/tools/check_site.py --output /tmp/sheepstation-site` produces the same publication
folder locally, excluding prompts, developer docs, and source artwork used only by the builder.

Deployment is dispatch-only, requires `main`, and uses the `github-pages` environment
(configured in Settings → Pages → Source → GitHub Actions). The workflow does not enable
Pages, change repository visibility, or publish automatically.

After merge and configuration, run the **Website** workflow on `main` with **Deploy site**
selected. The workflow uses GitHub's [custom Pages workflow](https://docs.github.com/en/pages/getting-started-with-github-pages/using-custom-workflows-with-github-pages)
artifact/deployment model. Download buttons point to the `v1.0.0-rc.4` release page
(`https://github.com/khawkins98/sheepstation/releases/tag/v1.0.0-rc.4`), with build-from-source
pointers to the public README. Verify the tag exists on GitHub Releases before deploying, and update
the links when a newer release replaces rc.4. The live hero captures show the native SDL3 Console from a development build.

Still to do for the 1.0 release (the `v1.0.0-rc.4` download links are prepared):

- Refresh the Finder and About This Computer captures from the packaged native SDL3 Console, and
  optionally refresh Guest Tools captures for Guest Tools 14 (16 wizard entries) and add an
  Automation (MCP) settings capture. Record the source and dimensions in ARTWORK.md.
- Add showcase captures / animated GIF of Panic's Audion (MP3 encoding & playback) and Photoshop
  7.0.1, plus matched cross-emulator benchmark comparisons (classic SheepShaver vs. SheepStation
  vs. QEMU) once measured and published in `docs/BENCHMARKS.md`.
