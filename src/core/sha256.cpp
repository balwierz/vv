// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Piotr Balwierz
//
// SHA-256 (FIPS 180-4), for --fingerprint. The processor's own SHA-256
// instructions do the blocks where it has them (x86 SHA-NI, ARMv8), the
// portable code elsewhere.

#include "internal.hpp"

#if defined(__x86_64__)
#include <cpuid.h>
#include <immintrin.h>
#define VV_SHA_X86 1
#elif defined(__aarch64__) && (defined(__ARM_FEATURE_SHA2) || (defined(__linux__) && defined(__GNUC__) && !defined(__clang__)))
#include <arm_neon.h>
#if !defined(__ARM_FEATURE_SHA2)
#include <asm/hwcap.h>
#include <sys/auxv.h>
#endif
#define VV_SHA_ARM 1
#endif

namespace {

constexpr uint32_t kK[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

inline uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

void blocks_portable(uint32_t* hv, const unsigned char* p, size_t n) {
    for (; n; --n, p += 64) {
        uint32_t w[64];
        for (int i = 0; i < 16; ++i)
            w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 |
                   (uint32_t)p[4 * i + 2] << 8 | (uint32_t)p[4 * i + 3];
        for (int i = 16; i < 64; ++i) {
            const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = hv[0], b = hv[1], c = hv[2], d = hv[3], e = hv[4], f = hv[5], g = hv[6], h = hv[7];
        for (int i = 0; i < 64; ++i) {
            const uint32_t t1 = h + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + kK[i] + w[i];
            const uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            h = g; g = f; f = e; e = d + t1;
            d = c; c = b; b = a; a = t1 + t2;
        }
        hv[0] += a; hv[1] += b; hv[2] += c; hv[3] += d;
        hv[4] += e; hv[5] += f; hv[6] += g; hv[7] += h;
    }
}

#ifdef VV_SHA_X86
__attribute__((target("sha,sse4.1,ssse3")))
void blocks_x86(uint32_t* hv, const unsigned char* p, size_t n) {
    const __m128i swap = _mm_set_epi64x(0x0c0d0e0f08090a0bLL, 0x0405060700010203LL);
    // The instructions keep the state as ABEF and CDGH.
    __m128i t  = _mm_shuffle_epi32(_mm_loadu_si128((const __m128i*)hv), 0xB1);             // CDAB
    __m128i s1 = _mm_shuffle_epi32(_mm_loadu_si128((const __m128i*)(hv + 4)), 0x1B);       // EFGH
    __m128i s0 = _mm_alignr_epi8(t, s1, 8);                                                // ABEF
    s1 = _mm_blend_epi16(s1, t, 0xF0);                                                     // CDGH
    for (; n; --n, p += 64) {
        const __m128i a = s0, c = s1;
        __m128i w[4];
        for (int i = 0; i < 4; ++i)
            w[i] = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(p + 16 * i)), swap);
        for (int i = 0; i < 16; ++i) {
            if (i >= 4) {                        // the next four words of the schedule
                __m128i x = _mm_sha256msg1_epu32(w[i & 3], w[(i + 1) & 3]);
                x = _mm_add_epi32(x, _mm_alignr_epi8(w[(i + 3) & 3], w[(i + 2) & 3], 4));
                w[i & 3] = _mm_sha256msg2_epu32(x, w[(i + 3) & 3]);
            }
            const __m128i k = _mm_add_epi32(w[i & 3], _mm_loadu_si128((const __m128i*)(kK + 4 * i)));
            s1 = _mm_sha256rnds2_epu32(s1, s0, k);
            s0 = _mm_sha256rnds2_epu32(s0, s1, _mm_shuffle_epi32(k, 0x0E));
        }
        s0 = _mm_add_epi32(s0, a);
        s1 = _mm_add_epi32(s1, c);
    }
    t  = _mm_shuffle_epi32(s0, 0x1B);                                                      // FEBA
    s1 = _mm_shuffle_epi32(s1, 0xB1);                                                      // DCHG
    _mm_storeu_si128((__m128i*)hv, _mm_blend_epi16(t, s1, 0xF0));                          // DCBA
    _mm_storeu_si128((__m128i*)(hv + 4), _mm_alignr_epi8(s1, t, 8));                       // HGFE
}

bool have_sha() {
    unsigned a, b, c, d;
    if (!__get_cpuid(1, &a, &b, &c, &d) || !(c & bit_SSE4_1) || !(c & bit_SSSE3)) return false;
    return __get_cpuid_count(7, 0, &a, &b, &c, &d) && (b & (1u << 29));
}
#endif

#ifdef VV_SHA_ARM
#if !defined(__ARM_FEATURE_SHA2)
__attribute__((target("+crypto")))
#endif
void blocks_arm(uint32_t* hv, const unsigned char* p, size_t n) {
    uint32x4_t s0 = vld1q_u32(hv), s1 = vld1q_u32(hv + 4);
    for (; n; --n, p += 64) {
        const uint32x4_t a = s0, e = s1;
        uint32x4_t w[4];
        for (int i = 0; i < 4; ++i) w[i] = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(p + 16 * i)));
        for (int i = 0; i < 16; ++i) {
            if (i >= 4)
                w[i & 3] = vsha256su1q_u32(vsha256su0q_u32(w[i & 3], w[(i + 1) & 3]), w[(i + 2) & 3], w[(i + 3) & 3]);
            const uint32x4_t k = vaddq_u32(w[i & 3], vld1q_u32(kK + 4 * i)), before = s0;
            s0 = vsha256hq_u32(s0, s1, k);
            s1 = vsha256h2q_u32(s1, before, k);
        }
        s0 = vaddq_u32(s0, a);
        s1 = vaddq_u32(s1, e);
    }
    vst1q_u32(hv, s0);
    vst1q_u32(hv + 4, s1);
}

bool have_sha() {
#if defined(__ARM_FEATURE_SHA2)
    return true;
#else
    return getauxval(AT_HWCAP) & HWCAP_SHA2;
#endif
}
#endif

using Blocks = void (*)(uint32_t*, const unsigned char*, size_t);

// VV_SHA256=portable: never the processor's instructions (for tests).
Blocks pick_blocks() {
    const char* e = std::getenv("VV_SHA256");
    if (e && std::strcmp(e, "portable") == 0) return blocks_portable;
#if defined(VV_SHA_X86)
    if (have_sha()) return blocks_x86;
#elif defined(VV_SHA_ARM)
    if (have_sha()) return blocks_arm;
#endif
    return blocks_portable;
}

const Blocks g_blocks = pick_blocks();

}  // namespace

Sha256::Sha256() {
    static constexpr uint32_t init[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                         0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    std::memcpy(h_, init, sizeof h_);
}

void Sha256::update(const void* data, size_t n) {
    auto* p = static_cast<const unsigned char*>(data);
    bytes_ += n;
    if (fill_) {
        const size_t take = std::min(n, sizeof buf_ - fill_);
        std::memcpy(buf_ + fill_, p, take);
        fill_ += take; p += take; n -= take;
        if (fill_ < sizeof buf_) return;
        g_blocks(h_, buf_, 1);
        fill_ = 0;
    }
    if (const size_t blocks = n / 64) {
        g_blocks(h_, p, blocks);
        p += blocks * 64;
        n -= blocks * 64;
    }
    std::memcpy(buf_, p, n);
    fill_ = n;
}

std::string Sha256::hex() {
    const uint64_t bits = bytes_ * 8;
    const unsigned char pad = 0x80;
    update(&pad, 1);
    const unsigned char zero = 0;
    while (fill_ != 56) update(&zero, 1);
    unsigned char len[8];
    for (int i = 0; i < 8; ++i) len[i] = (unsigned char)(bits >> (56 - 8 * i));
    update(len, 8);
    static const char digits[] = "0123456789abcdef";
    std::string out;
    for (uint32_t v : h_)
        for (int s = 28; s >= 0; s -= 4) out += digits[(v >> s) & 0xf];
    return out;
}
