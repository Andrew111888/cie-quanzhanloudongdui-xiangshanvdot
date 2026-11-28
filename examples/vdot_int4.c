#include <stdint.h>
#include "console.h"

volatile uint32_t expected_illegal;

union vec {
  uint8_t bytes[16];
  uint32_t words[4];
} __attribute__((aligned(16)));

#define STR_(x) #x
#define STR(x) STR_(x)
#define DOT_WORD(op, vm, d, a, b) \
  (((op) << 26) | ((vm) << 25) | ((b) << 20) | ((a) << 15) | ((d) << 7) | 0x0b)
#define CONFIG "vsetivli zero,16,e8,m1,tu,mu\n"
#define LOAD(a, b, d) \
  "vl1re8.v v" STR(a) ",(%[x])\n" \
  "vl1re8.v v" STR(b) ",(%[w])\n" \
  "vl1re8.v v" STR(d) ",(%[seed])\n"
#define STORE(d) "vs1r.v v" STR(d) ",(%[out])\n"
#define EXEC(op, ld_a, ld_b, ld_d, d, a, b, config) \
  asm volatile(LOAD(ld_a,ld_b,ld_d) config ".word " STR(DOT_WORD(op,1,d,a,b)) "\n" STORE(d) \
    :: [x] "r"(input), [w] "r"(weight), [seed] "r"(seed), [out] "r"(out) \
    : "memory", "v0", "v6", "v8", "v10", "v31")

static void run_int4(unsigned mode, const union vec *input, const union vec *weight,
                     const union vec *seed, union vec *out) {
  switch (mode) {
  case 0: EXEC(4,6,8,10,10,6,8,CONFIG); break;
  case 1: EXEC(4,6,8,10,6,6,8,CONFIG); break;
  case 2: EXEC(4,6,8,10,8,6,8,CONFIG); break;
  case 3: EXEC(4,6,8,10,6,6,6,CONFIG); break;
  default: EXEC(4,0,31,10,31,0,31,CONFIG); break;
  }
}

static unsigned cases, faults, failed;
static uint32_t signature = 2166136261u;

static void check_result(const union vec *output, const uint32_t expected[2]) {
  for (unsigned group = 0; group < 2; ++group) {
    failed += output->words[group] != expected[group];
    signature = (signature ^ output->words[group]) * 16777619u;
  }
  failed += output->words[2] != 0 || output->words[3] != 0;
  ++cases;
}

#ifdef VDOT4_RANDOM
struct sample {
  union vec input, weights, seed;
  uint32_t expected[5][2];
};
#include "random_inputs.h"

static void exercise_random(void) {
  for (unsigned i = 0; i < sizeof(samples) / sizeof(samples[0]); ++i) {
    const struct sample *item = &samples[i];
    for (unsigned mode = 0; mode < 5; ++mode) {
      union vec output;
      run_int4(mode, &item->input, &item->weights, &item->seed, &output);
      check_result(&output, item->expected[mode]);
    }
  }
}
#else
static void verify(const union vec *input, const union vec *weight,
                   const union vec *seed, unsigned mode) {
  union vec output;
  run_int4(mode, input, weight, seed, &output);
  const union vec *used_weights = mode == 3 ? input : weight;
  const union vec *initial = (mode == 1 || mode == 3) ? input :
                             (mode == 2 || mode == 4) ? weight : seed;
  uint32_t expected[2];
  for (unsigned group = 0; group < 2; ++group) {
    uint32_t wanted = initial->words[group];
    for (unsigned i = group * 8; i < (group + 1) * 8; ++i) {
      int w = (used_weights->bytes[i / 2] >> (4 * (i % 2))) & 15;
      if (w >= 8) w -= 16;
      wanted += (int8_t)input->bytes[i] * w;
    }
    expected[group] = wanted;
  }
  check_result(&output, expected);
}

#define ILLEGAL(config, vm, d, a, b, start, early) do { \
  const union vec before = {.words = {0x12345678, 0xabcdef01, 0x13579bdf, 0x2468ace0}}; \
  union vec after; \
  uintptr_t actual_start, actual_tval; \
  asm volatile(CONFIG "vl1re8.v v" STR(d) ",(%0)\n" :: "r"(&before) : "memory", "v0", "v24"); \
  expected_illegal = 1; \
  asm volatile(config "csrwi vstart," STR(start) "\n" \
    ".word " STR(DOT_WORD(4,vm,d,a,b)) "\n" \
    "csrr %0,vstart\ncsrr %1,mtval\ncsrwi vstart,0\n" CONFIG \
    "vs1r.v v" STR(d) ",(%2)\n" \
    : "=&r"(actual_start), "=&r"(actual_tval) : "r"(&after) : "memory", "t0", "t1", "v0", "v24"); \
  const uint32_t wanted_tval = (early) ? DOT_WORD(4,vm,d,a,b) : 0; \
  unsigned bad = expected_illegal || actual_start != (start) || actual_tval != wanted_tval; \
  for (unsigned i = 0; i < 4; ++i) bad |= before.words[i] != after.words[i]; \
  ++faults; \
  failed += !!bad; \
  if (bad) { puts_uart("VDOT4_FAULT_FAIL case="); print_uint(faults); putch('\n'); } \
} while (0)

static void exercise_illegal(void) {
  ILLEGAL("vsetivli zero,8,e8,m1,ta,ma\n",1,24,8,16,0,0);
  ILLEGAL("vsetivli zero,8,e16,m1,ta,ma\n",1,24,8,16,0,0);
  ILLEGAL("vsetivli zero,16,e8,m2,ta,ma\n",1,24,8,16,0,0);
  ILLEGAL("vsetivli zero,16,e8,m2,ta,ma\n",1,24,9,16,0,1);
  ILLEGAL(CONFIG,0,24,8,16,0,0);
  ILLEGAL(CONFIG,0,0,8,16,0,1);
  ILLEGAL(CONFIG,1,24,8,16,1,1);
  ILLEGAL("li t0,16\nli t1,256\nvsetvl zero,t0,t1\n",1,24,8,16,0,1);
}

static void check_other_dot_modes(void) {
  const union vec activation = {.words = {0x01010101,0x01010101,0x02020202,0x02020202}};
  const union vec weights = {.words = {0x01010101,0x01010101,0xfefefefe,0xfefefefe}};
  const union vec initial = {.words = {16,32,0x13579bdf,0x2468ace0}};
  const union vec *input = &activation, *weight = &weights, *seed = &initial;
  union vec result, *out = &result;
  EXEC(2,6,8,10,10,6,8,"vsetivli zero,8,e8,m1,ta,ma\n");
  failed += result.words[0] != 24 || result.words[1] != 16 || result.words[2] || result.words[3];
  EXEC(3,6,8,10,10,6,8,CONFIG);
  failed += result.words[0] != 24 || result.words[1] != 0 || result.words[2] || result.words[3];
}

static void exercise_directed(void) {
  union vec x, w, seed = {.words = {16,32,0x13579bdf,0x2468ace0}};
  // An asymmetric known result for the waveform, including irrelevant high bits.
  for (unsigned i = 0; i < 16; ++i) {
    x.bytes[i] = i < 8 ? 1 : 255;
    w.bytes[i] = i < 8 ? 0x87 : 0xba;
  }
  verify(&x, &w, &seed, 0);
  for (unsigned i = 8; i < 16; ++i) w.bytes[i] = 0x35;
  verify(&x, &w, &seed, 0);

  // Signed extrema, all nibble codes and independent wraparound in the slots.
  for (unsigned i = 0; i < 16; ++i) {
    x.bytes[i] = i < 8 ? 128 : 127;
    w.bytes[i] = 0x88;
  }
  seed.words[0] = 0xfffffff0;
  seed.words[1] = 0x10;
  verify(&x, &w, &seed, 0);
  for (unsigned i = 0; i < 8; ++i) w.bytes[i] = (2 * i) | ((2 * i + 1) << 4);
  verify(&x, &w, &seed, 0);
  for (unsigned i = 0; i < 16; ++i) x.bytes[i] = 0;
  verify(&x, &w, &seed, 0);

  exercise_illegal();
  check_other_dot_modes();
}
#endif

int main(void) {
#ifdef VDOT4_RANDOM
  exercise_random();
#else
  exercise_directed();
#endif
  puts_uart(failed ? "VDOT4_FAIL cases=" : "VDOT4_PASS cases=");
  print_uint(cases); puts_uart(" faults="); print_uint(faults);
  puts_uart(" signature="); print_uint(signature);
  puts_uart(" failures="); print_uint(failed); putch('\n');
  return failed ? 1 : 0;
}
