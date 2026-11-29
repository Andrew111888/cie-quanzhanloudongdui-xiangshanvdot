#include <stdint.h>
#include "console.h"

volatile uint32_t expected_illegal;

#ifndef GROUPED_SHAPE
#define GROUPED_SHAPE -1
#endif

union registers {
  uint8_t e8[128];
  uint16_t e16[64];
  uint32_t words[32];
} __attribute__((aligned(16)));

#define STR_(x) #x
#define STR(x) STR_(x)
#define WORD(vm, vd, vs1, vs2) (((7) << 26) | ((vm) << 25) | ((vs2) << 20) | ((vs1) << 15) | ((vd) << 7) | 0x0b)
#define LOADS "vl8re8.v v8,(%[a])\nvl8re8.v v16,(%[b])\nvl8re8.v v24,(%[seed])\nvl1re8.v v0,(%[mask])\n"
#define CLOBBERS "memory", "v0", "v8", "v9", "v10", "v11", "v12", "v13", "v14", "v15", \
    "v16", "v17", "v18", "v19", "v20", "v21", "v22", "v23", "v24", "v25", "v26", "v27", \
    "v28", "v29", "v30", "v31"
#define RUN(config, vm, dest) \
  asm volatile(LOADS "vsetvli zero,%[length]," config "\n.word " STR(WORD(vm,dest,8,16)) \
      "\nvs8r.v v" STR(dest) ",(%[out])\n" \
      :: [a] "r"(a), [b] "r"(b), [seed] "r"(seed), [mask] "r"(mask), [length] "r"(length), \
         [out] "r"(out) : CLOBBERS)
#define DESTINATIONS(config, vm) do { \
  if (alias == 1) { RUN(config, vm, 8); } \
  else if (alias == 2) { RUN(config, vm, 16); } \
  else { RUN(config, vm, 24); } \
} while (0)
#define WIDTH_AND_GROUP(config) do { \
  if (masked) { DESTINATIONS(config, 0); } \
  else { DESTINATIONS(config, 1); } \
} while (0)

static void execute(unsigned e16, unsigned lmul, unsigned length, unsigned masked, unsigned alias,
                    const union registers *a, const union registers *b,
                    const union registers *seed, const uint8_t *mask, union registers *out) {
  switch (e16 * 4 + lmul) {
  case 0: WIDTH_AND_GROUP("e8,m1,tu,mu"); break;
  case 1: WIDTH_AND_GROUP("e8,m2,tu,mu"); break;
  case 2: WIDTH_AND_GROUP("e8,m4,tu,mu"); break;
  case 3: WIDTH_AND_GROUP("e8,m8,tu,mu"); break;
  case 4: WIDTH_AND_GROUP("e16,m1,ta,ma"); break;
  case 5: WIDTH_AND_GROUP("e16,m2,ta,ma"); break;
  case 6: WIDTH_AND_GROUP("e16,m4,ta,ma"); break;
  case 7: WIDTH_AND_GROUP("e16,m8,ta,ma"); break;
  }
}

static unsigned cases, faults;
static uint32_t prefix[2][2][129];

static void reference(const union registers *a, const union registers *b, const uint8_t *mask) {
  for (unsigned e16 = 0; e16 < 2; ++e16) {
    const unsigned count = e16 ? 64 : 128;
    for (unsigned i = 0; i < count; ++i) {
      const int32_t x = e16 ? (int16_t)a->e16[i] : (int8_t)a->e8[i];
      const int32_t y = e16 ? (int16_t)b->e16[i] : (int8_t)b->e8[i];
      const uint32_t product = (uint32_t)(x * y);
      prefix[e16][0][i + 1] = prefix[e16][0][i] + product;
      prefix[e16][1][i + 1] = prefix[e16][1][i];
      if (mask[i / 8] & (1u << (i % 8))) prefix[e16][1][i + 1] += product;
    }
  }
}

static int check(const union registers *a, const union registers *b, const union registers *seed,
                 const uint8_t *mask, unsigned e16, unsigned lmul, unsigned length,
                 unsigned masked, unsigned alias) {
  union registers output;
  execute(e16, lmul, length, masked, alias, a, b, seed, mask, &output);
  const union registers *before = alias == 1 ? a : alias == 2 ? b : seed;
  const unsigned registers = 1u << lmul;
  const unsigned lanes = e16 ? 2 : 4;
  const uint32_t *sums = prefix[e16][masked];
  for (unsigned slot = 0; slot < 32; ++slot) {
    uint32_t expected = before->words[slot];
    if (length && slot < registers * 4) {
      expected = 0;
      const unsigned first = slot * lanes;
      const unsigned last = first + lanes < length ? first + lanes : length;
      if (first < last) expected = sums[last] - sums[first];
    }
    if (output.words[slot] != expected) {
      puts_uart("VDOT_GROUPED_MISMATCH case="); print_uint(cases);
      puts_uart(" word="); print_uint(slot);
      puts_uart(" actual="); print_uint(output.words[slot]);
      puts_uart(" expected="); print_uint(expected); putch('\n');
      return 1;
    }
  }
  ++cases;
  return 0;
}

#define ILLEGAL(config, vm, d, a, b, start) do { \
  const uint32_t before[4] __attribute__((aligned(16))) = {16, 32, 64, 128}; \
  uint32_t after[4] __attribute__((aligned(16))); \
  expected_illegal = 1; \
  asm volatile("vl1re8.v v" STR(d) ",(%0)\n" config "\ncsrwi vstart," STR(start) "\n" \
     ".word " STR(WORD(vm,d,a,b)) "\ncsrwi vstart,0\nvs1r.v v" STR(d) ",(%1)\n" \
     :: "r"(before), "r"(after) : CLOBBERS); \
  if (expected_illegal) return 1; \
  for (unsigned slot = 0; slot < 4; ++slot) if (before[slot] != after[slot]) return 1; \
  ++faults; \
} while (0)

static int legality(void) {
  ILLEGAL("vsetivli zero,4,e32,m1,ta,ma", 1, 24, 8, 16, 0);
  ILLEGAL("vsetivli zero,4,e8,mf2,ta,ma", 1, 24, 8, 16, 0);
  ILLEGAL("vsetivli zero,4,e8,m2,ta,ma", 1, 24, 9, 16, 0);
  ILLEGAL("vsetivli zero,4,e8,m1,ta,ma", 1, 24, 8, 16, 1);
  ILLEGAL("vsetivli zero,4,e16,m1,ta,ma", 0, 0, 8, 16, 0);
  return 0;
}

uint32_t state = 0xbd75f372;
static uint32_t next(void) {
  state ^= state << 13;
  state ^= state >> 17;
  state ^= state << 5;
  return state;
}

int main(void) {
  union registers a, b, seed;
  uint8_t mask[16] __attribute__((aligned(16)));
  for (unsigned i = 0; i < 32; ++i) {
    a.words[i] = next();
    b.words[i] = next();
    seed.words[i] = next();
  }
  /* Also cross the signed 32-bit sum boundary for the first e16 group. */
  a.words[0] = b.words[0] = 0x80008000;
  for (unsigned i = 0; i < 16; ++i) mask[i] = (uint8_t)next();
  reference(&a, &b, mask);
  int failure = GROUPED_SHAPE <= 0 ? legality() : 0;
  for (unsigned e16 = 0; !failure && e16 < 2; ++e16) {
    for (unsigned lmul = 0; !failure && lmul < 4; ++lmul) {
      if (GROUPED_SHAPE >= 0 && e16 * 4 + lmul != GROUPED_SHAPE) continue;
      const unsigned per_reg = e16 ? 8 : 16;
      const unsigned capacity = per_reg * (1u << lmul);
      const unsigned lengths[] = {0, 1, per_reg - 1, per_reg, capacity - 1, capacity};
      for (unsigned n = 0; !failure && n < 6; ++n) {
        for (unsigned masked = 0; !failure && masked < 2; ++masked) {
          for (unsigned alias = 0; !failure && alias < 3; ++alias)
            failure = check(&a, &b, &seed, mask, e16, lmul, lengths[n], masked, alias);
        }
      }
    }
  }
  puts_uart(failure ? "VDOT_GROUPED_FAIL" : "VDOT_GROUPED_PASS");
  puts_uart(" cases="); print_uint(cases);
  puts_uart(" faults="); print_uint(faults); putch('\n');
  return !!failure;
}
