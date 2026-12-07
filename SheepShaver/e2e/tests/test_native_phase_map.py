import copy
import pytest
from sse2e.native_phase_map import attribute


def snapshot():
    def endpoint(epoch, clock, rows):
        return dict(captured=True, epoch=epoch, cpuCaptureEpoch=epoch,
                    requestedEpoch=epoch, observedAppliedEpoch=epoch-1,
                    generationBefore=3, generationAfter=3, captureBeginNs=clock, captureEndNs=clock+1,
                    cpuThreadId=456, threadValid=True, arenaBase=100, arenaEnd=400, writeCursor=300,
                    maxBlockInsns=512,
                    clockValid=True, poolLive=True, overflow=False, invalid=0,
                    liveCount=len(rows), examined=len(rows), excluded=0, rows=rows)
    row = dict(start=100, end=120, guestPc=0xf10000, nInsns=4)
    new = dict(start=200, end=220, guestPc=0x10002000, nInsns=3)
    return dict(schema=1, pid=123, capacity=2, clock='CLOCK_MONOTONIC', boundary='rpc', state='frozen',
                coverage='legacy-live-endpoint-union',
                dumpRequestedEpoch=2, dumpAppliedEpoch=2, dumpPhaseState=2,
                start=endpoint(1, 10, [row]), stop=endpoint(2, 30, [row, new]))


def run(s, addresses=(99, 100, 119, 120, 200, 220), **kwargs):
    return attribute(s, addresses, expected_pid=123, start_epoch=1, generation=3,
                     sample_start_ns=kwargs.get('begin', 11), sample_stop_ns=kwargs.get('end', 29),
                     sample_clock=kwargs.get('clock', 'CLOCK_MONOTONIC'))


def test_union_dedup_and_half_open_edges():
    r = run(snapshot())
    assert r['state'] == 'MEASURED'
    assert [x['state'] for x in r['addresses']] == ['UNKNOWN', 'MAPPED', 'MAPPED', 'UNKNOWN', 'MAPPED', 'UNKNOWN']
    assert r['addresses'][4]['guestPc'] == 0x10002000


@pytest.mark.parametrize('field,value', [('generationBefore', 4), ('generationAfter', 4),
    ('overflow', True), ('captured', False), ('poolLive', False), ('clockValid', False),
    ('requestedEpoch', 9), ('observedAppliedEpoch', 9), ('invalid', 1), ('liveCount', 9), ('cpuThreadId', 457), ('threadValid', False),
    ('captureEndNs', 29)])
def test_refuses_unqualified_endpoint(field, value):
    s = snapshot(); s['stop'][field] = value
    assert run(s)['state'] == 'UNMEASURED'


@pytest.mark.parametrize('field,value', [('state', 'active'), ('pid', 124), ('boundary', 'automatic'), ('stop', None), ('dumpAppliedEpoch', 1), ('dumpRequestedEpoch', 3), ('dumpPhaseState', 1)])
def test_refuses_missing_stop_or_wrong_identity(field, value):
    s = snapshot(); s[field] = value
    assert run(s)['state'] == 'UNMEASURED'


def test_refuses_window_outside_snapshots():
    assert run(snapshot(), begin=10)['state'] == 'UNMEASURED'
    assert run(snapshot(), end=31)['state'] == 'UNMEASURED'


def test_overlap_never_guesses_owner():
    s = snapshot(); r = copy.deepcopy(s['stop']['rows'][0]); r['guestPc'] += 4
    s['stop']['rows'] = [r]; s['stop']['liveCount'] = s['stop']['examined'] = 1
    assert run(s, [100])['addresses'][0]['state'] == 'UNKNOWN'


def test_absent_transient_stays_unknown():
    assert run(snapshot(), [150])['addresses'][0]['state'] == 'UNKNOWN'


def test_clock_domain_is_explicit():
    assert run(snapshot(), clock='monotonic_ns')['state'] == 'UNMEASURED'


def test_sampler_uses_producer_clock(monkeypatch):
    from sse2e import native_phase_map
    observed=[]
    monkeypatch.setattr(native_phase_map.time, 'clock_gettime_ns', lambda domain: observed.append(domain) or 123)
    assert native_phase_map.sample_clock_ns() == 123
    assert observed == [native_phase_map.time.CLOCK_MONOTONIC]


@pytest.mark.parametrize('field,value', [('start', 96), ('start', 101), ('end', 121),
    ('end', 304), ('guestPc', 5), ('nInsns', 0), ('nInsns', 513)])
def test_refuses_malformed_live_extent(field, value):
    s=snapshot();s['start']['rows'][0][field]=value
    assert run(s)['state']=='UNMEASURED'


@pytest.mark.parametrize('field,value', [('arenaBase', 104), ('arenaEnd', 200),
    ('writeCursor', 401), ('writeCursor', 301), ('maxBlockInsns', 513)])
def test_refuses_invalid_arena(field, value):
    s=snapshot();s['stop'][field]=value
    assert run(s)['state']=='UNMEASURED'


def test_production_instruction_bound_remains_512():
    from pathlib import Path
    header=Path(__file__).parents[2] / 'src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.h'
    assert 'PPC_JIT_AARCH64_MAX_BLOCK_INSNS = 512' in header.read_text()


def test_refuses_cursor_rewind_or_changed_arena_without_generation():
    s=snapshot();s['stop']['writeCursor']=280
    assert run(s)['state']=='UNMEASURED'
    s=snapshot();s['stop']['arenaEnd']=500
    assert run(s)['state']=='UNMEASURED'
