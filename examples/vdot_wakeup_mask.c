#include <stdint.h>
#include "console.h"

volatile uint32_t expected_illegal;

int main(void) {
  uint8_t a[16], b[16], product[16], total[16], memory[16];
  for (unsigned i = 0; i < 16; ++i) {
    a[i] = 7 * i + 3;
    b[i] = i % 3 ? a[i] : a[i] + 1;
    memory[i] = 0x5a;
  }
  __asm__ volatile(
      "vsetivli zero,16,e8,m1,tu,mu\n"
      "vle8.v v8,(%0)\n"
      "vle8.v v9,(%1)\n"
      "vmv.v.i v10,11\n"
      "vmv.v.i v11,12\n"
      "vmseq.vv v0,v8,v9\n"
      "vmul.vv v10,v8,v9,v0.t\n"
      "vmsne.vv v0,v8,v9\n"
      "vadd.vv v11,v8,v9,v0.t\n"
      "vse8.v v10,(%2)\n"
      "vse8.v v11,(%3)\n"
      "vmseq.vv v0,v8,v9\n"
      "vse8.v v8,(%4),v0.t"
      : : "r"(a), "r"(b), "r"(product), "r"(total), "r"(memory)
      : "memory", "v0", "v8", "v9", "v10", "v11");
  for (unsigned i = 0; i < 16; ++i) {
    uint8_t equal = a[i] == b[i];
    uint8_t want_product = equal ? (uint8_t)(a[i] * b[i]) : 11;
    uint8_t want_total = equal ? 12 : (uint8_t)(a[i] + b[i]);
    if (product[i] != want_product || total[i] != want_total ||
        memory[i] != (equal ? a[i] : 0x5a)) return 1;
  }
  puts_uart("VF_MASK_PASS\n");
  return 0;
}
