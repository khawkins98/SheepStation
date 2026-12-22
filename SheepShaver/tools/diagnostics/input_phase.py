"""Bounded ordered SDL/ADB receipts; semantic qualification stays independent.

No polling, input, guest access, OCR rerun, or queue manipulation lives here.
The real controller supplies the already validated original Count reading.
"""
from dataclasses import dataclass
import hashlib
import json
import re

class Refusal(ValueError):
    pass

FIELDS = ('run kind tx client source client_source watermark keys pointers consumer endpoint status '
          'A E D O R P held hardware valid talk epoch ordinal').split()
NUMERIC = set(FIELDS) - {'run', 'endpoint', 'status'}
HEX32 = re.compile(r'[0-9a-f]{32}\Z')
HEX64 = re.compile(r'[0-9a-f]{64}\Z')


def decode(line):
    prefix = '[INPUT-PHASE] receipt '
    if not line.startswith(prefix):
        raise Refusal('not a phase receipt')
    pairs = line[len(prefix):].strip().split()
    result = {}
    for token in pairs:
        if token.count('=') != 1:
            raise Refusal('receipt token')
        key, value = token.split('=')
        if key not in FIELDS or key in result:
            raise Refusal('unknown/duplicate field')
        if key in NUMERIC:
            if not re.fullmatch(r'0|[1-9][0-9]*', value):
                raise Refusal('noncanonical integer')
            value = int(value)
            if value > 2**64-1:
                raise Refusal('integer wrap')
        result[key] = value
    if set(result) != set(FIELDS) or not HEX32.fullmatch(result['run']):
        raise Refusal('missing field or invalid run')
    if result['kind'] not in (1, 2, 3) or result['hardware'] not in (0, 1) or result['valid'] not in (0, 1):
        raise Refusal('enum or boolean')
    if result['endpoint'] != '-' and not HEX64.fullmatch(result['endpoint']):
        raise Refusal('endpoint hash')
    return result


def control(run, transaction, kind, endpoint='-'):
    if not HEX32.fullmatch(run) or type(transaction) is not int or not 0 < transaction < 2**64:
        raise Refusal('control identity')
    if kind not in ('begin', 'end', 'cancel'):
        raise Refusal('control kind')
    if (kind == 'end' and not HEX64.fullmatch(endpoint)) or (kind != 'end' and endpoint != '-'):
        raise Refusal('control endpoint')
    return f'NS-INPUT-PHASE/1 {run} {kind} {transaction} {endpoint}'.encode('ascii')


@dataclass(frozen=True)
class CountEndpoint:
    """Association packet for an already observed real Count reading.

    The live adapter must supply pinned numeric_reader.validate_bracket and an
    original read_frame result plus custody. This generic factory cannot attest
    external OCR execution, guest authenticity, live lease or caller honesty.
    A model callback is test coverage only; it is never a genuine guest witness.
    """
    packet: bytes
    digest: str
    metrics: dict

    @classmethod
    def observed(cls, reading, before, after, frame_bytes, lease, run, transaction,
                 validate_bracket):
        if type(reading) is not dict or type(reading.get('document')) is not str or not reading['document']:
            raise Refusal('reader document identity')
        for snap in (before, after):
            if type(snap.nonce) is not str or not snap.nonce or type(snap.raw.get('ticks')) is not int or not 0 <= snap.raw['ticks'] < 2**32:
                raise Refusal('endpoint nonce/tick type')
        if before.nonce == after.nonce or not 0 < (after.raw['ticks']-before.raw['ticks']) % 2**32 < 2**31:
            raise Refusal('endpoint nonce/tick order')
        validate_bracket(before, after, reading['document'])
        if reading['frame_sha256'] != hashlib.sha256(frame_bytes).hexdigest():
            raise Refusal('frame changed')
        for side, snap in (('before', before), ('after', after)):
            if type(reading.get(side+'_ticks')) is not int or reading[side+'_nonce'] != snap.nonce or reading[side+'_ticks'] != snap.raw['ticks']:
                raise Refusal('reader bracket association')
        metrics = reading.get('metrics', {})
        if set(metrics) != {'Characters', 'Words'} or any(type(v) is not int or v < 0 for v in metrics.values()):
            raise Refusal('numeric metrics')
        # Lease liveness must already have been verified by the controller's
        # exact existing runner.verify at this boundary. Retain its exact fields;
        # these bytes do not retrospectively attest a running process.
        required = {'emu_pid', 'wrapper_pid', 'label', 'start', 'rundir'}
        if type(lease) is not dict or not required <= set(lease):
            raise Refusal('lease identity')
        for key in ('emu_pid', 'wrapper_pid', 'start'):
            value = lease[key]
            if type(value) is int:
                valid = 0 < value < 2**63
            else:
                valid = type(value) is str and bool(re.fullmatch(r'[1-9][0-9]*', value)) and int(value) < 2**63
            if not valid:
                raise Refusal('lease numeric identity')
        if type(lease['label']) is not str or not lease['label'] or type(lease['rundir']) is not str or not lease['rundir'].startswith('/'):
            raise Refusal('lease label/rundir')
        if not HEX32.fullmatch(run) or type(transaction) is not int or not 0 < transaction < 2**64:
            raise Refusal('endpoint identity')
        packet = json.dumps({'schema': 1, 'producer': 'word-count-observed-v1',
            'run': run, 'transaction': transaction, 'lease': lease, 'reading': reading,
            'before': before.raw, 'after': after.raw}, sort_keys=True,
            separators=(',', ':'), allow_nan=False).encode()
        return cls(packet, hashlib.sha256(packet).hexdigest(), dict(metrics))


def validate(begin, end, endpoint, *, run, transaction, expected_edges, expected_metrics):
    """Return accounting plus the original metric verdict, never rescore mismatch."""
    if type(run) is not str or not HEX32.fullmatch(run) or type(transaction) is not int or not 0 < transaction < 2**64:
        raise Refusal('registered run/transaction identity')
    if type(expected_metrics) is not dict or set(expected_metrics) != {'Characters','Words'} or any(type(v) is not int or v<0 for v in expected_metrics.values()):
        raise Refusal('metric registration')
    if type(expected_edges) is not int or not 0 <= expected_edges <= 4096:
        raise Refusal('intended edge registration')
    for r in (begin, end):
        if set(r) != set(FIELDS) or any(type(r[k]) is not int or not 0 <= r[k] < 2**64 for k in NUMERIC):
            raise Refusal('receipt field type/bounds')
        if r['P'] > 15 or r['held'] > 255 or not 0 < r['source'] <= 4096 or not 0 < r['ordinal'] < 2**64-1:
            raise Refusal('receipt lane bounds')
        # Exact NSInputPhaseSnapshotRead marks saturated observer identities
        # invalid. Accepting valid=1 here would admit a cut it cannot produce.
        # Original A/E/D/O/R totals have no such saturation validity predicate.
        if r['talk'] == 2**64-1 or r['epoch'] == 2**64-1:
            raise Refusal('saturated snapshot identity')
        if r['run'] != run or r['tx'] != transaction or not 1 <= r['client'] <= 32:
            raise Refusal('wrong run/transaction/client')
        # Each marker occupies one immutable record; keys occupy the others.
        # Pointer callbacks advance client ordinals without occupying records.
        # These are transport populations, not the original ADB lifetime totals,
        # which may legitimately exceed 4096 due to input outside this observer.
        markers = r['source'] - r['keys']
        if not 1 <= markers <= 64 or r['consumer'] > r['keys'] or not 1 <= r['client_source'] <= r['source'] + r['pointers']:
            raise Refusal('impossible transport population')
        # Nonrefused phases alternate begin/end; cancellation latches failure
        # permanently and therefore cannot precede a later accounted phase.
        if r['kind'] in (1, 2) and markers % 2 != (1 if r['kind'] == 1 else 0):
            raise Refusal('impossible marker population')
        # Transport::append requires positive, strictly increasing begin tx.
        # Alternating markers therefore imply a minimum transaction, not an
        # exact one: skipped identities (including UINT64_MAX) remain valid.
        # This lower bound does not authenticate the unobserved prior phases.
        number = (markers + 1)//2 if r['kind'] == 1 else markers//2
        if r['kind'] in (1, 2) and number > transaction:
            raise Refusal('impossible marker transaction history')
        if r['valid'] != 1 or r['hardware'] != 1 or r['P'] or r['held']:
            raise Refusal('lifetime/mode/pending/held')
    if begin['kind'] != 1 or end['kind'] != 2 or begin['status'] != 'begun' or end['status'] != 'accounted':
        raise Refusal('incomplete/refused phase')
    if begin['endpoint'] != '-' or end['endpoint'] != endpoint.digest:
        raise Refusal('endpoint not joined')
    packet = json.loads(endpoint.packet)
    if hashlib.sha256(endpoint.packet).hexdigest() != endpoint.digest or packet['run'] != run or packet['transaction'] != transaction or packet['reading']['metrics'] != endpoint.metrics:
        raise Refusal('endpoint packet identity')
    if begin['client'] != end['client'] or begin['epoch'] != end['epoch']:
        raise Refusal('foreign client/reset')
    for key in ('source', 'client_source', 'ordinal'):
        if end[key] <= begin[key]:
            raise Refusal('duplicate/order')
    for key in ('A','E','D','O','R','talk','keys','consumer','pointers','watermark'):
        if end[key] < begin[key]:
            raise Refusal('counter wrap')
    delta = {k: end[k]-begin[k] for k in ('A','E','D','O','R','talk','keys','consumer','pointers')}
    if not delta['talk'] or delta['O'] or delta['R']:
        raise Refusal('inactive/overflow/reset-discard')
    if delta['A'] != delta['E'] + delta['O'] or begin['P']+delta['E'] != delta['D']+delta['R']+end['P']:
        raise Refusal('conservation')
    if not (delta['A'] == delta['keys'] == delta['consumer'] == expected_edges):
        raise Refusal('intended/source/consumer/ADB edge mismatch')
    if begin['keys'] != begin['consumer'] or end['keys'] != end['consumer'] or end['source']-begin['source'] != expected_edges+1:
        raise Refusal('consumer/source watermark')
    if begin['watermark'] != begin['source'] or end['watermark'] != end['source'] or end['client_source']-begin['client_source'] != expected_edges+delta['pointers']+1:
        raise Refusal('client source/consumer marker watermark')
    return {'accounting': 'ACCOUNTED', 'metrics': dict(endpoint.metrics),
            'semantic': 'OBSERVED-CARDINALITY' if endpoint.metrics == expected_metrics else 'NUMERIC-MISMATCH',
            'delta': delta, 'guest_delivery': 'UNMEASURED', 'exact_TEXT_Copy': 'UNMEASURED'}
