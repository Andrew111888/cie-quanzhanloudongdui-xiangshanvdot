#include <stdint.h>
#include "console.h"

volatile uint32_t expected_illegal;
typedef uint64_t probe(const int8_t *, const int8_t *, volatile uint32_t (*)[4], unsigned);
extern probe wakeup_acc8_one, wakeup_acc8_four, wakeup_acc16_one, wakeup_acc16_four;
static probe *const probes[] = {wakeup_acc8_one, wakeup_acc8_four, wakeup_acc16_one, wakeup_acc16_four};
static const int8_t a[16] __attribute__((aligned(16))) =
    {-128, 127, -4, 9, 84, -6, 0, 2, 12, 89, -90, -6, 77, 2, -65, 0};
static const int8_t b[16] __attribute__((aligned(16))) =
    {127, -128, 5, 2, -3, -44, 69, 4, -127, 6, -17, 49, 121, -31, 5, 0};
static volatile uint32_t output[5][4] __attribute__((aligned(16)));

int main(void) {
  const unsigned rounds[] = {4, 16};
  const uint32_t sentinel = 0x5aa5a55a;
  uint32_t sums[2] = {0};
  for (unsigned i = 0; i < 16; ++i) sums[i / 8] += (uint32_t)((int)a[i] * b[i]);
  uint32_t check = 2166136261u;
  for (unsigned size = 0; size < 2; ++size) {
    unsigned total = rounds[size] * 16;
    uint64_t samples[4][5];
    for (unsigned repeat = 0; repeat <= 5; ++repeat) {
      for (unsigned turn = 0; turn < 4; ++turn) {
        unsigned variant = (repeat + turn) % 4;
        unsigned chains = variant & 1u ? 4 : 1;
        for (unsigned row = 0; row < 5; ++row)
          for (unsigned word = 0; word < 4; ++word) output[row][word] = sentinel;
        uint64_t cycles = probes[variant](a, b, output, rounds[size]);
        for (unsigned row = 0; row < 5; ++row) {
          uint32_t seed = (row + 1) * 0x01010101u;
          for (unsigned word = 0; word < 4; ++word) {
            uint32_t want = sentinel;
            if (row < chains) {
              want = word == 0 || (word == 1 && variant >= 2)
                     ? seed + sums[word] * (total / chains) : 0;
            }
            if (output[row][word] != want) {
              puts_uart("WAKEUP_FAIL,"); print_uint(total);
              putch(','); print_uint(variant); putch(','); print_uint(row);
              putch(','); print_uint(word); putch(','); print_uint(output[row][word]);
              putch(','); print_uint(want); putch('\n');
              return 1;
            }
            check = (check ^ want) * 16777619u;
          }
        }
        if (repeat) samples[variant][repeat - 1] = cycles;
      }
    }
    for (unsigned variant = 0; variant < 4; ++variant) {
      puts_uart("WAKEUP,"); print_uint(total); putch(','); print_uint(variant);
      for (unsigned repeat = 0; repeat < 5; ++repeat) {
        putch(','); print_uint(samples[variant][repeat]);
      }
      putch('\n');
    }
  }
  puts_uart("WAKEUP_PASS,"); print_uint(check); putch('\n');
  return 0;
}
