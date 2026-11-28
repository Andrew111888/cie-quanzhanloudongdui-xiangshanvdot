#include <stddef.h>
#include <stdint.h>
#include "console.h"

volatile uint32_t expected_illegal;

typedef uint64_t long_kernel(const int8_t *, const int8_t *, size_t, volatile uint32_t *);
extern long_kernel vdot16_dual_int8, rvv_dual_int8, rvv_quad_int8;
static long_kernel *const kernels[] = {vdot16_dual_int8, rvv_dual_int8, rvv_quad_int8};
enum { variants = sizeof(kernels) / sizeof(kernels[0]), repeats = 5 };

#ifndef INT8_LENGTH
#define INT8_LENGTH 0
#endif
enum { capacity = INT8_LENGTH > 128 ? INT8_LENGTH : 128 };
static int8_t lhs[capacity + 2] __attribute__((aligned(64)));
static int8_t rhs[capacity + 2] __attribute__((aligned(64)));
static volatile uint32_t output[12] __attribute__((aligned(64)));
static const uint32_t sentinel = 0x5aa5a55a;

static uint32_t next(uint32_t value) {
  value ^= value << 13;
  value ^= value >> 17;
  return value ^ (value << 5);
}

static uint32_t scalar_dot(const int8_t *a, const int8_t *b, size_t count) {
  uint32_t sum = 0;
  for (size_t i = 0; i < count; ++i) sum += (uint32_t)((int)a[i] * b[i]);
  return sum;
}

static int check(unsigned variant, const int8_t *a, const int8_t *b, size_t count,
                 uint32_t expected, uint64_t *cycles) {
  for (unsigned i = 0; i < 12; ++i) output[i] = sentinel;
  *cycles = kernels[variant](a, b, count, &output[4]);
  for (unsigned i = 0; i < 12; ++i) {
    uint32_t want = i < 4 || i >= 8 ? sentinel : i == 4 ? expected : 0;
    if (output[i] == want) continue;
    puts_uart("INT8_FAIL,"); print_uint(count);
    putch(','); print_uint(variant);
    putch(','); print_uint(i);
    putch(','); print_uint(want);
    putch(','); print_uint(output[i]); putch('\n');
    return 0;
  }
  return 1;
}

int main(void) {
  uint32_t random = 20261128;
  for (unsigned i = 0; i < capacity + 2; ++i) {
    random = next(random); lhs[i] = (int)(random & 255u) - 128;
    random = next(random); rhs[i] = (int)(random & 255u) - 128;
  }
#if INT8_LENGTH
  uint32_t expected = scalar_dot(lhs, rhs, INT8_LENGTH);
  uint64_t samples[variants][repeats];
  for (unsigned repeat = 0; repeat <= repeats; ++repeat) {
    for (unsigned turn = 0; turn < variants; ++turn) {
      unsigned variant = (turn + repeat) % variants;
      uint64_t cycles;
      if (!check(variant, lhs, rhs, INT8_LENGTH, expected, &cycles)) return 1;
      if (repeat) samples[variant][repeat - 1] = cycles;
    }
  }
  for (unsigned variant = 0; variant < variants; ++variant) {
    puts_uart("INT8,"); print_uint(variant);
    for (unsigned repeat = 0; repeat < repeats; ++repeat) {
      putch(','); print_uint(samples[variant][repeat]);
    }
    putch('\n');
  }
  puts_uart("INT8_PASS,"); print_uint(INT8_LENGTH);
  putch(','); print_uint(expected); putch('\n');
#else
  unsigned cases = 0;
  for (unsigned count = 0; count <= 79; ++count) {
    const int8_t *a = lhs + (count & 1u);
    const int8_t *b = rhs + (count & 2u);
    uint32_t expected = scalar_dot(a, b, count);
    for (unsigned variant = 0; variant < variants; ++variant) {
      uint64_t cycles;
      if (!check(variant, a, b, count, expected, &cycles)) return 1;
    }
    ++cases;
  }
  static const int8_t edges[][2] = {{-128, -128}, {-128, 127}, {127, 127}, {0, -128}};
  for (unsigned edge = 0; edge < sizeof(edges) / sizeof(edges[0]); ++edge) {
    for (unsigned i = 0; i < capacity; ++i) {
      lhs[i] = edges[edge][0];
      rhs[i] = edges[edge][1];
    }
    unsigned count = 65 + edge * 4;
    uint32_t expected = scalar_dot(lhs, rhs, count);
    for (unsigned variant = 0; variant < variants; ++variant) {
      uint64_t cycles;
      if (!check(variant, lhs, rhs, count, expected, &cycles)) return 1;
    }
    ++cases;
  }
  puts_uart("INT8_PASS,"); print_uint(cases);
  putch(','); print_uint(cases * variants); putch('\n');
#endif
  return 0;
}
