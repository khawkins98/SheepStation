# Finder icons from staged Linux applications

The host can decorate pinned Retro68 MacBinary applications immediately
before Gallery creation. Use Python 3.11+ with Pillow and the verified
offline APK archive produced by the Unclassic staging command. No vendor
artwork is stored here.

From the applications directory, use the expected creator for each slot
and the digests recorded when the input files were built and staged.

```python
from icons import decorate

web = decorate(work, build / "build/UnclassicWeb.bin", repo, repo_digest,
               creator=b"UcWb", app_digest=pins["build/UnclassicWeb.bin"])
```

Pass the returned path to the normal Gallery builder. Use an empty private
work directory, with inputs outside it. Leave archive and build inputs
unchanged during staging and launch.

| Creator | Finder name | Icon source inside the approved package |
| --- | --- | --- |
| UcWb | Firefox | Firefox default 16 and 32 pixel PNGs |
| UcCa | Calculator | Galculator 48 pixel PNG reduced to 16 and 32 pixels |
| UcMp | Mousepad | org.xfce.mousepad hicolor 16 and 32 pixel PNGs |

Package paths are fixed and archive links are ignored. The template's
executable data and resource payloads remain intact. Each output gets a
creator signature and APPL bundle, 8-bit and monochrome icon suites at
IDs 128 and -16455, a refreshed MacBinary name and Finder flags, and a
new header checksum. Only the current compact, unnamed Retro68 resource
map layout is accepted. New template layouts require review.

Run `python3 -m unittest -v icons.test_icons` from the applications
directory. Tests build artificial PNGs, APKs and resource maps in memory.
They check the flags, mappings, palette indices and masks. Confirm Finder
and application switcher appearance independently on the product guest.
Keep generated files and captures local.
