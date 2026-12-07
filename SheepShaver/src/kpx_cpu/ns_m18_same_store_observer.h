#ifndef NS_M18_SAME_STORE_OBSERVER_H
#define NS_M18_SAME_STORE_OBSERVER_H

#include <stdint.h>
#include <stddef.h>
#include "vm_data_realm.h"
#include "namespace_admission.h"
#include "guest_data_mmu_live_platform.h"

namespace ns_same_store {
enum class Knowledge : uint8_t { NotConsulted, OutcomeInvariant, RequiredUnavailable, Observed };
enum class PolicyStatus : uint8_t { Decisive, Incomplete };
enum class Reason : uint8_t {
    InvalidSpan, MmioDecisive, MissingArena, OutsideWindows,
    LowAperture, HighGateInvariant, GateUnresolved, GateOutsideDomain, InvalidMmioInput
};
struct Query {
    uint32_t pc, ea, width;
    bool atomic, emulator_ready;
    MMIOBusSpanClass mmio;
    int htab_cached; // -1 is unresolved; never initialize policy to answer a query.
};
struct Policy {
    PolicyStatus status;
    VmDataRealmKind realm;
    Knowledge mmu32, shadow, htab;
    Reason reason;
};
// Current classifier policy under the interpreter's inactive-IRP request
// construction. Never claims guest IRP absence or intended architectural PA.
Policy query_policy(const Query &query);
enum class Stage : uint32_t { Empty, Pending, Complete, Incomplete };
enum Failure : uint32_t { Owner = 1, State = 2, PhysicalBefore = 4,
    PhysicalAfter = 8, Pair = 16, PolicyUnavailable = 32, WalkUnavailable = 64 };
struct Input {
    const void *registers;
    uint64_t site, destination, generation, sequence;
    uint32_t pc, opcode, ea, value, lane;
};
struct Record {
    Input input;
    Policy policy;
    newsheep::admission::SpanEvaluation walk;
    newsheep::nkdr::internal::GuestDataMmuCpuSnapshot cpu;
    newsheep::nkdr::internal::GuestDataMmuBe32RamWordReceipt physical[4];
    uint32_t before[4], after[4], failures;
    uint32_t before_mask, after_mask;
    int htab_cached;
    bool policy_attempted, walk_attempted;
    Stage stage;
};
// Single owned execution-thread bracket. Caller supplies bounded storage and
// publishes its completed count only after finish; Pending is never success.
void begin(Record &record, const Input &input);
void finish(Record &record, const Input &input);
size_t format_record(char *buffer, size_t capacity, const Record &record);
}
#endif
