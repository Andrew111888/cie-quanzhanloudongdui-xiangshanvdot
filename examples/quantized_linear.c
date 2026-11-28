#include <stdint.h>
#include "console.h"
#include "linear_inputs.h"

volatile uint32_t expected_illegal;

enum { tile = GEMV_M, group = 32, groups = (LINEAR_K + group - 1) / group,
       rows = (LINEAR_M + tile - 1) / tile * tile, repeats = 5 };
typedef uint64_t kernel(const int8_t *, const void *, unsigned,
                        volatile uint32_t (*)[4], uintptr_t);
extern kernel gemv_int4, gemv_rvv_int4, gemv_rvv_segmented, gemv_rvv_unit_stride;
static kernel *const kernels[] = {gemv_int4, gemv_rvv_int4, gemv_rvv_segmented, gemv_rvv_unit_stride};

static uint8_t weight_bytes[groups][rows][group / 2] __attribute__((aligned(64)));
static float weight_scale[groups][rows];
static int8_t activation_bytes[groups][group] __attribute__((aligned(64)));
static float activation_scale;
static float result[LINEAR_M];
static int32_t checked_dots[groups][LINEAR_M];

static unsigned group_count(unsigned g) {
  unsigned remaining = LINEAR_K - g * group;
  return remaining < group ? remaining : group;
}

static float abs_float(float x) { return x < 0.0f ? -x : x; }

static int quantize(float x, float inverse) {
  int q;
  float scaled = x * inverse;
  __asm__("fcvt.w.s %0,%1,rne" : "=r"(q) : "f"(scaled));
  return q;
}

static float weight_peak(const float *values, unsigned count) {
  float peak;
  __asm__ volatile(
      "vsetvli zero,%2,e32,m8,ta,ma\n"
      "vmv.v.i v0,0\n"
      "vle32.v v8,(%1)\n"
      "vfsgnjx.vv v16,v8,v8\n"
      "vfredmax.vs v0,v16,v0\n"
      "vfmv.f.s %0,v0"
      : "=f"(peak) : "r"(values), "r"(count)
      : "memory", "v0", "v8", "v9", "v10", "v11", "v12", "v13", "v14", "v15",
        "v16", "v17", "v18", "v19", "v20", "v21", "v22", "v23");
  return peak;
}

static void pack_weight_group(const float *values, uint8_t *packed, float inverse, unsigned count) {
  const unsigned high_nibble_mask = 0xf0;
  const unsigned full_group = group;
  __asm__ volatile(
      "vsetvli zero,%3,e32,m8,ta,ma\n"
      "vle32.v v8,(%0)\n"
      "vfmul.vf v8,v8,%2\n"
      "vfcvt.x.f.v v8,v8\n"
      "vsetvli zero,%3,e16,m4,ta,ma\n"
      "vnsra.wi v16,v8,0\n"
      "vsetvli zero,%5,e8,m2,ta,ma\n"
      "vmv.v.i v24,0\n"
      "vsetvli zero,%3,e8,m2,tu,ma\n"
      "vnsra.wi v24,v16,0\n"
      // Reinterpret each pair of bytes as a halfword and gather the two nibbles.
      "vsetivli zero,16,e16,m2,ta,ma\n"
      "vsrl.vi v26,v24,4\n"
      "vand.vx v26,v26,%4\n"
      "vand.vi v24,v24,15\n"
      "vor.vv v26,v26,v24\n"
      "vsetivli zero,16,e8,m1,ta,ma\n"
      "vnsrl.wi v28,v26,0\n"
      "vse8.v v28,(%1)"
      : : "r"(values), "r"(packed), "f"(inverse), "r"(count), "r"(high_nibble_mask), "r"(full_group)
      : "memory", "v8", "v9", "v10", "v11", "v12", "v13", "v14", "v15",
        "v16", "v17", "v18", "v19", "v24", "v25", "v26", "v27", "v28");
}

__attribute__((noinline, noclone)) static void prepare_weights(void) {
  for (unsigned g = 0; g < groups; ++g) {
    unsigned count = group_count(g);
    for (unsigned row = 0; row < rows; ++row) {
      if (row < LINEAR_M) {
        const float *values = &weights[row][g * group];
        float peak = weight_peak(values, count);
        weight_scale[g][row] = peak / 7.0f;
        float inverse = peak == 0.0f ? 0.0f : 7.0f / peak;
        pack_weight_group(values, weight_bytes[g][row], inverse, count);
      } else {
        weight_scale[g][row] = 0.0f;
        for (unsigned i = 0; i < group / 2; ++i) weight_bytes[g][row][i] = 0;
      }
    }
  }
}

__attribute__((noinline, noclone)) static void prepare_activation(void) {
  float peak = 0.0f;
  for (unsigned i = 0; i < LINEAR_K; ++i) {
    float magnitude = abs_float(activation[i]);
    if (magnitude > peak) peak = magnitude;
  }
  activation_scale = peak / 127.0f;
  float inverse = peak == 0.0f ? 0.0f : 127.0f / peak;
  for (unsigned g = 0; g < groups; ++g)
    for (unsigned i = 0; i < group; ++i)
      activation_bytes[g][i] = i < group_count(g) ? quantize(activation[g * group + i], inverse) : 0;
}

__attribute__((noinline, noclone)) static void project(kernel *dot, int check_groups) {
  volatile uint32_t out[tile][4] __attribute__((aligned(64)));
  for (unsigned row = 0; row < LINEAR_M; ++row) result[row] = 0.0f;
  for (unsigned g = 0; g < groups; ++g) {
    unsigned padded_k = (group_count(g) + 15) & ~15u;
    for (unsigned base = 0; base < LINEAR_M; base += tile) {
      dot(activation_bytes[g], weight_bytes[g][base], padded_k, out, sizeof(weight_bytes[0][0]));
      unsigned end = base + tile < LINEAR_M ? base + tile : LINEAR_M;
      for (unsigned row = base; row < end; ++row) {
        int32_t sum = (int32_t)out[row - base][0];
        if (check_groups) checked_dots[g][row] = sum;
        result[row] += (float)sum * (activation_scale * weight_scale[g][row]);
      }
    }
  }
}

static inline uint64_t cycle(void) {
  uint64_t value;
  __asm__ volatile("fence rw,rw\nrdcycle %0" : "=r"(value) : : "memory");
  return value;
}

static uint32_t float_bits(float value) {
  union { float f; uint32_t u; } bits = {.f = value};
  return bits.u;
}

static int verify(int check_groups) {
  for (unsigned row = 0; row < LINEAR_M; ++row) {
    if (float_bits(result[row]) != golden_bits[row]) {
      puts_uart("LINEAR_FLOAT_FAIL,"); print_uint(row);
      putch(','); print_uint(float_bits(result[row]));
      putch(','); print_uint(golden_bits[row]); putch('\n');
      return 0;
    }
    if (!check_groups) continue;
    for (unsigned g = 0; g < groups; ++g) {
      if (checked_dots[g][row] == golden_dots[g][row]) continue;
      puts_uart("LINEAR_GROUP_FAIL,"); print_uint(g); putch(','); print_uint(row); putch('\n');
      return 0;
    }
  }
  return 1;
}

int main(void) {
  kernel *dot = kernels[LINEAR_VARIANT];
  uint64_t begin = cycle();
  prepare_weights();
  uint64_t pack = cycle() - begin;
  prepare_activation();
  project(dot, 1);
  if (!verify(1)) return 1;

  uint64_t reuse[repeats];
  for (unsigned r = 0; r <= repeats; ++r) {
    begin = cycle();
    prepare_activation();
    project(dot, 0);
    uint64_t cycles = cycle() - begin;
    if (!verify(0)) return 2;
    if (r) reuse[r - 1] = cycles;
  }

  begin = cycle();
  prepare_weights();
  prepare_activation();
  project(dot, 0);
  uint64_t complete = cycle() - begin;
  if (!verify(0)) return 3;

  puts_uart("LINEAR,0,"); print_uint(pack); putch('\n');
  puts_uart("LINEAR,1");
  for (unsigned r = 0; r < repeats; ++r) { putch(','); print_uint(reuse[r]); }
  putch('\n');
  puts_uart("LINEAR,2,"); print_uint(complete); putch('\n');
  puts_uart("LINEAR_PASS,"); print_uint(LINEAR_M); putch(','); print_uint(LINEAR_K);
  putch(','); print_uint(groups); putch('\n');
  return 0;
}
