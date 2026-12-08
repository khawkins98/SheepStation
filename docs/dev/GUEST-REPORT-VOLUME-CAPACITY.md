# Guest System Report volume capacity

The report now prints qualified free and total byte counts for each mounted volume,
or `Capacity unavailable`. It no longer multiplies the compatibility allocation
counts from `PBHGetVInfo`, which can misstate capacity on modern volumes. Guest
System Report component version 2 ships on Guest Tools disc version 3.

The PPC32 CFM helper follows Apple's [FL07 synchronous glue](https://developer.apple.com/library/archive/qa/fl/fl07.html)
and [FL08 capability selection](https://developer.apple.com/library/archive/qa/fl/fl08.html).
Its packed-2 `XVolumeParam` appends wide totals at offsets 122 and 130; static asserts
check the legacy prefix and scalar widths. The query requires successful completion,
the requested volume reference, positive total bytes and free bytes no greater than total.

A first probe still printed incorrect values because the pinned Retro68 newlib 4.2.0
build disables `_WANT_IO_LONG_LONG`: `%llu` was not supported in the guest, although
host fixture formatting passed. The helper now converts unsigned 64-bit values to
bounded decimal strings before passing them to the formatter. The layout and corrected
D0/D1/A0 MixedMode glue did not change. Legacy/raw probe lines were removed after live
comparison; they are retained only in private evidence, not generated user reports.

On 2026-12-08, the `dc518b0b` helper was staged through ordinary Insert Folder and
created/opened a report on the installed Mac OS 9.2.2 / v02.28 / Coherent Memory /
256 MiB arm, with guest-controlled VM enabled. The bound run was
`20261208-032713.75439`, guest PID 75600; the report-open snapshot at tick 14366
showed SimpleText and DSErrCode zero. Exported report values included:

| Volume | Total bytes | Free bytes |
|---|---:|---:|
| Installed system | 4,293,926,912 | 3,725,262,848 |
| Runtime-mounted volume | 67,076,096 | 65,359,872 |
| Glider PRO | 6,352,896 | 405,504 |

The Glider PRO values agree with Finder's rounded 6 MB total / 396 K free display.
Original and decimal-probe reports, bound lease, snapshots and boot log remain in the
private overnight evidence packet. No ROM bytes, guest disk contents or reports are
committed. This validates the staged query/ABI/formatter on that arm; it does not
establish every filesystem, a live capacity above 4 GiB, or delivery of the final
rebuilt Guest Tools disc. Final concise-output helper/disc acceptance remains pending.

`test_guest_report_capacity` exercises the production query and report bodies,
qualification refusals, wide arithmetic, decimal boundary values and mutation controls.
Host stubs do not prove PPC packing or live File Manager behavior; the separate pinned
PPC build and staged guest comparison supply those checks.
