/* Vector form of Unicorn 2.1.4 target/arm/pauth_helper.c (LGPL-2.1-or-later).
 * Copyright (c) 2019 Linaro, Ltd.
 * One 4-bit cell per byte, least significant cell first. Only the pure
 * computation on a memo miss changes. Keep the scalar path for older CPUs. */
#include <tmmintrin.h>
#include <cpuid.h>

#define PAC_INLINE static inline __attribute__((always_inline, target("ssse3"))) __m128i

PAC_INLINE pac_expand(uint64_t value)
{
    __m128i v = _mm_cvtsi64_si128(value);
    return _mm_and_si128(_mm_unpacklo_epi8(v, _mm_srli_epi16(v, 4)), _mm_set1_epi8(15));
}

PAC_INLINE pac_forward(__m128i v)
{
    return _mm_shuffle_epi8(v, _mm_setr_epi8(13,6,11,0, 7,12,1,10, 8,3,14,5, 2,9,4,15));
}

PAC_INLINE pac_reverse(__m128i v)
{
    return _mm_shuffle_epi8(v, _mm_setr_epi8(3,6,12,9, 14,11,1,4, 8,13,7,2, 5,0,10,15));
}

PAC_INLINE pac_mix(__m128i v)
{
    /* Each row combines its two neighbours rotated by one bit and
     * the opposite row rotated by two. Each row is a 32-bit lane. */
    __m128i r1 = _mm_shuffle_epi8(_mm_setr_epi8(0,2,4,6,8,10,12,14,1,3,5,7,9,11,13,15), v);
    __m128i r2 = _mm_shuffle_epi8(_mm_setr_epi8(0,4,8,12,1,5,9,13,2,6,10,14,3,7,11,15), v);
    __m128i adjacent = _mm_xor_si128(_mm_shuffle_epi32(r1, _MM_SHUFFLE(0,3,2,1)),
                                     _mm_shuffle_epi32(r1, _MM_SHUFFLE(2,1,0,3)));
    return _mm_xor_si128(adjacent, _mm_shuffle_epi32(r2, _MM_SHUFFLE(1,0,3,2)));
}

PAC_INLINE pac_tweak(__m128i v)
{
    __m128i t = _mm_shuffle_epi8(v, _mm_setr_epi8(4,5,6,7, 11,2,3,8, 12,13,14,15, 0,1,10,9));
    __m128i rotate = _mm_setr_epi8(0,0,-1,0, -1,0,0,-1, 0,0,0,-1, -1,0,-1,-1);
    __m128i rotated = _mm_shuffle_epi8(_mm_setr_epi8(0,8,9,1,2,10,11,3,4,12,13,5,6,14,15,7), t);
    return _mm_or_si128(_mm_and_si128(rotate, rotated), _mm_andnot_si128(rotate, t));
}
#undef PAC_INLINE

static __attribute__((target("ssse3"))) uint64_t
pauth_ssse3(uint64_t data, uint64_t modifier, ARMPACKey key)
{
    static const uint64_t rc[5] = {
        0, 0x13198A2E03707344ULL, 0xA4093822299F31D0ULL,
        0x082EFA98EC4E6C89ULL, 0x452821E638D01377ULL
    };
    const __m128i alpha = pac_expand(0xC0AC29B7C97C50DDULL);
    const __m128i sub = _mm_setr_epi8(11,6,8,15,12,0,9,14,3,7,4,5,13,2,1,10);
    const __m128i inv = _mm_setr_epi8(5,14,13,8,10,11,1,9,2,6,15,0,4,12,7,3);
    uint64_t modk0 = (key.hi << 63) | ((key.hi >> 1) ^ (key.hi >> 63));
    __m128i t = pac_expand(modifier), v = pac_expand(data ^ key.hi);
    __m128i rounds[5];
    for (int i = 0; i < 5; ++i) {
        rounds[i] = _mm_xor_si128(t, pac_expand(key.lo ^ rc[i]));
        v = _mm_xor_si128(v, rounds[i]);
        if (i) v = pac_mix(pac_forward(v));
        v = _mm_shuffle_epi8(sub, v);
        t = pac_tweak(t);
    }
    v = _mm_xor_si128(v, _mm_xor_si128(t, pac_expand(modk0)));
    v = _mm_shuffle_epi8(sub, pac_mix(pac_forward(v)));
    v = pac_mix(pac_forward(v));
    v = pac_reverse(_mm_xor_si128(v, pac_expand(key.lo)));
    v = pac_reverse(pac_mix(_mm_shuffle_epi8(inv, v)));
    v = _mm_xor_si128(v, _mm_xor_si128(t, pac_expand(key.hi)));
    for (int i = 4; i >= 0; --i) {
        v = _mm_shuffle_epi8(inv, v);
        if (i) v = pac_reverse(pac_mix(v));
        v = _mm_xor_si128(v, _mm_xor_si128(rounds[i], alpha));
    }
    /* Pack adjacent cells, then discard the zero high bytes. */
    v = _mm_maddubs_epi16(v, _mm_set1_epi16(0x1001));
    return (uint64_t)_mm_cvtsi128_si64(_mm_packus_epi16(v, v)) ^ modk0;
}
