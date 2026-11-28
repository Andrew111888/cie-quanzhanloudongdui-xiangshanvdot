#include <stdint.h>
#include "console.h"
volatile uint32_t expected_illegal;
static const int8_t a[16] __attribute__((aligned(16))) =
    {1,2,3,4,5,6,7,8,-1,-2,-3,-4,-5,-6,-7,-8};
static const int8_t b[16] __attribute__((aligned(16))) =
    {1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1};
static volatile uint32_t output[1][4] __attribute__((aligned(16)));
extern uint64_t wakeup_acc16_one(const int8_t *, const int8_t *, volatile uint32_t (*)[4], unsigned);
int main(void) {
    wakeup_acc16_one(a, b, output, 1);
    if (output[0][0] != 0x01010101u + 16 * 36 ||
        output[0][1] != 0x01010101u - 16 * 36 || output[0][2] || output[0][3]) return 1;
    puts_uart("WAKEUP_WAVE_PASS\n");
    return 0;
}
