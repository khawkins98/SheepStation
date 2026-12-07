"""Parse paired host/guest clock telemetry and qualify guest-timed results.

CLOCK DOMAIN (#1938).  ``host_us`` is real host time when no guest clock is armed.  Under
``NS_GUEST_CLOCK=cpu|work`` on binaries without the #1938 split it is the PACED clock, so a
rate computed against it judges the guest clock by itself.  Binaries that split the domains
print real host time in ``host_us`` and append ``paced_us=``; this parser keeps the rate on
``host_us`` and records the paced span beside it (``paced_duration_seconds``), None when the
line carries no ``paced_us``.
"""
from __future__ import annotations

import re
from dataclasses import asdict, dataclass

TARGET_HZ = 60.15
TOLERANCE_HZ = 1.75
SAMPLE_TOLERANCE_HZ = 12.0
MIN_INTERVAL_SECONDS = 10.0

_SAMPLE = re.compile(
    r"^\[GUEST-CLOCK\] host_us=(?P<host_us>\d+) ticks=(?P<ticks>\d+) "
    r"unix60=(?P<unix60>\d+) mode68k=(?P<mode68k>\d+) "
    r"guest60=(?P<guest60>\d+) owner=(?P<owner>host|guest) "
    r"dec=(?P<dec>\d+)(?: paced_us=(?P<paced_us>\d+))?(?:\s|$)"
)
_CONFIG_SCALE = re.compile(r"^CONFIG-FP: .*\btimescale=(?P<timescale>\d+)(?:\s|$)")


@dataclass(frozen=True)
class Sample:
    host_us: int
    ticks: int
    unix60: int
    mode68k: int
    guest60: int
    owner: str
    dec: int
    paced_us: int | None = None


@dataclass(frozen=True)
class Qualification:
    valid: bool
    reason: str
    rate_hz: float | None
    target_hz: float
    tolerance_hz: float
    duration_seconds: float
    ticks_delta: int
    unix60_delta: int
    mode68k_delta: int
    guest60_delta: int
    owner: str | None
    sample_count: int
    dec_start: int | None = None
    dec_end: int | None = None
    dec_delta: int = 0
    timescale: int | None = None
    min_sample_rate_hz: float | None = None
    max_sample_rate_hz: float | None = None
    paced_duration_seconds: float | None = None

    def to_dict(self) -> dict[str, object]:
        return asdict(self)


def parse_samples(text: str) -> list[Sample]:
    samples: list[Sample] = []
    for line in text.splitlines():
        match = _SAMPLE.match(line)
        if match:
            fields = match.groupdict()
            samples.append(Sample(
                host_us=int(fields["host_us"]), ticks=int(fields["ticks"]),
                unix60=int(fields["unix60"]), mode68k=int(fields["mode68k"]),
                guest60=int(fields["guest60"]), owner=fields["owner"],
                dec=int(fields["dec"]),
                paced_us=(int(fields["paced_us"]) if fields["paced_us"] is not None else None),
            ))
    return samples


def parse_timescale(text: str) -> int | None:
    values = [int(match.group("timescale")) for line in text.splitlines()
              if (match := _CONFIG_SCALE.match(line))]
    return values[-1] if values else None


def _delta32(end: int, start: int) -> int:
    return (end - start) & 0xFFFFFFFF


def qualify(text: str, *, require_guest_owner: bool = False,
            require_timescale_one: bool = False, config_text: str | None = None,
            min_seconds: float = MIN_INTERVAL_SECONDS) -> Qualification:
    """Qualify the longest final same-owner interval in a log.

    Guest-owned runs additionally require the positive ownership handoff and zero
    host-writer deltas. `guest60` is a signature-derived producer-reach counter sampled
    at translated-block boundaries, not a count of every in-block 68k execution; cadence
    therefore comes from the real low-memory Ticks observable.
    """
    samples = parse_samples(text)
    timescale = parse_timescale(text if config_text is None else config_text)
    if not samples:
        return Qualification(False, "no paired guest-clock samples", None,
                             TARGET_HZ, TOLERANCE_HZ, 0.0, 0, 0, 0, 0,
                             None, 0)

    end = samples[-1]
    candidates = [sample for sample in samples if sample.owner == end.owner]
    if require_guest_owner:
        candidates = [sample for sample in candidates if sample.owner == "guest"]
    if not candidates:
        return Qualification(False, "authentic guest never claimed Ticks ownership", None,
                             TARGET_HZ, TOLERANCE_HZ, 0.0, 0, 0, 0, 0,
                             end.owner, len(samples))

    start = candidates[0]
    duration = (end.host_us - start.host_us) / 1_000_000.0
    paced_duration = ((end.paced_us - start.paced_us) / 1_000_000.0
                      if end.paced_us is not None and start.paced_us is not None else None)
    ticks_delta = _delta32(end.ticks, start.ticks)
    unix_delta = _delta32(end.unix60, start.unix60)
    mode_delta = _delta32(end.mode68k, start.mode68k)
    guest_delta = _delta32(end.guest60, start.guest60)
    dec_delta = _delta32(end.dec, start.dec)
    rate = ticks_delta / duration if duration > 0 else None
    sample_rates = [
        _delta32(right.ticks, left.ticks) /
        ((right.host_us - left.host_us) / 1_000_000.0)
        for left, right in zip(candidates, candidates[1:])
        if right.host_us > left.host_us
    ]

    reason = "guest clock is qualified"
    valid = True
    if duration < min_seconds:
        valid = False
        reason = f"paired interval {duration:.3f}s is shorter than {min_seconds:.1f}s"
    elif require_timescale_one and timescale != 1:
        valid = False
        shown = "missing" if timescale is None else str(timescale)
        reason = f"CONFIG-FP timescale is {shown}; comparable evidence requires timescale=1"
    elif rate is None or abs(rate - TARGET_HZ) > TOLERANCE_HZ:
        valid = False
        shown = "unavailable" if rate is None else f"{rate:.3f} Hz"
        reason = (f"guest Ticks rate {shown} is outside "
                  f"{TARGET_HZ:.2f}+/-{TOLERANCE_HZ:.2f} Hz")
    elif (len(sample_rates) != len(candidates) - 1 or
          any(abs(sample_rate - TARGET_HZ) > SAMPLE_TOLERANCE_HZ
              for sample_rate in sample_rates)):
        valid = False
        reason = ("guest Ticks cadence is unstable between paired samples "
                  f"(required {TARGET_HZ:.2f}+/-{SAMPLE_TOLERANCE_HZ:.2f} Hz)")
    elif require_guest_owner and (unix_delta or mode_delta):
        valid = False
        reason = ("host Ticks writers remained active after guest ownership "
                  f"(unix60={unix_delta}, mode68k={mode_delta})")
    return Qualification(
        valid, reason, None if rate is None else round(rate, 3),
        TARGET_HZ, TOLERANCE_HZ, round(duration, 3), ticks_delta,
        unix_delta, mode_delta, guest_delta, end.owner, len(samples),
        dec_start=start.dec, dec_end=end.dec, dec_delta=dec_delta,
        timescale=timescale,
        min_sample_rate_hz=(round(min(sample_rates), 3) if sample_rates else None),
        max_sample_rate_hz=(round(max(sample_rates), 3) if sample_rates else None),
        paced_duration_seconds=(None if paced_duration is None else round(paced_duration, 3)),
    )
