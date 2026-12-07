from sse2e import guest_clock


def _line(seconds, ticks, unix60, mode68k, guest60, owner="guest", dec=0):
    return (f"[GUEST-CLOCK] host_us={seconds * 1_000_000} ticks={ticks} "
            f"unix60={unix60} mode68k={mode68k} guest60={guest60} "
            f"owner={owner} dec={dec}")


def test_newworld_qualified_interval_requires_guest_owner_and_frozen_host_writers():
    text = "\n".join([
        _line(0, 100, 40, 20, 30),
        _line(5, 401, 40, 20, 331),
        _line(10, 702, 40, 20, 632),
    ])
    result = guest_clock.qualify(text, require_guest_owner=True)
    assert result.valid
    assert result.rate_hz == 60.2
    assert result.unix60_delta == result.mode68k_delta == 0


def test_newworld_rejects_duplicate_host_writer_after_handoff():
    text = "\n".join([
        _line(0, 100, 40, 20, 30),
        _line(10, 702, 41, 20, 632),
    ])
    result = guest_clock.qualify(text, require_guest_owner=True)
    assert not result.valid
    assert "remained active" in result.reason


def test_guest_producer_reach_counter_is_not_misread_as_per_tick_accounting():
    text = "\n".join([
        _line(0, 100, 40, 20, 30),
        _line(10, 702, 40, 20, 30),
    ])
    result = guest_clock.qualify(text, require_guest_owner=True)
    assert result.valid
    assert result.guest60_delta == 0


def test_guest_owner_uses_real_ticks_even_when_boundary_hit_count_differs():
    text = "\n".join([
        _line(0, 100, 40, 20, 30),
        _line(10, 702, 40, 20, 631),
    ])
    assert guest_clock.qualify(text, require_guest_owner=True).valid


def test_benchmark_rejects_out_of_tolerance_rate():
    text = "\n".join([
        _line(0, 100, 0, 0, 0, owner="host"),
        _line(10, 800, 0, 700, 0, owner="host"),
    ])
    result = guest_clock.qualify(text)
    assert not result.valid
    assert result.rate_hz == 70.0
    assert "outside" in result.reason


def test_rejects_short_or_missing_intervals():
    short = "\n".join([_line(0, 0, 0, 0, 0), _line(9, 541, 0, 0, 541)])
    assert not guest_clock.qualify(short, require_guest_owner=True).valid
    assert not guest_clock.qualify("ordinary log").valid


def test_live_guest_ownership_does_not_qualify_a_slow_or_fast_clock():
    # #1869 renewal keeps a live writer alone; it must not turn ownership
    # into a rate pass. These samples have no concurrent host contribution.
    for rate in (57, 58, 62, 64):
        text = "\n".join(
            _line(second, 100 + rate * second, 40, 20, 1)
            for second in range(11)
        )
        result = guest_clock.qualify(text, require_guest_owner=True)
        assert not result.valid
        assert result.rate_hz == rate
        assert "outside" in result.reason


def test_ticks_wrap_is_counted_modulo_32_bits():
    text = "\n".join([
        _line(0, 0xFFFFFF00, 0, 0, 0, owner="host"),
        _line(10, (0xFFFFFF00 + 602) & 0xFFFFFFFF, 0, 602, 0, owner="host"),
    ])
    result = guest_clock.qualify(text)
    assert result.valid
    assert result.ticks_delta == 602


def test_structured_artifact_records_dec_interval():
    text = "\n".join([
        _line(0, 100, 0, 0, 0, owner="host", dec=12),
        _line(10, 702, 0, 602, 0, owner="host", dec=34),
    ])
    result = guest_clock.qualify(text)
    assert result.valid
    assert (result.dec_start, result.dec_end, result.dec_delta) == (12, 34, 22)


def test_missing_dec_is_not_a_paired_sample():
    text = _line(0, 100, 0, 0, 0).replace(" dec=0", "")
    assert guest_clock.parse_samples(text) == []


def test_comparable_evidence_requires_explicit_timescale_one():
    samples = "\n".join([
        _line(0, 100, 0, 0, 0, owner="host"),
        _line(10, 702, 0, 602, 0, owner="host"),
    ])
    scaled = guest_clock.qualify(
        samples, require_timescale_one=True,
        config_text="CONFIG-FP: gates=x engine=jit timescale=4",
    )
    missing = guest_clock.qualify(samples, require_timescale_one=True)
    valid = guest_clock.qualify(
        samples, require_timescale_one=True,
        config_text="CONFIG-FP: gates=x engine=jit timescale=1",
    )
    assert not scaled.valid and "timescale is 4" in scaled.reason
    assert not missing.valid and "timescale is missing" in missing.reason
    assert valid.valid and valid.timescale == 1


def test_endpoint_average_cannot_hide_bursty_clock():
    text = "\n".join([
        _line(0, 100, 0, 0, 0, owner="host"),
        _line(5, 100, 0, 0, 0, owner="host"),
        _line(10, 702, 0, 602, 0, owner="host"),
    ])
    result = guest_clock.qualify(text)
    assert result.rate_hz == 60.2
    assert not result.valid
    assert "cadence is unstable" in result.reason


def test_paced_us_is_recorded_beside_the_host_rate():
    # #1938: a split-domain line keeps the rate on real host_us and records the paced span.
    text = "\n".join([
        _line(0, 100, 40, 20, 30) + " paced_us=0",
        _line(10, 702, 40, 20, 632) + " paced_us=9500000",
    ])
    result = guest_clock.qualify(text, require_guest_owner=True)
    assert result.valid
    assert result.duration_seconds == 10.0
    assert result.paced_duration_seconds == 9.5
    legacy = guest_clock.qualify("\n".join([
        _line(0, 100, 40, 20, 30), _line(10, 702, 40, 20, 632)]), require_guest_owner=True)
    assert legacy.paced_duration_seconds is None
