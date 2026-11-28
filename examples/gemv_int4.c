#include <stdint.h>
#include "console.h"

volatile uint32_t expected_illegal;

enum { kernels = 4, repeats = 5 };
typedef uint64_t (*kernel_t)(const int8_t *, const void *, unsigned,
                             volatile uint32_t (*)[4], uintptr_t);
extern uint64_t gemv_int4(const int8_t *, const void *, unsigned, volatile uint32_t (*)[4], uintptr_t);
extern uint64_t gemv_rvv_int4(const int8_t *, const void *, unsigned, volatile uint32_t (*)[4], uintptr_t);
extern uint64_t gemv_rvv_unpacked(const int8_t *, const void *, unsigned, volatile uint32_t (*)[4], uintptr_t);
extern uint64_t gemv_row16_strided(const int8_t *, const void *, unsigned, volatile uint32_t (*)[4], uintptr_t);

// Generated from the same signed weights for all four assembly paths.
#include "gemv_inputs.h"
static volatile uint32_t result[GEMV_M + 1][4] __attribute__((aligned(64)));
static const kernel_t run[kernels] = {gemv_int4, gemv_rvv_int4, gemv_rvv_unpacked, gemv_row16_strided};

static uint64_t measure(unsigned variant) {
  const uint32_t sentinel = 0x5aa5a55a;
  for (unsigned row = 0; row <= GEMV_M; ++row)
    for (unsigned w = 0; w < 4; ++w) result[row][w] = sentinel;
  const void *weights = variant < 2 ? (const void *)packed : (const void *)unpacked;
  unsigned stride = variant < 2 ? sizeof(packed[0]) : sizeof(unpacked[0]);
  uint64_t cycles = run[variant](input, weights, GEMV_K, result, stride);
  for (unsigned row = 0; row < GEMV_M; ++row) {
    if (result[row][0] != golden[row] || result[row][1] || result[row][2] || result[row][3]) {
      puts_uart("GEMV_INT4_FAIL variant="); print_uint(variant);
      puts_uart(" k="); print_uint(GEMV_K);
      puts_uart(" row="); print_uint(row);
      puts_uart(" expected="); print_uint(golden[row]);
      puts_uart(" actual="); print_uint(result[row][0]); putch('\n');
      return 0;
    }
  }
  for (unsigned w = 0; w < 4; ++w) if (result[GEMV_M][w] != sentinel) return 0;
  return cycles;
}

int main(void) {
#ifdef GEMV_EDGE
  for (unsigned v = 0; v < kernels; ++v) if (!measure(v)) return 1;
#else
  uint64_t samples[kernels][repeats];
  for (unsigned repeat = 0; repeat <= repeats; ++repeat) {
    for (unsigned turn = 0; turn < kernels; ++turn) {
      unsigned v = (repeat + turn) % kernels;
      uint64_t cycles = measure(v);
      if (!cycles) return 2;
      if (repeat) samples[v][repeat - 1] = cycles;
    }
  }
  for (unsigned v = 0; v < kernels; ++v) {
    puts_uart("GEMV_INT4,"); print_uint(GEMV_M); putch(','); print_uint(GEMV_K); putch(',');
    print_uint(v);
    for (unsigned repeat = 0; repeat < repeats; ++repeat) {
      putch(','); print_uint(samples[v][repeat]);
    }
    putch('\n');
  }
#endif
  puts_uart("GEMV_INT4_PASS\n");
  return 0;
}
