// Observe retirement from the unmodified full-core objects, then pass the
// original event to Difftest. The CSV clock is counted before each rising edge.
#include "VSimTop.h"
#include "VSimTop__Dpi.h"
#include <cstdio>
#include <cstdlib>

static unsigned long long cycle;
static FILE *commit_trace;

extern "C" void __real__ZN7VSimTop9eval_stepEv(VSimTop *);
extern "C" void __wrap__ZN7VSimTop9eval_stepEv(VSimTop *dut) {
    static bool last_clock;
    static bool initialized;
    if (!initialized) {
        initialized = true;
        if (const char *path = std::getenv("VDOT_COMMIT_TRACE")) {
            commit_trace = std::fopen(path, "w");
            if (!commit_trace) std::abort();
            std::fputs("cycle,slot,pc,instruction,rob,fused\n", commit_trace);
        }
    }
    if (!last_clock && dut->clock) ++cycle;
    last_clock = dut->clock;
    __real__ZN7VSimTop9eval_stepEv(dut);
}

extern "C" decltype(v_difftest_InstrCommit) __real_v_difftest_InstrCommit;
extern "C" decltype(v_difftest_InstrCommit) __wrap_v_difftest_InstrCommit;
extern "C" void __wrap_v_difftest_InstrCommit(
    svBit skip, svBit rvc, svBit rfwen, svBit fpwen, svBit vecwen, svBit v0wen,
    short wpdest, char wdest,
    short p0, short p1, short p2, short p3, short p4, short p5, short p6, short p7,
    short p8, short p9, short p10, short p11, short p12, short p13, short p14, short p15,
    long long pc, int instruction, short rob, char lq, char sq, svBit load, svBit store,
    char fused, char special, char core, char slot) {
    if (commit_trace && core == 0) {
        std::fprintf(commit_trace, "%llu,%u,0x%llx,0x%08x,%u,%u\n", cycle,
                     unsigned(static_cast<unsigned char>(slot)), static_cast<unsigned long long>(pc),
                     static_cast<unsigned>(instruction), unsigned(static_cast<unsigned short>(rob)),
                     unsigned(static_cast<unsigned char>(fused)));
    }
    __real_v_difftest_InstrCommit(skip, rvc, rfwen, fpwen, vecwen, v0wen, wpdest, wdest,
        p0, p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12, p13, p14, p15,
        pc, instruction, rob, lq, sq, load, store, fused, special, core, slot);
}
