#ifndef WP4_CONTEXT_RETURN_H
#define WP4_CONTEXT_RETURN_H

#include <cstdint>

namespace wp4_context_return {

// v02.28 full-switch path, pinned to the QEMU 7400 operand trace and decoded
// NanoKernel. Each event is an actual completed scalar access. In particular
// the late branch publishes the replacement through both the KDP and the TCB
// before the final loads. Treating the first selection as the final one would
// attribute a valid return to the wrong ContextBlock.
struct Site {
    uint32_t pc, word;
};

enum Step {
    save_context, save_pc, select_context, publish_task, publish_initial,
    publish_replacement, replace_context, load_pc, load_sp, publish_sp, end
};

constexpr Site sites[] = {
    {0x00f24554, 0x90df0088}, {0x00f24584, 0x914600fc},
    {0x00f2462c, 0x80de0088}, {0x00f2463c, 0x93d3fff8},
    {0x00f24640, 0x90d3ffec}, {0x00f246e0, 0x90d3ffec},
    {0x00f246e4, 0x90de0088}, {0x00f24778, 0x814600fc},
    {0x00f24798, 0x8106010c}, {0x00f247a4, 0x91130004},
};

inline int site_at(uint32_t pc)
{
    for (int i = 0; i < end; ++i)
        if (sites[i].pc == pc)
            return i;
    return -1;
}

struct Return {
    uint32_t pc, sp, tcb, context;
};

struct Sample {
    uint32_t interrupted_pc = 0;
    uint32_t outgoing_tcb = 0, outgoing_context = 0;
    uint32_t selected_tcb = 0, initial_context = 0, final_context = 0;
    uint32_t loaded_pc = 0, loaded_sp = 0;
    uint32_t live_kdp = 0;
    int next = save_context;
    bool interrupted = false;
    uint16_t native_steps=0, interp_steps=0;

    void observe(int step, uint32_t word, uint32_t address, uint32_t value, uint32_t kdp, bool native=false)
    {
        if (interrupted)
            return;
        if (next == save_context)
            live_kdp = kdp;
        // The direct path skips both late publications, and no other gap is
        // legal. A duplicate, reordered or half-observed replacement refuses.
        if (step == load_pc && next == publish_replacement)
            next = load_pc;
        if (step != next || step < 0 || step >= end || word != sites[step].word ||
            kdp != live_kdp || kdp < 0x14 || kdp > UINT32_MAX - 4u || !aligned(kdp)) {
            interrupted = true;
            return;
        }

        bool accepted = false;
        switch (step) {
        case save_context:
            accepted = address > 0x88 && aligned(address) &&
                       aligned(value) && value <= UINT32_MAX - 0x10cu;
            outgoing_tcb = address - 0x88;
            outgoing_context = value;
            break;
        case save_pc:
            accepted = address == outgoing_context + 0xfcu && value == interrupted_pc;
            break;
        case select_context:
            accepted = address > 0x88 && aligned(address) &&
                       aligned(value) && value <= UINT32_MAX - 0x10cu;
            selected_tcb = address - 0x88;
            initial_context = final_context = value;
            break;
        case publish_task:
            accepted = address == kdp - 8u && value == selected_tcb;
            break;
        case publish_initial:
            accepted = address == kdp - 0x14u && value == initial_context;
            break;
        case publish_replacement:
            accepted = address == kdp - 0x14u && aligned(value) &&
                       value != initial_context && value <= UINT32_MAX - 0x10cu;
            final_context = value;
            break;
        case replace_context:
            accepted = address == selected_tcb + 0x88u && value == final_context;
            break;
        case load_pc:
            accepted = address == final_context + 0xfcu && aligned(value);
            loaded_pc = value;
            break;
        case load_sp:
            accepted = address == final_context + 0x10cu;
            loaded_sp = value;
            break;
        case publish_sp:
            accepted = address == kdp + 4u && value == loaded_sp;
            break;
        }
        if (accepted) (native ? native_steps : interp_steps) |= uint16_t(1u<<step);
        interrupted = !accepted;
        ++next;
    }

    bool agrees(const Return &committed) const
    {
        // These are the PC and SP suppliers. The return MSR may undergo
        // further NanoKernel edits, so this comparison does not score it.
        return !interrupted && next == end && committed.pc == loaded_pc &&
               committed.sp == loaded_sp && committed.tcb == selected_tcb &&
               committed.context == final_context;
    }

private:
    static bool aligned(uint32_t value) { return value != 0 && (value & 3u) == 0; }
};

} // namespace wp4_context_return
#endif
