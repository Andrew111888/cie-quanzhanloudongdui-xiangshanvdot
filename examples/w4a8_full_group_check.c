#include <stdint.h>
#include "console.h"

volatile uint32_t expected_illegal;

union vector {
  uint8_t bytes[16];
  uint32_t words[4];
} __attribute__((aligned(16)));

#define STR_(x) #x
#define STR(x) STR_(x)
#define WORD(vm, vd, vs1, vs2) (0x2000000b | ((vm) << 25) | ((vs2) << 20) | ((vs1) << 15) | ((vd) << 7))
#define VL16 "vsetivli zero,16,e8,m1,tu,mu\n"
#define EXEC(vd, vs1, vs2, weight_load) do { \
  asm volatile(VL16 "vl2re8.v v" STR(vs1) ",(%[input])\n" weight_load \
    ".word " STR(WORD(1,vd,vs1,vs2)) "\nvs1r.v v" STR(vd) ",(%[out])\n" \
    :: [input] "r"(input), [weight] "r"(weights), [out] "r"(&out) \
    : "memory", "v6", "v7", "v8", "v10", "v30", "v31"); \
} while (0)
#define LOAD_WEIGHT "vl1re8.v v8,(%[weight])\n"

static uint32_t reference(const union vector input[2], const union vector *weights) {
  int32_t sum = 0;
  for (unsigned i = 0; i < 32; ++i) {
    const int nibble = (weights->bytes[i / 2] >> (4 * (i % 2))) & 15;
    const int activation = (int8_t)input[i / 16].bytes[i % 16];
    sum += activation * (nibble >= 8 ? nibble - 16 : nibble);
  }
  return (uint32_t)sum;
}

static unsigned cases, faults;

static int match(const union vector *out, uint32_t expected) {
  ++cases;
  return out->words[0] == expected && !out->words[1] && !out->words[2] && !out->words[3];
}

static int check(const union vector input[2], const union vector *weights) {
  union vector out = {.words = {~0u, ~0u, ~0u, ~0u}};
  const uint32_t expected = reference(input, weights);
  EXEC(10,6,8,LOAD_WEIGHT);
  if (!match(&out, expected)) return 1;
  EXEC(6,6,8,LOAD_WEIGHT);
  if (!match(&out, expected)) return 2;
  EXEC(7,6,8,LOAD_WEIGHT);
  if (!match(&out, expected)) return 3;
  EXEC(8,6,8,LOAD_WEIGHT);
  if (!match(&out, expected)) return 4;
  EXEC(7,6,7,"");
  if (!match(&out, reference(input, &input[1]))) return 5;
  EXEC(31,30,8,LOAD_WEIGHT);
  return match(&out, expected) ? 0 : 6;
}

#define EXPECT_ILLEGAL(vs1, vm, config, initial_start, trap_value) do { \
  const union vector initial = {.words = {0x56789abc,0xfedcba98,0x12345678,0x87654321}}; \
  union vector out; \
  uintptr_t next_start, mtval; \
  expected_illegal = 1; \
  asm volatile(VL16 "vl1re8.v v10,(%[initial])\n" config "csrwi vstart," STR(initial_start) "\n" \
    ".word " STR(WORD(vm,10,vs1,8)) "\ncsrr %[start],vstart\ncsrr %[tval],mtval\n" \
    "csrwi vstart,0\n" VL16 "vs1r.v v10,(%[out])\n" \
    : [start] "=&r"(next_start), [tval] "=&r"(mtval) \
    : [initial] "r"(&initial), [out] "r"(&out) : "memory", "v10"); \
  if (expected_illegal || next_start != (initial_start) || mtval != (trap_value)) return 7; \
  for (unsigned w = 0; w < 4; ++w) \
    if (out.words[w] != initial.words[w]) return 8; \
  ++faults; \
} while (0)

static int legality(void) {
  EXPECT_ILLEGAL(7,1,VL16,0,WORD(1,10,7,8));
  EXPECT_ILLEGAL(6,1,"vsetivli zero,15,e8,m1,ta,ma\n",0,0);
  EXPECT_ILLEGAL(6,1,"vsetivli zero,16,e16,m1,ta,ma\n",0,0);
  EXPECT_ILLEGAL(6,1,"vsetivli zero,16,e8,m2,ta,ma\n",0,0);
  EXPECT_ILLEGAL(6,0,VL16,0,0);
  EXPECT_ILLEGAL(6,1,VL16,1,WORD(1,10,6,8));
  return 0;
}

static uint32_t state = 0xa51a93d7u;
static uint32_t next(void) {
  state ^= state << 13;
  state ^= state >> 17;
  state ^= state << 5;
  return state;
}

int main(void) {
  int failure = legality();
  for (unsigned sample = 0; !failure && sample < 68; ++sample) {
    union vector input[2], weights;
    for (unsigned w = 0; w < 4; ++w) {
      if (sample < 4) {
        static const uint32_t activations[] = {0x80808080, 0x7f7f7f7f, 0, 0x81017f80};
        static const uint32_t nibbles[] = {0x88888888, 0x88888888, 0xf7318209, 0x18f36782};
        input[0].words[w] = activations[sample];
        input[1].words[w] = sample == 3 ? 0x840b0273 : activations[sample];
        weights.words[w] = nibbles[sample];
      } else {
        input[0].words[w] = next();
        input[1].words[w] = next();
        weights.words[w] = next();
      }
    }
    failure = check(input, &weights);
  }
  puts_uart(failure ? "W4A8_GROUP_FAIL" : "W4A8_GROUP_PASS");
  puts_uart(" cases="); print_uint(cases);
  puts_uart(" faults="); print_uint(faults);
  puts_uart(" failure="); print_uint(failure); putch('\n');
  return !!failure;
}
