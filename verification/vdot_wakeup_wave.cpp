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
#define REDUCE dut->rootp->JOIN(__PVT__, JOIN(PATH_TO_FU, Vimac__DOT__dot))

static void bits(FILE *file, char id, uint32_t value, unsigned width) {
    std::fputc('b', file);
    for (unsigned i = width; i > 0; --i) std::fputc('0' + ((value >> (i - 1)) & 1u), file);
    std::fprintf(file, " %c\n", id);
}

extern "C" void __real__ZN7VSimTop9eval_stepEv(VSimTop *);
extern "C" void __wrap__ZN7VSimTop9eval_stepEv(VSimTop *dut) {
    static const char *path = std::getenv("VDOT_WAKEUP_WAVE");
    static bool old_clock = true;
    static unsigned edge = 0;
    static unsigned first = 0;
    static FILE *trace = nullptr;
    __real__ZN7VSimTop9eval_stepEv(dut);
    if (!path) return;
    if (old_clock == dut->clock) return;
    old_clock = dut->clock;
    ++edge;
    const bool accept = SIGNAL(Vimac__DOT___vimacs_1_io_fire_T) && SIGNAL(Vimac__DOT__inUsesBothLanes);
    if (!first) {
        if (dut->clock || !accept) return;
        first = edge;
        trace = std::fopen(path, "w");
        if (!trace) std::abort();
        std::fputs("$timescale 1ns $end\n$scope module VIMacU $end\n"
                   "$var wire 1 c clock $end\n"
                   "$var wire 1 a IN_accept $end\n"
                   "$var wire 1 v OUT_valid $end\n"
                   "$var wire 32 s stage2_old_sum $end\n"
                   "$var wire 32 r OUT_sum0 $end\n"
                   "$var wire 8 p OUT_pdest $end\n"
                   "$upscope $end\n$enddefinitions $end\n", trace);
    }
    if (!trace) return;
    const bool valid = SIGNAL(_Vimac_io_out_valid) && SIGNAL(inPipe_1_2_fuOpType) == 0x103;
    unsigned time = (edge - first) * 5;
    std::fprintf(trace, "#%u\n%dc\n%da\n%dv\n", time, dut->clock, accept, valid);
    bits(trace, 's', SIGNAL(Vimac__DOT__accStage2), 32);
    bits(trace, 'r', REDUCE->io_result[0], 32);
    bits(trace, 'p', SIGNAL(inPipe_1_2_pdest), 8);
    if (edge == first + 300) {
        std::fclose(trace);
        trace = nullptr;
    }
}
