#include <stdint.h>
#include "console.h"

volatile uint32_t expected_illegal;

union vector {
  uint8_t bytes[16];
  uint32_t words[4];
} __attribute__((aligned(16)));

#define STR_(x) #x
#define STR(x) STR_(x)
#define WORD(op, vm, d, a, b) (((op) << 26) | ((vm) << 25) | ((b) << 20) | ((a) << 15) | ((d) << 7) | 0x0b)
#define VL16 "vsetivli zero,16,e8,m1,tu,mu\n"
#define LOADS "vl1re8.v v6,(%[x])\nvl1re8.v v8,(%[w])\nvl1re8.v v10,(%[old])\n"
#define EXEC(op, vd) \
  asm volatile(VL16 LOADS ".word " STR(WORD(op,1,vd,6,8)) "\nvs1r.v v" STR(vd) ",(%[out])\n" \
    :: [x] "r"(input), [w] "r"(weights), [old] "r"(old), [out] "r"(out) \
    : "memory", "v6", "v8", "v10")

static unsigned ran;

static void reference(const union vector *input, const union vector *weights,
                      unsigned offset, uint32_t sums[2]) {
  for (unsigned i = 0; i < 16; ++i) {
    int nibble = (weights->bytes[offset + i / 2] >> (4 * (i % 2))) & 15;
    int weight = (nibble ^ 8) - 8;
    sums[i / 8] += (int8_t)input->bytes[i] * weight;
  }
}

static int compare(const uint32_t sums[2], const union vector *old, const union vector *result) {
  uint32_t low = sums[0] + (old ? old->words[0] : 0);
  uint32_t high = sums[1] + (old ? old->words[1] : 0);
  ++ran;
  return result->words[0] == low && result->words[1] == high &&
         result->words[2] == 0 && result->words[3] == 0;
}

static int check(const union vector *input, const union vector *weights, const union vector *old) {
  union vector result;
  union vector *out = &result;
  uint32_t low[2] = {0}, high[2] = {0};
  reference(input, weights, 0, low);
  reference(input, weights, 8, high);
  EXEC(5,10);
  if (!compare(low, 0, out)) return 1;
  EXEC(5,6);
  if (!compare(low, 0, out)) return 2;
  EXEC(5,8);
  if (!compare(low, 0, out)) return 3;
  EXEC(6,10);
  if (!compare(high, old, out)) return 4;
  EXEC(6,6);
  if (!compare(high, input, out)) return 5;
  EXEC(6,8);
  if (!compare(high, weights, out)) return 6;
  return 0;
}

#define EXPECT_ILLEGAL(op, vm, config, start, trap_value) do { \
  union vector start_value = {.words={0x80000001,0xfffffff0,0xcabababe,0x13579bdf}}; \
  union vector result; \
  uintptr_t actual_start, mtval; \
  expected_illegal = 1; \
  asm volatile(VL16 "vl1re8.v v10,(%[old])\n" config "csrwi vstart," STR(start) "\n" \
    ".word " STR(WORD(op,vm,10,6,8)) "\ncsrr %[vstart_csr],vstart\ncsrr %[tval],mtval\n" \
    "csrwi vstart,0\n" VL16 "vs1r.v v10,(%[out])\n" \
    : [vstart_csr] "=&r"(actual_start), [tval] "=&r"(mtval) \
    : [old] "r"(&start_value), [out] "r"(&result) : "memory", "v10"); \
  if (expected_illegal || actual_start != (start) || mtval != (trap_value)) return 1; \
  for (unsigned w = 0; w < 4; ++w) \
    if (result.words[w] != start_value.words[w]) return 1; \
  ++faults; \
} while (0)

static unsigned faults;

static int legality(void) {
  EXPECT_ILLEGAL(5, 1, "vsetivli zero,15,e8,m1,ta,ma\n", 0, 0);
  EXPECT_ILLEGAL(6, 1, "vsetivli zero,15,e8,m1,ta,ma\n", 0, 0);
  EXPECT_ILLEGAL(5, 0, VL16, 0, 0);
  EXPECT_ILLEGAL(6, 0, VL16, 0, 0);
  EXPECT_ILLEGAL(5, 1, VL16, 1, WORD(5,1,10,6,8));
  EXPECT_ILLEGAL(6, 1, VL16, 1, WORD(6,1,10,6,8));
  return 0;
}

static uint32_t rand_state = 0xbe8120e7;
static uint32_t next(void) {
  rand_state ^= rand_state << 13;
  rand_state ^= rand_state >> 17;
  rand_state ^= rand_state << 5;
  return rand_state;
}

int main(void) {
  int failure = legality();
  for (unsigned sample = 0; !failure && sample < 65; ++sample) {
    union vector input, weights, old;
    for (unsigned i = 0; i < 4; ++i) {
      input.words[i] = sample ? next() : 0x80808080;
      weights.words[i] = sample ? next() : (i < 2 ? 0x88888888 : 0x77777777);
      old.words[i] = sample ? next() : 0xfffffff3;
    }
    failure = check(&input, &weights, &old);
  }
  puts_uart(failure ? "W4A8_FAST_FAIL" : "W4A8_FAST_PASS");
  puts_uart(" cases="); print_uint(ran);
  puts_uart(" faults="); print_uint(faults);
  puts_uart(" failure="); print_uint(failure); putch('\n');
  return !!failure;
}
