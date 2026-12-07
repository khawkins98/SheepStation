#include "ns_m18_same_store_observer.h"
#include "ppc_memory_realm.h"
namespace ns_same_store {
Policy query_policy(const Query &q)
{
    const Knowledge no = Knowledge::NotConsulted;
    const Knowledge missing = Knowledge::RequiredUnavailable;
    VmDataRealmRequest representative = {};
    representative.ea=q.ea; representative.width=q.width;
    representative.instruction_pc=q.pc; representative.atomic=q.atomic;
    representative.access=VM_DATA_WRITE; representative.mmio=q.mmio;
    representative.arena_context=NsPpcIsArenaInstruction(q.pc,q.emulator_ready);
    // Representative only: pruned fields are explicitly not observations.
    const auto decisive = [&](Reason reason, Knowledge shadow, Knowledge htab) {
        return Policy{PolicyStatus::Decisive, VmDataRealmClassify(representative).kind,
                      no, shadow, htab, reason};
    };
    if (!q.width || q.width > 32 || uint64_t(q.ea) + q.width > UINT64_C(0x100000000))
        return decisive(Reason::InvalidSpan,no,no);
    if (q.mmio == MMIO_SPAN_INVALID || (q.mmio == MMIO_SPAN_RESOLVED && q.atomic))
        return decisive(Reason::MmioDecisive,no,no);
    if (q.mmio == MMIO_SPAN_RESOLVED)
        return decisive(Reason::MmioDecisive,no,no);
    if (q.mmio != MMIO_SPAN_ABSENT)
        return {PolicyStatus::Incomplete, VM_DATA_FATAL, missing, missing, missing, Reason::InvalidMmioInput};
    if (!NsPpcIsArenaInstruction(q.pc, q.emulator_ready))
        return {PolicyStatus::Incomplete, VM_DATA_FATAL, missing, missing, missing, Reason::MissingArena};
    const bool low = q.ea >= 0xf20u && uint64_t(q.ea) + q.width <= 0xf30u;
    const bool high = q.ea >= 0x68fecf20u && uint64_t(q.ea) + q.width <= 0x68fecf30u;
    if (low)
        return decisive(Reason::LowAperture,no,no);
    if (!high)
        return {PolicyStatus::Incomplete, VM_DATA_FATAL, missing, missing, missing, Reason::OutsideWindows};
    if (q.htab_cached < 0)
        return {PolicyStatus::Incomplete, VM_DATA_FATAL, no, missing, missing, Reason::GateUnresolved};
    if (q.htab_cached >= 2)
        return {PolicyStatus::Incomplete, VM_DATA_FATAL, no, missing, missing, Reason::GateOutsideDomain};
    // Shadow branches may be consulted, but every permitted alternative has
    // the same result. This is not a fabricated all-zero namespace snapshot.
    return decisive(Reason::HighGateInvariant,Knowledge::OutcomeInvariant,Knowledge::Observed);
}

}
