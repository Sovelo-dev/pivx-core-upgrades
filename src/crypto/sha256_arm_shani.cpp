// Copyright (c) 2022 The Bitcoin Core developers
// Copyright (c) 2027 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.
// Based on Bitcoin Core 23.0 and Jeffrey Walton's public domain ARM SHA-256 code.

#ifdef HAVE_CONFIG_H
#include "config/pivx-config.h"
#endif

#ifdef ENABLE_ARM_SHANI
// Keep shared inline functions out of this translation unit built with +crypto.
#include <arm_neon.h>
#include <stddef.h>
#include <stdint.h>

namespace sha256_arm_shani {
static const uint32_t K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

void Transform(uint32_t* s, const unsigned char* chunk, size_t blocks)
{
    uint32x4_t a = vld1q_u32(s);
    uint32x4_t b = vld1q_u32(s + 4);
    for (; blocks > 0; --blocks, chunk += 64) {
        const uint32x4_t initial_a = a;
        const uint32x4_t initial_b = b;
        uint32x4_t m0 = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(chunk)));
        uint32x4_t m1 = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(chunk + 16)));
        uint32x4_t m2 = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(chunk + 32)));
        uint32x4_t m3 = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(chunk + 48)));

        // Both halves of a four-round group use the old value of a.
        auto rounds = [&](uint32x4_t t) {
            const uint32x4_t old_a = a;
            a = vsha256hq_u32(a, b, t);
            b = vsha256h2q_u32(b, old_a, t);
        };
        auto expand_and_round = [&](int offset, uint32x4_t& w, uint32x4_t x, uint32x4_t y, uint32x4_t z) {
            const uint32x4_t t = vaddq_u32(w, vld1q_u32(K + offset));
            w = vsha256su1q_u32(vsha256su0q_u32(w, x), y, z);
            rounds(t);
        };

        expand_and_round(0, m0, m1, m2, m3);
        expand_and_round(4, m1, m2, m3, m0);
        expand_and_round(8, m2, m3, m0, m1);
        expand_and_round(12, m3, m0, m1, m2);
        expand_and_round(16, m0, m1, m2, m3);
        expand_and_round(20, m1, m2, m3, m0);
        expand_and_round(24, m2, m3, m0, m1);
        expand_and_round(28, m3, m0, m1, m2);
        expand_and_round(32, m0, m1, m2, m3);
        expand_and_round(36, m1, m2, m3, m0);
        expand_and_round(40, m2, m3, m0, m1);
        expand_and_round(44, m3, m0, m1, m2);
        rounds(vaddq_u32(m0, vld1q_u32(K + 48)));
        rounds(vaddq_u32(m1, vld1q_u32(K + 52)));
        rounds(vaddq_u32(m2, vld1q_u32(K + 56)));
        rounds(vaddq_u32(m3, vld1q_u32(K + 60)));

        a = vaddq_u32(a, initial_a);
        b = vaddq_u32(b, initial_b);
    }
    vst1q_u32(s, a);
    vst1q_u32(s + 4, b);
}
} // namespace sha256_arm_shani
#endif // ENABLE_ARM_SHANI
