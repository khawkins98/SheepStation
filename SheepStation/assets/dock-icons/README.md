# SheepStation Guest Dock Icons

Original first-party macOS Dock icon set for running SheepStation guest VMs.
All artwork is clean-room original (no Apple logos or copied Apple bitmaps).

## Design Direction and Historical Research

We explored several directions (flat vector numerals, website editorial print,
CD jewel cases, pixel-art CRTs, and historical Finder/OS version evolutions)
before settling on the **Remastered Luminous Compact-Mac** family:

1. **Parallels Desktop guest identity pattern**: each running guest VM shows its
   OS version icon plus the user's VM name in the macOS Dock and Cmd+Tab
   switcher, rather than a generic executable icon or static `SheepShaver` /
   `SheepStation Machine` label.
2. **Classic Mac OS version color evolution**:
   - **Booting / Generic (`boot.png`)**: luminous cyan-blue glowing CRT with a
     friendly minimalist smile, nodding to the Happy Mac startup icon lineage.
   - **System 7 (`system7.png`)**: luminous teal CRT with classic serif `7`.
   - **Mac OS 8 (`macos8.png`)**: luminous crimson-red CRT with bold serif `8`,
     referencing the iconic red Mac OS 8 identity.
   - **Mac OS 9 (`macos9.png`)**: luminous warm tangerine-amber CRT with
     sweeping serif `9`, referencing the Mac OS 9 identity.
   - **SheepStation OS 9.3 (`os93-*.png`)**: luminous cobalt-indigo CRT matching
     SheepStation's Copland Indigo accent, with five kept variants ranging from
     pure sleek hardware to full sheep-Mac mascot.
3. **Remastered compact-Mac form factor**: a straight-on, brushed light-platinum
   compact Macintosh chassis with recessed bezel, floppy drive slot, power LED,
   recessed pedestal, and curved glowing CRT glass. All core icons share an
   identical chassis silhouette and baseline so side-by-side Dock entries align
   cleanly.
4. **Ice Platinum macOS squircle framing**: the active embedded set frames each
   compact Mac inside an Ice Platinum (`#FDFEFF` to `#E0EAF3`) continuous-curve
   macOS squircle (`n = 4.6` superellipse, ~9.5% inset) matching `SheepStation.app`
   and modern macOS Dock grids. Freestanding hardware renders are kept alongside
   in `standalone/`.

## Directory Layout

Both folders contain 9 chassis-aligned 512x512 RGBA PNGs:

- `squircle/` (active default embedded in `SheepShaver`)
- `standalone/` (freestanding hardware with soft studio drop shadow)

Files in each folder:

| File | Role |
|---|---|
| `boot.png` | Pre-Gestalt booting state and fallback when OS version is unknown |
| `system7.png` | System 7.5 / 7.6 guests |
| `macos8.png` | Mac OS 8.1 through 8.6 guests |
| `macos9.png` | Mac OS 9.0 through 9.2.2 guests |
| `os93-ears-wool.png` | **Active OS 9.3 default**: glowing serif `9.3` + smile with sculpted sheep ears and cream wool tuft |
| `os93-ears.png` | OS 9.3 alternate: glowing serif `9.3` + smile with sculpted sheep ears only |
| `os93-sleek.png` | OS 9.3 alternate: pure compact-Mac chassis with glowing serif `9.3` + smile |
| `os93-sheep.png` | OS 9.3 alternate: glowing sheep face + small `9.3` with sculpted ears and wool |
| `os93-rocket.png` | OS 9.3 alternate: hovering Sheep-Mac with twin rocket thrusters |

## Recreating or Extending the Set

### Image Generation Prompts

Generate at 1024x1024 on a flat `#FFFFFF` background with straight-on
orthographic framing (no 3/4 tilt, no Apple logo, no built-in squircle, minimal
floor shadow). Use an existing icon in this set as an image-to-image reference
so the chassis proportions, bevel lighting, floppy slot, and power LED stay
pixel-identical across versions.

- **Base chassis prompt (swap screen color and glyph per version)**:
  > Straight-on front-facing symmetrical orthographic 3D-remastered icon
  > illustration of a brushed light-platinum compact vintage Macintosh computer
  > on a pure solid `#FFFFFF` white background with generous padding. Recessed
  > monitor bezel, dark horizontal floppy drive slot on the lower-right, tiny
  > power LED dot on the lower-left, recessed lower pedestal base, smooth matte
  > platinum housing with soft studio lighting. Curved glowing glass CRT screen
  > filled with `<CRT COLOR>` displaying `<GLYPH>`. No Apple logo, no external
  > text, no squircle frame, minimal or zero floor shadow.

- **Per-version screen fill and glyph**:
  - `boot.png`: luminous sky-to-cobalt blue CRT (`#4FC3FF` to `#2064E8`) with a
    minimalist dark-navy friendly smile (two pill eyes + curved smile, no nose).
  - `system7.png`: luminous teal-emerald CRT (`#38D1C4` to `#0E6E75`) with a
    crisp dark serif `7`.
  - `macos8.png`: luminous crimson-ruby CRT (`#E63232` to `#8C1018`) with a
    crisp glowing white serif `8`.
  - `macos9.png`: luminous warm tangerine-amber CRT (`#FFB838` to `#D94E0A`)
    with a crisp dark espresso serif `9`.
  - `os93-sleek.png`: luminous cobalt-indigo CRT (`#4E94FF` to `#3A46B8`) with
    a large glowing white serif `9.3` and a small curved glowing smile underneath.
  - `os93-ears.png`: start from `os93-sleek` and add symmetrical smoothly
    sculpted dark espresso-brown sheep ears drooping from the upper-left and
    upper-right sides of the monitor casing; keep the top edge clean.
  - `os93-ears-wool.png`: start from `os93-sleek` and add both the sculpted
    dark espresso-brown sheep ears on the upper sides and a soft sculpted cream
    wool tuft resting neatly on top of the casing while keeping the large
    glowing white serif `9.3` + subtle smile on the screen.
  - `os93-sheep.png`: start from `os93-ears-wool` and replace the CRT screen
    glyph with a glowing cyan-indigo minimalist sheep face (two pill eyes, `Y`
    snout-smile) and small `9.3` underneath.
  - `os93-rocket.png`: start from `os93-sheep` and add twin dark gunmetal
    rocket nozzles beneath the lower pedestal with warm glowing amber-orange
    exhaust flames.

### Compositing and Header Regeneration

1. Cut out the `#FFFFFF` background via border flood-fill with soft edge
   anti-aliasing and studio floor-shadow removal (preserving crisp chassis
   gradients).
2. Scale all compact-Mac variants to a shared chassis height and baseline
   (`standalone/`: ~83% chassis height with 28% opacity 11px Gaussian drop
   shadow; `squircle/`: ~65% chassis height centered on a 512x512 superellipse
   `n = 4.6`, 9.5% margin, `#FDFEFF` to `#E0EAF3` vertical gradient, subtle 20%
   steel-blue hairline rim `#315C79`, and 24% outer drop shadow).
3. Regenerate `SheepShaver/src/MacOSX/dock_icons_data.h` and rebuild
   `SheepShaver`:

```sh
python3 SheepStation/tools/generate_dock_icons_header.py
# Or pick a different framing / OS 9.3 variant:
# python3 SheepStation/tools/generate_dock_icons_header.py --style standalone --os93 os93-ears
make -C SheepShaver build-ss
```
