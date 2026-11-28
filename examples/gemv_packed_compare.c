#include <stdint.h>
#include "console.h"
#include "gemv_inputs.h"

volatile uint32_t expected_illegal;

typedef uint64_t kernel(const int8_t *, const void *, unsigned,
                        volatile uint32_t (*)[4], uintptr_t);
extern kernel gemv_int4, gemv_rvv_int4, gemv_rvv_segmented, gemv_rvv_unit_stride;
static kernel *const kernels[] = {gemv_int4, gemv_rvv_int4, gemv_rvv_segmented, gemv_rvv_unit_stride};
enum { variants = sizeof(kernels) / sizeof(kernels[0]), repeats = 5 };

static volatile uint32_t output[GEMV_M + 1][4] __attribute__((aligned(64)));

static uint64_t run(unsigned variant) {
  const uint32_t sentinel = 0x5aa5a55a;
  for (unsigned row = 0; row <= GEMV_M; ++row)
    for (unsigned word = 0; word < 4; ++word) output[row][word] = sentinel;
  uint64_t cycles = kernels[variant](input, packed, GEMV_K, output, sizeof(packed[0]));
  for (unsigned row = 0; row <= GEMV_M; ++row) {
    for (unsigned word = 0; word < 4; ++word) {
      uint32_t want = row == GEMV_M ? sentinel : word == 0 ? golden[row] : 0;
      if (output[row][word] == want) continue;
      puts_uart("PACKED_FAIL,"); print_uint(variant); putch(','); print_uint(row);
      putch(','); print_uint(word); putch(','); print_uint(output[row][word]);
      putch(','); print_uint(want); putch('\n');
      return 0;
    }
  }
  return cycles;
}

int main(void) {
#ifdef GEMV_EDGE
  for (unsigned v = 0; v < variants; ++v) if (!run(v)) return 1;
#else
  uint64_t samples[variants][repeats];
  for (unsigned repeat = 0; repeat <= repeats; ++repeat) {
    for (unsigned turn = 0; turn < variants; ++turn) {
      unsigned v = (repeat + turn) % variants;
      uint64_t cycles = run(v);
      if (!cycles) return 1;
      if (repeat) samples[v][repeat - 1] = cycles;
    }
  }
  for (unsigned v = 0; v < variants; ++v) {
    puts_uart("PACKED,"); print_uint(v);
    for (unsigned r = 0; r < repeats; ++r) { putch(','); print_uint(samples[v][r]); }
    putch('\n');
  }
#endif
  puts_uart("PACKED_PASS\n");
  return 0;
}
