# Selected artwork and sources

The November 2026 website direction uses a magazine-style landing page, physical-object
illustrations, a booklet-style setup guide, and a shallow interactive CD case. Earlier layout,
packaging, and icon studies are not publication inputs.

## Credit

- Packaging inspiration: *Copland Developer Release: Tools Edition*. Thanks to
  [u/MrFahrenheit_451 on r/VintageApple](https://www.reddit.com/r/VintageApple/comments/1g08bni/we_dreamed_about_this_os_for_years_in_the_90s/)
  for sharing the original cover. This credits the shared reference, not authorship of Apple's
  original packaging. The credit appears on the download, artwork, and credits pages.
- Setup layout inspiration: the [original iMac booklet](https://archive.org/details/imacbooklet/mode/2up),
  preserved on Internet Archive. Original booklet pages are not redistributed here.
- Product page reference: maintainer-supplied photos of the Sonnet HARMONi G3 box and an Apple
  PowerBook G3 print spread. The detail strip takes its cue from the component cutouts and short
  feature captions, paired with SheepStation object illustrations.
- Features spread & editorial iconography (`product.html`, `index.html`, `setup.html`,
  `architecture.html`): Apple’s 1999 *Mac OS 9* 9-feature print sheet (archived on
  [ApfelWiki](https://www.apfelwiki.de/Main/MacOS9)), paired with original SheepStation Lunar Launch
  concept packaging (`rc2-box-lunar-launch.webp`), four feature cutouts (`rc2-tile-1-sheepssl.webp`,
  `rc2-tile-3-virtual-pc.webp`, `rc2-tile-8-pdf-printer.webp`, `rc2-tile-9-powerbook-sleep.webp`),
  and eight upgraded studio hardware/object cutouts (`rc2-icon-cockpit.webp`,
  `rc2-icon-ethernet.webp`, `rc2-icon-flux.webp`, `rc2-icon-cd-stack.webp`, `rc2-icon-disc.webp`,
  `rc2-icon-floppies.webp`, `rc2-icon-g4-sheep.webp`, and the vector-rendered Apple silicon MacBook
  cutout `rc2-icon-modern-mac.webp`), all hosted on
  `https://media.allaboutken.com/n/sheepstation/website/` rather than committed into git.
  Original Apple packaging artwork is not redistributed here. Interactive slideshows and the
  `product.html#gallery` application gallery also embed published live Mac OS 9.2.2 captures from the
  maintainer’s media host (`rc2-live-sheepssl-hn.webp` showing Internet Explorer 5 loading Hacker
  News via SheepSSL, `rc2-live-vpc-freedos-ver.webp` and `rc2-live-vpc-freedos-install.webp`
  showing Virtual PC 6.1 booting FreeDOS 1.2 via G4 little-endian mode, `SheepStation Settings`,
  `Finder → Special → Hibernate`, `LaserWriter 8` PDF printing, and `PowerBook3,2` battery telemetry).
- UnClassic editorial page (`unclassic.html`, `index.html`): generated concept studio cutouts
  for the fictional UnClassic 64 PCI coprocessor card (`unclassic-64-card.webp`, 1200×800), its
  2027 Edition retail concept box (`unclassic-64-box.webp`, 864×1152), and the closing
  *Sliders*-inspired wormhole editorial illustration (`unclassic-sliders-wormhole.webp`, 1200×800),
  all hosted on `https://media.allaboutken.com/n/sheepstation/website/`. Created with image
  generation referencing `assets/sheep.png`, `assets/rocket-campaign/campaign-arrival.webp`, and
  SheepStation’s late-1990s studio hardware cutouts; these are concept/editorial illustrations for
  the alternate-history page, not photographs of physical hardware.
- SheepStation (formerly NewSheep and SiliconSheep) builds on SheepShaver and the cebix, kanjitalk755, and rcarmo branches.
- `assets/sdl-logo.png` is Arne Claus’s [official SDL logo](https://www.libsdl.org/media/SDL_logo_b.png),
  kept as supplied. The [SDL project FAQ](https://wiki.libsdl.org/SDL3/FAQGeneral#is-there-an-official-logo)
  permits using the artwork to represent Simple DirectMedia Layer.

## Images

The selected processor, physical-object illustrations, lunar illustration, and CD art panel were
created using image generation with the supplied period references and project mascot. Exact prompts
are retained where available. The ATI box is an illustration based on period retail packaging; it
does not imply ATI sponsorship. The CD case is concept packaging, and hero pages wrap live native
Console screenshots in a reusable CSS `.macbook-frame`. Independent-project notices remain on the
site.

The rocket campaign retains its original portrait, `assets/rocket-campaign/platinum-moon-illustration.webp`,
and two AI-generated widescreen studies at 1664×936. `pale-moon-16x9.webp` stays close to the quiet
lunar palette and leaves room for copy. `daylight-16x9.webp` uses the blue-and-coral palette of the
orbital arrival artwork and is the preferred match for it. The widescreen studies are lossless
WebP source artwork for future use. The homepage footer uses the `campaign-arrival.webp` web
export, and the project story pairs it with `campaign-departure.webp`. `blue-visor-candidate.webp`
is the full-size alternate mascot study. Its 320 px web export, `blue-visor-editorial.webp`, is
used for editorial features and the lookbook. `assets/sheep.png` is the unhelmeted rocket-boot
source for the app, standalone engine, and Guest Tools setup icons. The browser favicon is a
32 px floating export of `assets/sheep.png`, `assets/apple-touch-icon.png` is a 180×180 opaque
Ice Platinum tile export for Safari and iOS bookmarks, and macOS app icons frame the sheep inside
an Ice Platinum squircle.

Guest Mac Dock icons (`brand.html#dock-icons`, `index.html#release-promo-modal`,
`product.html#display`, `architecture.html#native-console`, `download.html#whats-new`,
`setup.html#create-your-mac`): nine original
first-party Remastered Luminous Compact-Mac WebP exports hosted on
`https://media.allaboutken.com/n/sheepstation/website/` (`dock-icon-app-squircle.webp`,
`dock-icon-boot-squircle.webp`, `dock-icon-system7-squircle.webp`,
`dock-icon-macos8-squircle.webp`, `dock-icon-macos9-squircle.webp`,
`dock-icon-os93-squircle.webp` at 256×256; `dock-icon-os93-standalone.webp` at 512×512; and
`dock-icon-macos9-standalone.webp`, `dock-icon-macos8-standalone.webp` at 384×384).
All compact-Mac silhouettes are clean-room original illustrations (zero Apple logos or copied
Apple bitmaps), rendered from `SheepStation/assets/dock-icons/` with chassis-aligned scaling.

Social preview cards (`og:image`, 1200×630 WebP, hosted on
`https://media.allaboutken.com/n/sheepstation/website/`): four Graphite & Ice editorial cards
(`og-home.webp`, `og-download.webp`, `og-setup.webp`, `og-brand.webp`) pairing Georgia headlines
with live captures (`console-native-about.webp`, `setup-disk-choices.webp`) and the compact-Mac
icon family.

The CD generator (`tools/build-cd-case.py`) embeds the selected artwork panel and the unaltered
SheepSSL IE 5 screenshot (`ie5-sheepssl.webp`). Text and face geometry are code-native, so updated
screenshots do not require redrawing the packaging. For `v1.0.0-rc.5` (SheepStation OS 9.3 Beta 1),
`front-silicon.svg`, `disc-silicon.svg`, `back.svg`, `spine.svg`, and `sources.json` use
`assets/os93-beta1-c2-splash.webp`, a 640×480 lossless WebP export of the clean-room C2 startup
splash (`SheepStation/assets/os93-beta1-startup-screen.png`, preserving decoded RGBA pixel identity,
with zero Apple logos), framed inside the indigo cover window and the upper disc label so the C2
emblem and `SheepStation OS 9.3 / beta 1` type remain unclipped. The generated SVGs are checked in
and served directly (`assets/copland-studies/silicon/art.webp` is retained as the earlier silicon
processor study). There are no Desktop or Rocket variants in the selected site.

## Interface captures

- `console-native-finder` and `console-native-about`: window captures from a fresh SDL3 build of
  `2bc7afaae` on December 7, 2026, following the [Console cutover](https://github.com/khawkins98/NewSheep/pull/3829).
  Mac OS 9.2.2 with ROM v02.28 reached Finder from a private clone of the installed
  9.2.2 disk with guest-controlled Virtual Memory. The second view opens Finder’s About This
  Computer dialog. Both captures show only the 640×520 window with native managed chrome.
  Lossless WebP preserves the decoded RGBA pixels. These development-engine captures can be
  refreshed from the packaged release candidate.
- `console-user-startup`, `console-user-about`, and `console-user-netscape`: supplied by the
  maintainer on November 2, 2026. These show the alpha-era Console, before the native SDL3 cutover. They are original
  interface captures, not generated GUI artwork.
- `library-current`: packaged UI-tour capture from private-archive GUI modernization PR (`khawkins98/NewSheep#2805`). It is a
  nonbooting UI fixture, not guest execution evidence.
- `setup-live-20261203/setup-disk-choices`: the `04d-supported-media` shot from the surface
  tour (`SheepStation/test/webview/run-tour.sh` with `NS_TOUR_INSTALLER` set to the universal
  9.2.2 installer), on the renamed SheepStation app (main `c97d889a2`, ui-test build). WebDriver
  supplied only the native file-picker return value; production media validation was unchanged;
  the tour's isolated library and non-booting engine stub mean no Mac was created or started.
  Captured at 1x (600x660) and encoded as lossless WebP (decoded RGBA identical to the PNG). It
  replaces the 2026-11-03 capture, which showed the app's earlier name.
- `ie5-sheepssl`: the maintainer's `08a-ie5-example-com.png` guest-only VNC capture from
  [SheepSSL's default-on verification](https://github.com/khawkins98/NewSheep/pull/3788),
  archived at `23ff0921da77a0ae21ed8499e66b4a7e25e3fcc0`. It shows Example Domain in
  Internet Explorer 5 on the packaged SheepStation development build from `6c72b5380`.
  The lossless WebP preserves the 640×480 PNG's decoded RGBA pixels.
- `setup-live-20261103/macos-installer`: live guest framebuffer from the VM created by the
  2026-11-03 packaged New Mac wizard run (commit `288446439`), ready to
  install onto its fresh disk. The arm was the universal 9.2.2 installer with its own v02.28 ROM,
  native product profile, and guest Virtual Memory declined. The focused install stage passed,
  including installed-target boot. This is not a full golden-path or clean-second-Mac claim.
- `unclassic-live-{settings,software-center,firefox-wiki,geany,gimp,youtube}.webp` (hosted on
  `https://media.allaboutken.com/n/sheepstation/website/`): six 800×600 captures for the
  `unclassic.html#gallery` CSS 3D Cover Flow showcase, `index.html`, and `software.html#evolving`.
  `unclassic-live-settings` renders `SheepStation/src/settings/` (`Mac Settings → UnClassic`) from
  `6291f2c8` (`#133`) at a tight 4:3 framing scaled cleanly to 800×600; the five Mac OS 9.2.2
  shots (`software-center`, `firefox-wiki`, `geany`, `gimp`, `youtube`) are unmodified 800×600
  guest-only VNC framebuffer captures from `6291f2c8` (`#133`, including PR #126 unified Software
  Center & Finder artwork) on an isolated CoW clone of the Debian 13 ARM64 UnClassic runtime on
  Mac OS 9.2.2 with `v02.28` ROM, Coherent Memory, and the `SheepStation Daylight` desktop theme.
- `gt12-{disc-finder,setup-wizard,setup-review,dock,desktop-setup,network-check,system-preset}.webp`
  (hosted on `https://media.allaboutken.com/n/sheepstation/website/`): seven 640×480 unmodified
  guest-only VNC framebuffer captures from `main` (`3f0f223e`, PR #125, with `gt12-dock` and
  `gt12-network-check` recaptured from `6291f2c8` / `#133` on a tidied `Macintosh HD` desktop with
  `SheepStation Daylight` wallpaper) running Mac OS 9.2.2 (`newworld-native-product-v0228`,
  `v02.28` ROM, Coherent Memory) with the Guest Tools 12 virtual CD mounted. They showcase
  `Setup Guest Tools`, the new `Review your choices` confirmation screen, the optional clean-room
  `SheepStation Dock` floating over a `Desktop Setup` wallpapered desktop, `Desktop Setup`,
  `Network Check`, `System Preset`, and the `SheepStation Guest Tools` CD window in Finder.

- `gt14-setup-wizard.webp` and `gt14-disc-finder.webp` (hosted on
  `https://media.allaboutken.com/n/sheepstation/website/`): two 640×480 unmodified guest-only
  RPC/SHM framebuffer captures (`newworld-native-product-v0228`, `v02.28` ROM, Coherent Memory,
  `DSErrCode [$AF0] = 0000`, `NS_M18_ATAPI_DEVICE=1`) from `main` (`ca6570c13`) running Mac OS
  9.2.2 on a private APFS clone of `disk-apps-922` with the freshly built **Guest Tools 14**
  virtual CD mounted (`19` items, `16` wizard entries including `SheepStation Agent` and
  `Hosted OpenGL Preview`). Encoded with `cwebp -lossless -z 9`.
- `rc4-live-quake3-opengl.webp` (800×600), `rc4-live-gltron-opengl.webp` (715×525), and
  `rc4-live-cinebench-opengl.webp` (800×600) (hosted on
  `https://media.allaboutken.com/n/sheepstation/website/`): unmodified live Mac OS 9.2.2 guest
  framebuffer captures from the `game-benchmarks-20261220/worker1-opengl/` Hosted OpenGL Preview
  runs on SheepStation Display + Apple silicon Metal (`1c-quake3-800x600-vmoff/arena-action.png`,
  `3a-gltron-800x600-vmon/race-1.png`, and `2a-cinebench-800x600-vmon/finished-full.png` showing
  `1212 CB-GFX`). Encoded with `cwebp -lossless -z 9`.
- `rc4-ui-display.webp` (800×720), `rc4-ui-automation.webp` (800×660), `rc4-ui-mcp-settings.webp`
  (820×760), and `rc4-ui-mcp-consent.webp` (800×660) (hosted on
  `https://media.allaboutken.com/n/sheepstation/website/`): host UI renders captured directly from
  `SheepStation/src/` (`renderMacSettingsPanel`, `renderHardwarePage`, `renderAppSettings`, and
  `promptUserForConsent` at `ca6570c13`) using representative fixture names (`Power Mac G4 9.2.2`,
  `Claude Desktop`) to illustrate **Mac Settings → Display** (SheepStation Display default),
  **Mac Settings → Automation (MCP)** (`Remote Control active`), **SheepStation Settings →
  Automation (MCP)** (Unix socket, paired clients, and audit log), and the per-capability
  screen-sharing consent dialog. Encoded with `cwebp -lossless -z 9`.

The real installed VM and full run evidence remain outside the repository. A later Console
recapture was not completed: the existing GUI acceptance runner contained previous-toolbar
assertions, and a subsequent screenshot-only launch queued before acquiring a boot slot. Its
owned queued launcher was cancelled. The existing desktop image is retained rather than
presenting a startup or failed-capture image as the new desktop.

Lossless WebP encoding preserves the decoded RGBA pixels of selected PNGs, including alpha.
Screenshots were not resampled, retouched, or re-created. ROMs, installer images, VM disks,
logs, binary builds, and RAM dumps are not part of the website or its publication artifact.
