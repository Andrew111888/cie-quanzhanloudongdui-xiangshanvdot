// Link against the full-group MinimalConfig objects with vdot4_wave.mk.
#include "VSimTop.h"
#include "VSimTop_NewPipelineConnectPipe_13.h"
#include "VSimTop_VIMac64b.h"
#include "VSimTop_VdotProductReduction.h"
#include "VSimTop___024root.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>

#define PREFIX SimTop__DOT__cpu__DOT__l_soc__DOT__core_with_l2__DOT__core__DOT__backend__DOT__inner_vfExuBlock__DOT__exus__DOT__
#define JOIN_(a, b) a##b
#define JOIN(a, b) JOIN_(a, b)
#define SIGNAL(name) dut->rootp->JOIN(PREFIX, name)
#define MODULE(name) dut->rootp->JOIN(__PVT__, JOIN(PREFIX, Vimac__DOT__##name))
#define INPUT dut->rootp->__PVT__SimTop__DOT__cpu__DOT__l_soc__DOT__core_with_l2__DOT__core__DOT__backend__DOT__inner_bypassNetwork2vfExuBlock

static void emit_bits(FILE *trace, uint64_t value, unsigned width) {
    for (unsigned i = width; i > 0; --i)
        std::fputc('0' + ((value >> (i - 1)) & 1u), trace);
}

static void emit(FILE *trace, char name, uint64_t value, unsigned width) {
    std::fputc('b', trace);
    emit_bits(trace, value, width);
    std::fprintf(trace, " %c\n", name);
}

extern "C" void __real__ZN7VSimTop9eval_stepEv(VSimTop *);
extern "C" void __wrap__ZN7VSimTop9eval_stepEv(VSimTop *dut) {
    static const char *path = std::getenv("VDOT4_FULL_GROUP_WAVE");
    static bool last_clock;
    static unsigned edge;
    static FILE *trace;
    __real__ZN7VSimTop9eval_stepEv(dut);
    if (!path || last_clock == dut->clock) return;
    last_clock = dut->clock;
    if (++edge > 30000) return;
    if (!trace) {
        trace = std::fopen(path, "w");
        if (!trace) std::abort();
        std::fputs("$timescale 1ns $end\n$scope module VIMacU $end\n"
                   "$var wire 1 a clock $end\n"
                   "$var wire 1 b IN_accept $end\n"
                   "$var wire 64 c MAC0_first_activations $end\n"
                   "$var wire 64 d MAC0_second_activations $end\n"
                   "$var wire 64 e MAC0_paired_weights $end\n"
                   "$var wire 16 f MAC0_pair0_sum $end\n"
                   "$var wire 32 g MAC0_sum16 $end\n"
                   "$var wire 32 h MAC1_sum16 $end\n"
                   "$var wire 1 i OUT_valid $end\n"
                   "$var wire 128 j OUT_data $end\n"
                   "$var wire 8 k OUT_pdest $end\n"
                   "$upscope $end\n$enddefinitions $end\n", trace);
    }
    const auto &mac = *MODULE(vimacs_0);
    const auto &input = *INPUT;
    const bool accept = input.__PVT__data_fuOpType == 0x108 &&
                        SIGNAL(Vimac__DOT___vimacs_1_io_fire_T);
    const bool valid = SIGNAL(_Vimac_io_out_valid) && SIGNAL(inPipe_1_2_fuOpType) == 0x108;
    std::fprintf(trace, "#%u\n%da\n%db\n%di\n", 5 * (edge - 1),
                 last_clock, accept, valid);
    emit(trace, 'c', SIGNAL(Vimac__DOT____Vcellinp__vimacs_0__io_vs2), 64);
    emit(trace, 'd', input.__PVT__data_src_2[0] | (uint64_t(input.__PVT__data_src_2[1]) << 32), 64);
    emit(trace, 'e', SIGNAL(Vimac__DOT____Vcellinp__vimacs_0__io_vs1), 64);
    emit(trace, 'f', mac.__PVT__walOut_r[0] & 0xffffu, 16);
    emit(trace, 'g', MODULE(dot)->io_result[0], 32);
    emit(trace, 'h', MODULE(upperDot)->io_result[0], 32);
    const auto &result = SIGNAL(_Vimac_io_out_bits_res_data);
    std::fputc('b', trace);
    for (unsigned i = 4; i > 0; --i) emit_bits(trace, result[i - 1], 32);
    std::fputs(" j\n", trace);
    emit(trace, 'k', SIGNAL(inPipe_1_2_pdest), 8);
    if (edge == 30000) std::fclose(trace);
}
