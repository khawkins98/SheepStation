"""Synthetic logical memory only. Fixtures deliberately relocate the array."""

import struct
import sys

import pytest

from sse2e.finder_memory import Item, Selection, SelectionUnknown, read_selection


W = 0x500000
R, P, T, L = 0x39000000, 0x39001000, 0x39002000, 0x3D000000
J, N = 0x3A000000, 0x3C000000


class Memory:
    def __init__(self, count=2, selected=(0,)):
        self.calls = []
        self.blocks = {
            W: bytearray(160), R: bytearray(144), P: bytearray(400),
            T: bytearray(64), L: bytearray(12), L + 12: bytearray(4 * count),
        }
        self.put(W, 0x6C, 0x00140101)
        self.put(W, 0x98, R)
        self.put(R, 0x8C, W)
        self.put(R, 0x40, P)
        self.put(P, 0x2C, T)
        self.put(P, 0x44, 2)
        self.put(P, 0x180, 2)
        self.blocks[P][0x164] = 115 if selected else 123
        self.put(T, 8, L)
        self.put(T, 12, 4 * count)
        self.put(T, 32, 44)
        self.put(L, 0, 192 if 12 + count * 4 <= 192 else 448)
        self.put(L, 4, 12 + count * 4)
        for i in range(count):
            child = J + 512 * i
            name = N + 32 * i
            self.blocks[child] = bytearray(400)
            self.put(L + 12, i * 4, child)
            self.put(child, 0x24, name)
            self.put(child, 0x28, P)
            self.put(child, 0x44, 16 + i)
            self.put(child, 0x180, 16 + i)
            self.blocks[child][0x164] = 43 if i in selected else 35
            self.blocks[name] = bytearray(struct.pack("32p", f"Café {i}".encode("mac_roman")))

    def put(self, addr, offset, value):
        struct.pack_into(">I", self.blocks[addr], offset, value)

    def __call__(self, addr, length):
        self.calls.append((addr, length))
        return bytes(self.blocks[addr][:length])


@pytest.fixture(params=[False, True], ids=["vm-on", "vm-declined"])
def vm_declined(request, monkeypatch):
    if request.param:
        # Exercise all three allowed regions. The last child ends at
        # the upper bound and the array header sits in the same band.
        addresses = dict(R=0x0E9D1000, P=0x0E9D2000, T=0x0E9D3000,
                         L=0x0F081000, J=0x0F0A0000 - 95 * 512 - 388, N=0x0F062000)
        for key, address in addresses.items():
            monkeypatch.setattr(sys.modules[__name__], key, address)
    return request.param


def test_all_items_retained_with_exact_names_and_ids():
    assert read_selection(Memory(), W) == Selection(
        2, (Item("Café 0", 16, True), Item("Café 1", 17, False))
    )


@pytest.mark.parametrize("count,selected", [
    (1, ()), (2, (1,)), (18, (0, 17)), (32, range(32)),
    (33, ()), (64, (63,)), (96, range(96)),
])
def test_bounded_and_reread(count, selected, vm_declined):
    memory = Memory(count, selected)
    state = read_selection(memory, W, vm_declined=vm_declined)
    assert len(state.items) == count
    assert [i for i, item in enumerate(state.items) if item.selected] == list(selected)
    assert len(memory.calls) == 12 + count * 4
    assert max(n for _, n in memory.calls) == 388
    assert sum(n for _, n in memory.calls) == 1432 + 848 * count
    assert memory.calls == memory.calls[::-1]


@pytest.mark.parametrize("window", [True, None, "W", 0x10000, W + 1, 0x3FFFFFFE, 1 << 32])
def test_invalid_window_never_read(window):
    memory = Memory()
    with pytest.raises(SelectionUnknown):
        read_selection(memory, window)
    assert memory.calls == []


@pytest.mark.parametrize("addr,offset,value", [
    (W, 0x6C, 0x00150101), (W, 0x6C, 0x00140001), (W, 0x6C, 0x00140100),
    (W, 0x98, 0x30000000), (R, 0x8C, W + 4), (R, 0x40, R), (P, 0x2C, T + 1),
    (P, 0x180, 16), (T, 8, 0x3FFFFFFC), (L + 12, 4, J), (L + 12, 4, P),
    (J, 0x28, R), (J, 0x24, 0), (J, 0x24, 0xFFFFFFFE), (J, 0x180, 20),
    (J + 512, 0x24, N), (J + 512, 0x28, 0), (J + 512, 0x44, 0),
    (P, 0x164, 0x7B000000),
])
def test_inconsistent_route(addr, offset, value):
    memory = Memory()
    memory.put(addr, offset, value)
    with pytest.raises(SelectionUnknown):
        read_selection(memory, W)


@pytest.mark.parametrize("addr,offset,value", [
    (T, 12, 0), (T, 12, 5), (T, 12, 132), (T, 12, 0xFFFFFFFC),
    (L, 4, 16), (L, 4, 24), (L, 8, 1),
    (L, 0, 16), (L, 0, 21), (L, 0, 4100), (L, 0, 0xFFFFFFFF),
])
def test_never_follow_bad_array(addr, offset, value):
    memory = Memory()
    memory.put(addr, offset, value)
    with pytest.raises(SelectionUnknown):
        read_selection(memory, W)
    assert L + 12 not in dict(memory.calls)


@pytest.mark.parametrize("cid", [0, 1, 2, 15, 17, 0xFFFFFFFF])
def test_invalid_or_duplicate_identity(cid):
    memory = Memory()
    for offset in (0x44, 0x180):
        memory.put(J, offset, cid)
    with pytest.raises(SelectionUnknown):
        read_selection(memory, W)


@pytest.mark.parametrize("name", [b"", b"bad:name", b"a\x00b", b"caf\x8e 0", b"\nsecret"])
def test_invalid_or_duplicate_name(name):
    memory = Memory()
    memory.blocks[N + 32][:] = struct.pack("32p", name)
    with pytest.raises(SelectionUnknown) as exc:
        read_selection(memory, W)
    assert "secret" not in str(exc.value)


def test_overlong_pascal_name():
    memory = Memory()
    memory.blocks[N][0] = 32
    with pytest.raises(SelectionUnknown):
        read_selection(memory, W)


@pytest.mark.parametrize("call", range(20))
def test_no_partial_result_on_any_failed_read(call):
    memory = Memory()

    def short(addr, n):
        data = memory(addr, n)
        return data[:-1] if len(memory.calls) == call + 1 else data

    with pytest.raises(SelectionUnknown):
        read_selection(short, W)


@pytest.mark.parametrize("block,offset", [
    ("W", 0x98), ("R", 0x40), ("P", 0x2C), ("T", 8), ("L", 4), ("array", 4),
    ("J", 0x164), ("last_child", 0x44), ("N", 1), ("last_name", 1),
    ("array", 95 * 4), ("last_child", 0x164), ("last_child", 0x180),
])
def test_mutation_on_second_read(block, offset, vm_declined):
    target = dict(W=W, R=R, P=P, T=T, L=L, array=L + 12, J=J, N=N,
                  last_child=J + 95 * 512, last_name=N + 95 * 32)[block]
    memory = Memory(96, selected=(95,))

    def changed(addr, n):
        if addr == target and (addr, n) in memory.calls:
            memory.blocks[addr][offset] ^= 8
        return memory(addr, n)

    with pytest.raises(SelectionUnknown, match="changed"):
        read_selection(changed, W, vm_declined=vm_declined)


def test_transport_errors_propagate():
    def failed(addr, n):
        raise TimeoutError

    with pytest.raises(TimeoutError):
        read_selection(failed, W)


def test_name_pointer_into_child_rejected_before_read():
    memory = Memory()
    memory.put(J, 0x24, J + 2)
    with pytest.raises(SelectionUnknown, match="aliased"):
        read_selection(memory, W)
    assert J + 2 not in dict(memory.calls)


@pytest.mark.parametrize("distance", [6, 8])
def test_name_must_fit_before_neighboring_child(distance):
    memory = Memory()
    memory.blocks[J - distance] = memory.blocks.pop(N)
    memory.put(J, 0x24, J - distance)
    if distance == 6:
        with pytest.raises(SelectionUnknown, match="overlapping"):
            read_selection(memory, W)
    else:
        assert read_selection(memory, W).items[0].name == "Café 0"


@pytest.mark.parametrize("bad", [None, b"", bytearray(156), bytes(157)])
def test_bad_transport_payload(bad):
    with pytest.raises(SelectionUnknown):
        read_selection(lambda addr, size: bad, W)


def test_wrong_arena_refused_before_following_refcon(vm_declined):
    memory = Memory()
    with pytest.raises(SelectionUnknown, match="pointer range"):
        read_selection(memory, W, vm_declined=not vm_declined)
    assert memory.calls == [(W, 0x9C)]


@pytest.mark.parametrize("declined", [None, 0, 1, "False"])
def test_vm_arena_must_be_explicit_boolean(declined):
    memory = Memory()
    with pytest.raises(SelectionUnknown):
        read_selection(memory, W, vm_declined=declined)
    assert memory.calls == []


def test_child_inside_array_slack_never_read():
    memory = Memory()
    memory.put(L + 12, 4, L + 20)
    with pytest.raises(SelectionUnknown, match="aliased"):
        read_selection(memory, W)
    assert L + 20 not in dict(memory.calls)


@pytest.mark.parametrize("cross_table", [False, True])
def test_capacity_crossing_table_or_arena_stops_before_pointer_block(cross_table, vm_declined):
    high = 0x0EF00000 if vm_declined else 0x40000000
    base = (T if cross_table else high) - 64
    memory = Memory()
    memory.put(T, 8, base)
    memory.blocks[base] = memory.blocks.pop(L)
    with pytest.raises(SelectionUnknown):
        read_selection(memory, W, vm_declined=vm_declined)
    assert memory.calls[-1] == (base, 12)


def test_over_budget_even_if_size_fields_agree(vm_declined):
    memory = Memory(97)
    with pytest.raises(SelectionUnknown, match="unsupported array size"):
        read_selection(memory, W, vm_declined=vm_declined)
    assert memory.calls[-1] == (T, 16)


def test_late_cross_arena_name_never_read(vm_declined):
    if vm_declined:
        invalid_names = (0x0E900000, 0x0EEFFFF0, 0x0F050000, 0x0F06FFF0,
                         0x0F070010, 0x0F09FFF0, 0x39000000)
    else:
        invalid_names = (0x38000000, 0x3FFFFFF0, 0x0EA00000, 0x0F061000, 0x0F081000)
    for invalid in invalid_names:
        memory = Memory(96)
        memory.put(J + 95 * 512, 0x24, invalid)
        with pytest.raises(SelectionUnknown, match="pointer range"):
            read_selection(memory, W, vm_declined=vm_declined)
        assert invalid not in dict(memory.calls)


def test_incomplete_select_all_discards_entire_sample(vm_declined):
    memory = Memory(96, selected=range(96))
    memory.blocks[J + 95 * 512].clear()
    with pytest.raises(SelectionUnknown, match="incomplete record"):
        read_selection(memory, W, vm_declined=vm_declined)
