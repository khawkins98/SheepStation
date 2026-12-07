#ifndef PPC_INSTALLER_PSN_FIX_HPP
#define PPC_INSTALLER_PSN_FIX_HPP

#include <stdint.h>

/* #3245: exact-code matcher for the Mac OS 9.2.2 universal installer's PSLaunchFile exit.
 *
 * WHY (technical): "Mac OS Install" (pinned universal 9.2.2 ISO) launches each helper with
 * LaunchApplication, then polls WaitNextEvent / EventAvail / GetProcessInformation. On loop
 * exit it copies the launched PSN from its LaunchParamBlock (0x35c/0x360(r1)) to the caller's
 * slot (0/4(r24)) only if GetProcessInformation returned noErr AND processActiveTime
 * (0x308(r1)) is non-zero. When the helper has already quit (Drive Setup on a quiet host;
 * CleanupApp, the next launch in the same routine, under a work-paced clock), the call returns
 * procNotFound; after 600 ticks the code turns that into noErr WITHOUT the copy, so the slot
 * keeps the previous helper's PSN and the Integrated Installation plug-in then waits, with no
 * timeout, for a child-died PSN that can never match. The fix NOPs the two conditional
 * branches guarding the copy (word 2 `bne` and word 5 `beq`), so the PSN LaunchApplication
 * returned is published on every exit from the loop. The LaunchApplication failure path
 * branches past this code (0eafd2c0 bne 0xeafd408 in the stock listing), so the copied value
 * is always the one a successful launch wrote.
 * WHY (plain): on a fast guest a helper the installer launches (Drive Setup, or CleanupApp in
 * the same routine) can come and go between two polls; the installer then forgets which
 * helper it is waiting for and sits at "Updating Apple hard disk drivers" forever (Apple
 * Software Restore, the next step, never starts).
 *
 * The 17 words were extracted from the ISO by the root-cause script (disasm_install.py, read
 * as a plain file) and re-found exactly once in each of 14 retained exit RAM images (#3245
 * evidence fix-psn/scan-all.txt). Every branch is relative, so the words are
 * position-independent; the load address varies per run (EA 0eafd3c4, 0eaed3b4 and 0ea83724
 * seen, page offsets 0x3c4, 0x3b4, 0x724).
 *
 * What this matcher does NOT establish: that the code is this installer's PSLaunchFile beyond
 * these 17 words, or that the caller behaves as described. It is an identity pin, not a
 * semantic proof; a different build that happens to share the 17 words would be patched too. */
namespace ns_installer_psn_fix {

static const uint32_t kNop = 0x60000000u;
static const unsigned kCount = 17;
static const unsigned kBne = 2;   /* bne 0x...3ec: skips the copy when the call failed */
static const unsigned kBeq = 5;   /* beq 0x...3ec: skips the copy when active time is 0 */
/* A fetch that fails after this many matching words is reported as unfetchable rather than
 * "not this code". Four words (extsh r0,r31; cmpwi r0,0; bne +0x20; lwz r0,0x308(r1)) pin the
 * ProcessInfoRec stack offset and are rare enough for a receipt in an unrelated boot to mean
 * something; `extsh r0,r31; cmpwi r0,0` alone is CodeWarrior's everyday OSErr test. A cut inside
 * the first four words is therefore not a refusal (State::none with `cut` set): the hook only
 * counts it (summary `page_end_prefix`), and the status stays `signature-not-seen`. That is
 * not proof the code is absent. */
static const unsigned kUnfetchableMinPrefix = 4;

static const uint32_t kWords[kCount] = {
    0x7fe00734u, /* +0x00 extsh  r0,r31          anchor: block entry */
    0x2c000000u, /* +0x04 cmpwi  r0,0 */
    0x40820020u, /* +0x08 bne    +0x20 (->+0x28)  TARGET */
    0x80010308u, /* +0x0c lwz    r0,0x308(r1)     processActiveTime */
    0x28000000u, /* +0x10 cmplwi r0,0 */
    0x41820014u, /* +0x14 beq    +0x14 (->+0x28)  TARGET */
    0x8061035cu, /* +0x18 lwz    r3,0x35c(r1)     launchProcessSN.high */
    0x80010360u, /* +0x1c lwz    r0,0x360(r1)     launchProcessSN.low */
    0x90780000u, /* +0x20 stw    r3,0(r24)        caller's PSN slot */
    0x90180004u, /* +0x24 stw    r0,4(r24) */
    0x7fe00734u, /* +0x28 extsh  r0,r31 */
    0x2c00fda8u, /* +0x2c cmpwi  r0,-600          procNotFound */
    0x40820014u, /* +0x30 bne    +0x14 */
    0x57c0063eu, /* +0x34 clrlwi r0,r30,24        'dave'/'sean' cancel flag */
    0x28000000u, /* +0x38 cmplwi r0,0 */
    0x40820008u, /* +0x3c bne    +0x08 */
    0x3be00000u, /* +0x40 li     r31,0            procNotFound -> noErr */
};

enum class State {
    none,          /* not this code: some non-target word differs (silent) */
    original,      /* all 17 words match, both targets still Apple's branches */
    patched,       /* all 17 words match, both targets already NOP */
    target_state,  /* the 15 fixed words match, a target is neither original nor NOP, or
                      exactly one is NOP: refuse, never complete a half-applied edit */
    unfetchable,   /* >= kUnfetchableMinPrefix words matched, then a word could not be
                      fetched (XLATE page end, RAM end): refuse. Fewer is State::none
                      with `cut` set. */
};

struct Match {
    State state;
    unsigned matched;          /* words that matched before the verdict */
    const uint8_t *bne;        /* fetched bytes of word kBne (only when all 17 were read) */
    const uint8_t *beq;        /* fetched bytes of word kBeq */
    uint32_t bne_word, beq_word;
    bool cut;                  /* the verdict came from a failed fetch after `matched` words,
                                  not from a word compare */
};

static inline uint32_t word(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

/* `fetch(offset)` must return the bytes admitted for this compilation at entry PC + offset, or
 * NULL; there is no flat-memory fallback, so a missing word fails closed. */
template<class Fetch>
static inline Match match(Fetch fetch)
{
    Match m = {State::none, 0, nullptr, nullptr, 0, 0, false};
    for (unsigned i = 0; i < kCount; ++i) {
        const uint8_t *p = fetch(i * 4u);
        if (!p) {
            m.cut = true;
            m.state = i >= kUnfetchableMinPrefix ? State::unfetchable : State::none;
            return m;
        }
        const uint32_t w = word(p);
        if (i == kBne || i == kBeq) {
            /* Either value is admitted here; the pair is judged below. */
            if (i == kBne) { m.bne = p; m.bne_word = w; }
            else { m.beq = p; m.beq_word = w; }
        } else if (w != kWords[i]) {
            return m;   /* State::none */
        }
        m.matched = i + 1;
    }
    const bool both_original = m.bne_word == kWords[kBne] && m.beq_word == kWords[kBeq];
    const bool both_nop = m.bne_word == kNop && m.beq_word == kNop;
    /* Only the two complete states are actionable; a half-NOPed or foreign pair is refused
     * so this hook never completes, or reports as done, an edit it did not make. */
    m.state = both_original ? State::original
            : both_nop ? State::patched : State::target_state;
    return m;
}

} // namespace ns_installer_psn_fix
#endif
