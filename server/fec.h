#pragma once

#include <stdint.h>
#include <string.h>

#define K3_FEC_BYTES 1152
#define K3_FEC_DATA 8

static inline unsigned fec_blocks(unsigned size)
{
    if (!size || size > K3_FEC_DATA * K3_FEC_BYTES) return 0;
    return (size + K3_FEC_BYTES - 1) / K3_FEC_BYTES;
}

// GF(256) 的本原多项式为 0x11d。P 是各数据块的异或，Q 的第 i 块系数为 2^i。
static inline uint8_t fec_twice(uint8_t x)
{
    return (uint8_t)((x << 1) ^ ((x >> 7) * 0x1d));
}

static inline uint8_t fec_mul(uint8_t x, unsigned factor)
{
    uint8_t v = 0;
    for (; factor; factor >>= 1, x = fec_twice(x))
        if (factor & 1) v ^= x;
    return v;
}

// 一组最多 8 个数据块，末块按零补齐。parity 依次存放 P 和 Q，返回校验块数。
static inline unsigned fec_encode(const uint8_t *data, unsigned size, uint8_t *parity)
{
    unsigned n = fec_blocks(size);
    if (!n) return 0;
    unsigned i = n - 1, last = size - i * K3_FEC_BYTES;
    memcpy(parity, data + i * K3_FEC_BYTES, last);
    memset(parity + last, 0, K3_FEC_BYTES - last);
    if (n == 1) return 1;
    uint8_t *q = parity + K3_FEC_BYTES;
    memcpy(q, parity, K3_FEC_BYTES);
    while (i) {
        const uint8_t *block = data + --i * K3_FEC_BYTES;
        for (unsigned j = 0; j < K3_FEC_BYTES; ++j) {
            parity[j] ^= block[j];
            q[j] = fec_twice(q[j]) ^ block[j];
        }
    }
    return 2;
}

// mask 从低位起依次标记已收到的数据块、P 和 Q。成功时 data 前 size 字节完整。
static inline int fec_recover(uint8_t *data, unsigned size, const uint8_t *parity, unsigned mask)
{
    unsigned n = fec_blocks(size);
    if (!n || mask >> (n + 1 + (n > 1))) return 0;
    unsigned a = n, b = n;
    for (unsigned i = 0; i < n; ++i) {
        if (mask & (1u << i)) continue;
        if (a == n) a = i;
        else if (b == n) b = i;
        else return 0;
    }
    if (a == n) return 1;
    unsigned checks = mask >> n;
    if (!checks || (b < n && checks != 3)) return 0;

    uint8_t *x = data + a * K3_FEC_BYTES;
    unsigned nx = a + 1 == n ? size - a * K3_FEC_BYTES : K3_FEC_BYTES;
    unsigned ny = b == n ? 0 : b + 1 == n ? size - b * K3_FEC_BYTES : K3_FEC_BYTES;
    memset(x, 0, nx);
    if (ny) memset(data + b * K3_FEC_BYTES, 0, ny);
    uint8_t known[2 * K3_FEC_BYTES];
    fec_encode(data, size, known);
    if (!ny && (checks & 1)) {
        for (unsigned j = 0; j < nx; ++j) x[j] = parity[j] ^ known[j];
        return 1;
    }
    // 解 P = X + Y，Q = 2^a X + 2^b Y。只有 Q 时令 Y 的系数为 0。
    unsigned cy = ny ? 1u << b : 0;
    uint8_t d = (uint8_t)((1u << a) ^ cy), inv = 1;
    for (unsigned i = 0; i < 7; ++i) {
        d = fec_mul(d, d);
        inv = fec_mul(inv, d);
    }
    for (unsigned j = 0; j < nx; ++j) {
        uint8_t p = ny ? parity[j] ^ known[j] : 0;
        uint8_t q = parity[K3_FEC_BYTES + j] ^ known[K3_FEC_BYTES + j];
        x[j] = fec_mul(q ^ fec_mul(p, cy), inv);
        if (j < ny) data[b * K3_FEC_BYTES + j] = p ^ x[j];
    }
    return 1;
}
