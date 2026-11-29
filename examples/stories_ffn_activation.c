#include <math.h>
#include <riscv_vector.h>
#include <stdint.h>

static float scalar_swiglu(float gate, float up) {
  return (gate * (1.0f / (1.0f + expf(-gate)))) * up;
}

/*
 * Vector adaptation of the ordinary finite path in Newlib's ef_exp.c.
 * Copyright (C) 1993 by Sun Microsystems, Inc. All rights reserved.
 * Developed at SunPro, a Sun Microsystems, Inc. business.
 * Permission to use, copy, modify, and distribute this
 * software is freely granted, provided that this notice is preserved.
 *
 * Match the FMA sequence emitted for the pinned scalar library. The caller
 * keeps other ranges and non-finite values on the library path.
 */
static inline vfloat32m2_t exp_normal(vfloat32m2_t x, vuint32m2_t magnitude,
                                       size_t vl) {
  const vfloat32m2_t half = __riscv_vfmv_v_f_f32m2(0.5f, vl);
  vfloat32m2_t rounded = __riscv_vfsgnj_vv_f32m2(half, x, vl);
  rounded = __riscv_vfmacc_vf_f32m2(rounded, 1.4426950216f, x, vl);
  vint32m2_t k = __riscv_vfcvt_rtz_x_f_v_i32m2(rounded, vl);
  vint32m2_t sign = __riscv_vsra_vx_i32m2(__riscv_vreinterpret_v_f32m2_i32m2(x), 31, vl);
  vint32m2_t near = __riscv_vor_vx_i32m2(sign, 1, vl);
  vbool16_t direct = __riscv_vmsleu_vx_u32m2_b16(magnitude, 0x3f851591u, vl);
  k = __riscv_vmerge_vvm_i32m2(k, near, direct, vl);
  vbool16_t central = __riscv_vmsleu_vx_u32m2_b16(magnitude, 0x3eb17218u, vl);
  k = __riscv_vmerge_vxm_i32m2(k, 0, central, vl);
  vfloat32m2_t fk = __riscv_vfcvt_f_x_v_f32m2(k, vl);
  vfloat32m2_t hi = __riscv_vfnmsac_vf_f32m2(x, 6.9313812256e-01f, fk, vl);
  vfloat32m2_t lo = __riscv_vfmul_vf_f32m2(fk, 9.0580006145e-06f, vl);
  vfloat32m2_t r = __riscv_vfsub_vv_f32m2(hi, lo, vl);
  vfloat32m2_t square = __riscv_vfmul_vv_f32m2(r, r, vl);
  vfloat32m2_t c = __riscv_vfmv_v_f_f32m2(4.1381369442e-08f, vl);
  c = __riscv_vfmadd_vv_f32m2(c, square, __riscv_vfmv_v_f_f32m2(-1.6533901999e-06f, vl), vl);
  c = __riscv_vfmadd_vv_f32m2(c, square, __riscv_vfmv_v_f_f32m2(6.6137559770e-05f, vl), vl);
  c = __riscv_vfmadd_vv_f32m2(c, square, __riscv_vfmv_v_f_f32m2(-2.7777778450e-03f, vl), vl);
  c = __riscv_vfmadd_vv_f32m2(c, square, __riscv_vfmv_v_f_f32m2(1.6666667163e-01f, vl), vl);
  c = __riscv_vfnmsac_vv_f32m2(r, square, c, vl);
  vfloat32m2_t product = __riscv_vfmul_vv_f32m2(r, c, vl);
  vfloat32m2_t divisor = __riscv_vfrsub_vf_f32m2(c, 2.0f, vl);
  vfloat32m2_t correction = __riscv_vfdiv_vv_f32m2(product, divisor, vl);
  vfloat32m2_t y = __riscv_vfsub_vv_f32m2(lo, correction, vl);
  y = __riscv_vfsub_vv_f32m2(y, hi, vl);
  y = __riscv_vfrsub_vf_f32m2(y, 1.0f, vl);
  vint32m2_t exponent = __riscv_vsll_vx_i32m2(k, 23, vl);
  vint32m2_t bits = __riscv_vreinterpret_v_f32m2_i32m2(y);
  y = __riscv_vreinterpret_v_i32m2_f32m2(__riscv_vadd_vv_i32m2(bits, exponent, vl));
  vbool16_t tiny = __riscv_vmsltu_vx_u32m2_b16(magnitude, 0x34000000u, vl);
  return __riscv_vmerge_vvm_f32m2(y, __riscv_vfadd_vf_f32m2(x, 1.0f, vl), tiny, vl);
}

void swiglu_rvv(float *gate, const float *up, unsigned count) {
  for (unsigned row = 0; row < count;) {
    size_t vl = __riscv_vsetvl_e32m2(count - row);
    vfloat32m2_t g = __riscv_vle32_v_f32m2(gate + row, vl);
    vfloat32m2_t x = __riscv_vfneg_v_f32m2(g, vl);
    vuint32m2_t magnitude = __riscv_vand_vx_u32m2(
        __riscv_vreinterpret_v_f32m2_u32m2(x), 0x7fffffffu, vl);
    vbool16_t extreme = __riscv_vmsgtu_vx_u32m2_b16(magnitude, 0x42a00000u, vl);
    if (__riscv_vcpop_m_b16(extreme, vl)) {
      for (unsigned lane = 0; lane < vl; ++lane)
        gate[row + lane] = scalar_swiglu(gate[row + lane], up[row + lane]);
    } else {
      vfloat32m2_t y = exp_normal(x, magnitude, vl);
      vfloat32m2_t sigmoid = __riscv_vfrdiv_vf_f32m2(__riscv_vfadd_vf_f32m2(y, 1.0f, vl), 1.0f, vl);
      vfloat32m2_t u = __riscv_vle32_v_f32m2(up + row, vl);
      vfloat32m2_t result = __riscv_vfmul_vv_f32m2(__riscv_vfmul_vv_f32m2(g, sigmoid, vl), u, vl);
      __riscv_vse32_v_f32m2(gate + row, result, vl);
    }
    row += vl;
  }
}

float quantize_rvv(const float *input, int8_t *output, unsigned count) {
  size_t maximum = __riscv_vsetvlmax_e32m4();
  vfloat32m4_t peaks = __riscv_vfmv_v_f_f32m4(0.0f, maximum);
  for (unsigned i = 0; i < count;) {
    size_t vl = __riscv_vsetvl_e32m4(count - i);
    vfloat32m4_t x = __riscv_vle32_v_f32m4(input + i, vl);
    peaks = __riscv_vfmax_vv_f32m4_tu(peaks, peaks, __riscv_vfabs_v_f32m4(x, vl), vl);
    i += vl;
  }
  vfloat32m1_t seed = __riscv_vfmv_v_f_f32m1(0.0f, 1);
  float peak = __riscv_vfmv_f_s_f32m1_f32(__riscv_vfredmax_vs_f32m4_f32m1(peaks, seed, maximum));
  float inverse = peak == 0.0f ? 0.0f : 127.0f / peak;
  unsigned saved_mode;
  __asm__ volatile("fsrmi %0,0" : "=r"(saved_mode) : : "memory");
  for (unsigned i = 0; i < count;) {
    size_t vl = __riscv_vsetvl_e32m4(count - i);
    vfloat32m4_t x = __riscv_vle32_v_f32m4(input + i, vl);
    vint16m2_t q = __riscv_vfncvt_x_f_w_i16m2(__riscv_vfmul_vf_f32m4(x, inverse, vl), vl);
    __riscv_vse8_v_i8m1(output + i, __riscv_vnsra_wx_i8m1(q, 0, vl), vl);
    i += vl;
  }
  __asm__ volatile("fsrm %0" : : "r"(saved_mode) : "memory");
  for (unsigned i = count; i < (count + 31u) / 32u * 32u; ++i) output[i] = 0;
  return peak / 127.0f;
}
