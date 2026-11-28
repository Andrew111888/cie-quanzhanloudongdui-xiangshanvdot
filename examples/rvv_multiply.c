#include <stdint.h>
#include "console.h"

#ifndef RVV_SEW
#define RVV_SEW 8
#endif
#ifndef RVV_SAMPLES
#define RVV_SAMPLES 8
#endif

typedef unsigned __int128 u128;
typedef __int128 i128;

typedef struct {
  uint64_t words[4];
} __attribute__((aligned(16))) Vector;

volatile uint32_t expected_illegal;
static Vector a, b, seed, out;
static uint32_t checksum = 2166136261u;

enum Operation { LOW, HIGH, HIGH_UNSIGNED, HIGH_MIXED, ACC, FRACTION,
                 WIDE, WIDE_UNSIGNED, WIDE_ACC };

static void fail(unsigned sew, unsigned op, unsigned lane) {
  puts_uart("VDOT2_RVV_FAIL,");
  print_uint(sew);
  putch(',');
  print_uint(op);
  putch(',');
  print_uint(lane);
  putch('\n');
  __asm__ volatile("li a0,1\n.word 0x6b" : : : "a0", "memory");
  __builtin_unreachable();
}

static uint64_t lane(const Vector *v, unsigned width, unsigned i) {
  const unsigned offset = i * width;
  const uint64_t mask = UINT64_MAX >> (64 - width);
  return (v->words[offset / 64] >> (offset % 64)) & mask;
}

static i128 sign_extend(uint64_t x, unsigned width) {
  return (i128)x - ((i128)(x >> (width - 1)) << width);
}

static uint64_t expected(unsigned sew, enum Operation op, unsigned i, unsigned *saturated) {
  const uint64_t x = lane(&a, sew, i);
  const uint64_t y = lane(&b, sew, i);
  const i128 product = sign_extend(x, sew) * sign_extend(y, sew);
  const unsigned output_width = op >= WIDE ? sew * 2 : sew;
  u128 result;
  switch (op) {
    case HIGH: result = (u128)product >> sew; break;
    case HIGH_UNSIGNED: result = ((u128)x * y) >> sew; break;
    case HIGH_MIXED: result = (u128)((i128)x * sign_extend(y, sew)) >> sew; break;
    case ACC: result = (u128)product + lane(&seed, sew, i); break;
    case FRACTION: {
      const uint64_t sign = (uint64_t)1 << (sew - 1);
      if (x == sign && y == sign) {
        *saturated = 1;
        return sign - 1;
      }
      result = (u128)((product + ((i128)1 << (sew - 2))) >> (sew - 1));
      break;
    }
    case WIDE_UNSIGNED: result = (u128)x * y; break;
    case WIDE_ACC: result = (u128)product + lane(&seed, output_width, i); break;
    default: result = (u128)product; break;
  }
  return (uint64_t)result & (UINT64_MAX >> (64 - output_width));
}

#define RUN(INST, STORE) \
  __asm__ volatile("vl1re8.v v8,(%0)\nvl1re8.v v10,(%1)\nvl2re8.v v16,(%2)\n" \
                   INST "\n" STORE " v16,(%3)\n" \
                   : : "r"(&a), "r"(&b), "r"(&seed), "r"(&out) \
                   : "v8", "v10", "v16", "v17", "memory")

static void check(unsigned sew, enum Operation op) {
  __asm__ volatile("csrwi vxsat,0" : : : "memory");
  switch (op) {
    case LOW: RUN("vmul.vv v16,v10,v8", "vs1r.v"); break;
    case HIGH: RUN("vmulh.vv v16,v10,v8", "vs1r.v"); break;
    case HIGH_UNSIGNED: RUN("vmulhu.vv v16,v10,v8", "vs1r.v"); break;
    case HIGH_MIXED: RUN("vmulhsu.vv v16,v10,v8", "vs1r.v"); break;
    case ACC: RUN("vmacc.vv v16,v8,v10", "vs1r.v"); break;
    case FRACTION: RUN("vsmul.vv v16,v10,v8", "vs1r.v"); break;
    case WIDE: RUN("vwmul.vv v16,v10,v8", "vs2r.v"); break;
    case WIDE_UNSIGNED: RUN("vwmulu.vv v16,v10,v8", "vs2r.v"); break;
    case WIDE_ACC: RUN("vwmacc.vv v16,v8,v10", "vs2r.v"); break;
  }
  unsigned saturated = 0;
  for (unsigned i = 0; i < 128 / sew; ++i) {
    const uint64_t actual = lane(&out, op >= WIDE ? sew * 2 : sew, i);
    if (actual != expected(sew, op, i, &saturated)) fail(sew, op, i);
    checksum = ((checksum ^ (uint32_t)actual) * 16777619u ^ (uint32_t)(actual >> 32)) * 16777619u;
  }
  unsigned vxsat;
  __asm__ volatile("csrr %0,vxsat" : "=r"(vxsat));
  if (vxsat != saturated) fail(sew, op, 128 / sew);
}

static uint64_t state = UINT64_C(0x6a09e667f3bcc909);

static uint64_t random_word(void) {
  state ^= state << 13;
  state ^= state >> 7;
  state ^= state << 17;
  return state;
}

int main(void) {
  __asm__ volatile("csrwi vxrm,0" : : : "memory");
  const unsigned sew = RVV_SEW;
  unsigned checked = 0;
  switch (sew) {
    case 8: __asm__ volatile("vsetivli zero,16,e8,m1,tu,mu" : : : "memory"); break;
    case 16: __asm__ volatile("vsetivli zero,8,e16,m1,tu,mu" : : : "memory"); break;
    case 32: __asm__ volatile("vsetivli zero,4,e32,m1,tu,mu" : : : "memory"); break;
    default: __asm__ volatile("vsetivli zero,2,e64,m1,tu,mu" : : : "memory"); break;
  }
  const uint64_t minimum = (UINT64_MAX / (UINT64_MAX >> (64 - sew))) << (sew - 1);
  for (unsigned sample = 0; sample < RVV_SAMPLES; ++sample) {
    for (unsigned j = 0; j < 2; ++j) {
      a.words[j] = sample == 0 ? minimum : sample == 1 ? UINT64_MAX :
                   sample == 2 ? ~minimum : sample == 3 ? 0 : random_word();
      b.words[j] = sample == 0 ? minimum : sample == 1 ? UINT64_MAX :
                   sample == 2 ? minimum : sample == 3 ? UINT64_MAX : random_word();
    }
    for (unsigned j = 0; j < 4; ++j) seed.words[j] = sample < 4 ? UINT64_MAX : random_word();
    const enum Operation last = sew < 64 ? WIDE_ACC : FRACTION;
    for (enum Operation op = LOW; op <= last; ++op) {
      check(sew, op);
      ++checked;
    }
  }
  puts_uart("VDOT2_RVV_PASS,");
  print_uint(checked);
  putch(',');
  print_uint(checksum);
  putch('\n');
  return 0;
}
