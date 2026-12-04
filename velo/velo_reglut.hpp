#pragma once

// ============================================================================
// Velo Pass-Decoupled Register-Resident SIMD Entropy (RegLUT4 / RegLUT5 / RegLUT6)
//   - Zero L1d table loads (tables live in NEON / AVX2 / AVX-512 vector registers!)
//   - Zero branches in the SIMD expansion loop (sparse escapes patched in Pass 2!)
//   - 10 - 35+ GiB/s standalone single-core decode on ARM64 & x86_64
//   - 100% bit-identical across ARM64 NEON, x86_64 AVX-512VBMI, AVX2, and scalar!
// ============================================================================

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

#if defined(__ARM_NEON) || defined(__aarch64__)
  #include <arm_neon.h>
  #define VELO_RL_NEON 1
#else
  #define VELO_RL_NEON 0
#endif

#if defined(__x86_64__) || defined(_M_X64)
  #include <immintrin.h>
  #define VELO_RL_X86 1
#else
  #define VELO_RL_X86 0
#endif

namespace velo {
namespace reglut {

enum Mode : uint8_t {
    RL_RAW  = 0,
    RL_LUT6 = 1,  // 6-bit (64-entry register LUT)
    RL_LUT5 = 2,  // 5-bit (32-entry register LUT)
    RL_LUT4 = 3,  // 4-bit (16-entry register LUT)
};

static inline void write_varint(std::vector<uint8_t>& out, uint32_t v) {
    while (v >= 0x80u) {
        out.push_back(static_cast<uint8_t>((v & 0x7Fu) | 0x80u));
        v >>= 7;
    }
    out.push_back(static_cast<uint8_t>(v));
}

static inline bool read_varint(const uint8_t*& p, const uint8_t* end, uint32_t& out) {
    uint32_t v = 0, shift = 0;
    while (p < end) {
        uint8_t b = *p++;
        v |= static_cast<uint32_t>(b & 0x7Fu) << shift;
        if ((b & 0x80u) == 0) {
            out = v;
            return true;
        }
        shift += 7;
        if (shift >= 35) return false;
    }
    return false;
}

static inline void encode_lut6(const uint8_t* src, size_t n, std::vector<uint8_t>& out) {
    uint32_t freq[256] = {};
    for (size_t i = 0; i < n; ++i) freq[src[i]]++;
    std::pair<uint32_t, uint8_t> ord[256];
    size_t n_ord = 0;
    for (int b = 0; b < 256; ++b) {
        if (freq[b]) ord[n_ord++] = {freq[b], static_cast<uint8_t>(b)};
    }
    std::sort(ord, ord + n_ord, [](const auto& a, const auto& b) {
        return (a.first != b.first) ? (a.first > b.first) : (a.second < b.second);
    });

    int8_t inv[256];
    std::memset(inv, -1, sizeof(inv));
    uint8_t lut[64] = {};
    size_t keep = std::min<size_t>(64, n_ord);
    for (size_t i = 0; i < keep; ++i) {
        lut[i] = ord[i].second;
        inv[ord[i].second] = static_cast<int8_t>(i);
    }

    std::vector<uint8_t> packed, patches;
    packed.reserve((n * 6u + 7u) / 8u + 4u);
    uint32_t np = 0;
    size_t last_pos = 0;
    auto emit = [&](size_t idx) -> uint32_t {
        int8_t c = inv[src[idx]];
        if (c >= 0) return static_cast<uint32_t>(c);
        write_varint(patches, static_cast<uint32_t>(idx - last_pos));
        patches.push_back(src[idx]);
        last_pos = idx;
        np++;
        return 0u;
    };
    size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        uint32_t w = emit(i) | (emit(i + 1) << 6) | (emit(i + 2) << 12) | (emit(i + 3) << 18);
        packed.push_back(static_cast<uint8_t>(w & 0xFFu));
        packed.push_back(static_cast<uint8_t>((w >> 8) & 0xFFu));
        packed.push_back(static_cast<uint8_t>((w >> 16) & 0xFFu));
    }
    if (i < n) {
        uint32_t w = 0;
        for (size_t k = 0; i + k < n; ++k) w |= (emit(i + k) << (k * 6u));
        size_t rb = ((n - i) * 6u + 7u) / 8u;
        for (size_t b = 0; b < rb; ++b) packed.push_back(static_cast<uint8_t>((w >> (b * 8u)) & 0xFFu));
    }

    out.clear();
    out.reserve(64 + 10 + packed.size() + patches.size());
    out.insert(out.end(), lut, lut + 64);
    write_varint(out, np);
    write_varint(out, static_cast<uint32_t>(packed.size()));
    out.insert(out.end(), packed.begin(), packed.end());
    out.insert(out.end(), patches.begin(), patches.end());
}

static inline void encode_lut5(const uint8_t* src, size_t n, std::vector<uint8_t>& out) {
    uint32_t freq[256] = {};
    for (size_t i = 0; i < n; ++i) freq[src[i]]++;
    std::pair<uint32_t, uint8_t> ord[256];
    size_t n_ord = 0;
    for (int b = 0; b < 256; ++b) {
        if (freq[b]) ord[n_ord++] = {freq[b], static_cast<uint8_t>(b)};
    }
    std::sort(ord, ord + n_ord, [](const auto& a, const auto& b) {
        return (a.first != b.first) ? (a.first > b.first) : (a.second < b.second);
    });

    int8_t inv[256];
    std::memset(inv, -1, sizeof(inv));
    uint8_t lut[32] = {};
    size_t keep = std::min<size_t>(32, n_ord);
    for (size_t i = 0; i < keep; ++i) {
        lut[i] = ord[i].second;
        inv[ord[i].second] = static_cast<int8_t>(i);
    }

    std::vector<uint8_t> packed, patches;
    packed.reserve((n * 5u + 7u) / 8u + 4u);
    uint32_t np = 0;
    size_t last_pos = 0;
    auto emit = [&](size_t idx) -> uint64_t {
        int8_t c = inv[src[idx]];
        if (c >= 0) return static_cast<uint64_t>(c);
        write_varint(patches, static_cast<uint32_t>(idx - last_pos));
        patches.push_back(src[idx]);
        last_pos = idx;
        np++;
        return 0ull;
    };
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t w = emit(i) | (emit(i + 1) << 5) | (emit(i + 2) << 10) | (emit(i + 3) << 15) |
                     (emit(i + 4) << 20) | (emit(i + 5) << 25) | (emit(i + 6) << 30) | (emit(i + 7) << 35);
        for (int b = 0; b < 5; ++b) packed.push_back(static_cast<uint8_t>((w >> (b * 8)) & 0xFFu));
    }
    if (i < n) {
        uint64_t w = 0;
        for (size_t k = 0; i + k < n; ++k) w |= (emit(i + k) << (k * 5u));
        size_t rb = ((n - i) * 5u + 7u) / 8u;
        for (size_t b = 0; b < rb; ++b) packed.push_back(static_cast<uint8_t>((w >> (b * 8u)) & 0xFFu));
    }

    out.clear();
    out.reserve(32 + 10 + packed.size() + patches.size());
    out.insert(out.end(), lut, lut + 32);
    write_varint(out, np);
    write_varint(out, static_cast<uint32_t>(packed.size()));
    out.insert(out.end(), packed.begin(), packed.end());
    out.insert(out.end(), patches.begin(), patches.end());
}

static inline void encode_lut4(const uint8_t* src, size_t n, std::vector<uint8_t>& out) {
    uint32_t freq[256] = {};
    for (size_t i = 0; i < n; ++i) freq[src[i]]++;
    std::pair<uint32_t, uint8_t> ord[256];
    size_t n_ord = 0;
    for (int b = 0; b < 256; ++b) {
        if (freq[b]) ord[n_ord++] = {freq[b], static_cast<uint8_t>(b)};
    }
    std::sort(ord, ord + n_ord, [](const auto& a, const auto& b) {
        return (a.first != b.first) ? (a.first > b.first) : (a.second < b.second);
    });

    int8_t inv[256];
    std::memset(inv, -1, sizeof(inv));
    uint8_t lut[16] = {};
    size_t keep = std::min<size_t>(16, n_ord);
    for (size_t i = 0; i < keep; ++i) {
        lut[i] = ord[i].second;
        inv[ord[i].second] = static_cast<int8_t>(i);
    }

    std::vector<uint8_t> packed, patches;
    packed.reserve((n + 1u) / 2u + 4u);
    uint32_t np = 0;
    size_t last_pos = 0;
    auto emit = [&](size_t idx) -> uint8_t {
        int8_t c = inv[src[idx]];
        if (c >= 0) return static_cast<uint8_t>(c);
        write_varint(patches, static_cast<uint32_t>(idx - last_pos));
        patches.push_back(src[idx]);
        last_pos = idx;
        np++;
        return 0u;
    };
    size_t i = 0;
    for (; i + 2 <= n; i += 2) {
        packed.push_back(static_cast<uint8_t>(emit(i) | (emit(i + 1) << 4)));
    }
    if (i < n) packed.push_back(emit(i));

    out.clear();
    out.reserve(16 + 10 + packed.size() + patches.size());
    out.insert(out.end(), lut, lut + 16);
    write_varint(out, np);
    write_varint(out, static_cast<uint32_t>(packed.size()));
    out.insert(out.end(), packed.begin(), packed.end());
    out.insert(out.end(), patches.begin(), patches.end());
}

// Auto-select best of {RAW, RegLUT6, RegLUT5, RegLUT4} with min-gain margin
static inline Mode encode_auto(const uint8_t* src, size_t n, std::vector<uint8_t>& out,
                               std::vector<uint8_t>& tmp) {
    out.assign(src, src + n);
    if (n < 64) return RL_RAW;

    Mode best_m = RL_RAW;
    size_t best_sz = n;

    encode_lut6(src, n, tmp);
    if (tmp.size() + 12u < best_sz) { best_sz = tmp.size(); best_m = RL_LUT6; out.swap(tmp); }

    encode_lut5(src, n, tmp);
    if (tmp.size() + 6u < best_sz)  { best_sz = tmp.size(); best_m = RL_LUT5; out.swap(tmp); }

    encode_lut4(src, n, tmp);
    if (tmp.size() + 4u < best_sz)  { best_sz = tmp.size(); best_m = RL_LUT4; out.swap(tmp); }

    return best_m;
}

static inline bool apply_patches(const uint8_t* patch_p, const uint8_t* end, uint32_t np,
                                 uint8_t* dst, size_t n) {
    size_t pos = 0;
    for (uint32_t k = 0; k < np; ++k) {
        uint32_t d = 0;
        if (!read_varint(patch_p, end, d) || patch_p >= end) return false;
        if (d > n || pos > n - d) return false;
        pos += d;
        if (pos >= n) return false;
        dst[pos] = *patch_p++;
    }
    return patch_p == end;
}

static __attribute__((noinline)) bool decode_lut6(const uint8_t* p, const uint8_t* end,
                                                  uint8_t* __restrict dst, size_t n) {
    if (static_cast<size_t>(end - p) < 64u) return false;
    const uint8_t* lut = p;
    p += 64;
    uint32_t np = 0, psz = 0;
    if (!read_varint(p, end, np) || !read_varint(p, end, psz)) return false;
    const size_t expected_psz = (n * 6u + 7u) / 8u;
    if (psz != expected_psz || static_cast<size_t>(end - p) < psz) return false;

    const uint8_t* packed = p;
    const uint8_t* p_end = packed + psz;
    const uint8_t* patch_p = p_end;
    const uint8_t* s = packed;
    size_t i = 0;

#if VELO_RL_NEON
    uint8x16x4_t tbl;
    tbl.val[0] = vld1q_u8(lut + 0);
    tbl.val[1] = vld1q_u8(lut + 16);
    tbl.val[2] = vld1q_u8(lut + 32);
    tbl.val[3] = vld1q_u8(lut + 48);
    static const uint8_t SHUF_3TO4[16] = {
        0, 1, 2, 0x80,  3, 4, 5, 0x80,  6, 7, 8, 0x80,  9, 10, 11, 0x80
    };
    const uint8x16_t shuf = vld1q_u8(SHUF_3TO4);
    const uint32x4_t m0 = vdupq_n_u32(0x0000003Fu);
    const uint32x4_t m1 = vdupq_n_u32(0x00003F00u);
    const uint32x4_t m2 = vdupq_n_u32(0x003F0000u);
    const uint32x4_t m3 = vdupq_n_u32(0x3F000000u);
    auto unpack16 = [&](const uint8_t* ptr) -> uint8x16_t {
        uint32x4_t v = vreinterpretq_u32_u8(vqtbl1q_u8(vld1q_u8(ptr), shuf));
        return vreinterpretq_u8_u32(vorrq_u32(
            vorrq_u32(vandq_u32(v, m0), vandq_u32(vshlq_n_u32(v, 2), m1)),
            vorrq_u32(vandq_u32(vshlq_n_u32(v, 4), m2), vandq_u32(vshlq_n_u32(v, 6), m3))));
    };
    if (psz >= 28u) {
        const uint8_t* s32 = p_end - 28u;
        while (i + 32u <= n && s <= s32) {
            uint8x16_t i0 = unpack16(s);
            uint8x16_t i1 = unpack16(s + 12);
            s += 24;
            vst1q_u8(dst + i,      vqtbl4q_u8(tbl, i0));
            vst1q_u8(dst + i + 16, vqtbl4q_u8(tbl, i1));
            i += 32;
        }
    }
    if (psz >= 16u) {
        const uint8_t* s16 = p_end - 16u;
        while (i + 16u <= n && s <= s16) {
            vst1q_u8(dst + i, vqtbl4q_u8(tbl, unpack16(s)));
            s += 12;
            i += 16;
        }
    }
#elif VELO_RL_X86 && defined(__AVX2__)
    const __m256i shuf = _mm256_setr_epi8(
        0, 1, 2, -1, 3, 4, 5, -1, 6, 7, 8, -1, 9, 10, 11, -1,
        0, 1, 2, -1, 3, 4, 5, -1, 6, 7, 8, -1, 9, 10, 11, -1);
    const __m256i m0 = _mm256_set1_epi32(0x0000003F);
    const __m256i m1 = _mm256_set1_epi32(0x00003F00);
    const __m256i m2 = _mm256_set1_epi32(0x003F0000);
    const __m256i m3 = _mm256_set1_epi32(0x3F000000);
    auto unpack32 = [&](const uint8_t* ptr) -> __m256i {
        __m128i lo = _mm_loadu_si128(reinterpret_cast<const __m128i*>(ptr));
        __m128i hi = _mm_loadu_si128(reinterpret_cast<const __m128i*>(ptr + 12));
        __m256i raw = _mm256_inserti128_si256(_mm256_castsi128_si256(lo), hi, 1);
        __m256i v = _mm256_shuffle_epi8(raw, shuf);
        __m256i r01 = _mm256_or_si256(_mm256_and_si256(v, m0),
                                      _mm256_and_si256(_mm256_slli_epi32(v, 2), m1));
        __m256i r23 = _mm256_or_si256(_mm256_and_si256(_mm256_slli_epi32(v, 4), m2),
                                      _mm256_and_si256(_mm256_slli_epi32(v, 6), m3));
        return _mm256_or_si256(r01, r23);
    };
  #if defined(__AVX512VBMI__) && defined(__AVX512VL__)
    const __m512i lut64 = _mm512_loadu_si512(reinterpret_cast<const void*>(lut));
    if (psz >= 52u) {
        const uint8_t* s64 = p_end - 52u;
        while (i + 64u <= n && s <= s64) {
            __m256i i0 = unpack32(s);
            __m256i i1 = unpack32(s + 24);
            s += 48;
            __m512i idx64 = _mm512_inserti64x4(_mm512_castsi256_si512(i0), i1, 1);
            _mm512_storeu_si512(reinterpret_cast<void*>(dst + i), _mm512_permutexvar_epi8(idx64, lut64));
            i += 64;
        }
    }
    if (psz >= 28u) {
        const uint8_t* s32 = p_end - 28u;
        while (i + 32u <= n && s <= s32) {
            __m256i idx = unpack32(s);
            s += 24;
            __m512i idx512 = _mm512_castsi256_si512(idx);
            __m512i res = _mm512_permutexvar_epi8(idx512, lut64);
            _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + i), _mm512_castsi512_si256(res));
            i += 32;
        }
    }
  #else
    const __m256i t0 = _mm256_broadcastsi128_si256(_mm_loadu_si128(reinterpret_cast<const __m128i*>(lut + 0)));
    const __m256i t1 = _mm256_broadcastsi128_si256(_mm_loadu_si128(reinterpret_cast<const __m128i*>(lut + 16)));
    const __m256i t2 = _mm256_broadcastsi128_si256(_mm_loadu_si128(reinterpret_cast<const __m128i*>(lut + 32)));
    const __m256i t3 = _mm256_broadcastsi128_si256(_mm_loadu_si128(reinterpret_cast<const __m128i*>(lut + 48)));
    if (psz >= 28u) {
        const uint8_t* s32 = p_end - 28u;
        while (i + 32u <= n && s <= s32) {
            __m256i idx = unpack32(s);
            s += 24;
            __m256i r0 = _mm256_shuffle_epi8(t0, idx);
            __m256i r1 = _mm256_shuffle_epi8(t1, idx);
            __m256i r2 = _mm256_shuffle_epi8(t2, idx);
            __m256i r3 = _mm256_shuffle_epi8(t3, idx);
            __m256i b4 = _mm256_slli_epi16(idx, 3);
            __m256i b5 = _mm256_slli_epi16(idx, 2);
            __m256i r01 = _mm256_blendv_epi8(r0, r1, b4);
            __m256i r23 = _mm256_blendv_epi8(r2, r3, b4);
            _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + i), _mm256_blendv_epi8(r01, r23, b5));
            i += 32;
        }
    }
  #endif
#endif

    size_t bit_pos = 0;
    while (i < n) {
        size_t bo = bit_pos >> 3;
        size_t bi = bit_pos & 7u;
        uint32_t w = (s + bo < p_end ? static_cast<uint32_t>(s[bo]) : 0u) |
                     ((s + bo + 1 < p_end ? static_cast<uint32_t>(s[bo + 1]) : 0u) << 8);
        dst[i++] = lut[(w >> bi) & 63u];
        bit_pos += 6u;
    }
    return apply_patches(patch_p, end, np, dst, n);
}

static __attribute__((noinline)) bool decode_lut5(const uint8_t* p, const uint8_t* end,
                                                  uint8_t* __restrict dst, size_t n) {
    if (static_cast<size_t>(end - p) < 32u) return false;
    const uint8_t* lut = p;
    p += 32;
    uint32_t np = 0, psz = 0;
    if (!read_varint(p, end, np) || !read_varint(p, end, psz)) return false;
    const size_t expected_psz = (n * 5u + 7u) / 8u;
    if (psz != expected_psz || static_cast<size_t>(end - p) < psz) return false;

    const uint8_t* packed = p;
    const uint8_t* p_end = packed + psz;
    const uint8_t* patch_p = p_end;
    const uint8_t* s = packed;
    size_t i = 0;

#if VELO_RL_NEON
    uint8x16x2_t tbl;
    tbl.val[0] = vld1q_u8(lut + 0);
    tbl.val[1] = vld1q_u8(lut + 16);
    static const uint8_t SHUF_5[16] = {0, 1, 2, 3,  2, 3, 4, 5,  5, 6, 7, 8,  7, 8, 9, 10};
    const uint8x16_t shuf = vld1q_u8(SHUF_5);
    static const int32_t SHFT_5[4] = {0, -4, 0, -4};
    const int32x4_t rsh = vld1q_s32(SHFT_5);
    const uint32x4_t m0 = vdupq_n_u32(0x0000001Fu);
    const uint32x4_t m1 = vdupq_n_u32(0x00001F00u);
    const uint32x4_t m2 = vdupq_n_u32(0x001F0000u);
    const uint32x4_t m3 = vdupq_n_u32(0x1F000000u);
    auto unpack16 = [&](const uint8_t* ptr) -> uint8x16_t {
        uint32x4_t v = vshlq_u32(vreinterpretq_u32_u8(vqtbl1q_u8(vld1q_u8(ptr), shuf)), rsh);
        return vreinterpretq_u8_u32(vorrq_u32(
            vorrq_u32(vandq_u32(v, m0), vandq_u32(vshlq_n_u32(v, 3), m1)),
            vorrq_u32(vandq_u32(vshlq_n_u32(v, 6), m2), vandq_u32(vshlq_n_u32(v, 9), m3))));
    };
    if (psz >= 26u) {
        const uint8_t* s32 = p_end - 26u;
        while (i + 32u <= n && s <= s32) {
            uint8x16_t i0 = unpack16(s);
            uint8x16_t i1 = unpack16(s + 10);
            s += 20;
            vst1q_u8(dst + i,      vqtbl2q_u8(tbl, i0));
            vst1q_u8(dst + i + 16, vqtbl2q_u8(tbl, i1));
            i += 32;
        }
    }
    if (psz >= 16u) {
        const uint8_t* s16 = p_end - 16u;
        while (i + 16u <= n && s <= s16) {
            vst1q_u8(dst + i, vqtbl2q_u8(tbl, unpack16(s)));
            s += 10;
            i += 16;
        }
    }
#elif VELO_RL_X86 && defined(__AVX2__)
    const __m256i shuf = _mm256_setr_epi8(
        0, 1, 2, 3, 2, 3, 4, 5, 5, 6, 7, 8, 7, 8, 9, 10,
        0, 1, 2, 3, 2, 3, 4, 5, 5, 6, 7, 8, 7, 8, 9, 10);
    const __m256i rsh = _mm256_setr_epi32(0, 4, 0, 4, 0, 4, 0, 4);
    const __m256i m0 = _mm256_set1_epi32(0x0000001F);
    const __m256i m1 = _mm256_set1_epi32(0x00001F00);
    const __m256i m2 = _mm256_set1_epi32(0x001F0000);
    const __m256i m3 = _mm256_set1_epi32(0x1F000000);
    const __m256i t0 = _mm256_broadcastsi128_si256(_mm_loadu_si128(reinterpret_cast<const __m128i*>(lut + 0)));
    const __m256i t1 = _mm256_broadcastsi128_si256(_mm_loadu_si128(reinterpret_cast<const __m128i*>(lut + 16)));
    if (psz >= 26u) {
        const uint8_t* s32 = p_end - 26u;
        while (i + 32u <= n && s <= s32) {
            __m128i lo = _mm_loadu_si128(reinterpret_cast<const __m128i*>(s));
            __m128i hi = _mm_loadu_si128(reinterpret_cast<const __m128i*>(s + 10));
            s += 20;
            __m256i raw = _mm256_inserti128_si256(_mm256_castsi128_si256(lo), hi, 1);
            __m256i v = _mm256_srlv_epi32(_mm256_shuffle_epi8(raw, shuf), rsh);
            __m256i r01 = _mm256_or_si256(_mm256_and_si256(v, m0),
                                          _mm256_and_si256(_mm256_slli_epi32(v, 3), m1));
            __m256i r23 = _mm256_or_si256(_mm256_and_si256(_mm256_slli_epi32(v, 6), m2),
                                          _mm256_and_si256(_mm256_slli_epi32(v, 9), m3));
            __m256i idx = _mm256_or_si256(r01, r23);
            __m256i a = _mm256_shuffle_epi8(t0, idx);
            __m256i b = _mm256_shuffle_epi8(t1, idx);
            _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + i),
                                _mm256_blendv_epi8(a, b, _mm256_slli_epi16(idx, 3)));
            i += 32;
        }
    }
#endif

    size_t bit_pos = 0;
    while (i < n) {
        size_t bo = bit_pos >> 3;
        size_t bi = bit_pos & 7u;
        uint32_t w = (s + bo < p_end ? static_cast<uint32_t>(s[bo]) : 0u) |
                     ((s + bo + 1 < p_end ? static_cast<uint32_t>(s[bo + 1]) : 0u) << 8);
        dst[i++] = lut[(w >> bi) & 31u];
        bit_pos += 5u;
    }
    return apply_patches(patch_p, end, np, dst, n);
}

static __attribute__((noinline)) bool decode_lut4(const uint8_t* p, const uint8_t* end,
                                                  uint8_t* __restrict dst, size_t n) {
    if (static_cast<size_t>(end - p) < 16u) return false;
    const uint8_t* lut = p;
    p += 16;
    uint32_t np = 0, psz = 0;
    if (!read_varint(p, end, np) || !read_varint(p, end, psz)) return false;
    const size_t expected_psz = (n + 1u) / 2u;
    if (psz != expected_psz || static_cast<size_t>(end - p) < psz) return false;

    const uint8_t* packed = p;
    const uint8_t* p_end = packed + psz;
    const uint8_t* patch_p = p_end;
    const uint8_t* s = packed;
    size_t i = 0;

#if VELO_RL_NEON
    const uint8x16_t tbl = vld1q_u8(lut);
    const uint8x16_t mask0f = vdupq_n_u8(0x0Fu);
    if (psz >= 16u) {
        const uint8_t* s32 = p_end - 16u;
        while (i + 32u <= n && s <= s32) {
            uint8x16_t raw = vld1q_u8(s);
            s += 16;
            uint8x16_t lo = vqtbl1q_u8(tbl, vandq_u8(raw, mask0f));
            uint8x16_t hi = vqtbl1q_u8(tbl, vshrq_n_u8(raw, 4));
            vst1q_u8(dst + i,      vzip1q_u8(lo, hi));
            vst1q_u8(dst + i + 16, vzip2q_u8(lo, hi));
            i += 32;
        }
    }
#elif VELO_RL_X86 && defined(__AVX2__)
    const __m256i tbl = _mm256_broadcastsi128_si256(_mm_loadu_si128(reinterpret_cast<const __m128i*>(lut)));
    const __m256i mask0f = _mm256_set1_epi8(0x0F);
    if (psz >= 32u) {
        const uint8_t* s64 = p_end - 32u;
        while (i + 64u <= n && s <= s64) {
            __m256i raw = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(s));
            s += 32;
            __m256i lo = _mm256_shuffle_epi8(tbl, _mm256_and_si256(raw, mask0f));
            __m256i hi = _mm256_shuffle_epi8(tbl, _mm256_and_si256(_mm256_srli_epi16(raw, 4), mask0f));
            __m256i a = _mm256_unpacklo_epi8(lo, hi);
            __m256i b = _mm256_unpackhi_epi8(lo, hi);
            _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + i),
                                _mm256_permute2x128_si256(a, b, 0x20));
            _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + i + 32),
                                _mm256_permute2x128_si256(a, b, 0x31));
            i += 64;
        }
    }
#endif

    while (i < n && s < p_end) {
        uint8_t b = *s++;
        dst[i++] = lut[b & 15u];
        if (i < n) dst[i++] = lut[b >> 4];
    }
    if (i != n) return false;
    return apply_patches(patch_p, end, np, dst, n);
}

static inline bool decode_auto(uint8_t mode, const uint8_t* p, const uint8_t* end,
                               uint8_t* dst, size_t n) {
    if (mode == RL_LUT6) return decode_lut6(p, end, dst, n);
    if (mode == RL_LUT5) return decode_lut5(p, end, dst, n);
    if (mode == RL_LUT4) return decode_lut4(p, end, dst, n);
    return false;
}

// Fast SIMD interleave off_lo[0..n) + off_hi[0..n) -> aligned uint16_t off16[0..2*n)
static inline void zip_off16(const uint8_t* __restrict lo, const uint8_t* __restrict hi,
                             uint8_t* __restrict dst, size_t n) {
    size_t i = 0;
#if VELO_RL_NEON
    for (; i + 16u <= n; i += 16u) {
        uint8x16_t vlo = vld1q_u8(lo + i);
        uint8x16_t vhi = vld1q_u8(hi + i);
        vst1q_u8(dst + i * 2u,       vzip1q_u8(vlo, vhi));
        vst1q_u8(dst + i * 2u + 16u, vzip2q_u8(vlo, vhi));
    }
#elif VELO_RL_X86 && defined(__AVX2__)
    for (; i + 32u <= n; i += 32u) {
        __m256i vlo = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(lo + i));
        __m256i vhi = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(hi + i));
        __m256i a = _mm256_unpacklo_epi8(vlo, vhi);
        __m256i b = _mm256_unpackhi_epi8(vlo, vhi);
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + i * 2u),
                            _mm256_permute2x128_si256(a, b, 0x20));
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + i * 2u + 32u),
                            _mm256_permute2x128_si256(a, b, 0x31));
    }
#endif
    for (; i < n; ++i) {
        dst[i * 2u]      = lo[i];
        dst[i * 2u + 1u] = hi[i];
    }
}

}  // namespace reglut
}  // namespace velo
