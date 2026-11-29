#include <math.h>
#include <stdint.h>
#include "console.h"
#include <stories_ffn_inputs.h>

volatile uint32_t expected_illegal;
enum { group = 32, tile = 8, repeats = 5 };
typedef void kernel(const int8_t *, const void *, unsigned,
                    volatile uint32_t (*)[4], uintptr_t);
extern kernel gemv_int4_ffn, gemv_rvv_int4_ffn, gemv_rvv_segmented_ffn, gemv_rvv_unit_stride_ffn;
static kernel *const kernels[] = {
  gemv_int4_ffn, gemv_rvv_int4_ffn, gemv_rvv_segmented_ffn, gemv_rvv_unit_stride_ffn,
};

struct matrix {
  const uint8_t (*bytes)[group / 2];
  const float *scale;
  const int32_t *golden_dot;
  unsigned rows, columns;
};
static const struct matrix gate = {w1_bytes, w1_scale, w1_dot, model_hidden, model_dim};
static const struct matrix up = {w3_bytes, w3_scale, w3_dot, model_hidden, model_dim};
static const struct matrix down = {w2_bytes, w2_scale, w2_dot, model_dim, model_hidden};

static float normalized[model_dim], result[model_dim];
static float gate_result[model_hidden], up_result[model_hidden];
static int8_t quantized[(model_hidden + group - 1) / group * group] __attribute__((aligned(64)));
extern void swiglu_rvv(float *, const float *, unsigned);
extern float quantize_rvv(const float *, int8_t *, unsigned);
typedef void projection_tile(const int8_t *, const uint8_t *, const float *, float *,
                             float, unsigned, unsigned, unsigned, int32_t *);
extern projection_tile ffn_project_vdot4, ffn_project_rvv;

static inline uint64_t cycle(void) {
  uint64_t count;
  __asm__ volatile("fence rw,rw\nrdcycle %0" : "=r"(count) : : "memory");
  return count;
}

static float abs_float(float x) { return x < 0.0f ? -x : x; }

static void normalize(void) {
  float variance = 0.0f;
  for (unsigned i = 0; i < model_dim; ++i) variance += residual_input[i] * residual_input[i];
  float inverse = 1.0f / __builtin_sqrtf(variance / model_dim + 1e-5f);
  for (unsigned i = 0; i < model_dim; ++i) normalized[i] = norm_weight[i] * (inverse * residual_input[i]);
}

static float quantize(const float *input, unsigned length) {
#if FFN_FUSED
  return quantize_rvv(input, quantized, length);
#else
  float peak = 0.0f;
  for (unsigned i = 0; i < length; ++i) {
    if (abs_float(input[i]) > peak) peak = abs_float(input[i]);
  }
  float inverse = peak == 0.0f ? 0.0f : 127.0f / peak;
  for (unsigned i = 0; i < length; ++i) {
    int q;
    __asm__("fcvt.w.s %0,%1,rne" : "=r"(q) : "f"(input[i] * inverse));
    quantized[i] = q;
  }
  for (unsigned i = length; i < (length + group - 1) / group * group; ++i) quantized[i] = 0;
  return peak / 127.0f;
#endif
}

static int check_quantized(const int8_t *expected, unsigned length) {
  for (unsigned i = 0; i < length; ++i) {
    if (quantized[i] != expected[i]) return 0;
  }
  return 1;
}

static int project(const struct matrix *matrix, const float activation_scale, float *output,
                   kernel *dot, int audit) {
#if FFN_FUSED
  projection_tile *calculate = FFN_VARIANT == 0 ? ffn_project_vdot4 : ffn_project_rvv;
  const unsigned stride = (matrix->rows + tile - 1) / tile * tile;
  int32_t observed[(model_hidden + group - 1) / group][tile];
  (void)dot;
  for (unsigned base = 0; base < matrix->rows; base += tile) {
    unsigned rows = matrix->rows - base < tile ? matrix->rows - base : tile;
    calculate(quantized, matrix->bytes[base], matrix->scale + base, output + base,
              activation_scale, rows, matrix->columns, stride, audit ? &observed[0][0] : 0);
    if (audit) {
      for (unsigned g = 0; g * group < matrix->columns; ++g) {
        for (unsigned row = 0; row < rows; ++row)
          if (observed[g][row] != matrix->golden_dot[g * matrix->rows + base + row]) return 0;
      }
    }
  }
#else
  volatile uint32_t partial[tile][4] __attribute__((aligned(64)));
  const unsigned stride = (matrix->rows + tile - 1) / tile * tile;
  for (unsigned row = 0; row < matrix->rows; ++row) output[row] = 0.0f;
  for (unsigned start = 0, g = 0; start < matrix->columns; start += group, ++g) {
    unsigned length = matrix->columns - start;
    unsigned padded_k = length >= group ? group : (length + 15) & ~15u;
    for (unsigned base = 0; base < matrix->rows; base += tile) {
      unsigned weight = g * stride + base;
      dot(&quantized[start], &matrix->bytes[weight], padded_k, partial, sizeof(matrix->bytes[0]));
      for (unsigned row = 0; row < tile && base + row < matrix->rows; ++row) {
        int32_t value = (int32_t)partial[row][0];
        if (audit && (value != matrix->golden_dot[g * matrix->rows + base + row] ||
                      partial[row][1] || partial[row][2] || partial[row][3])) return 0;
        output[base + row] += (float)value * (activation_scale * matrix->scale[weight + row]);
      }
    }
  }
#endif
  return 1;
}

static float scalar_swiglu(float gate, float up) {
  return (gate * (1.0f / (1.0f + expf(-gate)))) * up;
}

static unsigned ffn(kernel *dot, int audit) {
  normalize();
  float scale = quantize(normalized, model_dim);
  if (audit && !check_quantized(golden_input, model_dim)) return 1;
  if (!project(&gate, scale, gate_result, dot, audit)) return 2;
  if (!project(&up, scale, up_result, dot, audit)) return 3;
#if FFN_FUSED
  if (audit) {
    float scalar[model_hidden];
    for (unsigned row = 0; row < model_hidden; ++row)
      scalar[row] = scalar_swiglu(gate_result[row], up_result[row]);
    swiglu_rvv(gate_result, up_result, model_hidden);
    for (unsigned row = 0; row < model_hidden; ++row) {
      union { float f; uint32_t u; } expected = {.f = scalar[row]};
      union { float f; uint32_t u; } observed = {.f = gate_result[row]};
      if (expected.u != observed.u) return 6;
    }
  } else {
    swiglu_rvv(gate_result, up_result, model_hidden);
  }
#else
  for (unsigned row = 0; row < model_hidden; ++row)
    gate_result[row] = scalar_swiglu(gate_result[row], up_result[row]);
#endif
  scale = quantize(gate_result, model_hidden);
  if (audit && !check_quantized(golden_hidden, model_hidden)) return 4;
  if (!project(&down, scale, result, dot, audit)) return 5;
  for (unsigned row = 0; row < model_dim; ++row) result[row] += residual_input[row];
  return 0;
}

static int check_output(uint32_t *checksum) {
  uint32_t sum = 2166136261u;
  for (unsigned row = 0; row < model_dim; ++row) {
    float expected = golden_output[row];
    if (!(abs_float(result[row] - expected) <= 2e-6f + 4e-6f * abs_float(expected))) return 0;
    union { float f; uint32_t u; } bits = {.f = result[row]};
    sum = (sum ^ bits.u) * 16777619u;
  }
  *checksum = sum;
  return 1;
}

int main(void) {
  kernel *dot = kernels[FFN_VARIANT];
  unsigned failure = ffn(dot, 1);
  uint32_t reference;
  if (failure || !check_output(&reference)) {
    puts_uart("FFN_FAIL,"); print_uint(failure); putch('\n');
    return 1;
  }
  if (ffn(dot, 0)) return 4;
  uint64_t samples[repeats];
  for (unsigned repeat = 0; repeat < repeats; ++repeat) {
    uint64_t start = cycle();
    if (ffn(dot, 0)) return 2;
    samples[repeat] = cycle() - start;
    uint32_t checksum = 0;
    if (!check_output(&checksum) || checksum != reference) {
      puts_uart("FFN_OUTPUT_FAIL,"); print_uint(checksum); putch('\n');
      return 3;
    }
  }
  puts_uart("FFN,"); print_uint(FFN_VARIANT);
  for (unsigned repeat = 0; repeat < repeats; ++repeat) {
    putch(','); print_uint(samples[repeat]);
  }
  putch('\n');
  puts_uart("FFN_PASS,"); print_uint(model_dim);
  putch(','); print_uint(model_hidden); putch(','); print_uint(reference); putch('\n');
  return 0;
}
