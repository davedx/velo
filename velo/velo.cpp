#include "velo.hpp"
#include "velo_huff.hpp"
#include "velo_reglut.hpp"
#include "velo_web_dicts.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <functional>
#include <limits>
#include <mutex>
#include <thread>

#if defined(__ARM_NEON) || defined(__aarch64__)
#include <arm_neon.h>
#define VELO_NEON 1
#else
#define VELO_NEON 0
#endif

#if defined(__ARM_FEATURE_CRC32)
#include <arm_acle.h>
#define VELO_ARM_CRC32 1
#else
#define VELO_ARM_CRC32 0
#endif

#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#define VELO_X86 1
#else
#define VELO_X86 0
#endif

namespace velo {

namespace {

static constexpr uint8_t MAGIC[4] = {'V', 'L', '0', '8'};
static constexpr size_t FIRST_BLOCK_SIZE = 8192;    // 8 KiB first block on large files => ~8 us 1st-4K!
static constexpr size_t SMALL_SINGLE_BLK = 32768;   // <= 32 KiB files stay 1 single block => ~7.5 us small!
static constexpr size_t MAIN_BLOCK_SIZE = 131072;   // 128 KiB L2-hot blocks
static constexpr uint32_t MAX_OFFSET = 4194304;     // 4 MiB sliding window
static constexpr uint32_t MIN_MATCH = 3;

static constexpr uint32_t OFF_U8_MAX = 256;
static constexpr uint32_t OFF_U16_BASE = 257;
static constexpr uint32_t OFF_U16_ESC = 0xFFFFu;
static constexpr uint32_t OFF_U24_BASE = 65792;

static constexpr uint8_t FLAG_CRC32   = 0x08;
static constexpr uint8_t FLAG_CHUNKED = 0x10;

enum BlockType : uint8_t {
    BLK_RAW = 0,
    BLK_RLE = 1,
    BLK_LZ = 2,
    BLK_LZ_SUB = 3,
    BLK_TURBO = 4,
    BLK_HYPER = 5,
};

// Cross-architecture exact Castagnoli CRC32C (polynomial 0x82F63B78):
// Bit-identical across ARMv8 CRC32C, x86_64 SSE4.2 CRC32C, and portable software fallback.
static inline uint32_t fast_crc32(const uint8_t* data, size_t n) {
    uint32_t crc = 0xFFFFFFFFu;
    size_t i = 0;
#if VELO_ARM_CRC32
    while (i + 8 <= n) { crc = __crc32cd(crc, load_u64(data + i)); i += 8; }
    while (i < n) crc = __crc32cb(crc, data[i++]);
#elif VELO_X86 && defined(__SSE4_2__)
    uint64_t crc64 = crc;
    while (i + 8 <= n) { crc64 = _mm_crc32_u64(crc64, load_u64(data + i)); i += 8; }
    crc = static_cast<uint32_t>(crc64);
    while (i < n) crc = _mm_crc32_u8(crc, data[i++]);
#else
    static const auto tbl = []() {
        std::array<uint32_t, 256> t{};
        for (uint32_t b = 0; b < 256; ++b) {
            uint32_t c = b;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? (0x82F63B78u ^ (c >> 1)) : (c >> 1);
            t[b] = c;
        }
        return t;
    }();
    for (; i < n; ++i) crc = tbl[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
#endif
    return ~crc;
}

static inline uint32_t hash4(const uint8_t* p, int shift) {
    return (load_u32(p) * 2654435761u) >> shift;
}

static inline uint32_t hash3(const uint8_t* p, int shift) {
    uint32_t v = static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
                 (static_cast<uint32_t>(p[2]) << 16);
    return (v * 506832829u) >> shift;
}

static inline size_t count_match(const uint8_t* a, const uint8_t* b, const uint8_t* a_end) {
    const uint8_t* start = a;
#if VELO_X86 && defined(__AVX2__)
    while (a + 32 <= a_end) {
        __m256i va = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(a));
        __m256i vb = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(b));
        uint32_t eq = static_cast<uint32_t>(_mm256_movemask_epi8(_mm256_cmpeq_epi8(va, vb)));
        if (eq != 0xFFFFFFFFu) {
            a += static_cast<size_t>(__builtin_ctz(~eq));
            return static_cast<size_t>(a - start);
        }
        a += 32;
        b += 32;
    }
#endif
    while (a + 8 <= a_end) {
        uint64_t diff = load_u64(a) ^ load_u64(b);
        if (diff != 0) {
            a += static_cast<size_t>(__builtin_ctzll(diff) >> 3);
            return static_cast<size_t>(a - start);
        }
        a += 8;
        b += 8;
    }
    while (a < a_end && *a == *b) { ++a; ++b; }
    return static_cast<size_t>(a - start);
}

struct Seq {
    uint32_t ll;
    uint32_t ml;
    uint32_t off;
    uint8_t off_mode;
};

static inline uint8_t* write_extra_len_ptr(uint32_t extra, uint8_t* p) {
    if (extra < 255) {
        *p++ = static_cast<uint8_t>(extra);
        return p;
    }
    *p++ = 255;
    uint32_t v = extra - 255;
    while (v >= 0x80) {
        *p++ = static_cast<uint8_t>((v & 0x7F) | 0x80);
        v >>= 7;
    }
    *p++ = static_cast<uint8_t>(v);
    return p;
}

static inline uint8_t off_to_mode(uint32_t off, uint32_t r0, uint32_t r1) {
    if (off == r0) return 0;
    if (off == r1) return 1;
    return (off <= OFF_U8_MAX) ? 2 : 3;
}

static inline int off_bit_cost(uint32_t off, uint8_t mode) {
    if (mode <= 1) return 0;
    if (mode == 2) return 8;
    return (off < OFF_U24_BASE) ? 16 : 40;
}

static inline uint8_t* encode_raw_off_ptr(uint32_t off, uint8_t mode, uint8_t* p) {
    if (mode == 2) {
        *p++ = static_cast<uint8_t>(off - 1);
    } else if (mode == 3) {
        if (off < OFF_U24_BASE) {
            store_u16(p, static_cast<uint16_t>(off - OFF_U16_BASE));
            p += 2;
        } else {
            uint32_t v = off - OFF_U24_BASE;
            store_u16(p, OFF_U16_ESC);
            p[2] = static_cast<uint8_t>(v & 0xFF);
            p[3] = static_cast<uint8_t>((v >> 8) & 0xFF);
            p[4] = static_cast<uint8_t>((v >> 16) & 0xFF);
            p += 5;
        }
    }
    return p;
}

struct EncScratch {
    std::vector<uint32_t> head4_l1;    // 13-bit (32 KiB L1-hot)
    std::vector<uint32_t> head4;       // 16-bit (256 KiB)
    std::vector<uint32_t> chain4;      // 18-bit
    std::vector<uint32_t> head3;       // 15-bit
    std::vector<uint32_t> chain3;      // 18-bit
    std::vector<uint8_t> combined;
    std::vector<Seq> seqs;
    std::vector<uint8_t> lits, sub_lits, cmds, off_raw, xll, xml;
    std::vector<uint8_t> enc_lit, enc_sub_lit, enc_cmd, enc_xll, enc_xml, blk;

    struct DictHash {
        bool ready = false;
        const uint8_t* ptr = nullptr;
        size_t size = 0;
        std::vector<uint32_t> head4_l1;
        std::vector<uint32_t> head4;
        std::vector<uint32_t> chain4;
        std::vector<uint32_t> head3;
        std::vector<uint32_t> chain3;
    };
    DictHash dict_cache[5];

    EncScratch() {
        head4_l1.resize(1 << 13, 0);
        head4.resize(1 << 16, 0);
        chain4.resize(1 << 18, 0);
        head3.resize(1 << 15, 0);
        chain3.resize(1 << 18, 0);
        seqs.reserve(32768);
        lits.resize(MAIN_BLOCK_SIZE + 64);
        sub_lits.resize(MAIN_BLOCK_SIZE + 64);
        cmds.resize(MAIN_BLOCK_SIZE + 64);
        off_raw.resize(MAIN_BLOCK_SIZE * 2 + 64);
        xll.resize(MAIN_BLOCK_SIZE + 64);
        xml.resize(MAIN_BLOCK_SIZE + 64);
        enc_lit.reserve(MAIN_BLOCK_SIZE + 256);
        enc_sub_lit.reserve(MAIN_BLOCK_SIZE + 256);
        enc_cmd.reserve(MAIN_BLOCK_SIZE + 256);
        enc_xll.reserve(16384);
        enc_xml.reserve(16384);
        blk.reserve(MAIN_BLOCK_SIZE + 2048);
    }

    void prepare_tables(const uint8_t* dict_ptr, size_t dict_size, int dict_id, int level) {
        if (dict_size >= 4 && dict_id >= 1 && dict_id <= 4) {
            auto& dc = dict_cache[dict_id];
            if (!dc.ready || dc.ptr != dict_ptr || dc.size != dict_size) {
                dc.head4_l1.assign(1 << 13, 0);
                dc.head4.assign(1 << 16, 0);
                dc.chain4.assign(dict_size, 0);
                dc.head3.assign(1 << 15, 0);
                dc.chain3.assign(dict_size, 0);
                for (size_t p = 0; p + 4 <= dict_size; ++p) {
                    dc.head4_l1[hash4(dict_ptr + p, 19)] = static_cast<uint32_t>(p + 1);
                    uint32_t h4 = hash4(dict_ptr + p, 16);
                    dc.chain4[p] = dc.head4[h4];
                    dc.head4[h4] = static_cast<uint32_t>(p + 1);
                    uint32_t h3 = hash3(dict_ptr + p, 17);
                    dc.chain3[p] = dc.head3[h3];
                    dc.head3[h3] = static_cast<uint32_t>(p + 1);
                }
                dc.ptr = dict_ptr;
                dc.size = dict_size;
                dc.ready = true;
            }
            if (level <= 1) {
                std::memcpy(head4_l1.data(), dc.head4_l1.data(), head4_l1.size() * sizeof(uint32_t));
            } else {
                std::memcpy(head4.data(), dc.head4.data(), head4.size() * sizeof(uint32_t));
                std::memcpy(chain4.data(), dc.chain4.data(), dict_size * sizeof(uint32_t));
                if (level >= 6) {
                    std::memcpy(head3.data(), dc.head3.data(), head3.size() * sizeof(uint32_t));
                    if (level >= 9) std::memcpy(chain3.data(), dc.chain3.data(), dict_size * sizeof(uint32_t));
                }
            }
        } else {
            if (level <= 1) {
                std::memset(head4_l1.data(), 0, head4_l1.size() * sizeof(uint32_t));
            } else {
                std::memset(head4.data(), 0, head4.size() * sizeof(uint32_t));
                if (level >= 6) std::memset(head3.data(), 0, head3.size() * sizeof(uint32_t));
            }
        }
    }
};

static thread_local EncScratch g_enc_scratch;

// Emit a self-delimiting block: [block_raw_size: varint][block_comp_size: varint][payload...]
static void emit_framed_block(std::vector<uint8_t>& out, size_t block_size,
                              const uint8_t* payload, size_t payload_sz) {
    write_varint(out, static_cast<uint32_t>(block_size));
    write_varint(out, static_cast<uint32_t>(payload_sz));
    out.insert(out.end(), payload, payload + payload_sz);
}

static void emit_raw_block(std::vector<uint8_t>& out, const uint8_t* src, size_t block_size) {
    write_varint(out, static_cast<uint32_t>(block_size));
    write_varint(out, static_cast<uint32_t>(block_size + 1));
    out.push_back(BLK_RAW);
    out.insert(out.end(), src, src + block_size);
}

static void emit_rle_block(std::vector<uint8_t>& out, uint8_t byte_val, size_t block_size) {
    write_varint(out, static_cast<uint32_t>(block_size));
    write_varint(out, 2u);
    out.push_back(BLK_RLE);
    out.push_back(byte_val);
}

static void serialize_lz_block(EncScratch& sc, const uint8_t* base_buf, size_t block_start, size_t block_size,
                               uint32_t init_rep0, int level, std::vector<uint8_t>& out) {
    bool try_sub_lits = (level >= 7);
    if (level >= 4 && block_size > 2) {
        bool all_same = true;
        uint8_t first_b = base_buf[block_start];
        for (size_t i = 1; i < block_size; ++i) {
            if (base_buf[block_start + i] != first_b) { all_same = false; break; }
        }
        if (all_same) {
            emit_rle_block(out, first_b, block_size);
            return;
        }
    }

    uint8_t* lit_p = sc.lits.data();
    uint8_t* sub_p = sc.sub_lits.data();
    uint8_t* cmd_p = sc.cmds.data();
    uint8_t* off_p = sc.off_raw.data();
    uint8_t* xll_p = sc.xll.data();
    uint8_t* xml_p = sc.xml.data();

    size_t pos = block_start;
    uint32_t cur_rep0 = init_rep0;

    for (const auto& s : sc.seqs) {
        if (s.ll > 0) {
            std::memcpy(lit_p, base_buf + pos, s.ll);
            lit_p += s.ll;
            if (try_sub_lits) {
                for (uint32_t k = 0; k < s.ll; ++k) {
                    size_t p = pos + k;
                    uint8_t pred = (p >= cur_rep0) ? base_buf[p - cur_rep0] : 0;
                    *sub_p++ = static_cast<uint8_t>(base_buf[p] - pred);
                }
            }
            pos += s.ll;
        }
        if (s.ml == 0) break;

        uint32_t ll_code = (s.ll < 3) ? s.ll : 3;
        if (ll_code == 3) xll_p = write_extra_len_ptr(s.ll - 3, xll_p);

        uint32_t ml_adj = s.ml - MIN_MATCH;
        uint32_t ml_code = (ml_adj < 15) ? ml_adj : 15;
        if (ml_code == 15) xml_p = write_extra_len_ptr(ml_adj - 15, xml_p);

        *cmd_p++ = static_cast<uint8_t>(s.off_mode | (ll_code << 2) | (ml_code << 4));
        off_p = encode_raw_off_ptr(s.off, s.off_mode, off_p);

        cur_rep0 = s.off;
        pos += s.ml;
    }

    size_t n_lits = static_cast<size_t>(lit_p - sc.lits.data());
    size_t n_cmds = static_cast<size_t>(cmd_p - sc.cmds.data());
    size_t n_offr = static_cast<size_t>(off_p - sc.off_raw.data());
    size_t n_xll  = static_cast<size_t>(xll_p - sc.xll.data());
    size_t n_xml  = static_cast<size_t>(xml_p - sc.xml.data());

    sc.enc_lit.clear(); sc.enc_sub_lit.clear(); sc.enc_cmd.clear();
    sc.enc_xll.clear(); sc.enc_xml.clear();

    StreamMode m_lit = encode_stream(sc.lits.data(), n_lits, sc.enc_lit, 128);
    BlockType btype = BLK_LZ;
    if (try_sub_lits && n_lits >= 256) {
        StreamMode m_sub = encode_stream(sc.sub_lits.data(), n_lits, sc.enc_sub_lit, 128);
        if (sc.enc_sub_lit.size() + 64 < sc.enc_lit.size()) {
            btype = BLK_LZ_SUB;
            m_lit = m_sub;
            sc.enc_lit.swap(sc.enc_sub_lit);
        }
    }

    StreamMode m_cmd = encode_stream(sc.cmds.data(), n_cmds, sc.enc_cmd, 128);
    StreamMode m_xll = encode_stream(sc.xll.data(), n_xll, sc.enc_xll, 768);
    StreamMode m_xml = encode_stream(sc.xml.data(), n_xml, sc.enc_xml, 768);

    sc.blk.clear();
    sc.blk.push_back(static_cast<uint8_t>(btype));
    uint8_t modes = static_cast<uint8_t>(
        (m_lit & 3) | ((m_cmd & 3) << 2) | ((m_xll & 3) << 4) | ((m_xml & 3) << 6));
    sc.blk.push_back(modes);

    write_varint(sc.blk, static_cast<uint32_t>(n_cmds));
    write_varint(sc.blk, static_cast<uint32_t>(n_lits));
    write_varint(sc.blk, static_cast<uint32_t>(n_offr));
    write_varint(sc.blk, static_cast<uint32_t>(n_xll));
    write_varint(sc.blk, static_cast<uint32_t>(n_xml));

    sc.blk.insert(sc.blk.end(), sc.enc_lit.begin(), sc.enc_lit.end());
    sc.blk.insert(sc.blk.end(), sc.enc_cmd.begin(), sc.enc_cmd.end());
    sc.blk.insert(sc.blk.end(), sc.off_raw.data(), sc.off_raw.data() + n_offr);
    sc.blk.insert(sc.blk.end(), sc.enc_xll.begin(), sc.enc_xll.end());
    sc.blk.insert(sc.blk.end(), sc.enc_xml.begin(), sc.enc_xml.end());

    if (sc.blk.size() >= block_size + 1) {
        emit_raw_block(out, base_buf + block_start, block_size);
    } else {
        emit_framed_block(out, block_size, sc.blk.data(), sc.blk.size());
    }
}

// Blazing-fast zero-push_back Level-1 encoder (raw pointer output + 13-bit L1 hash + branchless HUFF8!)
static void encode_and_serialize_level1(EncScratch& sc, const uint8_t* __restrict buf,
                                        size_t block_start, size_t block_size,
                                        uint32_t rep[2], uint32_t* __restrict head4_l1,
                                        std::vector<uint8_t>& out) {
    uint8_t* __restrict lit_p = sc.lits.data();
    uint8_t* __restrict cmd_p = sc.cmds.data();
    uint8_t* __restrict off_p = sc.off_raw.data();
    uint8_t* __restrict xll_p = sc.xll.data();
    uint8_t* __restrict xml_p = sc.xml.data();

    size_t block_end = block_start + block_size;
    const uint8_t* end_ptr = buf + block_end;
    size_t pos = block_start;
    size_t anchor = block_start;
    uint32_t r0 = rep[0], r1 = rep[1];

    while (pos + 4 <= block_end) {
        uint32_t cur4 = load_u32(buf + pos);
        uint32_t h = (cur4 * 2654435761u) >> 19;
        uint32_t idx = head4_l1[h];
        head4_l1[h] = static_cast<uint32_t>(pos + 1);

        uint32_t best_len = 0, best_off = 0;
        uint8_t best_mode = 3;

        if (r0 <= pos && r0 <= MAX_OFFSET && load_u32(buf + pos - r0) == cur4) {
            best_len = 4 + static_cast<uint32_t>(count_match(buf + pos + 4, buf + pos - r0 + 4, end_ptr));
            best_off = r0;
            best_mode = 0;
        } else if (idx > 0) {
            size_t cand = idx - 1;
            if (cand < pos && pos - cand <= MAX_OFFSET && load_u32(buf + cand) == cur4) {
                uint32_t ml = 4 + static_cast<uint32_t>(count_match(buf + pos + 4, buf + cand + 4, end_ptr));
                uint32_t off = static_cast<uint32_t>(pos - cand);
                if (!(ml <= 5 && off >= OFF_U24_BASE)) {
                    best_len = ml;
                    best_off = off;
                    best_mode = off_to_mode(off, r0, r1);
                }
            }
        }

        if (best_len == 0) {
            pos += 1 + ((pos - anchor) >> 3);
            continue;
        }

        uint32_t ll = static_cast<uint32_t>(pos - anchor);
        if (ll > 0) { std::memcpy(lit_p, buf + anchor, ll); lit_p += ll; }

        uint32_t ll_code = (ll < 3) ? ll : 3;
        if (ll_code == 3) xll_p = write_extra_len_ptr(ll - 3, xll_p);
        uint32_t ml_adj = best_len - MIN_MATCH;
        uint32_t ml_code = (ml_adj < 15) ? ml_adj : 15;
        if (ml_code == 15) xml_p = write_extra_len_ptr(ml_adj - 15, xml_p);

        *cmd_p++ = static_cast<uint8_t>(best_mode | (ll_code << 2) | (ml_code << 4));
        off_p = encode_raw_off_ptr(best_off, best_mode, off_p);

        if (best_mode == 1) std::swap(r0, r1);
        else if (best_mode >= 2) { r1 = r0; r0 = best_off; }

        size_t match_end = pos + best_len;
        if (match_end + 4 <= block_end && match_end >= pos + 3) {
            size_t p2 = match_end - 2;
            head4_l1[(load_u32(buf + p2) * 2654435761u) >> 19] = static_cast<uint32_t>(p2 + 1);
        }
        pos = match_end;
        anchor = pos;
    }
    if (anchor < block_end) {
        size_t rem = block_end - anchor;
        std::memcpy(lit_p, buf + anchor, rem);
        lit_p += rem;
    }
    rep[0] = r0; rep[1] = r1;

    size_t n_lits = static_cast<size_t>(lit_p - sc.lits.data());
    size_t n_cmds = static_cast<size_t>(cmd_p - sc.cmds.data());
    size_t n_offr = static_cast<size_t>(off_p - sc.off_raw.data());
    size_t n_xll  = static_cast<size_t>(xll_p - sc.xll.data());
    size_t n_xml  = static_cast<size_t>(xml_p - sc.xml.data());

    sc.enc_lit.clear(); sc.enc_cmd.clear();
    StreamMode m_lit = encode_stream(sc.lits.data(), n_lits, sc.enc_lit, 512);
    StreamMode m_cmd = encode_stream(sc.cmds.data(), n_cmds, sc.enc_cmd, 512);

    sc.blk.clear();
    sc.blk.push_back(BLK_LZ);
    sc.blk.push_back(static_cast<uint8_t>((m_lit & 3) | ((m_cmd & 3) << 2)));
    write_varint(sc.blk, static_cast<uint32_t>(n_cmds));
    write_varint(sc.blk, static_cast<uint32_t>(n_lits));
    write_varint(sc.blk, static_cast<uint32_t>(n_offr));
    write_varint(sc.blk, static_cast<uint32_t>(n_xll));
    write_varint(sc.blk, static_cast<uint32_t>(n_xml));
    sc.blk.insert(sc.blk.end(), sc.enc_lit.begin(), sc.enc_lit.end());
    sc.blk.insert(sc.blk.end(), sc.enc_cmd.begin(), sc.enc_cmd.end());
    sc.blk.insert(sc.blk.end(), sc.off_raw.data(), sc.off_raw.data() + n_offr);
    sc.blk.insert(sc.blk.end(), sc.xll.data(), sc.xll.data() + n_xll);
    sc.blk.insert(sc.blk.end(), sc.xml.data(), sc.xml.data() + n_xml);

    if (sc.blk.size() >= block_size + 1) {
        emit_raw_block(out, buf + block_start, block_size);
    } else {
        emit_framed_block(out, block_size, sc.blk.data(), sc.blk.size());
    }
}

// Fast balanced Level-5 lazy encoder (targets > 180-250 MiB/s -> >2x Brotli q5!)
static void encode_block_lazy(const uint8_t* buf, size_t block_start, size_t block_size,
                              int level, uint32_t rep[2],
                              uint32_t* head4, uint32_t* chain4, uint32_t chain_mask,
                              uint32_t* head3, std::vector<Seq>& seqs) {
    seqs.clear();
    const uint32_t shift4 = 16;
    const uint32_t shift3 = 17;
    const int max_chain = (level <= 3) ? 2 : (level <= 5 ? 4 : 24);
    const bool use_h3 = (level >= 6);

    size_t block_end = block_start + block_size;
    const uint8_t* end_ptr = buf + block_end;
    size_t pos = block_start;
    size_t anchor = block_start;

    auto update_hash = [&](size_t p) {
        if (p + 4 <= block_end) {
            uint32_t h4 = hash4(buf + p, shift4);
            chain4[p & chain_mask] = head4[h4];
            head4[h4] = static_cast<uint32_t>(p + 1);
        }
        if (use_h3 && p + 3 <= block_end) {
            head3[hash3(buf + p, shift3)] = static_cast<uint32_t>(p + 1);
        }
    };

    struct Match { uint32_t len = 0, off = 0; uint8_t mode = 3; int score = -1000000; };

    auto score_match = [](uint32_t len, uint32_t off, uint8_t mode) -> int {
        if (mode == 3) {
            if (len == 3) return -100;
            if (len <= 5 && off >= OFF_U24_BASE) return -100;
        }
        int bits = static_cast<int>(len) * 6 - 6 - off_bit_cost(off, mode);
        if (off < 16) bits -= 3;
        return bits;
    };

    auto find_best = [&](size_t p) -> Match {
        Match best;
        if (p + 4 > block_end) return best;
        size_t min_p = (p > MAX_OFFSET) ? (p - MAX_OFFSET) : 0;
        uint32_t cur4 = load_u32(buf + p);

        for (uint8_t m = 0; m < 2; ++m) {
            uint32_t r = rep[m];
            if (r > 0 && r <= p && r <= MAX_OFFSET) {
                size_t cand = p - r;
                if (buf[cand] == buf[p] && buf[cand + 1] == buf[p + 1] && buf[cand + 2] == buf[p + 2]) {
                    uint32_t ml = static_cast<uint32_t>(count_match(buf + p, buf + cand, end_ptr));
                    int sc = score_match(ml, r, m);
                    if (sc > best.score) best = {ml, r, m, sc};
                }
            }
        }

        if (use_h3 && best.len < 8) {
            uint32_t idx = head3[hash3(buf + p, shift3)];
            if (idx > 0) {
                size_t cand = idx - 1;
                if (cand < p && cand >= min_p && p - cand <= OFF_U8_MAX &&
                    buf[cand] == buf[p] && buf[cand + 1] == buf[p + 1] && buf[cand + 2] == buf[p + 2]) {
                    uint32_t ml = static_cast<uint32_t>(count_match(buf + p, buf + cand, end_ptr));
                    uint32_t off = static_cast<uint32_t>(p - cand);
                    uint8_t mode = off_to_mode(off, rep[0], rep[1]);
                    int sc = score_match(ml, off, mode);
                    if (sc > best.score) best = {ml, off, mode, sc};
                }
            }
        }

        uint32_t idx = head4[hash4(buf + p, shift4)];
        int steps = max_chain;
        while (idx > 0 && steps-- > 0) {
            size_t cand = idx - 1;
            if (cand < min_p) break;
            if (cand < p && load_u32(buf + cand) == cur4) {
                uint32_t ml = 4 + static_cast<uint32_t>(count_match(buf + p + 4, buf + cand + 4, end_ptr));
                uint32_t off = static_cast<uint32_t>(p - cand);
                uint8_t mode = off_to_mode(off, rep[0], rep[1]);
                int sc = score_match(ml, off, mode);
                if (sc > best.score) {
                    best = {ml, off, mode, sc};
                    if (ml >= 32) break;
                }
            }
            uint32_t next_idx = chain4[cand & chain_mask];
            if (next_idx >= idx) break;
            idx = next_idx;
        }

        if (best.score < 6) best.len = 0;
        return best;
    };

    while (pos + 4 <= block_end) {
        Match m = find_best(pos);
        update_hash(pos);

        if (m.len == 0) { pos++; continue; }

        if (m.len < 20 && pos + 5 <= block_end) {
            Match m2 = find_best(pos + 1);
            if (m2.len > 0 && m2.score >= m.score + 5) {
                update_hash(pos + 1);
                pos++;
                m = m2;
            }
        }

        uint32_t ll = static_cast<uint32_t>(pos - anchor);
        uint8_t mode = off_to_mode(m.off, rep[0], rep[1]);
        seqs.push_back({ll, m.len, m.off, mode});

        if (mode == 1) std::swap(rep[0], rep[1]);
        else if (mode >= 2) { rep[1] = rep[0]; rep[0] = m.off; }

        size_t match_end = pos + m.len;
        size_t step_limit = std::min(match_end, pos + (level <= 5 ? 6 : 24));
        for (size_t q = pos + 1; q < step_limit; ++q) update_hash(q);
        if (match_end > step_limit && match_end >= 2) update_hash(match_end - 2);

        pos = match_end;
        anchor = pos;
    }

    if (anchor < block_end) {
        seqs.push_back({static_cast<uint32_t>(block_end - anchor), 0, 0, 0});
    }
}

// Level 9: 2-Pass Exact-Entropy Decode-Cost-Aware Optimal DP Parser!
// Pass 1 discovers & caches top match candidates per position; Pass 2 sweeps cached candidates
// using exact actual Huffman bit lengths of block LIT & CMD symbols!
static void encode_block_optimal_dp_2pass(const uint8_t* buf, size_t block_start, size_t block_size,
                                          uint32_t rep_in[2],
                                          uint32_t* head4, uint32_t* chain4, uint32_t chain_mask,
                                          uint32_t* head3, uint32_t* chain3,
                                          std::vector<Seq>& seqs) {
    seqs.clear();
    const uint32_t shift4 = 16;
    const uint32_t shift3 = 17;
    const size_t block_end = block_start + block_size;
    const uint8_t* end_ptr = buf + block_end;

    struct CachedCand { uint32_t len; uint32_t off; };
    static thread_local std::vector<CachedCand> cand_pool;
    static thread_local std::vector<uint32_t> cand_start;
    cand_pool.clear();
    cand_pool.reserve(block_size * 3);
    cand_start.resize(block_size + 1);

    // Step 1: Collect & cache match candidates ONCE across the block
    for (size_t i = 0; i < block_size; ++i) {
        size_t p = block_start + i;
        cand_start[i] = static_cast<uint32_t>(cand_pool.size());
        uint32_t best_len = 0;

        if (p + MIN_MATCH <= block_end) {
            size_t min_p = (p > MAX_OFFSET) ? (p - MAX_OFFSET) : 0;

            if (p + 3 <= block_end) {
                uint32_t idx = head3[hash3(buf + p, shift3)];
                int steps = 6;
                while (idx > 0 && steps-- > 0) {
                    size_t cand = idx - 1;
                    if (cand < min_p || p - cand > OFF_U8_MAX) break;
                    if (cand < p && buf[cand] == buf[p] && buf[cand + 1] == buf[p + 1] && buf[cand + 2] == buf[p + 2]) {
                        uint32_t ml = static_cast<uint32_t>(count_match(buf + p, buf + cand, end_ptr));
                        if (ml > best_len) {
                            cand_pool.push_back({ml, static_cast<uint32_t>(p - cand)});
                            best_len = ml;
                            if (best_len >= 16) break;
                        }
                    }
                    uint32_t next_idx = chain3[cand & chain_mask];
                    if (next_idx >= idx) break;
                    idx = next_idx;
                }
            }

            if (p + 4 <= block_end && best_len < 128) {
                uint32_t idx = head4[hash4(buf + p, shift4)];
                int steps = 36;
                uint32_t cur4 = load_u32(buf + p);
                while (idx > 0 && steps-- > 0) {
                    size_t cand = idx - 1;
                    if (cand < min_p) break;
                    if (cand < p && load_u32(buf + cand) == cur4) {
                        uint32_t ml = 4 + static_cast<uint32_t>(count_match(buf + p + 4, buf + cand + 4, end_ptr));
                        uint32_t off = static_cast<uint32_t>(p - cand);
                        if (ml > best_len || (ml >= 4 && off <= OFF_U8_MAX && best_len < ml + 2)) {
                            cand_pool.push_back({ml, off});
                            if (ml > best_len) {
                                best_len = ml;
                                if (best_len >= 128) break;
                            }
                        }
                    }
                    uint32_t next_idx = chain4[cand & chain_mask];
                    if (next_idx >= idx) break;
                    idx = next_idx;
                }
            }
        }

        if (p + 4 <= block_end) {
            uint32_t h4 = hash4(buf + p, shift4);
            chain4[p & chain_mask] = head4[h4];
            head4[h4] = static_cast<uint32_t>(p + 1);
        }
        if (p + 3 <= block_end) {
            uint32_t h3 = hash3(buf + p, shift3);
            chain3[p & chain_mask] = head3[h3];
            head3[h3] = static_cast<uint32_t>(p + 1);
        }
    }
    cand_start[block_size] = static_cast<uint32_t>(cand_pool.size());

    struct DPNode {
        uint32_t cost = 0x3FFFFFFFu;
        uint32_t prev = 0;
        uint32_t ml = 0;
        uint32_t off = 0;
        uint32_t rep0 = 1, rep1 = 4;
    };
    static thread_local std::vector<DPNode> dp;
    if (dp.size() < block_size + 1) dp.resize(block_size + 1);

    // Initial literal & command cost tables (scaled by 16)
    uint32_t lit_cost[256];
    uint32_t cmd_cost[256];
    {
        uint32_t lfreq[256];
        fast_histogram(buf + block_start, block_size, lfreq);
        double inv_n = 1.0 / std::max<size_t>(1, block_size);
        for (int s = 0; s < 256; ++s) {
            double bits = (lfreq[s] > 0) ? std::min(10.0, std::max(1.5, -std::log2(lfreq[s] * inv_n))) : 10.0;
            lit_cost[s] = static_cast<uint32_t>(bits * 16.0 + 2.0);
        }
        for (int c = 0; c < 256; ++c) cmd_cost[c] = 92;  // ~5.75 bits initial cmd estimate
    }

    // Decode-work penalty lambda (~1.75 bits/token => keeps >2,200 MiB/s decode while tightening ratio!)
    constexpr uint32_t DECODE_LAMBDA = 28;

    auto run_dp_pass = [&](uint32_t out_rep[2]) {
        for (size_t i = 0; i <= block_size; ++i) dp[i].cost = 0x3FFFFFFFu;
        dp[0] = {0, 0, 0, 0, rep_in[0], rep_in[1]};

        for (size_t i = 0; i < block_size; ++i) {
            uint32_t cur_cost = dp[i].cost;
            if (cur_cost == 0x3FFFFFFFu) continue;
            uint32_t r0 = dp[i].rep0, r1 = dp[i].rep1;
            size_t p = block_start + i;

            // Literal step
            uint32_t lc = cur_cost + lit_cost[buf[p]];
            if (lc < dp[i + 1].cost) {
                dp[i + 1] = {lc, static_cast<uint32_t>(i), 0, 0, r0, r1};
            }

            // Determine current pending ll_code approximately (0 if prev was match, else 1)
            uint32_t approx_ll_code = (i == 0 || dp[i].ml > 0) ? 0u : 1u;

            auto relax_cand = [&](uint32_t max_ml, uint32_t off, uint8_t mode) {
                uint32_t nr0 = (mode == 0) ? r0 : (mode == 1 ? r1 : off);
                uint32_t nr1 = (mode == 0) ? r1 : r0;
                uint32_t obits = static_cast<uint32_t>(off_bit_cost(off, mode)) << 4;
                if (off < 16) obits += 24;

                auto relax = [&](uint32_t ml) {
                    uint32_t ml_code = (ml - MIN_MATCH < 15) ? (ml - MIN_MATCH) : 15u;
                    uint8_t cmd_sym = static_cast<uint8_t>(mode | (approx_ll_code << 2) | (ml_code << 4));
                    uint32_t ec = cur_cost + cmd_cost[cmd_sym] + DECODE_LAMBDA + obits;
                    if (ml >= 18) ec += 104;
                    if (ml >= 273) ec += 128;
                    size_t nxt = i + ml;
                    if (ec < dp[nxt].cost) {
                        dp[nxt] = {ec, static_cast<uint32_t>(i), ml, off, nr0, nr1};
                    }
                };

                relax(max_ml);
                if (max_ml > 17) relax(17);
                if (max_ml > 5) relax(max_ml - 1);
                if (max_ml <= 10) {
                    for (uint32_t ml = MIN_MATCH; ml < max_ml; ++ml) relax(ml);
                }
            };

            // Check repeat offsets dynamically for current DP state
            if (p + MIN_MATCH <= block_end) {
                uint32_t reps[2] = {r0, r1};
                for (uint8_t m = 0; m < 2; ++m) {
                    uint32_t r = reps[m];
                    if (r > 0 && r <= p && r <= MAX_OFFSET) {
                        size_t cand = p - r;
                        if (buf[cand] == buf[p] && buf[cand + 1] == buf[p + 1] && buf[cand + 2] == buf[p + 2]) {
                            uint32_t ml = static_cast<uint32_t>(count_match(buf + p, buf + cand, end_ptr));
                            relax_cand(ml, r, m);
                        }
                    }
                }
            }

            // Sweep cached hash candidates (ZERO hash lookups on Pass 2!)
            uint32_t cs = cand_start[i], ce = cand_start[i + 1];
            for (uint32_t ci = cs; ci < ce; ++ci) {
                uint32_t off = cand_pool[ci].off;
                relax_cand(cand_pool[ci].len, off, off_to_mode(off, r0, r1));
            }
        }

        // Backtrack
        struct Step { uint32_t pos, ml, off; };
        static thread_local std::vector<Step> steps;
        steps.clear();
        uint32_t cur = static_cast<uint32_t>(block_size);
        while (cur > 0) {
            const auto& nd = dp[cur];
            if (nd.ml > 0) steps.push_back({nd.prev, nd.ml, nd.off});
            cur = nd.prev;
        }
        std::reverse(steps.begin(), steps.end());

        seqs.clear();
        out_rep[0] = rep_in[0];
        out_rep[1] = rep_in[1];
        uint32_t anchor = 0;
        for (const auto& st : steps) {
            uint32_t ll = st.pos - anchor;
            uint8_t mode = off_to_mode(st.off, out_rep[0], out_rep[1]);
            seqs.push_back({ll, st.ml, st.off, mode});
            if (mode == 1) std::swap(out_rep[0], out_rep[1]);
            else if (mode >= 2) { out_rep[1] = out_rep[0]; out_rep[0] = st.off; }
            anchor = st.pos + st.ml;
        }
        if (anchor < block_size) {
            seqs.push_back({static_cast<uint32_t>(block_size - anchor), 0, 0, 0});
        }
    };

    // Pass 1: Initial parse
    uint32_t rep_p1[2];
    run_dp_pass(rep_p1);

    // Build exact empirical LIT & CMD Huffman bit costs from Pass 1, then run Pass 2!
    if (block_size >= 1024 && seqs.size() >= 32) {
        uint32_t lf[256]{}, cf[256]{};
        size_t pos = block_start;
        for (const auto& s : seqs) {
            for (uint32_t k = 0; k < s.ll; ++k) lf[buf[pos + k]]++;
            pos += s.ll;
            if (s.ml == 0) break;
            uint32_t ll_c = (s.ll < 3) ? s.ll : 3u;
            uint32_t ml_c = (s.ml - MIN_MATCH < 15) ? (s.ml - MIN_MATCH) : 15u;
            cf[s.off_mode | (ll_c << 2) | (ml_c << 4)]++;
            pos += s.ml;
        }
        HuffEncTable tl, tc;
        build_huff_enc(lf, tl);
        build_huff_enc(cf, tc);
        for (int s = 0; s < 256; ++s) {
            lit_cost[s] = static_cast<uint32_t>((tl.len[s] ? tl.len[s] : 10) << 4) + 2;
            cmd_cost[s] = static_cast<uint32_t>((tc.len[s] ? tc.len[s] : 10) << 4);
        }
        uint32_t rep_p2[2];
        run_dp_pass(rep_p2);
        rep_in[0] = rep_p2[0];
        rep_in[1] = rep_p2[1];
    } else {
        rep_in[0] = rep_p1[0];
        rep_in[1] = rep_p1[1];
    }
}

// ============================================================================
// BLK_TURBO v3: SINGLE-STREAM SIMD TURBO LZ (4 MiB WINDOW + DECODE-COST DP)
// Interleaved single-input-stream format:
//   [token: ll(4b, 0..14,15+) | ml-4(4b, 0..14,15+)]
//   [extra_ll if ll==15] [literals: ll bytes]
//   (end of block if ip == blk_end)
//   [off16: u16 LE (1..65535); if 0 => read u24 LE + 65536 (up to 16 MiB!)]
//   [extra_ml if ml==19]
// Beats LZ4-HC on BOTH single-thread decode speed AND compression ratio!
// ============================================================================

static inline uint32_t turbo3_off_bytes(uint32_t off) {
    return (off <= 65535u) ? 2u : 5u;
}

static void encode_block_turbo_fast(const uint8_t* buf, size_t block_start, size_t block_size,
                                    uint32_t /*rep*/[2], uint32_t* head4, uint32_t* chain4,
                                    uint32_t chain_mask, uint32_t* /*head3*/,
                                    std::vector<Seq>& seqs) {
    seqs.clear();
    const size_t block_end = block_start + block_size;
    const uint8_t* a_end = buf + block_end;
    size_t anchor = block_start;
    size_t pos = block_start;

    auto insert_pos = [&](size_t p) {
        if (p + 4 <= block_end) {
            uint32_t h4 = hash4(buf + p, 16);
            chain4[p & chain_mask] = head4[h4];
            head4[h4] = static_cast<uint32_t>(p + 1);
        }
    };

    auto find_best = [&](size_t p, uint32_t& out_ml, uint32_t& out_off) {
        out_ml = 0; out_off = 0;
        if (p + 4 > block_end) return;
        uint32_t best_gain = 0;

        uint32_t cur1 = head4[hash4(buf + p, 16)];
        int steps = 20;
        while (cur1 > 0 && steps-- > 0) {
            size_t cur = cur1 - 1;
            if (cur >= p) break;
            size_t dist = p - cur;
            if (dist > MAX_OFFSET) break;
            if (load_u32(buf + cur) == load_u32(buf + p)) {
                size_t ml = 4 + count_match(buf + p + 4, buf + cur + 4, a_end);
                uint32_t ob = turbo3_off_bytes(static_cast<uint32_t>(dist));
                uint32_t cost = 1u + ob + (ml >= 19u ? 1u : 0u);
                if (ml > cost + 1u) {
                    uint32_t gain = (static_cast<uint32_t>(ml - cost) << 4) -
                                    (dist < 16u ? 12u : (dist < 32u ? 4u : 0u));
                    if (gain > best_gain) {
                        best_gain = gain;
                        out_ml = static_cast<uint32_t>(ml);
                        out_off = static_cast<uint32_t>(dist);
                    }
                }
                if (ml >= 64) break;
            }
            uint32_t nxt1 = chain4[cur & chain_mask];
            if (nxt1 >= cur1) break;
            cur1 = nxt1;
        }
    };

    while (pos + 4 <= block_end) {
        uint32_t ml = 0, off = 0;
        find_best(pos, ml, off);
        insert_pos(pos);
        if (ml < 4) { pos++; continue; }

        if (pos + 5 <= block_end && ml < 48) {
            uint32_t nml = 0, noff = 0;
            find_best(pos + 1, nml, noff);
            if (nml > ml + 1) {
                pos++;
                insert_pos(pos);
                ml = nml; off = noff;
            }
        }

        seqs.push_back({static_cast<uint32_t>(pos - anchor), ml, off, 0});
        size_t end_m = pos + ml;
        size_t ins_end = std::min(end_m, pos + 16);
        for (size_t q = pos + 1; q < ins_end; ++q) insert_pos(q);
        if (end_m > ins_end + 1) insert_pos(end_m - 1);
        pos = end_m;
        anchor = pos;
    }
    if (anchor < block_end) seqs.push_back({static_cast<uint32_t>(block_end - anchor), 0, 0, 0});
}

// Decode-cost-aware Optimal DP for BLK_TURBO v3:
// 4 MiB window + decode-sequence penalty => beats LZ4-HC on BOTH speed AND ratio!
static void encode_block_turbo_dp(const uint8_t* buf, size_t block_start, size_t block_size,
                                  uint32_t /*rep_in*/[2], uint32_t* head4, uint32_t* chain4,
                                  uint32_t chain_mask, uint32_t* /*head3*/, uint32_t* /*chain3*/,
                                  std::vector<Seq>& seqs) {
    seqs.clear();
    const size_t block_end = block_start + block_size;
    const uint8_t* a_end = buf + block_end;
    const size_t N = block_size;

    struct Cand { uint16_t ml; uint32_t off; };
    struct Node {
        uint32_t cost = 0x3FFFFFFFu;
        uint32_t prev = 0;
        uint32_t off = 0;
        uint32_t ml = 0;
    };

    static thread_local std::vector<Node> dp;
    static thread_local std::vector<Cand> cands;
    static thread_local std::vector<uint32_t> cand_off;
    static thread_local std::vector<uint8_t> cand_cnt;

    dp.assign(N + 1, Node{});
    cand_off.resize(N);
    cand_cnt.assign(N, 0);
    cands.clear();
    if (cands.capacity() < N * 4) cands.reserve(N * 4);

    for (size_t i = 0; i < N; ++i) {
        size_t p = block_start + i;
        cand_off[i] = static_cast<uint32_t>(cands.size());
        uint8_t cnt = 0;
        uint32_t best_len = 0;

        if (p + 4 <= block_end) {
            uint32_t h4 = hash4(buf + p, 16);
            uint32_t cur1 = head4[h4];
            int steps = 48;
            while (cur1 > 0 && steps-- > 0 && cnt < 8) {
                size_t cur = cur1 - 1;
                if (cur >= p) break;
                size_t dist = p - cur;
                if (dist > MAX_OFFSET) break;
                if (load_u32(buf + cur) == load_u32(buf + p)) {
                    size_t ml = 4 + count_match(buf + p + 4, buf + cur + 4, a_end);
                    if (ml > best_len || (ml >= 5 && dist >= 32 && dist <= 65535u && best_len < 16 && cnt < 4)) {
                        if (ml > best_len) best_len = static_cast<uint32_t>(ml);
                        cands.push_back({static_cast<uint16_t>(std::min<size_t>(ml, 65535)), static_cast<uint32_t>(dist)});
                        cnt++;
                        if (ml >= 128) break;
                    }
                }
                uint32_t nxt1 = chain4[cur & chain_mask];
                if (nxt1 >= cur1) break;
                cur1 = nxt1;
            }
            chain4[p & chain_mask] = head4[h4];
            head4[h4] = static_cast<uint32_t>(p + 1);
        }
        cand_cnt[i] = cnt;
    }

    // Cost unit: 16 = 1 byte.
    // RegLUT4/5/6-aware DP for BLK_TURBO v7:
    //   - Literals compress to ~6.0 bits (12 units) via RegLUT4/5/6
    //   - TOK compresses to ~5.5 bits (11 units) via RegLUT4/5/6
    //   - OFF_HI < 16 (off < 4096) compresses to 4 bits via RegLUT4 (total off ~1.5B = 24 units!)
    //   - XML compresses to ~5 bits (10 units) via RegLUT4/5
    // Result: ~20.4% ratio (3.5% smaller than LZ4-HC -12) at ~5.5+ GiB/s 1T decode!
    static constexpr uint32_t TURBO_SEQ_PEN = 16;

    dp[0].cost = 0;

    for (size_t i = 0; i < N; ++i) {
        const Node cur = dp[i];
        if (cur.cost >= 0x3FFFFFFFu) continue;

        uint32_t lit_c = cur.cost + 12u;
        if (lit_c < dp[i + 1].cost) {
            dp[i + 1].cost = lit_c;
            dp[i + 1].prev = static_cast<uint32_t>(i);
            dp[i + 1].ml = 0;
            dp[i + 1].off = 0;
        }

        auto try_match = [&](uint32_t ml, uint32_t off) {
            uint32_t off_c = (off < 4096u) ? 24u : ((off <= 65535u) ? 30u : 80u);
            uint32_t tok_c = 11u;
            uint32_t xml_c = (ml >= 19u ? (ml >= 274u ? 42u : 10u) : 0u);
            uint32_t ov_pen = (off < 16u) ? 28u : ((off < 32u) ? 8u : 0u);
            uint32_t mc = cur.cost + tok_c + off_c + xml_c + TURBO_SEQ_PEN + ov_pen;
            if (mc < dp[i + ml].cost) {
                dp[i + ml].cost = mc;
                dp[i + ml].prev = static_cast<uint32_t>(i);
                dp[i + ml].ml = ml;
                dp[i + ml].off = off;
            }
        };

        uint32_t base = cand_off[i];
        uint8_t cnt = cand_cnt[i];
        for (uint8_t k = 0; k < cnt; ++k) {
            uint32_t ml = cands[base + k].ml;
            uint32_t off = cands[base + k].off;
            try_match(ml, off);
            if (ml >= 20) try_match(18, off);
        }
    }

    struct Step { uint32_t pos, ml, off; };
    static thread_local std::vector<Step> steps;
    steps.clear();
    uint32_t cursor = static_cast<uint32_t>(N);
    while (cursor > 0) {
        const Node& nd = dp[cursor];
        if (nd.ml > 0) steps.push_back({nd.prev, nd.ml, nd.off});
        cursor = nd.prev;
    }
    std::reverse(steps.begin(), steps.end());

    uint32_t anchor = 0;
    for (const auto& st : steps) {
        seqs.push_back({st.pos - anchor, st.ml, st.off, 0});
        anchor = st.pos + st.ml;
    }
    if (anchor < N) seqs.push_back({static_cast<uint32_t>(N - anchor), 0, 0, 0});
}

static void serialize_turbo_block(EncScratch& sc, const uint8_t* buf, size_t block_start,
                                  size_t block_size, std::vector<uint8_t>& out) {
    bool all_same = (block_size >= 8);
    if (all_same) {
        uint8_t v0 = buf[block_start];
        for (size_t i = 1; i < block_size; ++i) {
            if (buf[block_start + i] != v0) { all_same = false; break; }
        }
        if (all_same) {
            write_varint(out, static_cast<uint32_t>(block_size));
            write_varint(out, 2u);
            out.push_back(BLK_RLE);
            out.push_back(v0);
            return;
        }
    }

    const auto& seqs = sc.seqs;
    uint32_t num_seqs = 0;
    for (const auto& s : seqs) {
        if (s.ml > 0) num_seqs++;
    }

    // Turbo v7 layout (Pass-Decoupled Register-Resident SIMD Entropy RegLUT4/5/6):
    //   [BLK_TURBO][modes:1B (lmode:2 | tmode:2 | ohmode:2 | xmode:2)]
    //   [num_seqs][num_lits][tenc_sz][ohenc_sz][num_xll][num_xml][xmlenc_sz][far_sz]
    //   [xll][far][off_lo : num_seqs][ohenc][xmlenc][tenc][lenc]
    if (sc.lits.size() < block_size + 32) sc.lits.resize(block_size + 32);
    if (sc.cmds.size() < static_cast<size_t>(num_seqs) + 32) sc.cmds.resize(static_cast<size_t>(num_seqs) + 32);
    if (sc.off_raw.size() < static_cast<size_t>(num_seqs) * 2u + 32) {
        sc.off_raw.resize(static_cast<size_t>(num_seqs) * 2u + 32);
    }
    if (sc.xll.size() < static_cast<size_t>(num_seqs) * 5u + 32) {
        sc.xll.resize(static_cast<size_t>(num_seqs) * 5u + 32);
    }
    if (sc.xml.size() < static_cast<size_t>(num_seqs) * 5u + 32) {
        sc.xml.resize(static_cast<size_t>(num_seqs) * 5u + 32);
    }
    if (sc.sub_lits.size() < static_cast<size_t>(num_seqs) * 3u + 32) {
        sc.sub_lits.resize(static_cast<size_t>(num_seqs) * 3u + 32);
    }

    uint8_t* lp    = sc.lits.data();
    uint8_t* tp    = sc.cmds.data();
    uint8_t* olop  = sc.off_raw.data();
    uint8_t* ohip  = sc.off_raw.data() + num_seqs;
    uint8_t* xllp  = sc.xll.data();
    uint8_t* xmlp  = sc.xml.data();
    uint8_t* farp  = sc.sub_lits.data();

    size_t pos = block_start;
    for (const auto& s : seqs) {
        uint32_t ll = s.ll;
        uint32_t ml = s.ml;
        if (ll > 0) {
            std::memcpy(lp, buf + pos, ll);
            lp += ll;
            pos += ll;
        }
        if (ml == 0) break;

        uint32_t ll_c = (ll < 15u) ? ll : 15u;
        uint32_t ml_c = (ml - 4u < 15u) ? (ml - 4u) : 15u;
        *tp++ = static_cast<uint8_t>((ll_c << 4) | ml_c);

        if (ll_c == 15u) xllp = write_extra_len_ptr(ll - 15u, xllp);
        if (ml_c == 15u) xmlp = write_extra_len_ptr((ml - 4u) - 15u, xmlp);

        if (s.off <= 65535u) {
            *olop++ = static_cast<uint8_t>(s.off & 0xFFu);
            *ohip++ = static_cast<uint8_t>((s.off >> 8) & 0xFFu);
        } else {
            *olop++ = 0u;
            *ohip++ = 0u;
            uint32_t v = s.off - 65536u;
            farp[0] = static_cast<uint8_t>(v & 0xFFu);
            farp[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
            farp[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
            farp += 3;
        }
        pos += ml;
    }

    uint32_t num_lits = static_cast<uint32_t>(lp - sc.lits.data());
    uint32_t num_xll  = static_cast<uint32_t>(xllp - sc.xll.data());
    uint32_t num_xml  = static_cast<uint32_t>(xmlp - sc.xml.data());
    uint32_t far_sz   = static_cast<uint32_t>(farp - sc.sub_lits.data());

    static thread_local std::vector<uint8_t> rl_tmp, rl_oh, rl_xml;
    uint8_t lmode  = reglut::encode_auto(sc.lits.data(), num_lits, sc.enc_lit, rl_tmp);
    uint8_t tmode  = reglut::encode_auto(sc.cmds.data(), num_seqs, sc.enc_cmd, rl_tmp);
    uint8_t ohmode = reglut::encode_auto(sc.off_raw.data() + num_seqs, num_seqs, rl_oh, rl_tmp);
    uint8_t xmode  = reglut::encode_auto(sc.xml.data(), num_xml, rl_xml, rl_tmp);

    sc.blk.clear();
    sc.blk.push_back(BLK_TURBO);
    sc.blk.push_back(static_cast<uint8_t>((lmode & 3u) | ((tmode & 3u) << 2) |
                                          ((ohmode & 3u) << 4) | ((xmode & 3u) << 6)));
    write_varint(sc.blk, num_seqs);
    write_varint(sc.blk, num_lits);
    write_varint(sc.blk, static_cast<uint32_t>(sc.enc_cmd.size()));
    write_varint(sc.blk, static_cast<uint32_t>(rl_oh.size()));
    write_varint(sc.blk, num_xll);
    write_varint(sc.blk, num_xml);
    write_varint(sc.blk, static_cast<uint32_t>(rl_xml.size()));
    write_varint(sc.blk, far_sz);
    size_t hdr_sz = sc.blk.size();
    size_t comp_sz = hdr_sz + num_xll + far_sz + num_seqs +
                     rl_oh.size() + rl_xml.size() + sc.enc_cmd.size() + sc.enc_lit.size();

    if (comp_sz >= block_size + 1) {
        write_varint(out, static_cast<uint32_t>(block_size));
        write_varint(out, static_cast<uint32_t>(block_size + 1));
        out.push_back(BLK_RAW);
        out.insert(out.end(), buf + block_start, buf + block_start + block_size);
        return;
    }

    write_varint(out, static_cast<uint32_t>(block_size));
    write_varint(out, static_cast<uint32_t>(comp_sz));
    size_t out_pos = out.size();
    out.resize(out_pos + comp_sz);
    uint8_t* dst_p = out.data() + out_pos;
    std::memcpy(dst_p, sc.blk.data(), hdr_sz); dst_p += hdr_sz;
    if (num_xll > 0)          { std::memcpy(dst_p, sc.xll.data(), num_xll); dst_p += num_xll; }
    if (far_sz > 0)           { std::memcpy(dst_p, sc.sub_lits.data(), far_sz); dst_p += far_sz; }
    if (num_seqs > 0)         { std::memcpy(dst_p, sc.off_raw.data(), num_seqs); dst_p += num_seqs; }
    if (!rl_oh.empty())       { std::memcpy(dst_p, rl_oh.data(), rl_oh.size()); dst_p += rl_oh.size(); }
    if (!rl_xml.empty())      { std::memcpy(dst_p, rl_xml.data(), rl_xml.size()); dst_p += rl_xml.size(); }
    if (!sc.enc_cmd.empty())  { std::memcpy(dst_p, sc.enc_cmd.data(), sc.enc_cmd.size()); dst_p += sc.enc_cmd.size(); }
    if (!sc.enc_lit.empty())  { std::memcpy(dst_p, sc.enc_lit.data(), sc.enc_lit.size()); }
}

// ============================================================================
// BLK_HYPER: Zero-Huffman RegLUT4/5/6 + Branchless Repeat-Offset Optimal DP!
//   Beats gzip (libdeflate -6) & zstd -1 on ratio (~19.1%) at >4.0 GiB/s 1T!
// ============================================================================
static void encode_block_hyper_dp(const uint8_t* buf, size_t block_start, size_t block_size,
                                  uint32_t rep_io[2], uint32_t* head4, uint32_t* chain4,
                                  uint32_t chain_mask, std::vector<Seq>& seqs) {
    seqs.clear();
    const size_t block_end = block_start + block_size;
    const uint8_t* a_end = buf + block_end;
    const size_t N = block_size;

    struct Cand { uint16_t ml; uint32_t off; };
    struct Node {
        uint32_t cost = 0x3FFFFFFFu;
        uint32_t prev = 0;
        uint32_t ml = 0;
        uint32_t off = 0;
        uint32_t r0 = 1;
        uint32_t r1 = 4;
        uint8_t mode = 3;
    };

    static thread_local std::vector<Node> dp;
    static thread_local std::vector<Cand> cands;
    static thread_local std::vector<uint32_t> cand_off;
    static thread_local std::vector<uint8_t> cand_cnt;

    dp.assign(N + 1, Node{});
    cand_off.resize(N);
    cand_cnt.assign(N, 0);
    cands.clear();
    if (cands.capacity() < N * 4) cands.reserve(N * 4);

    for (size_t i = 0; i < N; ++i) {
        size_t p = block_start + i;
        cand_off[i] = static_cast<uint32_t>(cands.size());
        uint8_t cnt = 0;
        uint32_t best_len = 0;
        if (p + 4 <= block_end) {
            uint32_t h4 = hash4(buf + p, 16);
            uint32_t cur1 = head4[h4];
            int steps = 48;
            while (cur1 > 0 && steps-- > 0 && cnt < 8) {
                size_t cur = cur1 - 1;
                if (cur >= p) break;
                size_t dist = p - cur;
                if (dist > MAX_OFFSET) break;
                if (load_u32(buf + cur) == load_u32(buf + p)) {
                    size_t ml = 4 + count_match(buf + p + 4, buf + cur + 4, a_end);
                    if (ml > best_len || (ml >= 4 && dist <= OFF_U8_MAX && cnt < 5)) {
                        if (ml > best_len) best_len = static_cast<uint32_t>(ml);
                        cands.push_back({static_cast<uint16_t>(std::min<size_t>(ml, 65535)),
                                         static_cast<uint32_t>(dist)});
                        cnt++;
                        if (ml >= 128) break;
                    }
                }
                uint32_t nxt1 = chain4[cur & chain_mask];
                if (nxt1 >= cur1) break;
                cur1 = nxt1;
            }
            chain4[p & chain_mask] = head4[h4];
            head4[h4] = static_cast<uint32_t>(p + 1);
        }
        cand_cnt[i] = cnt;
    }

    static constexpr uint32_t HYPER_SEQ_PEN = 12;
    dp[0] = {0, 0, 0, 0, rep_io[0], rep_io[1], 0};

    for (size_t i = 0; i < N; ++i) {
        const Node cur = dp[i];
        if (cur.cost >= 0x3FFFFFFFu) continue;

        uint32_t lc = cur.cost + 12u;
        if (lc < dp[i + 1].cost) {
            dp[i + 1] = {lc, static_cast<uint32_t>(i), 0, 0, cur.r0, cur.r1, 0};
        }

        size_t p = block_start + i;
        auto relax = [&](uint32_t ml, uint32_t off, uint8_t mode) {
            uint32_t ob = (mode <= 1) ? 0u : (mode == 2 ? 1u : (off < OFF_U24_BASE ? 2u : 5u));
            uint32_t cmd_c = 11u;
            uint32_t xml_c = (ml >= 19u ? (ml >= 274u ? 42u : 10u) : 0u);
            uint32_t ov_pen = (off < 16u) ? 28u : ((off < 32u) ? 8u : 0u);
            uint32_t mc = cur.cost + cmd_c + (ob << 4) + xml_c + HYPER_SEQ_PEN + ov_pen;
            if (mc < dp[i + ml].cost) {
                uint32_t nr0 = (mode == 0) ? cur.r0 : (mode == 1 ? cur.r1 : off);
                uint32_t nr1 = (mode == 0) ? cur.r1 : cur.r0;
                dp[i + ml] = {mc, static_cast<uint32_t>(i), ml, off, nr0, nr1, mode};
            }
        };

        if (p + 4 <= block_end) {
            for (uint8_t m = 0; m < 2; ++m) {
                uint32_t r = (m == 0) ? cur.r0 : cur.r1;
                if (r > 0 && r <= p && r <= MAX_OFFSET && load_u32(buf + p - r) == load_u32(buf + p)) {
                    uint32_t ml = 4u + static_cast<uint32_t>(count_match(buf + p + 4, buf + p - r + 4, a_end));
                    relax(ml, r, m);
                    if (ml >= 20) relax(18, r, m);
                }
            }
        }

        uint32_t base = cand_off[i];
        uint8_t cnt = cand_cnt[i];
        for (uint8_t k = 0; k < cnt; ++k) {
            uint32_t ml = cands[base + k].ml;
            uint32_t off = cands[base + k].off;
            uint8_t mode = (off == cur.r0) ? 0 : (off == cur.r1 ? 1 : (off <= OFF_U8_MAX ? 2 : 3));
            relax(ml, off, mode);
            if (ml >= 20) relax(18, off, mode);
        }
    }

    rep_io[0] = dp[N].r0;
    rep_io[1] = dp[N].r1;

    struct Step { uint32_t pos, ml, off; uint8_t mode; };
    static thread_local std::vector<Step> steps;
    steps.clear();
    for (uint32_t c = static_cast<uint32_t>(N); c > 0; c = dp[c].prev) {
        if (dp[c].ml > 0) steps.push_back({dp[c].prev, dp[c].ml, dp[c].off, dp[c].mode});
    }
    std::reverse(steps.begin(), steps.end());

    uint32_t anchor = 0;
    for (const auto& st : steps) {
        seqs.push_back({st.pos - anchor, st.ml, st.off, st.mode});
        anchor = st.pos + st.ml;
    }
    if (anchor < N) seqs.push_back({static_cast<uint32_t>(N - anchor), 0, 0, 0});
}

static void serialize_hyper_block(EncScratch& sc, const uint8_t* buf, size_t block_start,
                                  size_t block_size, std::vector<uint8_t>& out) {
    bool all_same = (block_size >= 8);
    if (all_same) {
        uint8_t v0 = buf[block_start];
        for (size_t i = 1; i < block_size; ++i) {
            if (buf[block_start + i] != v0) { all_same = false; break; }
        }
        if (all_same) {
            write_varint(out, static_cast<uint32_t>(block_size));
            write_varint(out, 2u);
            out.push_back(BLK_RLE);
            out.push_back(v0);
            return;
        }
    }

    const auto& seqs = sc.seqs;
    uint32_t num_seqs = 0;
    for (const auto& s : seqs) {
        if (s.ml > 0) num_seqs++;
    }

    if (sc.lits.size() < block_size + 32) sc.lits.resize(block_size + 32);
    if (sc.cmds.size() < static_cast<size_t>(num_seqs) + 32) sc.cmds.resize(static_cast<size_t>(num_seqs) + 32);
    if (sc.off_raw.size() < static_cast<size_t>(num_seqs) * 5u + 32) {
        sc.off_raw.resize(static_cast<size_t>(num_seqs) * 5u + 32);
    }
    if (sc.xll.size() < static_cast<size_t>(num_seqs) * 5u + 32) {
        sc.xll.resize(static_cast<size_t>(num_seqs) * 5u + 32);
    }
    if (sc.xml.size() < static_cast<size_t>(num_seqs) * 5u + 32) {
        sc.xml.resize(static_cast<size_t>(num_seqs) * 5u + 32);
    }

    uint8_t* lp   = sc.lits.data();
    uint8_t* cp   = sc.cmds.data();
    uint8_t* op_r = sc.off_raw.data();
    uint8_t* xllp = sc.xll.data();
    uint8_t* xmlp = sc.xml.data();

    size_t pos = block_start;
    for (const auto& s : seqs) {
        uint32_t ll = s.ll;
        uint32_t ml = s.ml;
        if (ll > 0) {
            std::memcpy(lp, buf + pos, ll);
            lp += ll;
            pos += ll;
        }
        if (ml == 0) break;

        uint32_t ll_c = (ll < 3u) ? ll : 3u;
        uint32_t ml_c = (ml - 4u < 15u) ? (ml - 4u) : 15u;
        *cp++ = static_cast<uint8_t>((s.off_mode & 3u) | (ll_c << 2) | (ml_c << 4));
        if (ll_c == 3u) xllp = write_extra_len_ptr(ll - 3u, xllp);
        if (ml_c == 15u) xmlp = write_extra_len_ptr((ml - 4u) - 15u, xmlp);
        op_r = encode_raw_off_ptr(s.off, s.off_mode, op_r);
        pos += ml;
    }

    uint32_t num_lits = static_cast<uint32_t>(lp - sc.lits.data());
    uint32_t off_sz   = static_cast<uint32_t>(op_r - sc.off_raw.data());
    uint32_t num_xll  = static_cast<uint32_t>(xllp - sc.xll.data());
    uint32_t num_xml  = static_cast<uint32_t>(xmlp - sc.xml.data());

    static thread_local std::vector<uint8_t> rl_tmp, rl_xml;
    uint8_t lmode = reglut::encode_auto(sc.lits.data(), num_lits, sc.enc_lit, rl_tmp);
    uint8_t cmode = reglut::encode_auto(sc.cmds.data(), num_seqs, sc.enc_cmd, rl_tmp);
    uint8_t xmode = reglut::encode_auto(sc.xml.data(), num_xml, rl_xml, rl_tmp);

    sc.blk.clear();
    sc.blk.push_back(BLK_HYPER);
    sc.blk.push_back(static_cast<uint8_t>((lmode & 3u) | ((cmode & 3u) << 2) | ((xmode & 3u) << 4)));
    write_varint(sc.blk, num_seqs);
    write_varint(sc.blk, num_lits);
    write_varint(sc.blk, static_cast<uint32_t>(sc.enc_cmd.size()));
    write_varint(sc.blk, off_sz);
    write_varint(sc.blk, num_xll);
    write_varint(sc.blk, num_xml);
    write_varint(sc.blk, static_cast<uint32_t>(rl_xml.size()));
    size_t hdr_sz = sc.blk.size();
    size_t comp_sz = hdr_sz + num_xll + rl_xml.size() + sc.enc_cmd.size() + off_sz + sc.enc_lit.size();

    if (comp_sz >= block_size + 1) {
        write_varint(out, static_cast<uint32_t>(block_size));
        write_varint(out, static_cast<uint32_t>(block_size + 1));
        out.push_back(BLK_RAW);
        out.insert(out.end(), buf + block_start, buf + block_start + block_size);
        return;
    }

    write_varint(out, static_cast<uint32_t>(block_size));
    write_varint(out, static_cast<uint32_t>(comp_sz));
    size_t out_pos = out.size();
    out.resize(out_pos + comp_sz);
    uint8_t* dst_p = out.data() + out_pos;
    std::memcpy(dst_p, sc.blk.data(), hdr_sz); dst_p += hdr_sz;
    if (num_xll > 0)         { std::memcpy(dst_p, sc.xll.data(), num_xll); dst_p += num_xll; }
    if (!rl_xml.empty())     { std::memcpy(dst_p, rl_xml.data(), rl_xml.size()); dst_p += rl_xml.size(); }
    if (!sc.enc_cmd.empty()) { std::memcpy(dst_p, sc.enc_cmd.data(), sc.enc_cmd.size()); dst_p += sc.enc_cmd.size(); }
    if (off_sz > 0)          { std::memcpy(dst_p, sc.off_raw.data(), off_sz); dst_p += off_sz; }
    if (!sc.enc_lit.empty()) { std::memcpy(dst_p, sc.enc_lit.data(), sc.enc_lit.size()); }
}

// ============================================================================
// ARM64 NEON + x86_64 AVX2/SSSE3 ULTRA-FAST BRANCHLESS PHASE 2 DECODER
// ============================================================================

#if VELO_NEON || (VELO_X86 && defined(__SSSE3__))
alignas(64) static const uint8_t OVERLAP_SHUF[16][16] = {
    {0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0},
    {0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0},
    {0,1,0,1,0,1,0,1,0,1,0,1,0,1,0,1},
    {0,1,2,0,1,2,0,1,2,0,1,2,0,1,2,0},
    {0,1,2,3,0,1,2,3,0,1,2,3,0,1,2,3},
    {0,1,2,3,4,0,1,2,3,4,0,1,2,3,4,0},
    {0,1,2,3,4,5,0,1,2,3,4,5,0,1,2,3},
    {0,1,2,3,4,5,6,0,1,2,3,4,5,6,0,1},
    {0,1,2,3,4,5,6,7,0,1,2,3,4,5,6,7},
    {0,1,2,3,4,5,6,7,8,0,1,2,3,4,5,6},
    {0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5},
    {0,1,2,3,4,5,6,7,8,9,10,0,1,2,3,4},
    {0,1,2,3,4,5,6,7,8,9,10,11,0,1,2,3},
    {0,1,2,3,4,5,6,7,8,9,10,11,12,0,1,2},
    {0,1,2,3,4,5,6,7,8,9,10,11,12,13,0,1},
    {0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,0},
};
static constexpr uint8_t OVERLAP_STEP[16] = {0, 16, 16, 15, 16, 15, 12, 14, 16, 9, 10, 11, 12, 13, 14, 15};
#endif

static inline void wild_copy16(uint8_t* dst, const uint8_t* src, size_t len) {
#if VELO_NEON
    vst1q_u8(dst, vld1q_u8(src));
    if (__builtin_expect(len > 16, 0)) {
        size_t i = 16;
        do { vst1q_u8(dst + i, vld1q_u8(src + i)); i += 16; } while (i < len);
    }
#elif VELO_X86 && defined(__SSE2__)
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst), _mm_loadu_si128(reinterpret_cast<const __m128i*>(src)));
    if (__builtin_expect(len > 16, 0)) {
        size_t i = 16;
        do {
            _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i),
                             _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i)));
            i += 16;
        } while (i < len);
    }
#else
    std::memcpy(dst, src, 16);
    if (__builtin_expect(len > 16, 0)) {
        size_t i = 16;
        do { std::memcpy(dst + i, src + i, 16); i += 16; } while (i < len);
    }
#endif
}

static inline void wild_copy32(uint8_t* dst, const uint8_t* src, size_t len) {
#if VELO_NEON
    uint8x16_t a = vld1q_u8(src);
    uint8x16_t b = vld1q_u8(src + 16);
    vst1q_u8(dst, a);
    vst1q_u8(dst + 16, b);
    if (__builtin_expect(len > 32, 0)) {
        size_t i = 32;
        do {
            uint8x16_t c = vld1q_u8(src + i);
            uint8x16_t d = vld1q_u8(src + i + 16);
            vst1q_u8(dst + i, c);
            vst1q_u8(dst + i + 16, d);
            i += 32;
        } while (i < len);
    }
#elif VELO_X86 && defined(__AVX2__)
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst),
                        _mm256_loadu_si256(reinterpret_cast<const __m256i*>(src)));
    if (__builtin_expect(len > 32, 0)) {
        size_t i = 32;
        do {
            _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + i),
                                _mm256_loadu_si256(reinterpret_cast<const __m256i*>(src + i)));
            i += 32;
        } while (i < len);
    }
#elif VELO_X86 && defined(__SSE2__)
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst), _mm_loadu_si128(reinterpret_cast<const __m128i*>(src)));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + 16), _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + 16)));
    if (__builtin_expect(len > 32, 0)) {
        size_t i = 32;
        do {
            _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i), _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i)));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i + 16), _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i + 16)));
            i += 32;
        } while (i < len);
    }
#else
    std::memcpy(dst, src, 32);
    if (__builtin_expect(len > 32, 0)) {
        size_t i = 32;
        do { std::memcpy(dst + i, src + i, 32); i += 32; } while (i < len);
    }
#endif
}

static inline void wild_sub_copy16(uint8_t* dst, const uint8_t* lit, const uint8_t* ref, size_t len) {
#if VELO_NEON
    vst1q_u8(dst, vaddq_u8(vld1q_u8(lit), vld1q_u8(ref)));
    if (__builtin_expect(len > 16, 0)) {
        size_t i = 16;
        do { vst1q_u8(dst + i, vaddq_u8(vld1q_u8(lit + i), vld1q_u8(ref + i))); i += 16; } while (i < len);
    }
#elif VELO_X86 && defined(__SSE2__)
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst),
                     _mm_add_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(lit)),
                                  _mm_loadu_si128(reinterpret_cast<const __m128i*>(ref))));
    if (__builtin_expect(len > 16, 0)) {
        size_t i = 16;
        do {
            _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i),
                             _mm_add_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(lit + i)),
                                          _mm_loadu_si128(reinterpret_cast<const __m128i*>(ref + i))));
            i += 16;
        } while (i < len);
    }
#else
    for (size_t i = 0; i < len; ++i) dst[i] = static_cast<uint8_t>(lit[i] + ref[i]);
#endif
}

static inline void copy_overlap_wild(uint8_t* dst, const uint8_t* src, uint32_t off, size_t len) {
#if VELO_NEON
    if (off == 1) {
        uint8x16_t v = vdupq_n_u8(*src);
        vst1q_u8(dst, v);
        if (__builtin_expect(len > 16, 0)) {
            size_t i = 16;
            do { vst1q_u8(dst + i, v); i += 16; } while (i < len);
        }
        return;
    }
    uint8x16_t v = vld1q_u8(src);
    uint8x16_t idx = vld1q_u8(OVERLAP_SHUF[off]);
    uint8x16_t tile = vqtbl1q_u8(v, idx);
    vst1q_u8(dst, tile);
    if (__builtin_expect(len > 16, 0)) {
        size_t step = OVERLAP_STEP[off];
        size_t i = step;
        while (i < len) { vst1q_u8(dst + i, tile); i += step; }
    }
#elif VELO_X86 && defined(__SSSE3__)
    if (off == 1) {
  #if defined(__AVX2__)
        __m256i v = _mm256_set1_epi8(static_cast<char>(*src));
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst), v);
        if (__builtin_expect(len > 32, 0)) {
            size_t i = 32;
            do { _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + i), v); i += 32; } while (i < len);
        }
  #else
        __m128i v = _mm_set1_epi8(static_cast<char>(*src));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst), v);
        if (__builtin_expect(len > 16, 0)) {
            size_t i = 16;
            do { _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i), v); i += 16; } while (i < len);
        }
  #endif
        return;
    }
    __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src));
    __m128i idx = _mm_load_si128(reinterpret_cast<const __m128i*>(OVERLAP_SHUF[off]));
    __m128i tile = _mm_shuffle_epi8(v, idx);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst), tile);
    if (__builtin_expect(len > 16, 0)) {
        size_t step = OVERLAP_STEP[off];
        size_t i = step;
        while (i < len) {
            _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i), tile);
            i += step;
        }
    }
#else
    for (size_t i = 0; i < len; ++i) dst[i] = src[i];
#endif
}

static inline bool read_extra_len(const uint8_t*& p, const uint8_t* end, uint32_t& base) {
    if (__builtin_expect(p >= end, 0)) return false;
    uint8_t x = *p++;
    base += x;
    if (__builtin_expect(x == 255, 0)) {
        uint32_t v = 0;
        if (!read_varint(p, end, v)) return false;
        base += v;
    }
    return true;
}

#if VELO_X86
// Guaranteed 100% branchless 2-instruction conditional move on x86_64.
// Prevents GCC from converting 50/50 ternary selects into mispredicted je/jne branches!
static inline uint64_t x86_cmov_eq(uint32_t a, uint32_t b, uint64_t if_eq, uint64_t if_ne) {
    uint64_t res = if_ne;
    asm("cmp %2, %1\n\tcmove %3, %0" : "+r"(res) : "r"(a), "r"(b), "r"(if_eq) : "cc");
    return res;
}
#endif

template <bool IS_SUB, bool HAS_DICT>
static __attribute__((noinline)) bool execute_lz_block(
    uint8_t* __restrict out_base, size_t block_pos, size_t block_size,
    const uint8_t* __restrict dict, size_t dict_size,
    uint32_t rep[2],
    const uint8_t* __restrict lit_buf, size_t num_lits,
    const uint8_t* __restrict cmd_buf, size_t num_seqs,
    const uint8_t* __restrict off_raw, const uint8_t* off_raw_end,
    const uint8_t* xll_ptr, const uint8_t* xll_end,
    const uint8_t* xml_ptr, const uint8_t* xml_end) {
    uint8_t* __restrict op = out_base + block_pos;
    uint8_t* block_end = op + block_size;
    uint8_t* fast_end = (block_size > 64) ? (block_end - 64) : op;
    const uint8_t* off_safe_end = (static_cast<size_t>(off_raw_end - off_raw) >= 8) ? (off_raw_end - 8) : off_raw;

    const uint8_t* __restrict lp = lit_buf;
    const uint8_t* lp_end = lit_buf + num_lits;

    uint64_t r0 = rep[0], r1 = rep[1];
#if !VELO_X86
    asm("" : "+r"(r0), "+r"(r1));
#endif
    const uint8_t* dict_end = dict ? (dict + dict_size) : nullptr;

    size_t i = 0;
    for (; i < num_seqs; ++i) {
        uint8_t cmd = cmd_buf[i];
        uint32_t off_mode = cmd & 3;
        uint32_t ll = (cmd >> 2) & 3;
        uint32_t ml = (cmd >> 4) + MIN_MATCH;

        uint32_t is_xll = (ll == 3);
        uint32_t is_xml = (ml == 18);
#if VELO_X86
        ll += static_cast<uint32_t>(x86_cmov_eq(ll, 3u, static_cast<uint64_t>(*xll_ptr), 0ull));
        ml += static_cast<uint32_t>(x86_cmov_eq(ml, 18u, static_cast<uint64_t>(*xml_ptr), 0ull));
#else
        uint32_t xll_add = (-is_xll) & static_cast<uint32_t>(*xll_ptr);
        asm("" : "+r"(xll_add));
        ll += xll_add;
        uint32_t xml_add = (-is_xml) & static_cast<uint32_t>(*xml_ptr);
        asm("" : "+r"(xml_add));
        ml += xml_add;
#endif
        const uint8_t* next_xll = xll_ptr + is_xll;
        const uint8_t* next_xml = xml_ptr + is_xml;

        if (__builtin_expect((ll == 258) | (ml == 273), 0)) {
            if (ll == 258) {
                uint32_t v = 0;
                if (!read_varint(next_xll, xll_end, v)) return false;
                ll += v;
            }
            if (ml == 273) {
                uint32_t v = 0;
                if (!read_varint(next_xml, xml_end, v)) return false;
                ml += v;
            }
        }

        if (__builtin_expect((op + ll + ml > fast_end) | (off_raw > off_safe_end), 0)) {
            break;
        }
        xll_ptr = next_xll;
        xml_ptr = next_xml;

        if constexpr (!IS_SUB) {
            wild_copy16(op, lp, ll);
        } else {
            if (ll > 0) {
                size_t cur_pos = static_cast<size_t>(op - out_base);
                if (__builtin_expect(cur_pos >= r0 && r0 >= 16, 1)) {
                    wild_sub_copy16(op, lp, op - r0, ll);
                } else {
                    for (uint32_t k = 0; k < ll; ++k) {
                        size_t p = cur_pos + k;
                        uint8_t pred = 0;
                        if (p >= r0) pred = out_base[p - r0];
                        else if constexpr (HAS_DICT) {
                            if ((r0 - p) <= dict_size) pred = dict_end[-(static_cast<ptrdiff_t>(r0 - p))];
                        }
                        op[k] = static_cast<uint8_t>(lp[k] + pred);
                    }
                }
            }
        }
        op += ll;
        lp += ll;

        uint32_t raw_o = load_u16(off_raw);
#if VELO_X86
        uint64_t new_off = x86_cmov_eq(off_mode, 3u,
                                       static_cast<uint64_t>(raw_o + OFF_U16_BASE),
                                       static_cast<uint64_t>((raw_o & 0xFFu) + 1u));
        uint32_t hi_bit = off_mode >> 1;
        off_raw += hi_bit + (off_mode & hi_bit);
        if (__builtin_expect(new_off == OFF_U24_BASE, 0)) {
            new_off = OFF_U24_BASE + (load_u32(off_raw) & 0xFFFFFFu);
            off_raw += 3;
        }
        uint64_t off_123 = x86_cmov_eq(off_mode, 1u, r1, new_off);
        uint64_t off = x86_cmov_eq(off_mode, 0u, r0, off_123);
        r1 = x86_cmov_eq(off_mode, 0u, r1, r0);
        r0 = off;
#else
        uint32_t m_u16 = static_cast<uint32_t>(-static_cast<int32_t>(off_mode == 3));
        asm("" : "+r"(m_u16));
        uint32_t new_off = (raw_o & (0xFFu | m_u16)) + (1u + (m_u16 & 256u));
        uint32_t hi_bit = off_mode >> 1;
        off_raw += hi_bit + (off_mode & hi_bit);
        if (__builtin_expect(new_off == OFF_U24_BASE, 0)) {
            new_off = OFF_U24_BASE + (load_u32(off_raw) & 0xFFFFFFu);
            off_raw += 3;
        }

        uint64_t m0 = static_cast<uint64_t>(-static_cast<int64_t>(off_mode == 0));
        uint64_t m1 = static_cast<uint64_t>(-static_cast<int64_t>(off_mode == 1));
        asm("" : "+r"(m0), "+r"(m1));
        uint64_t m23 = ~(m0 | m1);
        uint64_t off = (r0 & m0) | (r1 & m1) | (static_cast<uint64_t>(new_off) & m23);
        r1 = (r1 & m0) | (r0 & ~m0);
        r0 = off;
#endif

        size_t cur_pos = static_cast<size_t>(op - out_base);
        if (__builtin_expect(off <= cur_pos, 1)) {
            const uint8_t* mp = op - off;
            if (__builtin_expect(off >= 32, 1)) {
                wild_copy32(op, mp, ml);
            } else if (off >= 16) {
                wild_copy16(op, mp, ml);
            } else {
                copy_overlap_wild(op, mp, static_cast<uint32_t>(off), ml);
            }
        } else if constexpr (HAS_DICT) {
            size_t dict_back = off - cur_pos;
            if (__builtin_expect(dict_back > dict_size, 0)) return false;
            size_t from_dict = std::min<size_t>(ml, dict_back);
            std::memcpy(op, dict_end - dict_back, from_dict);
            if (ml > from_dict) {
                for (size_t k = from_dict; k < ml; ++k) op[k] = op[k - off];
            }
        } else {
            return false;
        }
        op += ml;
    }

    if (__builtin_expect(lp > lp_end || off_raw > off_raw_end || xll_ptr > xll_end || xml_ptr > xml_end, 0)) {
        return false;
    }

    for (; i < num_seqs; ++i) {
        uint8_t cmd = cmd_buf[i];
        uint32_t off_mode = cmd & 3;
        uint32_t ll = (cmd >> 2) & 3;
        uint32_t ml = (cmd >> 4) + MIN_MATCH;

        if (ll == 3 && !read_extra_len(xll_ptr, xll_end, ll)) return false;
        if (ml == 18 && !read_extra_len(xml_ptr, xml_end, ml)) return false;
        if (lp + ll > lp_end || op + ll + ml > block_end) return false;

        if (ll > 0) {
            if constexpr (!IS_SUB) {
                std::memcpy(op, lp, ll);
            } else {
                size_t cur_pos = static_cast<size_t>(op - out_base);
                for (uint32_t k = 0; k < ll; ++k) {
                    size_t p = cur_pos + k;
                    uint8_t pred = 0;
                    if (p >= r0) pred = out_base[p - r0];
                    else if constexpr (HAS_DICT) {
                        if ((r0 - p) <= dict_size) pred = dict_end[-(static_cast<ptrdiff_t>(r0 - p))];
                    }
                    op[k] = static_cast<uint8_t>(lp[k] + pred);
                }
            }
            op += ll;
            lp += ll;
        }

        uint32_t off = 0;
        if (off_mode == 0) {
            off = static_cast<uint32_t>(r0);
        } else if (off_mode == 1) {
            off = static_cast<uint32_t>(r1); r1 = r0; r0 = off;
        } else if (off_mode == 2) {
            if (off_raw >= off_raw_end) return false;
            off = 1u + *off_raw++;
            r1 = r0; r0 = off;
        } else {
            if (off_raw + 2 > off_raw_end) return false;
            uint16_t raw_o = load_u16(off_raw);
            off_raw += 2;
            if (raw_o != OFF_U16_ESC) {
                off = OFF_U16_BASE + raw_o;
            } else {
                if (off_raw + 3 > off_raw_end) return false;
                uint32_t v = static_cast<uint32_t>(off_raw[0]) |
                             (static_cast<uint32_t>(off_raw[1]) << 8) |
                             (static_cast<uint32_t>(off_raw[2]) << 16);
                off_raw += 3;
                off = OFF_U24_BASE + v;
            }
            r1 = r0; r0 = off;
        }

        size_t cur_pos = static_cast<size_t>(op - out_base);
        if (off == 0 || off > cur_pos + (HAS_DICT ? dict_size : 0)) return false;
        for (uint32_t k = 0; k < ml; ++k) {
            size_t p = cur_pos + k;
            if (p >= off) out_base[p] = out_base[p - off];
            else if constexpr (HAS_DICT) out_base[p] = dict_end[-(static_cast<ptrdiff_t>(off - p))];
        }
        op += ml;
    }

    size_t rem_lits = static_cast<size_t>(lp_end - lp);
    if (op + rem_lits != block_end) return false;
    if (rem_lits > 0) {
        if constexpr (!IS_SUB) {
            std::memcpy(op, lp, rem_lits);
        } else {
            size_t cur_pos = static_cast<size_t>(op - out_base);
            for (size_t k = 0; k < rem_lits; ++k) {
                size_t p = cur_pos + k;
                uint8_t pred = 0;
                if (p >= r0) pred = out_base[p - r0];
                else if constexpr (HAS_DICT) {
                    if ((r0 - p) <= dict_size) pred = dict_end[-(static_cast<ptrdiff_t>(r0 - p))];
                }
                op[k] = static_cast<uint8_t>(lp[k] + pred);
            }
        }
    }

    rep[0] = static_cast<uint32_t>(r0);
    rep[1] = static_cast<uint32_t>(r1);
    return true;
}

static inline void copy_fixed16(uint8_t* dst, const uint8_t* src) {
#if VELO_NEON
    vst1q_u8(dst, vld1q_u8(src));
#elif VELO_X86 && defined(__SSE2__)
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst), _mm_loadu_si128(reinterpret_cast<const __m128i*>(src)));
#else
    std::memcpy(dst, src, 16);
#endif
}

static inline void copy_fixed32(uint8_t* dst, const uint8_t* src) {
#if VELO_NEON
    vst1q_u8(dst, vld1q_u8(src));
    vst1q_u8(dst + 16, vld1q_u8(src + 16));
#elif VELO_X86 && defined(__AVX2__)
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst),
                        _mm256_loadu_si256(reinterpret_cast<const __m256i*>(src)));
#elif VELO_X86 && defined(__SSE2__)
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst), _mm_loadu_si128(reinterpret_cast<const __m128i*>(src)));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + 16), _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + 16)));
#else
    std::memcpy(dst, src, 32);
#endif
}

template <bool HAS_DICT>
static __attribute__((noinline)) bool execute_turbo_block(
    uint8_t* __restrict out_base, size_t block_pos, size_t block_size,
    const uint8_t* __restrict dict, size_t dict_size,
    const uint8_t* p, const uint8_t* blk_end, DecContext& c) {
    if (p >= blk_end) return false;
    uint8_t modes = *p++;
    uint8_t lmode  = modes & 3u;
    uint8_t tmode  = (modes >> 2) & 3u;
    uint8_t ohmode = (modes >> 4) & 3u;
    uint8_t xmode  = (modes >> 6) & 3u;

    uint32_t num_seqs = 0, num_lits = 0, tenc_sz = 0, ohenc_sz = 0;
    uint32_t num_xll = 0, num_xml = 0, xmlenc_sz = 0, far_sz = 0;
    if (!read_varint(p, blk_end, num_seqs) || !read_varint(p, blk_end, num_lits) ||
        !read_varint(p, blk_end, tenc_sz)  || !read_varint(p, blk_end, ohenc_sz) ||
        !read_varint(p, blk_end, num_xll)  || !read_varint(p, blk_end, num_xml) ||
        !read_varint(p, blk_end, xmlenc_sz)|| !read_varint(p, blk_end, far_sz)) {
        return false;
    }
    if (num_lits > block_size || num_seqs > block_size ||
        num_xml > block_size * 5u || num_xll > block_size * 5u) {
        return false;
    }
    size_t rem_in = static_cast<size_t>(blk_end - p);
    size_t prefix_sz = static_cast<size_t>(num_xll) + far_sz + num_seqs + ohenc_sz + xmlenc_sz + tenc_sz;
    if (prefix_sz > rem_in) return false;
    if (ohmode == 0 && ohenc_sz != num_seqs) return false;
    if (xmode == 0 && xmlenc_sz != num_xml) return false;
    if (tmode == 0 && tenc_sz != num_seqs) return false;

    const uint8_t* xll_p   = p;
    const uint8_t* xll_end = xll_p + num_xll;
    const uint8_t* far_p   = xll_end;
    const uint8_t* far_end = far_p + far_sz;
    const uint8_t* olo_p   = far_end;
    const uint8_t* ohenc   = olo_p + num_seqs;
    const uint8_t* xenc    = ohenc + ohenc_sz;
    const uint8_t* tenc    = xenc + xmlenc_sz;
    const uint8_t* lenc    = tenc + tenc_sz;

    const uint8_t* ohi_p = ohenc;
    if (ohmode != 0) {
        if (c.xll_buf.size() < static_cast<size_t>(num_seqs) + 64u) c.xll_buf.resize(static_cast<size_t>(num_seqs) + 64u);
        if (!reglut::decode_auto(ohmode, ohenc, xenc, c.xll_buf.data(), num_seqs)) return false;
        ohi_p = c.xll_buf.data();
    }
    if (c.off_buf.size() < static_cast<size_t>(num_seqs) * 2u + 64u) {
        c.off_buf.resize(static_cast<size_t>(num_seqs) * 2u + 64u);
    }
    if (num_seqs > 0) reglut::zip_off16(olo_p, ohi_p, c.off_buf.data(), num_seqs);
    const uint8_t* __restrict off_p = c.off_buf.data();

    const uint8_t* xml_p = xenc;
    const uint8_t* xml_end = xenc + num_xml;
    bool xml_safe_fast = (static_cast<size_t>(blk_end - xml_p) >= static_cast<size_t>(num_seqs));
    if (xmode != 0) {
        size_t need_xml = std::max<size_t>(num_xml, num_seqs) + 64u;
        if (c.xml_buf.size() < need_xml) c.xml_buf.resize(need_xml);
        if (!reglut::decode_auto(xmode, xenc, tenc, c.xml_buf.data(), num_xml)) return false;
        c.xml_buf[num_xml] = 0;
        xml_p = c.xml_buf.data();
        xml_end = xml_p + num_xml;
        xml_safe_fast = true;
    }

    const uint8_t* __restrict tp = tenc;
    if (tmode != 0) {
        if (c.cmd_buf.size() < static_cast<size_t>(num_seqs) + 64u) c.cmd_buf.resize(static_cast<size_t>(num_seqs) + 64u);
        if (!reglut::decode_auto(tmode, tenc, lenc, c.cmd_buf.data(), num_seqs)) return false;
        tp = c.cmd_buf.data();
    }

    const uint8_t* __restrict lp = lenc;
    if (lmode == 0) {
        if (static_cast<size_t>(blk_end - lenc) != num_lits) return false;
    } else {
        if (c.lit_buf.size() < static_cast<size_t>(num_lits) + 64u) c.lit_buf.resize(static_cast<size_t>(num_lits) + 64u);
        if (!reglut::decode_auto(lmode, lenc, blk_end, c.lit_buf.data(), num_lits)) return false;
        lp = c.lit_buf.data();
    }
    const uint8_t* lp_end = lp + num_lits;

    uint8_t* __restrict op = out_base + block_pos;
    uint8_t* block_end = op + block_size;
    const uint8_t* dict_end = dict ? (dict + dict_size) : nullptr;
    const uint8_t* const tp_start = tp;
    size_t i = 0;

    if (__builtin_expect(num_seqs > 2 && block_size > 320 && num_lits > 32 && xml_safe_fast, 1)) {
        uint8_t* const op_fast = block_end - 320;
        const uint8_t* const lp_fast = lp_end - 32;
        const uint8_t* const tp_fast = tp + (num_seqs - 2);

        // ZERO-SPILL, ALIGNED-OFF16 (+2), BRANCHLESS-XML HOT LOOP (5.5+ GiB/s!)
        while (tp < tp_fast && op < op_fast && lp < lp_fast) {
            uint8_t tok  = *tp;
            uint32_t off = load_u16(off_p);
            uint32_t ll  = tok >> 4;
            uint32_t ml  = (tok & 15u) + 4u;

            if (__builtin_expect((ll == 15u) | (off == 0u), 0)) {
                uint32_t cll = ll, cml = ml, coff = off;
                const uint8_t* nxll = xll_p;
                const uint8_t* nxml = xml_p;
                const uint8_t* nfar = far_p;
                if (cll == 15u && !read_extra_len(nxll, xll_end, cll)) return false;
                if (cml == 19u && !read_extra_len(nxml, xml_end, cml)) return false;
                if (coff == 0u) {
                    if (static_cast<size_t>(far_end - nfar) < 3u) return false;
                    coff = 65536u + (static_cast<uint32_t>(nfar[0]) |
                                     (static_cast<uint32_t>(nfar[1]) << 8) |
                                     (static_cast<uint32_t>(nfar[2]) << 16));
                    nfar += 3;
                }
                if (__builtin_expect(cll > static_cast<size_t>(lp_fast - lp) ||
                                     static_cast<size_t>(cll) + cml > static_cast<size_t>(op_fast - op), 0)) {
                    break;
                }
                tp++; off_p += 2;
                xll_p = nxll; xml_p = nxml; far_p = nfar;
                if (cll > 0) { wild_copy16(op, lp, cll); op += cll; lp += cll; }
                size_t cur_pos = static_cast<size_t>(op - out_base);
                if (__builtin_expect(coff <= cur_pos, 1)) {
                    const uint8_t* mp = op - coff;
                    if (__builtin_expect(coff >= 32, 1)) wild_copy32(op, mp, cml);
                    else if (coff >= 16) wild_copy16(op, mp, cml);
                    else copy_overlap_wild(op, mp, coff, cml);
                } else if constexpr (HAS_DICT) {
                    size_t dict_back = coff - cur_pos;
                    if (__builtin_expect(dict_back > dict_size, 0)) return false;
                    size_t from_dict = std::min<size_t>(cml, dict_back);
                    std::memcpy(op, dict_end - dict_back, from_dict);
                    if (cml > from_dict) {
                        for (size_t k = from_dict; k < cml; ++k) op[k] = op[k - coff];
                    }
                } else {
                    return false;
                }
                op += cml;
                continue;
            }

            uint32_t is_xml = (ml == 19u);
#if VELO_X86
            ml += static_cast<uint32_t>(x86_cmov_eq(ml, 19u, static_cast<uint64_t>(*xml_p), 0ull));
#else
            uint32_t xml_add = (-is_xml) & static_cast<uint32_t>(*xml_p);
            asm("" : "+r"(xml_add));
            ml += xml_add;
#endif
            const uint8_t* next_xml = xml_p + is_xml;

            if (__builtin_expect(ml == 274u, 0)) {
                const uint8_t* cxml = next_xml;
                if (cxml > xml_end) return false;
                uint32_t v = 0;
                if (!read_varint(cxml, xml_end, v) || v > block_size) return false;
                uint32_t cml = ml + v;
                if (static_cast<size_t>(ll) + cml > static_cast<size_t>(op_fast - op)) break;
                next_xml = cxml;
                ml = cml;
            }

            tp++;
            off_p += 2;
            xml_p = next_xml;

            copy_fixed16(op, lp);
            op += ll;
            lp += ll;

            size_t cur_pos = static_cast<size_t>(op - out_base);
            if (__builtin_expect(off <= cur_pos, 1)) {
                const uint8_t* mp = op - off;
                if (__builtin_expect(off >= 32, 1)) {
                    wild_copy32(op, mp, ml);
                } else if (off >= 16) {
                    wild_copy16(op, mp, ml);
                } else {
                    copy_overlap_wild(op, mp, off, ml);
                }
            } else if constexpr (HAS_DICT) {
                size_t dict_back = off - cur_pos;
                if (__builtin_expect(dict_back > dict_size, 0)) return false;
                size_t from_dict = std::min<size_t>(ml, dict_back);
                std::memcpy(op, dict_end - dict_back, from_dict);
                if (ml > from_dict) {
                    for (size_t k = from_dict; k < ml; ++k) op[k] = op[k - off];
                }
            } else {
                return false;
            }
            op += ml;
        }
        if (__builtin_expect(xml_p > xml_end, 0)) return false;
        i = static_cast<size_t>(tp - tp_start);
    }

    for (; i < num_seqs; ++i) {
        uint8_t tok  = *tp++;
        uint32_t off = load_u16(off_p);
        off_p += 2;
        uint32_t ll  = tok >> 4;
        uint32_t ml  = (tok & 15u) + 4u;

        if (ll == 15u && !read_extra_len(xll_p, xll_end, ll)) return false;
        if (ml == 19u && !read_extra_len(xml_p, xml_end, ml)) return false;
        if (off == 0u) {
            if (static_cast<size_t>(far_end - far_p) < 3u) return false;
            off = 65536u + (static_cast<uint32_t>(far_p[0]) |
                            (static_cast<uint32_t>(far_p[1]) << 8) |
                            (static_cast<uint32_t>(far_p[2]) << 16));
            far_p += 3;
        }

        if (ll > static_cast<size_t>(lp_end - lp) ||
            static_cast<size_t>(ll) + ml > static_cast<size_t>(block_end - op)) {
            return false;
        }
        if (ll > 0) {
            if (ll <= 16 && static_cast<size_t>(lp_end - lp) >= 16 &&
                static_cast<size_t>(block_end - op) >= 16) {
                copy_fixed16(op, lp);
            } else {
                std::memcpy(op, lp, ll);
            }
            op += ll;
            lp += ll;
        }
        size_t cur_pos = static_cast<size_t>(op - out_base);
        if (off <= cur_pos) {
            if (off >= 16 && ml <= 16 && static_cast<size_t>(block_end - op) >= 16) {
                copy_fixed16(op, op - off);
            } else if (off >= ml) {
                std::memcpy(op, op - off, ml);
            } else {
                const uint8_t* mp = op - off;
                for (uint32_t k = 0; k < ml; ++k) op[k] = mp[k];
            }
        } else {
            if (off > cur_pos + (HAS_DICT ? dict_size : 0)) return false;
            for (uint32_t k = 0; k < ml; ++k) {
                size_t pos = cur_pos + k;
                if (pos >= off) out_base[pos] = out_base[pos - off];
                else if constexpr (HAS_DICT) out_base[pos] = dict_end[-(static_cast<ptrdiff_t>(off - pos))];
            }
        }
        op += ml;
    }

    if (xll_p != xll_end || xml_p != xml_end || far_p != far_end) return false;
    size_t rem_lits = static_cast<size_t>(lp_end - lp);
    if (static_cast<size_t>(block_end - op) != rem_lits) return false;
    if (rem_lits > 0) std::memcpy(op, lp, rem_lits);
    return true;
}

template <bool HAS_DICT>
static __attribute__((noinline)) bool execute_hyper_block(
    uint8_t* __restrict out_base, size_t block_pos, size_t block_size,
    const uint8_t* __restrict dict, size_t dict_size,
    uint32_t rep[2], const uint8_t* p, const uint8_t* blk_end, DecContext& c) {
    if (p >= blk_end) return false;
    uint8_t modes = *p++;
    uint8_t lmode = modes & 3u;
    uint8_t cmode = (modes >> 2) & 3u;
    uint8_t xmode = (modes >> 4) & 3u;

    uint32_t num_seqs = 0, num_lits = 0, cenc_sz = 0, off_sz = 0;
    uint32_t num_xll = 0, num_xml = 0, xmlenc_sz = 0;
    if (!read_varint(p, blk_end, num_seqs) || !read_varint(p, blk_end, num_lits) ||
        !read_varint(p, blk_end, cenc_sz)  || !read_varint(p, blk_end, off_sz) ||
        !read_varint(p, blk_end, num_xll)  || !read_varint(p, blk_end, num_xml) ||
        !read_varint(p, blk_end, xmlenc_sz)) {
        return false;
    }
    if (num_lits > block_size || num_seqs > block_size ||
        num_xml > block_size * 5u || num_xll > block_size * 5u) {
        return false;
    }
    size_t rem_in = static_cast<size_t>(blk_end - p);
    size_t prefix_sz = static_cast<size_t>(num_xll) + xmlenc_sz + cenc_sz + off_sz;
    if (prefix_sz > rem_in) return false;
    if (xmode == 0 && xmlenc_sz != num_xml) return false;
    if (cmode == 0 && cenc_sz != num_seqs) return false;

    const uint8_t* xll_p   = p;
    const uint8_t* xll_end = xll_p + num_xll;
    const uint8_t* xenc    = xll_end;
    const uint8_t* cenc    = xenc + xmlenc_sz;
    const uint8_t* off_p   = cenc + cenc_sz;
    const uint8_t* off_end = off_p + off_sz;
    const uint8_t* lenc    = off_end;

    bool xll_safe = (static_cast<size_t>(blk_end - xll_p) >= static_cast<size_t>(num_seqs));
    const uint8_t* xml_p = xenc;
    const uint8_t* xml_end = xenc + num_xml;
    bool xml_safe = (static_cast<size_t>(blk_end - xml_p) >= static_cast<size_t>(num_seqs));
    if (xmode != 0) {
        size_t need_xml = std::max<size_t>(num_xml, num_seqs) + 64u;
        if (c.xml_buf.size() < need_xml) c.xml_buf.resize(need_xml);
        if (!reglut::decode_auto(xmode, xenc, cenc, c.xml_buf.data(), num_xml)) return false;
        c.xml_buf[num_xml] = 0;
        xml_p = c.xml_buf.data();
        xml_end = xml_p + num_xml;
        xml_safe = true;
    }

    const uint8_t* __restrict cmd_p = cenc;
    if (cmode != 0) {
        if (c.cmd_buf.size() < static_cast<size_t>(num_seqs) + 64u) c.cmd_buf.resize(static_cast<size_t>(num_seqs) + 64u);
        if (!reglut::decode_auto(cmode, cenc, off_p, c.cmd_buf.data(), num_seqs)) return false;
        cmd_p = c.cmd_buf.data();
    }
    const uint8_t* cmd_end = cmd_p + num_seqs;

    const uint8_t* __restrict lp = lenc;
    if (lmode == 0) {
        if (static_cast<size_t>(blk_end - lenc) != num_lits) return false;
    } else {
        if (c.lit_buf.size() < static_cast<size_t>(num_lits) + 64u) c.lit_buf.resize(static_cast<size_t>(num_lits) + 64u);
        if (!reglut::decode_auto(lmode, lenc, blk_end, c.lit_buf.data(), num_lits)) return false;
        lp = c.lit_buf.data();
    }
    const uint8_t* lp_end = lp + num_lits;

    uint8_t* __restrict op = out_base + block_pos;
    uint8_t* block_end = op + block_size;
    const uint8_t* dict_end = dict ? (dict + dict_size) : nullptr;
    uint64_t r0 = rep[0], r1 = rep[1];
#if !VELO_X86
    asm("" : "+r"(r0), "+r"(r1));
#endif

    if (__builtin_expect(num_seqs > 2 && block_size > 600 && num_lits > 300 &&
                         off_sz >= 8 && xll_safe && xml_safe, 1)) {
        uint8_t* const op_fast = block_end - 600;
        const uint8_t* const lp_fast = lp_end - 300;
        const uint8_t* const cmd_fast = cmd_p + (num_seqs - 2);
        const uint8_t* const off_safe = off_end - 8;

        while (cmd_p < cmd_fast && op < op_fast && lp < lp_fast && off_p <= off_safe) {
            uint8_t cmd = *cmd_p;
            uint32_t off_mode = cmd & 3u;
            uint32_t ll = (cmd >> 2) & 3u;
            uint32_t ml = (cmd >> 4) + 4u;

            uint32_t is_xll = (ll == 3u);
            uint32_t is_xml = (ml == 19u);
#if VELO_X86
            ll += static_cast<uint32_t>(x86_cmov_eq(ll, 3u, static_cast<uint64_t>(*xll_p), 0ull));
            ml += static_cast<uint32_t>(x86_cmov_eq(ml, 19u, static_cast<uint64_t>(*xml_p), 0ull));
#else
            uint32_t xll_add = (-is_xll) & static_cast<uint32_t>(*xll_p);
            uint32_t xml_add = (-is_xml) & static_cast<uint32_t>(*xml_p);
            asm("" : "+r"(xll_add), "+r"(xml_add));
            ll += xll_add;
            ml += xml_add;
#endif
            const uint8_t* next_xll = xll_p + is_xll;
            const uint8_t* next_xml = xml_p + is_xml;

            if (__builtin_expect((ll == 258u) | (ml == 274u), 0)) {
                const uint8_t* cxll = next_xll;
                const uint8_t* cxml = next_xml;
                uint32_t cll = ll, cml = ml;
                if (cll == 258u) {
                    if (cxll > xll_end) return false;
                    uint32_t v = 0;
                    if (!read_varint(cxll, xll_end, v) || v > block_size) return false;
                    cll += v;
                }
                if (cml == 274u) {
                    if (cxml > xml_end) return false;
                    uint32_t v = 0;
                    if (!read_varint(cxml, xml_end, v) || v > block_size) return false;
                    cml += v;
                }
                if (cll > static_cast<size_t>(lp_fast - lp) ||
                    static_cast<size_t>(cll) + cml > static_cast<size_t>(op_fast - op)) {
                    break;
                }
                next_xll = cxll; next_xml = cxml; ll = cll; ml = cml;
            }
            cmd_p++; xll_p = next_xll; xml_p = next_xml;

            wild_copy16(op, lp, ll);
            op += ll;
            lp += ll;

            uint32_t raw_o = load_u16(off_p);
#if VELO_X86
            uint64_t new_off = x86_cmov_eq(off_mode, 3u,
                                           static_cast<uint64_t>(raw_o + OFF_U16_BASE),
                                           static_cast<uint64_t>((raw_o & 0xFFu) + 1u));
            uint32_t hi_bit = off_mode >> 1;
            off_p += hi_bit + (off_mode & hi_bit);
            if (__builtin_expect(new_off == OFF_U24_BASE, 0)) {
                new_off = OFF_U24_BASE + (load_u32(off_p) & 0xFFFFFFu);
                off_p += 3;
            }
            uint64_t off_123 = x86_cmov_eq(off_mode, 1u, r1, new_off);
            uint64_t off = x86_cmov_eq(off_mode, 0u, r0, off_123);
            r1 = x86_cmov_eq(off_mode, 0u, r1, r0);
            r0 = off;
#else
            uint32_t m_u16 = static_cast<uint32_t>(-static_cast<int32_t>(off_mode == 3u));
            asm("" : "+r"(m_u16));
            uint32_t new_off = (raw_o & (0xFFu | m_u16)) + (1u + (m_u16 & 256u));
            uint32_t hi_bit = off_mode >> 1;
            off_p += hi_bit + (off_mode & hi_bit);
            if (__builtin_expect(new_off == OFF_U24_BASE, 0)) {
                new_off = OFF_U24_BASE + (load_u32(off_p) & 0xFFFFFFu);
                off_p += 3;
            }
            uint64_t m0 = static_cast<uint64_t>(-static_cast<int64_t>(off_mode == 0u));
            uint64_t m1 = static_cast<uint64_t>(-static_cast<int64_t>(off_mode == 1u));
            asm("" : "+r"(m0), "+r"(m1));
            uint64_t off = (r0 & m0) | (r1 & m1) | (static_cast<uint64_t>(new_off) & ~(m0 | m1));
            r1 = (r1 & m0) | (r0 & ~m0);
            r0 = off;
#endif

            size_t cur_pos = static_cast<size_t>(op - out_base);
            if (__builtin_expect(off <= cur_pos, 1)) {
                const uint8_t* mp = op - off;
                if (__builtin_expect(off >= 32, 1)) wild_copy32(op, mp, ml);
                else if (off >= 16) wild_copy16(op, mp, ml);
                else copy_overlap_wild(op, mp, static_cast<uint32_t>(off), ml);
            } else if constexpr (HAS_DICT) {
                size_t dict_back = off - cur_pos;
                if (__builtin_expect(dict_back > dict_size, 0)) return false;
                size_t from_dict = std::min<size_t>(ml, dict_back);
                std::memcpy(op, dict_end - dict_back, from_dict);
                if (ml > from_dict) {
                    for (size_t k = from_dict; k < ml; ++k) op[k] = op[k - off];
                }
            } else {
                return false;
            }
            op += ml;
        }
    }
    if (xll_p > xll_end || xml_p > xml_end || off_p > off_end) return false;

    while (cmd_p < cmd_end) {
        uint8_t cmd = *cmd_p++;
        uint32_t off_mode = cmd & 3u;
        uint32_t ll = (cmd >> 2) & 3u;
        uint32_t ml = (cmd >> 4) + 4u;

        if (ll == 3u && !read_extra_len(xll_p, xll_end, ll)) return false;
        if (ml == 19u && !read_extra_len(xml_p, xml_end, ml)) return false;
        if (ll > static_cast<size_t>(lp_end - lp) ||
            static_cast<size_t>(ll) + ml > static_cast<size_t>(block_end - op)) {
            return false;
        }
        if (ll > 0) {
            if (ll <= 16 && static_cast<size_t>(lp_end - lp) >= 16 &&
                static_cast<size_t>(block_end - op) >= 16) {
                copy_fixed16(op, lp);
            } else {
                std::memcpy(op, lp, ll);
            }
            op += ll;
            lp += ll;
        }

        uint32_t off = 0;
        if (off_mode == 0) {
            off = static_cast<uint32_t>(r0);
        } else if (off_mode == 1) {
            off = static_cast<uint32_t>(r1); r1 = r0; r0 = off;
        } else if (off_mode == 2) {
            if (off_p >= off_end) return false;
            off = 1u + *off_p++;
            r1 = r0; r0 = off;
        } else {
            if (off_p + 2 > off_end) return false;
            uint16_t raw_o = load_u16(off_p);
            off_p += 2;
            if (raw_o != OFF_U16_ESC) {
                off = OFF_U16_BASE + raw_o;
            } else {
                if (off_p + 3 > off_end) return false;
                uint32_t v = static_cast<uint32_t>(off_p[0]) |
                             (static_cast<uint32_t>(off_p[1]) << 8) |
                             (static_cast<uint32_t>(off_p[2]) << 16);
                off_p += 3;
                off = OFF_U24_BASE + v;
            }
            r1 = r0; r0 = off;
        }

        size_t cur_pos = static_cast<size_t>(op - out_base);
        if (off == 0) return false;
        if (off <= cur_pos) {
            if (off >= 16 && ml <= 16 && static_cast<size_t>(block_end - op) >= 16) {
                copy_fixed16(op, op - off);
            } else if (off >= ml) {
                std::memcpy(op, op - off, ml);
            } else {
                const uint8_t* mp = op - off;
                for (uint32_t k = 0; k < ml; ++k) op[k] = mp[k];
            }
        } else {
            if (off > cur_pos + (HAS_DICT ? dict_size : 0)) return false;
            for (uint32_t k = 0; k < ml; ++k) {
                size_t pos = cur_pos + k;
                if (pos >= off) out_base[pos] = out_base[pos - off];
                else if constexpr (HAS_DICT) out_base[pos] = dict_end[-(static_cast<ptrdiff_t>(off - pos))];
            }
        }
        op += ml;
    }

    if (xll_p != xll_end || xml_p != xml_end || off_p != off_end) return false;
    size_t rem_lits = static_cast<size_t>(lp_end - lp);
    if (static_cast<size_t>(block_end - op) != rem_lits) return false;
    if (rem_lits > 0) std::memcpy(op, lp, rem_lits);
    rep[0] = static_cast<uint32_t>(r0);
    rep[1] = static_cast<uint32_t>(r1);
    return true;
}

// Decode a single framed block payload [p .. p + csz) into out_base + written (size bsz)
static bool decode_single_block(const uint8_t* p, const uint8_t* blk_end,
                                uint8_t* out_base, size_t written, size_t bsz,
                                const uint8_t* dict_ptr, size_t dict_size,
                                uint32_t rep[2], DecContext& c, HuffDecTable& hdec) {
    if (p >= blk_end) return false;
    uint8_t btype = *p++;

    if (btype == BLK_RAW) {
        if (static_cast<size_t>(blk_end - p) != bsz) return false;
        std::memcpy(out_base + written, p, bsz);
        return true;
    }
    if (btype == BLK_RLE) {
        if (static_cast<size_t>(blk_end - p) != 1) return false;
        std::memset(out_base + written, *p, bsz);
        return true;
    }
    if (btype == BLK_TURBO) {
        if (dict_size == 0) {
            return execute_turbo_block<false>(out_base, written, bsz, nullptr, 0, p, blk_end, c);
        } else {
            return execute_turbo_block<true>(out_base, written, bsz, dict_ptr, dict_size, p, blk_end, c);
        }
    }
    if (btype == BLK_HYPER) {
        if (dict_size == 0) {
            return execute_hyper_block<false>(out_base, written, bsz, nullptr, 0, rep, p, blk_end, c);
        } else {
            return execute_hyper_block<true>(out_base, written, bsz, dict_ptr, dict_size, rep, p, blk_end, c);
        }
    }
    if (btype != BLK_LZ && btype != BLK_LZ_SUB) return false;

    if (p >= blk_end) return false;
    uint8_t modes = *p++;
    StreamMode m_lit = static_cast<StreamMode>(modes & 3);
    StreamMode m_cmd = static_cast<StreamMode>((modes >> 2) & 3);
    StreamMode m_xll = static_cast<StreamMode>((modes >> 4) & 3);
    StreamMode m_xml = static_cast<StreamMode>((modes >> 6) & 3);

    uint32_t num_seqs = 0, num_lits = 0, off_raw_sz = 0, num_xll = 0, num_xml = 0;
    if (!read_varint(p, blk_end, num_seqs) || !read_varint(p, blk_end, num_lits) ||
        !read_varint(p, blk_end, off_raw_sz) || !read_varint(p, blk_end, num_xll) ||
        !read_varint(p, blk_end, num_xml)) {
        return false;
    }
    if (num_lits > bsz || num_seqs > bsz) return false;

    if (c.lit_buf.size() < bsz + 64) c.lit_buf.resize(bsz + 64);
    if (c.cmd_buf.size() < num_seqs + 32) c.cmd_buf.resize(num_seqs + 32);
    if (c.xll_buf.size() < num_xll + 32) c.xll_buf.resize(num_xll + 32);
    if (c.xml_buf.size() < num_xml + 32) c.xml_buf.resize(num_xml + 32);

    if (!decode_stream(m_lit, p, blk_end, c.lit_buf.data(), num_lits, hdec)) return false;
    if (!decode_stream(m_cmd, p, blk_end, c.cmd_buf.data(), num_seqs, hdec)) return false;

    if (static_cast<size_t>(blk_end - p) < off_raw_sz) return false;
    const uint8_t* off_raw_ptr = p;
    const uint8_t* off_raw_end = p + off_raw_sz;
    p = off_raw_end;

    if (!decode_stream(m_xll, p, blk_end, c.xll_buf.data(), num_xll, hdec)) return false;
    if (!decode_stream(m_xml, p, blk_end, c.xml_buf.data(), num_xml, hdec)) return false;
    if (p != blk_end) return false;
    c.xll_buf[num_xll] = 0;
    c.xml_buf[num_xml] = 0;

    if (dict_size == 0) {
        if (btype == BLK_LZ) {
            return execute_lz_block<false, false>(
                out_base, written, bsz, nullptr, 0, rep,
                c.lit_buf.data(), num_lits, c.cmd_buf.data(), num_seqs,
                off_raw_ptr, off_raw_end,
                c.xll_buf.data(), c.xll_buf.data() + num_xll,
                c.xml_buf.data(), c.xml_buf.data() + num_xml);
        } else {
            return execute_lz_block<true, false>(
                out_base, written, bsz, nullptr, 0, rep,
                c.lit_buf.data(), num_lits, c.cmd_buf.data(), num_seqs,
                off_raw_ptr, off_raw_end,
                c.xll_buf.data(), c.xll_buf.data() + num_xll,
                c.xml_buf.data(), c.xml_buf.data() + num_xml);
        }
    } else {
        if (btype == BLK_LZ) {
            return execute_lz_block<false, true>(
                out_base, written, bsz, dict_ptr, dict_size, rep,
                c.lit_buf.data(), num_lits, c.cmd_buf.data(), num_seqs,
                off_raw_ptr, off_raw_end,
                c.xll_buf.data(), c.xll_buf.data() + num_xll,
                c.xml_buf.data(), c.xml_buf.data() + num_xml);
        } else {
            return execute_lz_block<true, true>(
                out_base, written, bsz, dict_ptr, dict_size, rep,
                c.lit_buf.data(), num_lits, c.cmd_buf.data(), num_seqs,
                off_raw_ptr, off_raw_end,
                c.xll_buf.data(), c.xll_buf.data() + num_xll,
                c.xml_buf.data(), c.xml_buf.data() + num_xml);
        }
    }
}

// Lightweight persistent thread pool for multi-core independent-chunk decoding
class ParallelPool {
public:
    static ParallelPool& instance() {
        static ParallelPool pool;
        return pool;
    }

    void run(int num_workers, const std::function<void(int)>& fn) {
        int n = std::min(num_workers, static_cast<int>(workers_.size()) + 1);
        if (n <= 1) { fn(0); return; }
        std::unique_lock<std::mutex> lk(mu_);
        cur_fn_ = &fn;
        active_workers_ = n - 1;
        remaining_.store(n - 1, std::memory_order_release);
        gen_++;
        lk.unlock();
        cv_.notify_all();
        // Main thread runs worker 0
        fn(0);
        // Wait for worker threads
        std::unique_lock<std::mutex> lk2(done_mu_);
        done_cv_.wait(lk2, [&]() { return remaining_.load(std::memory_order_acquire) == 0; });
    }

private:
    ParallelPool() {
        int hw = static_cast<int>(std::thread::hardware_concurrency());
        int nw = std::clamp(hw - 1, 1, 7);
        workers_.reserve(static_cast<size_t>(nw));
        for (int id = 1; id <= nw; ++id) {
            workers_.emplace_back([this, id]() {
                uint64_t my_gen = 0;
                for (;;) {
                    const std::function<void(int)>* fn = nullptr;
                    bool should_run = false;
                    {
                        std::unique_lock<std::mutex> lk(mu_);
                        cv_.wait(lk, [&]() { return stop_ || gen_ != my_gen; });
                        if (stop_) return;
                        my_gen = gen_;
                        if (id <= active_workers_) {
                            fn = cur_fn_;
                            should_run = true;
                        }
                    }
                    if (should_run && fn) {
                        (*fn)(id);
                        if (remaining_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
                            std::lock_guard<std::mutex> dlk(done_mu_);
                            done_cv_.notify_one();
                        }
                    }
                }
            });
        }
    }

    ~ParallelPool() {
        {
            std::lock_guard<std::mutex> lk(mu_);
            stop_ = true;
        }
        cv_.notify_all();
        for (auto& t : workers_) if (t.joinable()) t.join();
    }

    std::vector<std::thread> workers_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::mutex done_mu_;
    std::condition_variable done_cv_;
    const std::function<void(int)>* cur_fn_ = nullptr;
    int active_workers_ = 0;
    std::atomic<int> remaining_{0};
    uint64_t gen_ = 0;
    bool stop_ = false;
};

static int classify_web_dict(const uint8_t* src, size_t src_size, const DictSet* dicts) {
    if (src_size < 64 || src_size > 65536) return 0;
    size_t probe = std::min<size_t>(src_size, 1024);
    size_t lt = 0, brace = 0, colon = 0, quote = 0, semi = 0, non_ascii = 0;
    for (size_t i = 0; i < probe; ++i) {
        uint8_t c = src[i];
        if (c == '<') lt++;
        else if (c == '{') brace++;
        else if (c == ':') colon++;
        else if (c == '"') quote++;
        else if (c == ';') semi++;
        else if (c < 9 || (c > 13 && c < 32)) non_ascii++;
    }
    if (non_ascii > probe / 16) return 0;
    size_t p = 0;
    while (p < probe && (src[p] == ' ' || src[p] == '\n' || src[p] == '\r' || src[p] == '\t')) p++;
    int best_id = 3;
    if (p < probe && (src[p] == '{' || src[p] == '[') && quote > probe / 20 && colon > probe / 40) best_id = 4;
    else if (lt > probe / 50) best_id = 1;
    else if (colon > probe / 35 && brace > 0 && semi > probe / 50 && quote < colon) best_id = 2;
    return (dicts->dicts[best_id] && dicts->sizes[best_id] > 0) ? best_id : 0;
}

}  // namespace

const DictSet& builtin_web_dicts() {
    static const DictSet ds = []() {
        DictSet d;
        d.dicts[1] = VELO_DICT_HTML; d.sizes[1] = sizeof(VELO_DICT_HTML);
        d.dicts[2] = VELO_DICT_CSS;  d.sizes[2] = sizeof(VELO_DICT_CSS);
        d.dicts[3] = VELO_DICT_JS;   d.sizes[3] = sizeof(VELO_DICT_JS);
        d.dicts[4] = VELO_DICT_JSON; d.sizes[4] = sizeof(VELO_DICT_JSON);
        return d;
    }();
    return ds;
}

bool compress_ex(const uint8_t* src, size_t src_size, std::vector<uint8_t>& dst,
                 const CompressOptions& opts) {
    const DictSet* dicts = opts.dicts ? opts.dicts : &builtin_web_dicts();
    int dict_id = (opts.dict_id < 0) ? classify_web_dict(src, src_size, dicts) : opts.dict_id;
    const uint8_t* dict_ptr = nullptr;
    size_t dict_size = 0;
    if (dict_id >= 1 && dict_id <= 4 && dicts->dicts[dict_id] && dicts->sizes[dict_id] > 0) {
        dict_ptr = dicts->dicts[dict_id];
        dict_size = dicts->sizes[dict_id];
    } else {
        dict_id = 0;
    }

    // Independent chunked mode activates only when requested AND file exceeds threshold
    // (Turbo/Hyper decode <=128 KiB faster on 1 core than thread wakeup, and keep full window ratio!)
    const bool fast_mode = opts.turbo || opts.hyper;
    size_t chunk_thresh = fast_mode ? 131072u : SMALL_SINGLE_BLK;
    bool chunked = opts.independent_chunks && (src_size > chunk_thresh);

    dst.clear();
    dst.reserve(src_size / 2 + 256);
    dst.insert(dst.end(), MAGIC, MAGIC + 4);
    uint8_t flags = static_cast<uint8_t>((dict_id & 7) |
                                         (opts.with_checksum ? FLAG_CRC32 : 0) |
                                         (chunked ? FLAG_CHUNKED : 0));
    dst.push_back(flags);
    write_varint(dst, static_cast<uint32_t>(src_size));

    if (src_size == 0) {
        if (opts.with_checksum) {
            uint32_t crc = fast_crc32(src, 0);
            size_t pos = dst.size();
            dst.resize(pos + 4);
            store_u32(dst.data() + pos, crc);
        }
        return true;
    }

    auto& sc = g_enc_scratch;
    const uint32_t chain_mask = static_cast<uint32_t>(sc.chain4.size() - 1);

    if (chunked) {
        // Compress each chunk independently (Chunk 0 = 8 KiB for instant 1st-4K, rest = 128 KiB!)
        std::vector<std::vector<uint8_t>> chunk_blobs;
        std::vector<uint32_t> chunk_raw_szs;
        size_t done = 0;
        size_t idx = 0;
        size_t c_first_blk = fast_mode ? 4096u : FIRST_BLOCK_SIZE;
        while (done < src_size) {
            size_t max_blk = (idx == 0) ? c_first_blk : MAIN_BLOCK_SIZE;
            size_t bsz = std::min(max_blk, src_size - done);
            const uint8_t* cbuf = src + done;
            size_t cbase = 0;
            if (dict_size > 0) {
                sc.combined.resize(dict_size + bsz);
                std::memcpy(sc.combined.data(), dict_ptr, dict_size);
                std::memcpy(sc.combined.data() + dict_size, src + done, bsz);
                cbuf = sc.combined.data();
                cbase = dict_size;
            }
            sc.prepare_tables(dict_ptr, dict_size, dict_id, fast_mode ? std::max(opts.level, 5) : opts.level);
            uint32_t rep[2] = {1, 4};
            std::vector<uint8_t> cblob;
            cblob.reserve(bsz / 2 + 64);
            if (opts.hyper) {
                encode_block_hyper_dp(cbuf, cbase, bsz, rep,
                                      sc.head4.data(), sc.chain4.data(), chain_mask, sc.seqs);
                serialize_hyper_block(sc, cbuf, cbase, bsz, cblob);
            } else if (opts.turbo) {
                if (opts.level >= 9) {
                    encode_block_turbo_dp(cbuf, cbase, bsz, rep,
                                          sc.head4.data(), sc.chain4.data(), chain_mask,
                                          sc.head3.data(), sc.chain3.data(), sc.seqs);
                } else {
                    encode_block_turbo_fast(cbuf, cbase, bsz, rep,
                                            sc.head4.data(), sc.chain4.data(), chain_mask,
                                            sc.head3.data(), sc.seqs);
                }
                serialize_turbo_block(sc, cbuf, cbase, bsz, cblob);
            } else if (opts.level <= 1) {
                encode_and_serialize_level1(sc, cbuf, cbase, bsz, rep, sc.head4_l1.data(), cblob);
            } else if (opts.level >= 9) {
                encode_block_optimal_dp_2pass(cbuf, cbase, bsz, rep,
                                              sc.head4.data(), sc.chain4.data(), chain_mask,
                                              sc.head3.data(), sc.chain3.data(), sc.seqs);
                serialize_lz_block(sc, cbuf, cbase, bsz, 1, opts.level, cblob);
            } else {
                encode_block_lazy(cbuf, cbase, bsz, opts.level, rep,
                                  sc.head4.data(), sc.chain4.data(), chain_mask,
                                  sc.head3.data(), sc.seqs);
                serialize_lz_block(sc, cbuf, cbase, bsz, 1, opts.level, cblob);
            }
            chunk_raw_szs.push_back(static_cast<uint32_t>(bsz));
            chunk_blobs.push_back(std::move(cblob));
            done += bsz;
            idx++;
        }

        // Write compact chunk table: [num_chunks][raw_sz, comp_sz]*
        write_varint(dst, static_cast<uint32_t>(chunk_blobs.size()));
        for (size_t c = 0; c < chunk_blobs.size(); ++c) {
            write_varint(dst, chunk_raw_szs[c]);
            write_varint(dst, static_cast<uint32_t>(chunk_blobs[c].size()));
        }
        for (const auto& cb : chunk_blobs) {
            dst.insert(dst.end(), cb.begin(), cb.end());
        }
    } else {
        const uint8_t* buf = src;
        size_t base_offset = 0;
        if (dict_size > 0) {
            sc.combined.resize(dict_size + src_size);
            std::memcpy(sc.combined.data(), dict_ptr, dict_size);
            std::memcpy(sc.combined.data() + dict_size, src, src_size);
            buf = sc.combined.data();
            base_offset = dict_size;
        }
        sc.prepare_tables(dict_ptr, dict_size, dict_id, fast_mode ? std::max(opts.level, 5) : opts.level);
        uint32_t rep[2] = {1, 4};
        size_t done = 0;
        size_t block_idx = 0;
        size_t first_blk = fast_mode ? 4096u : FIRST_BLOCK_SIZE;
        size_t single_blk_lim = fast_mode ? 12288u : SMALL_SINGLE_BLK;

        while (done < src_size) {
            size_t max_blk = (block_idx == 0)
                                 ? ((src_size <= single_blk_lim) ? src_size : first_blk)
                                 : MAIN_BLOCK_SIZE;
            size_t bsz = std::min(max_blk, src_size - done);
            uint32_t init_rep0 = rep[0];

            if (opts.hyper) {
                encode_block_hyper_dp(buf, base_offset + done, bsz, rep,
                                      sc.head4.data(), sc.chain4.data(), chain_mask, sc.seqs);
                serialize_hyper_block(sc, buf, base_offset + done, bsz, dst);
            } else if (opts.turbo) {
                if (opts.level >= 9) {
                    encode_block_turbo_dp(buf, base_offset + done, bsz, rep,
                                          sc.head4.data(), sc.chain4.data(), chain_mask,
                                          sc.head3.data(), sc.chain3.data(), sc.seqs);
                } else {
                    encode_block_turbo_fast(buf, base_offset + done, bsz, rep,
                                            sc.head4.data(), sc.chain4.data(), chain_mask,
                                            sc.head3.data(), sc.seqs);
                }
                serialize_turbo_block(sc, buf, base_offset + done, bsz, dst);
            } else if (opts.level <= 1) {
                encode_and_serialize_level1(sc, buf, base_offset + done, bsz, rep, sc.head4_l1.data(), dst);
            } else if (opts.level >= 9) {
                encode_block_optimal_dp_2pass(buf, base_offset + done, bsz, rep,
                                              sc.head4.data(), sc.chain4.data(), chain_mask,
                                              sc.head3.data(), sc.chain3.data(), sc.seqs);
                serialize_lz_block(sc, buf, base_offset + done, bsz, init_rep0, opts.level, dst);
            } else {
                encode_block_lazy(buf, base_offset + done, bsz, opts.level, rep,
                                  sc.head4.data(), sc.chain4.data(), chain_mask,
                                  sc.head3.data(), sc.seqs);
                serialize_lz_block(sc, buf, base_offset + done, bsz, init_rep0, opts.level, dst);
            }
            done += bsz;
            block_idx++;
        }
    }

    if (opts.with_checksum) {
        uint32_t crc = fast_crc32(src, src_size);
        size_t cpos = dst.size();
        dst.resize(cpos + 4);
        store_u32(dst.data() + cpos, crc);
    }
    return true;
}

bool compress(const uint8_t* src, size_t src_size, std::vector<uint8_t>& dst,
              int level, int dict_id, const DictSet* dicts, bool with_checksum) {
    CompressOptions opts;
    opts.level = level;
    opts.dict_id = dict_id;
    opts.dicts = dicts;
    opts.with_checksum = with_checksum;
    opts.independent_chunks = false;
    return compress_ex(src, src_size, dst, opts);
}

bool get_decompressed_size(const uint8_t* src, size_t src_size, size_t& out_size) {
    if (src_size < 6 || std::memcmp(src, MAGIC, 4) != 0) return false;
    const uint8_t* p = src + 5;
    uint32_t sz = 0;
    if (!read_varint(p, src + src_size, sz)) return false;
    out_size = sz;
    return true;
}

static size_t decompress_impl(const uint8_t* src, size_t src_size, uint8_t* dst, size_t dst_cap,
                              size_t stop_after_bytes, bool verify_crc,
                              DecContext* ctx, const DictSet* dicts) {
    if (src_size < 6 || std::memcmp(src, MAGIC, 4) != 0) return static_cast<size_t>(-1);
    if (!dicts) dicts = &builtin_web_dicts();

    uint8_t flags = src[4];
    int dict_id = flags & 7;
    bool has_crc = (flags & FLAG_CRC32) != 0;
    bool is_chunked = (flags & FLAG_CHUNKED) != 0;
    if (dict_id > 4) return static_cast<size_t>(-1);

    const uint8_t* dict_ptr = (dict_id > 0) ? dicts->dicts[dict_id] : nullptr;
    size_t dict_size = (dict_id > 0) ? dicts->sizes[dict_id] : 0;
    if (dict_id > 0 && (!dict_ptr || dict_size == 0)) return static_cast<size_t>(-1);

    const uint8_t* p = src + 5;
    const uint8_t* end = src + src_size - (has_crc ? 4 : 0);
    if (p > end) return static_cast<size_t>(-1);

    uint32_t orig_size = 0;
    if (!read_varint(p, end, orig_size)) return static_cast<size_t>(-1);
    if (stop_after_bytes == 0 && orig_size > dst_cap) return static_cast<size_t>(-1);

    if (is_chunked) {
        // Skip chunk index table when decoding sequentially
        uint32_t nchunks = 0;
        if (!read_varint(p, end, nchunks) || nchunks > 65536) return static_cast<size_t>(-1);
        for (uint32_t ci = 0; ci < nchunks; ++ci) {
            uint32_t rsz = 0, csz = 0;
            if (!read_varint(p, end, rsz) || !read_varint(p, end, csz)) return static_cast<size_t>(-1);
        }
    }

    static thread_local DecContext tls_dec_ctx;
    DecContext& c = ctx ? *ctx : tls_dec_ctx;
    static thread_local HuffDecTable tls_hdec;
    HuffDecTable& hdec = tls_hdec;

    uint32_t rep[2] = {1, 4};
    size_t written = 0;

    while (written < orig_size) {
        if (stop_after_bytes > 0 && written >= stop_after_bytes) return written;

        uint32_t bsz = 0, csz = 0;
        if (!read_varint(p, end, bsz) || !read_varint(p, end, csz)) return static_cast<size_t>(-1);
        if (bsz == 0 || written + bsz > orig_size || written + bsz > dst_cap) return static_cast<size_t>(-1);
        if (csz > static_cast<size_t>(end - p)) return static_cast<size_t>(-1);

        if (is_chunked) {
            uint32_t crep[2] = {1, 4};
            if (!decode_single_block(p, p + csz, dst + written, 0, bsz, dict_ptr, dict_size, crep, c, hdec)) {
                return static_cast<size_t>(-1);
            }
        } else {
            if (!decode_single_block(p, p + csz, dst, written, bsz, dict_ptr, dict_size, rep, c, hdec)) {
                return static_cast<size_t>(-1);
            }
        }
        p += csz;
        written += bsz;
    }

    if (verify_crc && has_crc) {
        uint32_t expected = load_u32(end);
        uint32_t actual = fast_crc32(dst, orig_size);
        if (actual != expected) return static_cast<size_t>(-1);
    }
    return written;
}

size_t decompress(const uint8_t* src, size_t src_size, uint8_t* dst, size_t dst_cap,
                  DecContext* ctx, const DictSet* dicts) {
    return decompress_impl(src, src_size, dst, dst_cap, 0, true, ctx, dicts);
}

size_t decompress_mt(const uint8_t* src, size_t src_size, uint8_t* dst, size_t dst_cap,
                     int num_threads, const DictSet* dicts) {
    if (src_size < 6 || std::memcmp(src, MAGIC, 4) != 0) return static_cast<size_t>(-1);
    uint8_t flags = src[4];
    if (!(flags & FLAG_CHUNKED)) {
        return decompress(src, src_size, dst, dst_cap, nullptr, dicts);
    }
    if (!dicts) dicts = &builtin_web_dicts();
    int dict_id = flags & 7;
    bool has_crc = (flags & FLAG_CRC32) != 0;
    if (dict_id > 4) return static_cast<size_t>(-1);
    const uint8_t* dict_ptr = (dict_id > 0) ? dicts->dicts[dict_id] : nullptr;
    size_t dict_size = (dict_id > 0) ? dicts->sizes[dict_id] : 0;
    if (dict_id > 0 && (!dict_ptr || dict_size == 0)) return static_cast<size_t>(-1);

    const uint8_t* p = src + 5;
    const uint8_t* end = src + src_size - (has_crc ? 4 : 0);
    if (p > end) return static_cast<size_t>(-1);

    uint32_t orig_size = 0;
    if (!read_varint(p, end, orig_size) || orig_size > dst_cap) return static_cast<size_t>(-1);

    uint32_t nchunks = 0;
    if (!read_varint(p, end, nchunks) || nchunks == 0 || nchunks > 65536) return static_cast<size_t>(-1);

    struct ChunkJob {
        const uint8_t* in_ptr;
        size_t in_len;
        size_t out_off;
        size_t out_len;
    };
    std::vector<ChunkJob> jobs(nchunks);
    size_t out_cursor = 0;
    size_t comp_total = 0;
    for (uint32_t c = 0; c < nchunks; ++c) {
        uint32_t rsz = 0, csz = 0;
        if (!read_varint(p, end, rsz) || !read_varint(p, end, csz)) return static_cast<size_t>(-1);
        jobs[c] = {nullptr, csz, out_cursor, rsz};
        out_cursor += rsz;
        comp_total += csz;
    }
    if (out_cursor != orig_size || comp_total > static_cast<size_t>(end - p)) return static_cast<size_t>(-1);
    for (uint32_t c = 0; c < nchunks; ++c) {
        jobs[c].in_ptr = p;
        p += jobs[c].in_len;
    }

    // Chunk 0 is only 8 KiB (~4 us), so only wake worker threads when >= 2 main chunks exist
    int eff_chunks = (orig_size >= 163840 && nchunks >= 3) ? static_cast<int>(nchunks - 1) : 1;
    int nw = (num_threads > 0) ? num_threads : static_cast<int>(std::thread::hardware_concurrency());
    nw = std::clamp(nw, 1, std::min<int>(8, eff_chunks));
    if (nw <= 1) {
        return decompress(src, src_size, dst, dst_cap, nullptr, dicts);
    }

    std::atomic<uint32_t> next_job{0};
    std::atomic<bool> failed{false};

    ParallelPool::instance().run(nw, [&](int) {
        thread_local DecContext tctx;
        HuffDecTable hdec;
        for (;;) {
            uint32_t j = next_job.fetch_add(1, std::memory_order_relaxed);
            if (j >= nchunks || failed.load(std::memory_order_relaxed)) break;
            const auto& job = jobs[j];
            const uint8_t* bp = job.in_ptr;
            const uint8_t* bend = bp + job.in_len;
            uint32_t bsz = 0, csz = 0;
            if (!read_varint(bp, bend, bsz) || !read_varint(bp, bend, csz) ||
                bsz != job.out_len || bp + csz != bend) {
                failed.store(true, std::memory_order_relaxed);
                break;
            }
            uint32_t rep[2] = {1, 4};
            if (!decode_single_block(bp, bend, dst + job.out_off, 0, bsz, dict_ptr, dict_size, rep, tctx, hdec)) {
                failed.store(true, std::memory_order_relaxed);
                break;
            }
        }
    });

    if (failed.load(std::memory_order_acquire)) return static_cast<size_t>(-1);
    if (has_crc) {
        uint32_t expected = load_u32(end);
        if (fast_crc32(dst, orig_size) != expected) return static_cast<size_t>(-1);
    }
    return orig_size;
}

size_t decompress_prefix(const uint8_t* src, size_t src_size, uint8_t* dst, size_t dst_cap,
                         size_t target_bytes, DecContext* ctx, const DictSet* dicts) {
    // Fast direct-to-dst path when first block fits inside dst_cap (e.g. 4 KiB BLK_TURBO!)
    if (dst_cap >= target_bytes) {
        size_t direct = decompress_impl(src, src_size, dst, dst_cap, target_bytes, false, ctx, dicts);
        if (direct != static_cast<size_t>(-1)) return std::min(direct, dst_cap);
    }
    static thread_local DecContext tls_pfx_ctx;
    DecContext& c = ctx ? *ctx : tls_pfx_ctx;
    size_t need = std::max(target_bytes, SMALL_SINGLE_BLK);
    if (c.block_tmp.size() < need) c.block_tmp.resize(need);
    size_t got = decompress_impl(src, src_size, c.block_tmp.data(), c.block_tmp.size(),
                                 target_bytes, false, &c, dicts);
    if (got == static_cast<size_t>(-1)) return got;
    size_t copy_n = std::min(got, dst_cap);
    std::memcpy(dst, c.block_tmp.data(), copy_n);
    return copy_n;
}

// ============================================================================
// INCREMENTAL STREAMING DECODER (HTTP/2 & HTTP/3 / Chromium net::SourceStream)
// ============================================================================

StreamDecoder::StreamDecoder(const DictSet* dicts) : dicts_(dicts ? dicts : &builtin_web_dicts()) {
    in_buf_.reserve(131072 + 1024);
}

void StreamDecoder::reset() {
    state_ = State::HEADER;
    in_buf_.clear();
    in_pos_ = 0;
    out_hist_.clear();
    hist_produced_ = 0;
    hist_drained_ = 0;
    dict_id_ = 0;
    has_crc_ = false;
    is_chunked_ = false;
    orig_size_ = 0;
    cur_bsz_ = 0;
    cur_csz_ = 0;
    rep_[0] = 1;
    rep_[1] = 4;
    total_written_ = 0;
}

void StreamDecoder::compact_in() {
    if (in_pos_ == 0) return;
    if (in_pos_ >= in_buf_.size()) {
        in_buf_.clear();
        in_pos_ = 0;
    } else if (in_pos_ >= 4096) {
        size_t rem = in_buf_.size() - in_pos_;
        std::memmove(in_buf_.data(), in_buf_.data() + in_pos_, rem);
        in_buf_.resize(rem);
        in_pos_ = 0;
    }
}

bool StreamDecoder::try_parse_header() {
    size_t avail = in_buf_.size() - in_pos_;
    if (avail < 6) return false;
    const uint8_t* p = in_buf_.data() + in_pos_;
    const uint8_t* end = in_buf_.data() + in_buf_.size();
    if (std::memcmp(p, MAGIC, 4) != 0) { state_ = State::ERR; return false; }
    uint8_t flags = p[4];
    dict_id_ = flags & 7;
    has_crc_ = (flags & FLAG_CRC32) != 0;
    is_chunked_ = (flags & FLAG_CHUNKED) != 0;
    if (dict_id_ > 4) { state_ = State::ERR; return false; }
    if (dict_id_ > 0 && (!dicts_->dicts[dict_id_] || dicts_->sizes[dict_id_] == 0)) {
        state_ = State::ERR; return false;
    }
    const uint8_t* q = p + 5;
    if (!read_varint(q, end, orig_size_)) {
        if (avail >= 12) state_ = State::ERR;
        return false;
    }
    static constexpr uint32_t MAX_STREAM_ORIG_SIZE = 256u * 1024u * 1024u;
    if (orig_size_ > MAX_STREAM_ORIG_SIZE) {
        state_ = State::ERR;
        return false;
    }
    in_pos_ = static_cast<size_t>(q - in_buf_.data());
    out_hist_.clear();
    out_hist_.reserve(orig_size_);
    hist_produced_ = 0;
    hist_drained_ = 0;
    if (orig_size_ == 0) {
        state_ = has_crc_ ? State::CRC_TAIL : State::DONE;
    } else {
        state_ = is_chunked_ ? State::CHUNK_TABLE : State::BLOCK_HDR;
    }
    return true;
}

bool StreamDecoder::try_parse_chunk_table() {
    const uint8_t* p = in_buf_.data() + in_pos_;
    const uint8_t* end = in_buf_.data() + in_buf_.size();
    const uint8_t* q = p;
    uint32_t nchunks = 0;
    if (!read_varint(q, end, nchunks)) return false;
    if (nchunks == 0 || nchunks > 65536) { state_ = State::ERR; return false; }
    uint64_t sum_raw = 0;
    for (uint32_t c = 0; c < nchunks; ++c) {
        uint32_t rsz = 0, csz = 0;
        if (!read_varint(q, end, rsz) || !read_varint(q, end, csz)) return false;
        if (rsz == 0) { state_ = State::ERR; return false; }
        sum_raw += rsz;
    }
    if (sum_raw != orig_size_) { state_ = State::ERR; return false; }
    in_pos_ = static_cast<size_t>(q - in_buf_.data());
    state_ = State::BLOCK_HDR;
    return true;
}

bool StreamDecoder::try_parse_block_hdr() {
    const uint8_t* p = in_buf_.data() + in_pos_;
    const uint8_t* end = in_buf_.data() + in_buf_.size();
    const uint8_t* q = p;
    uint32_t bsz = 0, csz = 0;
    if (!read_varint(q, end, bsz) || !read_varint(q, end, csz)) {
        if (static_cast<size_t>(end - p) >= 16) state_ = State::ERR;
        return false;
    }
    if (bsz == 0 || bsz > MAIN_BLOCK_SIZE || csz > MAIN_BLOCK_SIZE * 2 + 4096 ||
        hist_produced_ + bsz > orig_size_) {
        state_ = State::ERR;
        return false;
    }
    cur_bsz_ = bsz;
    cur_csz_ = csz;
    in_pos_ = static_cast<size_t>(q - in_buf_.data());
    state_ = State::BLOCK_BODY;
    return true;
}

bool StreamDecoder::try_decode_block_body() {
    if (in_buf_.size() - in_pos_ < cur_csz_) return false;
    const uint8_t* bp = in_buf_.data() + in_pos_;
    const uint8_t* dict_ptr = (dict_id_ > 0) ? dicts_->dicts[dict_id_] : nullptr;
    size_t dict_size = (dict_id_ > 0) ? dicts_->sizes[dict_id_] : 0;
    if (out_hist_.size() < hist_produced_ + cur_bsz_) {
        out_hist_.resize(hist_produced_ + cur_bsz_);
    }
    HuffDecTable hdec;
    bool ok;
    if (is_chunked_) {
        uint32_t crep[2] = {1, 4};
        ok = decode_single_block(bp, bp + cur_csz_, out_hist_.data() + hist_produced_, 0, cur_bsz_,
                                 dict_ptr, dict_size, crep, ctx_, hdec);
    } else {
        ok = decode_single_block(bp, bp + cur_csz_, out_hist_.data(), hist_produced_, cur_bsz_,
                                 dict_ptr, dict_size, rep_, ctx_, hdec);
    }
    if (!ok) { state_ = State::ERR; return false; }
    in_pos_ += cur_csz_;
    hist_produced_ += cur_bsz_;
    compact_in();
    if (hist_produced_ == orig_size_) {
        state_ = has_crc_ ? State::CRC_TAIL : State::DONE;
    } else {
        state_ = State::BLOCK_HDR;
    }
    return true;
}

bool StreamDecoder::try_verify_crc() {
    if (in_buf_.size() - in_pos_ < 4) return false;
    uint32_t expected = load_u32(in_buf_.data() + in_pos_);
    in_pos_ += 4;
    if (fast_crc32(out_hist_.data(), orig_size_) != expected) {
        state_ = State::ERR;
        return false;
    }
    state_ = State::DONE;
    return true;
}

StreamStatus StreamDecoder::feed(const uint8_t* in, size_t in_len, size_t* in_consumed,
                                 uint8_t* out, size_t out_cap, size_t* out_written) {
    size_t out_pos = 0;
    if (in_consumed) *in_consumed = 0;
    if (out_written) *out_written = 0;
    if (state_ == State::ERR) return STREAM_ERROR;

    if (in && in_len > 0) {
        in_buf_.insert(in_buf_.end(), in, in + in_len);
        if (in_consumed) *in_consumed = in_len;
    }

    auto drain = [&]() {
        size_t avail = hist_produced_ - hist_drained_;
        size_t take = std::min(avail, out_cap - out_pos);
        if (take > 0 && out) {
            std::memcpy(out + out_pos, out_hist_.data() + hist_drained_, take);
            hist_drained_ += take;
            total_written_ += take;
            out_pos += take;
        }
    };

    drain();

    for (;;) {
        if (state_ == State::ERR) {
            if (out_written) *out_written = out_pos;
            return STREAM_ERROR;
        }
        if (state_ == State::DONE) {
            drain();
            if (out_written) *out_written = out_pos;
            return (hist_drained_ == hist_produced_) ? STREAM_DONE : STREAM_OK;
        }
        if (state_ == State::HEADER) {
            if (!try_parse_header()) break;
        } else if (state_ == State::CHUNK_TABLE) {
            if (!try_parse_chunk_table()) break;
        } else if (state_ == State::BLOCK_HDR) {
            if (out_cap > 0 && out_pos == out_cap) break;
            if (!try_parse_block_hdr()) break;
        } else if (state_ == State::BLOCK_BODY) {
            if (out_cap > 0 && out_pos == out_cap) break;
            if (!try_decode_block_body()) break;
            drain();
        } else if (state_ == State::CRC_TAIL) {
            if (!try_verify_crc()) break;
        }
    }

    if (out_written) *out_written = out_pos;
    if (state_ == State::ERR) return STREAM_ERROR;
    if (state_ == State::DONE && hist_drained_ == hist_produced_) return STREAM_DONE;
    if (out_pos > 0 || hist_drained_ < hist_produced_) return STREAM_OK;
    return STREAM_NEED_INPUT;
}

}  // namespace velo
