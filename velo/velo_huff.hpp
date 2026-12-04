#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

#if defined(__ARM_NEON) || defined(__aarch64__)
#include <arm_neon.h>
#define VELO_HUFF_NEON 1
#else
#define VELO_HUFF_NEON 0
#endif

#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#define VELO_HUFF_X86 1
#else
#define VELO_HUFF_X86 0
#endif

namespace velo {

static constexpr int HUFF_MAX_BITS = 10;
static constexpr int HUFF_TABLE_SIZE = 1 << HUFF_MAX_BITS;  // 1024 entries = 2 KiB L1-resident!
static constexpr int HUFF_SHIFT_10 = 64 - HUFF_MAX_BITS;    // 54

static inline uint16_t load_u16(const uint8_t* p) {
    uint16_t v;
    std::memcpy(&v, p, 2);
    return v;
}

static inline uint32_t load_u32(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}

static inline uint64_t load_u64(const uint8_t* p) {
    uint64_t v;
    std::memcpy(&v, p, 8);
    return v;
}

static inline uint64_t load_be64(const uint8_t* p) {
    return __builtin_bswap64(load_u64(p));
}

static inline void store_u16(uint8_t* p, uint16_t v) { std::memcpy(p, &v, 2); }
static inline void store_u32(uint8_t* p, uint32_t v) { std::memcpy(p, &v, 4); }
static inline void store_u64(uint8_t* p, uint64_t v) { std::memcpy(p, &v, 8); }

static inline void write_varint(std::vector<uint8_t>& out, uint32_t v) {
    while (v >= 0x80) {
        out.push_back(static_cast<uint8_t>((v & 0x7F) | 0x80));
        v >>= 7;
    }
    out.push_back(static_cast<uint8_t>(v));
}

static inline bool read_varint(const uint8_t*& p, const uint8_t* end, uint32_t& out) {
    uint32_t v = 0;
    int shift = 0;
    while (p < end && shift < 35) {
        uint8_t b = *p++;
        v |= static_cast<uint32_t>(b & 0x7F) << shift;
        if ((b & 0x80) == 0) {
            out = v;
            return true;
        }
        shift += 7;
    }
    return false;
}

// 4-way unrolled byte histogram (avoids store-forwarding stalls on repeated characters!)
static inline void fast_histogram(const uint8_t* __restrict data, size_t n, uint32_t freq[256]) {
    uint32_t f0[256]{}, f1[256]{}, f2[256]{}, f3[256]{};
    size_t i = 0;
    while (i + 4 <= n) {
        f0[data[i]]++;
        f1[data[i + 1]]++;
        f2[data[i + 2]]++;
        f3[data[i + 3]]++;
        i += 4;
    }
    while (i < n) f0[data[i++]]++;
    for (int s = 0; s < 256; ++s) {
        freq[s] = f0[s] + f1[s] + f2[s] + f3[s];
    }
}

struct HuffEncTable {
    uint8_t len[256]{};
    uint16_t code[256]{};
    int max_sym = 0;
    int num_syms = 0;
    uint8_t single_sym = 0;
};

// Zero-heap 2-queue linear-time length-limited (<= 10 bits) canonical Huffman builder
inline void build_huff_enc(const uint32_t freq[256], HuffEncTable& tbl) {
    std::memset(tbl.len, 0, sizeof(tbl.len));
    std::memset(tbl.code, 0, sizeof(tbl.code));
    tbl.num_syms = 0;
    tbl.max_sym = 0;

    struct Leaf { uint32_t w; uint16_t sym; };
    Leaf leaves[256];
    int nl = 0;
    for (int s = 0; s < 256; ++s) {
        if (freq[s] > 0) {
            leaves[nl++] = {freq[s], static_cast<uint16_t>(s)};
            tbl.single_sym = static_cast<uint8_t>(s);
            tbl.max_sym = s;
        }
    }
    tbl.num_syms = nl;
    if (nl < 2) {
        if (nl == 1) {
            tbl.len[tbl.single_sym] = 1;
            tbl.code[tbl.single_sym] = 0;
        }
        return;
    }

    std::sort(leaves, leaves + nl, [](const Leaf& a, const Leaf& b) {
        return (a.w != b.w) ? (a.w < b.w) : (a.sym < b.sym);
    });

    int16_t parent[512];
    int leaf_i = 0;
    int int_head = 0, int_tail = 0;
    uint64_t int_w[256];
    int int_id[256];

    auto pop_min = [&](int& out_id) -> uint64_t {
        bool has_leaf = (leaf_i < nl);
        bool has_int = (int_head < int_tail);
        if (has_leaf && (!has_int || leaves[leaf_i].w <= int_w[int_head])) {
            out_id = leaf_i;
            return leaves[leaf_i++].w;
        } else {
            out_id = int_id[int_head];
            return int_w[int_head++];
        }
    };

    int next_id = nl;
    for (int step = 0; step < nl - 1; ++step) {
        int a, b;
        uint64_t wa = pop_min(a);
        uint64_t wb = pop_min(b);
        int id = next_id++;
        parent[a] = static_cast<int16_t>(id);
        parent[b] = static_cast<int16_t>(id);
        int_w[int_tail] = wa + wb;
        int_id[int_tail] = id;
        int_tail++;
    }
    int root = next_id - 1;
    if (root < 0 || root >= 512) return;
    parent[root] = -1;

    uint8_t depth[512];
    depth[root] = 0;
    for (int i = root - 1; i >= nl; --i) {
        depth[i] = static_cast<uint8_t>(depth[parent[i]] + 1);
    }
    int max_len = 0;
    for (int i = 0; i < nl; ++i) {
        uint8_t d = static_cast<uint8_t>(depth[parent[i]] + 1);
        tbl.len[leaves[i].sym] = d;
        if (d > max_len) max_len = d;
    }

    if (max_len > HUFF_MAX_BITS) {
        uint32_t kraft = 0;
        for (int i = 0; i < nl; ++i) {
            int s = leaves[i].sym;
            if (tbl.len[s] > HUFF_MAX_BITS) tbl.len[s] = HUFF_MAX_BITS;
            kraft += 1u << (HUFF_MAX_BITS - tbl.len[s]);
        }
        constexpr uint32_t target = HUFF_TABLE_SIZE;
        while (kraft > target) {
            for (int i = 0; i < nl && kraft > target; ++i) {
                int s = leaves[i].sym;
                if (tbl.len[s] < HUFF_MAX_BITS) {
                    uint32_t old_w = 1u << (HUFF_MAX_BITS - tbl.len[s]);
                    tbl.len[s]++;
                    kraft -= old_w >> 1;
                }
            }
        }
        while (kraft < target) {
            bool changed = false;
            for (int i = nl - 1; i >= 0; --i) {
                int s = leaves[i].sym;
                if (tbl.len[s] > 1) {
                    uint32_t add_w = 1u << (HUFF_MAX_BITS - tbl.len[s]);
                    if (kraft + add_w <= target) {
                        tbl.len[s]--;
                        kraft += add_w;
                        changed = true;
                        break;
                    }
                }
            }
            if (!changed) break;
        }
    }

    uint32_t bl_count[HUFF_MAX_BITS + 1]{};
    for (int s = 0; s <= tbl.max_sym; ++s)
        if (tbl.len[s]) bl_count[tbl.len[s]]++;

    uint32_t next_code[HUFF_MAX_BITS + 1]{};
    uint32_t c = 0;
    for (int bits = 1; bits <= HUFF_MAX_BITS; ++bits) {
        c = (c + bl_count[bits - 1]) << 1;
        next_code[bits] = c;
    }

    for (int s = 0; s <= tbl.max_sym; ++s) {
        int l = tbl.len[s];
        if (l > 0) tbl.code[s] = static_cast<uint16_t>(next_code[l]++);
    }
}

inline void write_huff_header(const HuffEncTable& tbl, std::vector<uint8_t>& out) {
    out.push_back(static_cast<uint8_t>(tbl.max_sym));
    uint8_t nibs[512];
    int nn = 0;
    int i = 0;
    while (i <= tbl.max_sym) {
        if (tbl.len[i] == 0) {
            int run = 0;
            while (i + run <= tbl.max_sym && tbl.len[i + run] == 0) run++;
            i += run;
            while (run > 0) {
                if (run == 1) {
                    nibs[nn++] = 0;
                    run -= 1;
                } else if (run <= 17) {
                    nibs[nn++] = 12;
                    nibs[nn++] = static_cast<uint8_t>(run - 2);
                    run = 0;
                } else {
                    int chunk = std::min(run, 273);
                    int v = chunk - 18;
                    nibs[nn++] = 13;
                    nibs[nn++] = static_cast<uint8_t>(v & 0xF);
                    nibs[nn++] = static_cast<uint8_t>((v >> 4) & 0xF);
                    run -= chunk;
                }
            }
        } else {
            nibs[nn++] = tbl.len[i];
            i++;
        }
    }
    if (nn & 1) nibs[nn++] = 0;
    size_t old = out.size();
    out.resize(old + static_cast<size_t>(nn >> 1));
    uint8_t* dst = out.data() + old;
    for (int k = 0; k < nn; k += 2) {
        *dst++ = static_cast<uint8_t>(nibs[k] | (nibs[k + 1] << 4));
    }
}

struct HuffDecTable {
    alignas(64) uint16_t lut[HUFF_TABLE_SIZE];
};

static inline void fill_u16_fast(uint16_t* dst, size_t count, uint16_t val) {
#if VELO_HUFF_NEON
    if (count >= 8) {
        uint16x8_t v = vdupq_n_u16(val);
        size_t i = 0;
        do { vst1q_u16(dst + i, v); i += 8; } while (i < count);
        return;
    }
#elif VELO_HUFF_X86
  #if defined(__AVX2__)
    if (count >= 16) {
        __m256i v = _mm256_set1_epi16(static_cast<short>(val));
        size_t i = 0;
        do {
            _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + i), v);
            i += 16;
        } while (i < count);
        return;
    }
  #endif
  #if defined(__SSE2__)
    if (count >= 8) {
        __m128i v = _mm_set1_epi16(static_cast<short>(val));
        size_t i = 0;
        do {
            _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i), v);
            i += 8;
        } while (i < count);
        return;
    }
  #endif
#endif
    uint32_t v32 = static_cast<uint32_t>(val) | (static_cast<uint32_t>(val) << 16);
    if (count == 4) {
        store_u32(reinterpret_cast<uint8_t*>(dst), v32);
        store_u32(reinterpret_cast<uint8_t*>(dst + 2), v32);
    } else if (count == 2) {
        store_u32(reinterpret_cast<uint8_t*>(dst), v32);
    } else if (count == 1) {
        dst[0] = val;
    } else {
        for (size_t i = 0; i < count; ++i) dst[i] = val;
    }
}

inline bool read_huff_header_and_build(const uint8_t*& p, const uint8_t* end, HuffDecTable& dec) {
    if (__builtin_expect(p >= end, 0)) return false;
    int max_sym = *p++;
    uint8_t lens[256];
    uint32_t bl_count[HUFF_MAX_BITS + 1]{};

    int sym = 0;
    uint32_t nib_buf = 0;
    int has_nib = 0;
    auto get_nib = [&]() -> int {
        if (has_nib) { has_nib = 0; return static_cast<int>(nib_buf); }
        if (__builtin_expect(p >= end, 0)) return -1;
        uint8_t b = *p++;
        nib_buf = b >> 4;
        has_nib = 1;
        return b & 0xF;
    };

    while (sym <= max_sym) {
        int n = get_nib();
        if (__builtin_expect(n < 0, 0)) return false;
        if (__builtin_expect(n <= HUFF_MAX_BITS, 1)) {
            lens[sym++] = static_cast<uint8_t>(n);
            bl_count[n]++;
        } else if (n == 12) {
            int extra = get_nib();
            if (__builtin_expect(extra < 0, 0)) return false;
            int run = extra + 2;
            if (__builtin_expect(sym + run > max_sym + 1, 0)) return false;
            std::memset(lens + sym, 0, static_cast<size_t>(run));
            sym += run;
        } else if (n == 13) {
            int lo = get_nib();
            int hi = get_nib();
            if (__builtin_expect(lo < 0 || hi < 0, 0)) return false;
            int run = (lo | (hi << 4)) + 18;
            if (__builtin_expect(sym + run > max_sym + 1, 0)) return false;
            std::memset(lens + sym, 0, static_cast<size_t>(run));
            sym += run;
        } else {
            return false;
        }
    }

    uint32_t next_slot[HUFF_MAX_BITS + 1]{};
    uint32_t pos = 0;
    for (int bits = 1; bits <= HUFF_MAX_BITS; ++bits) {
        next_slot[bits] = pos;
        pos += bl_count[bits] << (HUFF_MAX_BITS - bits);
    }
    if (__builtin_expect(pos != HUFF_TABLE_SIZE, 0)) return false;

    uint16_t* __restrict lut = dec.lut;
    for (int s = 0; s <= max_sym; ++s) {
        int l = lens[s];
        if (l == 0) continue;
        size_t cnt = size_t(1) << (HUFF_MAX_BITS - l);
        uint32_t slot = next_slot[l];
        next_slot[l] = slot + static_cast<uint32_t>(cnt);
        uint16_t entry = static_cast<uint16_t>((l << 8) | s);
        fill_u16_fast(lut + slot, cnt, entry);
    }
    return true;
}

enum StreamMode : uint8_t {
    STREAM_RAW = 0,
    STREAM_RLE = 1,
    STREAM_HUFF8 = 2,
    STREAM_HUFF1 = 3,
};

// Branchless 4-symbols-per-store MSB bitstream encoder
static inline size_t encode_strided_msb(const uint8_t* __restrict src, size_t n, size_t start, size_t stride,
                                        const HuffEncTable& tbl, uint8_t* __restrict out_buf) {
    uint8_t* __restrict op = out_buf;
    const uint8_t* __restrict len = tbl.len;
    const uint16_t* __restrict code = tbl.code;
    uint64_t bitbuf = 0;
    int bitcnt = 0;
    size_t i = start;
    const size_t s2 = stride * 2;
    const size_t s3 = stride * 3;
    const size_t s4 = stride * 4;

    while (i + s3 < n) {
        uint8_t c0 = src[i];
        uint8_t c1 = src[i + stride];
        uint8_t c2 = src[i + s2];
        uint8_t c3 = src[i + s3];
        int l0 = len[c0]; bitbuf = (bitbuf << l0) | code[c0]; bitcnt += l0;
        int l1 = len[c1]; bitbuf = (bitbuf << l1) | code[c1]; bitcnt += l1;
        int l2 = len[c2]; bitbuf = (bitbuf << l2) | code[c2]; bitcnt += l2;
        int l3 = len[c3]; bitbuf = (bitbuf << l3) | code[c3]; bitcnt += l3;
        store_u64(op, __builtin_bswap64(bitbuf << (64 - bitcnt)));
        op += bitcnt >> 3;
        bitcnt &= 7;
        i += s4;
    }
    for (; i < n; i += stride) {
        uint8_t s = src[i];
        int l = len[s];
        bitbuf = (bitbuf << l) | code[s];
        bitcnt += l;
        if (bitcnt >= 32) {
            bitcnt -= 32;
            store_u32(op, __builtin_bswap32(static_cast<uint32_t>(bitbuf >> bitcnt)));
            op += 4;
        }
    }
    while (bitcnt >= 8) {
        bitcnt -= 8;
        *op++ = static_cast<uint8_t>((bitbuf >> bitcnt) & 0xFF);
    }
    if (bitcnt > 0) {
        *op++ = static_cast<uint8_t>((bitbuf << (8 - bitcnt)) & 0xFF);
    }
    return static_cast<size_t>(op - out_buf);
}

struct HuffEncScratch {
    std::vector<uint8_t> sbuf[8];
    HuffEncScratch() {
        for (int k = 0; k < 8; ++k) sbuf[k].reserve(32768 + 64);
    }
};
static thread_local HuffEncScratch g_huff_enc_scratch;

// Zero-copy direct-to-`out` stream encoder (reverts `out` if RAW is smaller!)
inline StreamMode encode_stream(const uint8_t* data, size_t n, std::vector<uint8_t>& out,
                                size_t min_huff_n = 96) {
    if (n == 0) return STREAM_RAW;

    uint32_t freq[256];
    fast_histogram(data, n, freq);

    int unique = 0;
    uint8_t only = 0;
    for (int s = 0; s < 256; ++s) {
        if (freq[s]) { unique++; only = static_cast<uint8_t>(s); }
    }
    if (unique == 1) {
        out.push_back(only);
        return STREAM_RLE;
    }
    if (n < min_huff_n) {
        out.insert(out.end(), data, data + n);
        return STREAM_RAW;
    }

    HuffEncTable tbl;
    build_huff_enc(freq, tbl);

    uint64_t total_bits = 0;
    for (int s = 0; s <= tbl.max_sym; ++s) total_bits += static_cast<uint64_t>(freq[s]) * tbl.len[s];
    if ((total_bits >> 3) + 64 >= n && n < 256) {
        out.insert(out.end(), data, data + n);
        return STREAM_RAW;
    }

    auto& sc = g_huff_enc_scratch;
    size_t saved_pos = out.size();
    write_huff_header(tbl, out);

    if (n >= 512) {
        size_t max_each = (n >> 3) * 2 + 48;
        size_t sz[8];
        size_t sum_sz = 0;
        for (int k = 0; k < 8; ++k) {
            if (sc.sbuf[k].size() < max_each) sc.sbuf[k].resize(max_each);
            sz[k] = encode_strided_msb(data, n, static_cast<size_t>(k), 8, tbl, sc.sbuf[k].data());
            write_varint(out, static_cast<uint32_t>(sz[k]));
            sum_sz += sz[k];
        }
        size_t total_written = (out.size() - saved_pos) + sum_sz;
        if (total_written + 24 >= n) {
            out.resize(saved_pos);
            out.insert(out.end(), data, data + n);
            return STREAM_RAW;
        }
        size_t dst_off = out.size();
        out.resize(dst_off + sum_sz);
        uint8_t* dp = out.data() + dst_off;
        for (int k = 0; k < 8; ++k) {
            std::memcpy(dp, sc.sbuf[k].data(), sz[k]);
            dp += sz[k];
        }
        return STREAM_HUFF8;
    } else {
        size_t cap = n * 2 + 32;
        if (sc.sbuf[0].size() < cap) sc.sbuf[0].resize(cap);
        size_t sz0 = encode_strided_msb(data, n, 0, 1, tbl, sc.sbuf[0].data());
        write_varint(out, static_cast<uint32_t>(sz0));
        if ((out.size() - saved_pos) + sz0 + 16 >= n) {
            out.resize(saved_pos);
            out.insert(out.end(), data, data + n);
            return STREAM_RAW;
        }
        out.insert(out.end(), sc.sbuf[0].data(), sc.sbuf[0].data() + sz0);
        return STREAM_HUFF1;
    }
}

static inline bool decode_strided_tail_msb(const uint8_t* p, const uint8_t* pe, uint64_t bo,
                                           uint8_t* dst, size_t n, size_t start, size_t stride,
                                           const uint16_t* lut) {
    for (size_t i = start; i < n; i += stride) {
        const uint8_t* cur = p + (bo >> 3);
        if (cur >= pe) return false;
        uint64_t raw = 0;
        size_t rem = static_cast<size_t>(pe - cur);
        if (rem >= 8) {
            raw = load_be64(cur);
        } else {
            uint8_t buf[8]{};
            std::memcpy(buf, cur, rem);
            raw = load_be64(buf);
        }
        uint64_t b = raw << (bo & 7);
        uint32_t e = lut[b >> HUFF_SHIFT_10];
        dst[i] = static_cast<uint8_t>(e);
        bo += e >> 8;
        if ((bo >> 3) > static_cast<size_t>(pe - p) ||
            ((bo >> 3) == static_cast<size_t>(pe - p) && (bo & 7) > 0)) {
            return false;
        }
    }
    return true;
}

#if VELO_HUFF_X86
// x86_64 has 16 GP registers (vs 31 on ARM64). Keeping each 4-stream half in a
// dedicated `noinline` function prevents the register allocator from spilling across
// all 8 streams, decodes 5 symbols per 64-bit refill (5*10 + 7 = 57 <= 64 bits),
// and emits ONE 32-bit store per 4 symbols (avoiding 4-byte store-buffer saturation).
// 100% bitstream-identical to VL08.
static __attribute__((noinline)) void huff4_5sym_x86(
    const uint16_t* __restrict lut, size_t iters,
    const uint8_t* p0, const uint8_t* p1,
    const uint8_t* p2, const uint8_t* p3,
    uint64_t* bo, uint8_t* __restrict out) {
    uint64_t o0 = bo[0], o1 = bo[1], o2 = bo[2], o3 = bo[3];
    for (size_t k = 0; k < iters; ++k) {
        uint64_t b0 = load_be64(p0 + (o0 >> 3)) << (o0 & 7);
        uint64_t b1 = load_be64(p1 + (o1 >> 3)) << (o1 & 7);
        uint64_t b2 = load_be64(p2 + (o2 >> 3)) << (o2 & 7);
        uint64_t b3 = load_be64(p3 + (o3 >> 3)) << (o3 & 7);

        #define VELO_H4_STEP(off) do { \
            uint32_t e0 = lut[b0 >> HUFF_SHIFT_10]; uint32_t l0 = e0 >> 8; b0 <<= l0; o0 += l0; \
            uint32_t e1 = lut[b1 >> HUFF_SHIFT_10]; uint32_t l1 = e1 >> 8; b1 <<= l1; o1 += l1; \
            uint32_t e2 = lut[b2 >> HUFF_SHIFT_10]; uint32_t l2 = e2 >> 8; b2 <<= l2; o2 += l2; \
            uint32_t e3 = lut[b3 >> HUFF_SHIFT_10]; uint32_t l3 = e3 >> 8; b3 <<= l3; o3 += l3; \
            uint32_t pk = (e0 & 0xFFu) | ((e1 & 0xFFu) << 8) | ((e2 & 0xFFu) << 16) | ((e3 & 0xFFu) << 24); \
            store_u32(out + (off), pk); \
        } while (0)

        VELO_H4_STEP(0);
        VELO_H4_STEP(8);
        VELO_H4_STEP(16);
        VELO_H4_STEP(24);
        VELO_H4_STEP(32);
        #undef VELO_H4_STEP
        out += 40;
    }
    bo[0] = o0; bo[1] = o1; bo[2] = o2; bo[3] = o3;
}

static inline void huff8_interleaved_kernel_x86(
    const uint16_t* __restrict lut, size_t iters,
    const uint8_t* __restrict p0, const uint8_t* __restrict p1,
    const uint8_t* __restrict p2, const uint8_t* __restrict p3,
    const uint8_t* __restrict p4, const uint8_t* __restrict p5,
    const uint8_t* __restrict p6, const uint8_t* __restrict p7,
    uint64_t bo[8], uint8_t* __restrict out) {
    // Tile at 256 iters (10 KiB output) so both passes stay hot in L1d cache!
    while (iters > 0) {
        size_t tile = (iters > 256) ? 256 : iters;
        huff4_5sym_x86(lut, tile, p0, p1, p2, p3, bo, out);
        huff4_5sym_x86(lut, tile, p4, p5, p6, p7, bo + 4, out + 4);
        out += tile * 40;
        iters -= tile;
    }
}
#else
static __attribute__((noinline)) void huff8_interleaved_kernel(
    const uint16_t* __restrict lut, size_t iters,
    const uint8_t* __restrict p0, const uint8_t* __restrict p1,
    const uint8_t* __restrict p2, const uint8_t* __restrict p3,
    const uint8_t* __restrict p4, const uint8_t* __restrict p5,
    const uint8_t* __restrict p6, const uint8_t* __restrict p7,
    uint64_t bo[8], uint8_t* __restrict out) {
    uint64_t bo0 = bo[0], bo1 = bo[1], bo2 = bo[2], bo3 = bo[3];
    uint64_t bo4 = bo[4], bo5 = bo[5], bo6 = bo[6], bo7 = bo[7];

    for (size_t k = 0; k < iters; ++k) {
        uint64_t b0 = load_be64(p0 + (bo0 >> 3)) << (bo0 & 7);
        uint64_t b1 = load_be64(p1 + (bo1 >> 3)) << (bo1 & 7);
        uint64_t b2 = load_be64(p2 + (bo2 >> 3)) << (bo2 & 7);
        uint64_t b3 = load_be64(p3 + (bo3 >> 3)) << (bo3 & 7);
        uint64_t b4 = load_be64(p4 + (bo4 >> 3)) << (bo4 & 7);
        uint64_t b5 = load_be64(p5 + (bo5 >> 3)) << (bo5 & 7);
        uint64_t b6 = load_be64(p6 + (bo6 >> 3)) << (bo6 & 7);
        uint64_t b7 = load_be64(p7 + (bo7 >> 3)) << (bo7 & 7);

        for (int u = 0; u < 4; ++u) {
            uint32_t e0 = lut[b0 >> HUFF_SHIFT_10]; uint32_t l0 = e0 >> 8; b0 <<= l0; bo0 += l0;
            uint32_t e1 = lut[b1 >> HUFF_SHIFT_10]; uint32_t l1 = e1 >> 8; b1 <<= l1; bo1 += l1;
            uint32_t e2 = lut[b2 >> HUFF_SHIFT_10]; uint32_t l2 = e2 >> 8; b2 <<= l2; bo2 += l2;
            uint32_t e3 = lut[b3 >> HUFF_SHIFT_10]; uint32_t l3 = e3 >> 8; b3 <<= l3; bo3 += l3;
            uint32_t e4 = lut[b4 >> HUFF_SHIFT_10]; uint32_t l4 = e4 >> 8; b4 <<= l4; bo4 += l4;
            uint32_t e5 = lut[b5 >> HUFF_SHIFT_10]; uint32_t l5 = e5 >> 8; b5 <<= l5; bo5 += l5;
            uint32_t e6 = lut[b6 >> HUFF_SHIFT_10]; uint32_t l6 = e6 >> 8; b6 <<= l6; bo6 += l6;
            uint32_t e7 = lut[b7 >> HUFF_SHIFT_10]; uint32_t l7 = e7 >> 8; b7 <<= l7; bo7 += l7;
            out[0] = static_cast<uint8_t>(e0);
            out[1] = static_cast<uint8_t>(e1);
            out[2] = static_cast<uint8_t>(e2);
            out[3] = static_cast<uint8_t>(e3);
            out[4] = static_cast<uint8_t>(e4);
            out[5] = static_cast<uint8_t>(e5);
            out[6] = static_cast<uint8_t>(e6);
            out[7] = static_cast<uint8_t>(e7);
            out += 8;
        }
    }
    bo[0] = bo0; bo[1] = bo1; bo[2] = bo2; bo[3] = bo3;
    bo[4] = bo4; bo[5] = bo5; bo[6] = bo6; bo[7] = bo7;
}
#endif

inline bool decode_stream(StreamMode mode, const uint8_t*& src, const uint8_t* src_end,
                          uint8_t* dst, size_t n, HuffDecTable& dec) {
    if (n == 0) return true;
    if (mode == STREAM_RAW) {
        if (static_cast<size_t>(src_end - src) < n) return false;
        std::memcpy(dst, src, n);
        src += n;
        return true;
    }
    if (mode == STREAM_RLE) {
        if (src >= src_end) return false;
        std::memset(dst, *src++, n);
        return true;
    }
    if (mode == STREAM_HUFF1) {
        if (!read_huff_header_and_build(src, src_end, dec)) return false;
        uint32_t sz0 = 0;
        if (!read_varint(src, src_end, sz0) || sz0 > static_cast<size_t>(src_end - src)) return false;
        const uint8_t* p0 = src;
        src += sz0;
        return decode_strided_tail_msb(p0, p0 + sz0, 0, dst, n, 0, 1, dec.lut);
    }
    if (mode != STREAM_HUFF8) return false;

    if (!read_huff_header_and_build(src, src_end, dec)) return false;

    uint32_t sz[8];
    uint64_t total_sz = 0;
    for (int k = 0; k < 8; ++k) {
        if (!read_varint(src, src_end, sz[k])) return false;
        total_sz += sz[k];
    }
    if (total_sz > static_cast<uint64_t>(src_end - src)) return false;

    const uint8_t* p[8];
    const uint8_t* pe[8];
    const uint8_t* cur = src;
    for (int k = 0; k < 8; ++k) {
        p[k] = cur;
        cur += sz[k];
        pe[k] = cur;
    }
    src = cur;

    uint64_t bo[8]{};
    size_t done = 0;
    const uint8_t* safe_buf = (total_sz >= 8) ? (pe[7] - 8) : p[0];

    for (;;) {
#if VELO_HUFF_X86
        if (done + 40 > n) break;
        size_t iters = (n - done) / 40;
        for (int k = 0; k < 8; ++k) {
            const uint8_t* pk = p[k] + (bo[k] >> 3);
            uint64_t stream_bits = static_cast<uint64_t>(sz[k]) * 8;
            if (pk > safe_buf || bo[k] + 50 > stream_bits) { iters = 0; break; }
            uint64_t avail_stream = stream_bits - bo[k];
            uint64_t avail_buf = static_cast<uint64_t>(safe_buf - pk) * 8 + 50;
            size_t rk = static_cast<size_t>(std::min(avail_stream, avail_buf) / 50);
            if (rk < iters) iters = rk;
        }
        if (iters == 0) break;
        huff8_interleaved_kernel_x86(dec.lut, iters, p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7],
                                     bo, dst + done);
        done += iters * 40;
#else
        if (done + 32 > n) break;
        size_t iters = (n - done) >> 5;
        for (int k = 0; k < 8; ++k) {
            const uint8_t* pk = p[k] + (bo[k] >> 3);
            const uint8_t* lim = std::min(safe_buf, (sz[k] >= 6) ? (pe[k] - 6) : p[k]);
            if (k == 7) lim = std::min(safe_buf, (sz[7] >= 8) ? (pe[7] - 8) : p[7]);
            if (pk > lim) { iters = 0; break; }
            size_t rk = (static_cast<size_t>(lim - pk) / 5) + 1;
            if (rk < iters) iters = rk;
        }
        if (iters == 0) break;
        huff8_interleaved_kernel(dec.lut, iters, p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7],
                                 bo, dst + done);
        done += iters << 5;
#endif
    }

    for (int k = 0; k < 8; ++k) {
        if (!decode_strided_tail_msb(p[k], pe[k], bo[k], dst, n, done + static_cast<size_t>(k), 8, dec.lut)) {
            return false;
        }
    }
    return true;
}

}  // namespace velo
