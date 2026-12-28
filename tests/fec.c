#include <assert.h>
#include <stdint.h>
#include <string.h>
#include "../server/fec.h"

// 全部数据块与校验块的到达组合，也覆盖最后一块不足 1152 字节的情况。
static void check(unsigned size)
{
    uint8_t original[K3_FEC_DATA * K3_FEC_BYTES], data[sizeof original];
    uint8_t parity[2 * K3_FEC_BYTES], received[sizeof parity];
    for (unsigned i = 0; i < size; ++i)
        original[i] = (uint8_t)(i * 113 + i / 7 + i / K3_FEC_BYTES);
    unsigned n = fec_blocks(size);
    unsigned checks = fec_encode(original, size, parity);
    assert(checks == (n == 1 ? 1 : 2));
    for (unsigned mask = 0; mask < (1u << (n + checks)); ++mask) {
        unsigned present = 0;
        memset(data, 0, size);
        memset(received, 0, sizeof received);
        for (unsigned i = 0; i < n + checks; ++i) {
            if (!(mask & (1u << i))) continue;
            ++present;
            if (i < n) {
                unsigned pos = i * K3_FEC_BYTES;
                unsigned bytes = i + 1 == n ? size - pos : K3_FEC_BYTES;
                memcpy(data + pos, original + pos, bytes);
            } else {
                unsigned pos = (i - n) * K3_FEC_BYTES;
                memcpy(received + pos, parity + pos, n == 1 ? size : K3_FEC_BYTES);
            }
        }
        int ok = fec_recover(data, size, received, mask);
        assert(ok == (present >= n));
        if (ok) assert(!memcmp(data, original, size));
    }
}

int main(void)
{
    assert(!fec_blocks(0) && !fec_blocks(K3_FEC_DATA * K3_FEC_BYTES + 1));
    for (unsigned blocks = 1; blocks <= K3_FEC_DATA; ++blocks) {
        check(blocks * K3_FEC_BYTES);
        check(blocks * K3_FEC_BYTES - 1);
        check((blocks - 1) * K3_FEC_BYTES + 1);
    }
    return 0;
}
