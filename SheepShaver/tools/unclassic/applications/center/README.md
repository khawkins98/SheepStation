# UnClassic Software Center

Run this optional host utility on the Mac that owns the private application
library. Use the same signed Alpine package workflow as the
[Linux applications launcher](../../../../../docs/dev/UNCLASSIC.md).
Build with the current Apple silicon macOS command line tools. From this
directory, supply a private output directory outside the checkout and one
trusted, absolute executable wrapper path.

```bash
bash check.sh
bash build.sh "$OUT"
"$OUT/Software Center" "$RUNNER"
```

The wrapper must supply the fixed build, media, site digest and library
arguments to `packages.py` and forward the remaining arguments unchanged.
Use a trusted executable and parent folder. The executable inherits the
environment, so provide a PATH with Python, QEMU and hfsutils available.
Software Center invokes it directly with one of these argument lists.

| Arguments | Result |
| --- | --- |
| `list` | One ASCII package ID, space and version per line, or empty for a new library |
| `install firefox`, `install galculator` | Stage and verify the selected packages |
| `remove firefox`, `remove galculator` | Remove the selection for the next boot and retain the cache |
| `open` | Launch Mac OS 9 with the current library |
| `shell` | Include the temporary Linux terminal in the session |

The window reads the library after each operation. Only version information
is displayed. For diagnostics, run the trusted wrapper from a private host
terminal. The wrapper must stay in the foreground through cleanup. Stop
signals that child and waits for it to exit. Prefer Special → Shut Down
in Finder to end a session.

`check.sh` exercises the inventory parser and command routing against a
simulated launcher. It also compiles the GUI and checks an invalid path.
It never downloads a package or boots a guest.
