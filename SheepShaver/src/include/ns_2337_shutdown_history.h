/* #2337: bounded register-only history after the authentic shutdown request.
 * This records observed stores/commits, not ownership of a guest context or a
 * proof that an earlier SRR value had the right producer. No guest memory reads. */
#ifndef NS_2337_SHUTDOWN_HISTORY_H
#define NS_2337_SHUTDOWN_HISTORY_H
#include <stdint.h>
#include <stdio.h>
#include <mutex>

namespace ns2337 {
inline bool enabled(const char *value) {
    return value && value[0] == '1' && value[1] == '\0';
}
enum Event { MsrStore, Srr0Store, Srr1Store, RfiCommit, WindowOutcome, DsiCommit, Events };
struct Snapshot {
    uintptr_t cpu;
    uint32_t pc, msr, srr0, srr1, dar, dsisr, lr, ctr, gpr[32];
    int depth;
};
struct Row {
    uint64_t sequence;
    Event event;
    uint32_t source_pc, opcode, aux0, aux1, aux2;
    Snapshot state;
};
class History {
    // Timeout drain callbacks can run off the CPU thread. Protect the host
    // history so their output is one consistent observation, not a data race.
    mutable std::mutex mutex_;
public:
    static const unsigned Capacity = 256;
    Row rows[Capacity] = {};
    uint64_t count = 0, counts[Events] = {}, before_shutdown = 0;
    void note_before_shutdown() {
        std::lock_guard<std::mutex> lock(mutex_);
        ++before_shutdown;
    }
    void note(unsigned phase, Event event, const Snapshot &state,
              uint32_t source_pc, uint32_t opcode, uint32_t a0 = 0,
              uint32_t a1 = 0, uint32_t a2 = 0) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (unsigned(event) >= unsigned(Events)) return;
        if (phase < 2) { ++before_shutdown; return; }
        ++counts[event];
        rows[count % Capacity] = Row{count + 1, event, source_pc, opcode,
                                    a0, a1, a2, state};
        ++count;
    }
    static const char *name(Event event) {
        static const char *const names[] = {
            "MSR-STORE", "SRR0-STORE", "SRR1-STORE", "RFI-COMMIT",
            "WINDOW-OUTCOME", "DSI-COMMIT"
        };
        return names[event];
    }
    void dump(FILE *sink, const char *reason, const Snapshot *fatal = NULL,
              uint32_t pc = 0, uint32_t opcode = 0, uint32_t ea = 0) const {
        std::lock_guard<std::mutex> lock(mutex_);
        const uint64_t begin = count > Capacity ? count - Capacity : 0;
        fprintf(sink, "[2337-HISTORY] BEGIN reason=%s events=%llu retained=%llu "
                "overwritten=%llu before_shutdown=%llu scope=register-commits "
                "writer_ownership=UNMEASURED coverage=%s\n", reason,
                (unsigned long long)count, (unsigned long long)(count - begin),
                (unsigned long long)begin, (unsigned long long)before_shutdown,
                count ? "REACHED" : "UNREACHED");
        for (unsigned i = 0; i < Events; ++i)
            fprintf(sink, "[2337-HISTORY] COUNT event=%s n=%llu\n",
                    name(Event(i)), (unsigned long long)counts[i]);
        for (uint64_t i = begin; i < count; ++i) {
            const Row &r = rows[i % Capacity];
            const Snapshot &s = r.state;
            fprintf(sink, "[2337-HISTORY] ROW n=%llu event=%s cpu=%llx depth=%d "
                    "source=%08x op=%08x pc=%08x msr=%08x srr0=%08x srr1=%08x "
                    "dar=%08x dsisr=%08x lr=%08x r1=%08x r2=%08x r3=%08x "
                    "r12=%08x r24=%08x r31=%08x aux0=%08x aux1=%08x aux2=%08x\n",
                    (unsigned long long)r.sequence, name(r.event),
                    (unsigned long long)s.cpu, s.depth, r.source_pc, r.opcode,
                    s.pc, s.msr, s.srr0, s.srr1, s.dar, s.dsisr, s.lr,
                    s.gpr[1], s.gpr[2], s.gpr[3], s.gpr[12], s.gpr[24], s.gpr[31],
                    r.aux0, r.aux1, r.aux2);
        }
        if (fatal) {
            fprintf(sink, "[2337-HISTORY] FATAL cpu=%llx source=%08x op=%08x "
                    "ea=%08x msr=%08x srr0=%08x srr1=%08x lr=%08x\n",
                    (unsigned long long)fatal->cpu, pc, opcode, ea, fatal->msr,
                    fatal->srr0, fatal->srr1, fatal->lr);
            for (unsigned i = 0; i < 32; ++i)
                fprintf(sink, "[2337-HISTORY] GPR r%u=%08x\n", i, fatal->gpr[i]);
        }
        fprintf(sink, "[2337-HISTORY] END reason=%s rows=%llu\n", reason,
                (unsigned long long)(count - begin));
        fflush(sink);
    }
};
} // namespace ns2337

extern "C" {
extern uint8_t ns_m18_2337_history_on;
void ns_m18_2337_history_init(void);
void ns_m18_2337_history_note(unsigned event, const void *state, int depth,
    uint32_t pc, uint32_t opcode, uint32_t aux0 = 0,
    uint32_t aux1 = 0, uint32_t aux2 = 0);
void ns_m18_2337_history_fatal(const void *state, uint32_t pc,
    uint32_t opcode, uint32_t ea);
}
#endif
