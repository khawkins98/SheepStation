# Test in a throwaway virtual Mac

> **Status:** Active · **Tracker:** [#419](https://github.com/khawkins98/SheepStation/issues/419) ·
> **Scripts:** [`tools/virtual-mac/`](../../tools/virtual-mac/)

One command makes a copy of a clean macOS 26 virtual Mac, runs something in it, brings the results back
and deletes the copy. Nothing appears on your screen and nothing on your own Mac changes. It needs
Apple Silicon, 30 GB free and [lume](https://github.com/trycua/cua/tree/main/libs/lume).

This is about a virtual **macOS** computer. To try things inside Mac OS 9, use
[`mcp_guest.py`](AGENT-CONTEXT.md#trying-things-in-a-live-guest).

## When to use it

| You want to | Virtual Mac? |
|---|---|
| Test a release zip as a new user would: download, Open Anyway, install, update | **Yes.** Your own Mac has tools, settings and permissions that hide faults |
| Test something that changes macOS settings, permissions or `/Applications` | **Yes** |
| Run tests that open windows while you keep working | Probably. `product-smoke` in a virtual Mac is **UNMEASURED** |
| Get a steady result while your Mac is busy | **No.** The virtual Mac shares the same processor and slows down with it |
| Benchmark, or run a test with a time limit | **No** |
| Measure graphics speed | **No.** The graphics hardware is virtual |
| Run UnClassic or anything that needs Hypervisor.framework | **No.** macOS guests have no nested virtualization |

On 31 December 2026 this found faults that no test on a development Mac had shown, such as
buttons cut off at the default window size and a macOS question that pauses the first start.

## Run one command

```sh
tools/virtual-mac/throwaway-mac.sh --copy build.zip --shot screen.png --fetch /tmp/result.txt:. \
  -- 'cd ~/in && ditto -x -k build.zip . && ls > /tmp/result.txt'
```

- `--copy FILE` puts a file in the virtual Mac's `~/in/`. Repeat it for more files.
- `--fetch GUESTPATH:HOSTDIR` copies a file back. `--shot FILE.png` saves a picture of its screen.
- The exit code is your command's, with three exceptions. 90: the script refused or could not start. 91: your
  command succeeded, but a picture, a `--fetch` or deleting the copy failed. 124: the time limit expired.
- `--timeout SECS` limits your command. The default is one hour. Output is lost when the limit expires, so
  write anything important to a file in a kept copy.

Expect about a minute on top of your command. The script refuses to start with less than 30 GB free, or
while another virtual Mac runs. Logs are in `~/Library/Logs/throwaway-mac/`.

## Use it by hand

```sh
tools/virtual-mac/throwaway-mac.sh --keep --name rc6 --copy SheepStation.zip -- true
screen() { /usr/bin/python3 -I tools/virtual-mac/guest_screen.py throwaway-rc6 "$@"; }
screen shot now.png          # look
screen click 1280 800        # pixels in that picture
screen type "hello"; screen key cmd+q
lume ssh throwaway-rc6 'log show --last 5m | tail'
tools/virtual-mac/throwaway-mac.sh --delete throwaway-rc6
```

`guest_screen.py` uses lume's local screen connection. It never touches your own screen and needs no
privacy permission. Delete the copy when you finish: a kept copy blocks the next run.

## Test a release zip

Follow [`RELEASE-CLEAN-MAC-TEST.md`](RELEASE-CLEAN-MAC-TEST.md) in a kept copy. In the first use, rows C1,
A1, C2, W1, U1 and U2 could be settled this way. A2, G1, F1, F2, Q1 and S1 were not tried in full.

1. Download the zip with Safari **inside** the virtual Mac, so macOS marks it as downloaded. A zip copied in
   with `--copy` has no such mark, and the first open is then not a real test.
2. Compare the SHA-256 with the release record before you open it.
3. For an update test, install the previous release first, suspend a Mac in it, then replace the app.
4. In the report, name the macOS version and build, and say the result is from a virtual Mac.

## Rules

- Never start or change the clean image, except to build it. Work in copies.
- Enter no Apple Account or any other account.
- Accept a licence only with the maintainer's approval, and write down which one and when.
- Mac OS 9 discs, ROMs and disk images copied in must not leave the copy, and go when it is deleted.
- Code from outside contributors needs a review first, also in a virtual Mac on the maintainer host.
- A result from a virtual Mac does not replace a measurement on real hardware.

## Build the clean image

Needed once per Mac. It was built once this way on 31 December 2026. Repeating it from these steps is
**UNMEASURED**. Allow about 70 GB free during the build: the macOS restore image (delete it afterwards) and
the finished image, which takes about 26 GB.

```sh
brew install lume
export LUME_TELEMETRY_ENABLED=false LUME_UPDATE_CHECK=false
lume create sheep-clean-macos26 --cpu 4 --memory 8GB --disk-size 80GB --display 1440x900 --ipsw RESTORE.ipsw
lume setup sheep-clean-macos26 --unattended tahoe
```

With lume 0.11.18, `lume setup` failed both times with `-69854: A disk with a mount point is required`.
The user and SSH were ready by then. Finish the remaining steps inside the virtual Mac:

```sh
lume run sheep-clean-macos26 --no-display --detach
until lume ssh sheep-clean-macos26 --timeout 10 true; do sleep 4; done
lume cp tools/virtual-mac/finish_clean_image.sh sheep-clean-macos26:/tmp/finish.sh
lume ssh sheep-clean-macos26 'echo lume | sudo -S bash /tmp/finish.sh'
lume ssh sheep-clean-macos26 'rm /tmp/finish.sh /tmp/preboot.log; echo lume | sudo -S shutdown -h now'
lume ls    # wait until it says "stopped"
```

Leave the image's files writable. A copy inherits the file mode, and lume cannot start a read-only disk.

The result has user `lume` with password `lume` (lume's default), SSH on, Gatekeeper and System Integrity
Protection on, and no developer tools. Keep it that way, because that is what makes it a clean test.

## Known problems

- **One at a time.** Each copy gets the clean image's machine identity. Otherwise macOS may show its
  setup screens again. Two running Macs with one identity are not safe.
- **Reconnecting quickly to the virtual screen crashes the virtual Mac.** `guest_screen.py` holds one
  connection open for that reason. Do not open another viewer beside it.
- **The picture can freeze on a very busy host** while the virtual Mac keeps running. Compare its clock
  with `lume ssh NAME date` before you trust a picture.
- **An old lume earlier in your `PATH`** does not know these commands. The scripts use
  `/opt/homebrew/bin/lume`; set `LUME` to change that.
