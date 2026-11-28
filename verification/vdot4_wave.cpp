// Sample the first packed-dot probe in the same MinimalConfig model used
// for performance. Run the linked probe with VDOT4_WAVE=/path/to/wave.vcd.
#include "VSimTop.h"
#include "VSimTop_VdotProductReduction.h"
#include "VSimTop___024root.h"
#include <cstdint>
#include <cstdio>
#include <cstdlib>

#define PATH_TO_FU SimTop__DOT__cpu__DOT__l_soc__DOT__core_with_l2__DOT__core__DOT__backend__DOT__inner_vfExuBlock__DOT__exus__DOT__
#define JOIN_(a, b) a##b
#define JOIN(a, b) JOIN_(a, b)
#define SIGNAL(name) dut->rootp->JOIN(PATH_TO_FU, name)
#define REDUCE(name) dut->rootp->JOIN(__PVT__, JOIN(PATH_TO_FU, Vimac__DOT__##name))

static void bits(FILE *file, char id, uint64_t value, unsigned width) {
    std::fputc('b', file);
    for (unsigned i = width; i > 0; --i) std::fputc('0' + ((value >> (i - 1)) & 1u), file);
    std::fprintf(file, " %c\n", id);
}

extern "C" void __real__ZN7VSimTop9eval_stepEv(VSimTop *);
extern "C" void __wrap__ZN7VSimTop9eval_stepEv(VSimTop *dut) {
    static const char *path = std::getenv("VDOT4_WAVE");
    static unsigned cycle = 0;
    static bool last_clock = true;
    static FILE *trace = nullptr;
    __real__ZN7VSimTop9eval_stepEv(dut);
    if (!path) return;
    bool falling = last_clock && !dut->clock;
    last_clock = dut->clock;
    if (!falling || ++cycle > 5000) return;
    if (!trace) {
        trace = std::fopen(path, "w");
        if (!trace) std::abort();
        std::fputs("$timescale 1ns $end\n$scope module VIMacU $end\n"
                   "$var wire 1 a IN_accept $end\n"
                   "$var wire 64 b IN_packed_weights $end\n"
                   "$var wire 64 c MAC0_weights $end\n"
                   "$var wire 64 d MAC1_weights $end\n"
                   "$var wire 32 e MAC0_old_sum $end\n"
                   "$var wire 32 f MAC1_old_sum $end\n"
                   "$var wire 1 g OUT_valid $end\n"
                   "$var wire 32 h OUT_sum0 $end\n"
                   "$var wire 32 i OUT_sum1 $end\n"
                   "$var wire 8 j OUT_pdest $end\n"
                   "$upscope $end\n$enddefinitions $end\n", trace);
    }
    // The workload starts with INT4 and reaches the other two-group modes
    // only after the sampling window. OUT_valid also checks the operation tag.
    const bool accept = SIGNAL(Vimac__DOT___vimacs_1_io_fire_T) && SIGNAL(Vimac__DOT__inUsesBothLanes);
    const bool valid = SIGNAL(_Vimac_io_out_valid) && SIGNAL(inPipe_1_2_fuOpType) == 0x104;
    std::fprintf(trace, "#%u\n%da\n%dg\n", cycle, accept, valid);
    bits(trace, 'b', SIGNAL(Vimac__DOT__vs2VecUsed_0), 64);
    bits(trace, 'c', SIGNAL(Vimac__DOT____Vcellinp__vimacs_0__io_vs2), 64);
    bits(trace, 'd', SIGNAL(Vimac__DOT____Vcellinp__vimacs_1__io_vs2), 64);
    bits(trace, 'e', SIGNAL(Vimac__DOT__accStage2), 32);
    bits(trace, 'f', SIGNAL(Vimac__DOT__upperAccStage2), 32);
    bits(trace, 'h', REDUCE(dot)->io_result[0], 32);
    bits(trace, 'i', REDUCE(upperDot)->io_result[0], 32);
    bits(trace, 'j', SIGNAL(inPipe_1_2_pdest), 8);
    if (cycle == 5000) {
        std::fclose(trace);
        trace = nullptr;
    }
}
