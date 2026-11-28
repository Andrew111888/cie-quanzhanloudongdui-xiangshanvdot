/* Reuse the archived loop bodies verbatim so the full-core versions can be compared. */
#define main acc_benchmark_main
#include "acc_benchmark.c"
#undef main

typedef uint64_t row_kernel(const int8_t *, const void *, unsigned,
                            volatile uint32_t (*)[4], uintptr_t);
extern row_kernel gemv_row16_strided, gemv_row16_split_strided;

static volatile uint32_t row_output[2][4] __attribute__((aligned(64)));
static row_kernel *const row_kernels[] = {gemv_row16_strided, gemv_row16_split_strided};
static uint64_t (*const long_kernels[])(unsigned) = {
  dot_four, rvv_reduce_four, rvv_lane_sixteen, acc_four,
};
enum { variants = LONG_VARIANTS + sizeof(row_kernels) / sizeof(row_kernels[0]) };

static uint64_t measure_long(unsigned variant, unsigned k) {
  if (variant < LONG_VARIANTS) return long_kernels[variant](k);
  const uint32_t sentinel = 0x5aa5a55a;
  for (unsigned row = 0; row < 2; ++row)
    for (unsigned word = 0; word < 4; ++word) row_output[row][word] = sentinel;
  uint64_t cycles = row_kernels[variant - LONG_VARIANTS](input_a, input_b, k, row_output, MAX_K);
  for (unsigned word = 0; word < 4; ++word) {
    uint32_t want = word == 0 ? (uint32_t)expected_result : 0;
    if (row_output[0][word] != want) fail_word(97, k, word, row_output[0][word], want);
    if (row_output[1][word] != sentinel) fail_word(98, k, word, row_output[1][word], sentinel);
  }
  return cycles;
}

int main(void) {
  uint32_t rng = 20261106;
  for (unsigned i = 0; i < MAX_K; ++i) {
    input_a[i] = (int8_t)random_word(&rng);
    input_b[i] = (int8_t)random_word(&rng);
  }
  expected_result = golden(LONG_K);
  uint64_t samples[variants][REPEATS];
  for (unsigned repeat = 0; repeat <= REPEATS; ++repeat) {
    for (unsigned turn = 0; turn < variants; ++turn) {
      unsigned v = (repeat + turn) % variants;
      uint64_t cycles = measure_long(v, LONG_K);
      if (repeat) samples[v][repeat - 1] = cycles;
    }
  }
  for (unsigned v = 0; v < variants; ++v) {
    puts_uart("INT8_LONG,"); print_uint(v);
    for (unsigned r = 0; r < REPEATS; ++r) { putch(','); print_uint(samples[v][r]); }
    putch('\n');
  }
  puts_uart("INT8_LONG_PASS,"); print_signed(expected_result); putch('\n');
  return 0;
}
