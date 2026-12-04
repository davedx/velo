#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace velo {

struct DictSet {
    // 4 optional 16 KiB typed static prefix dictionaries: 1=HTML, 2=CSS, 3=JS, 4=JSON
    const uint8_t* dicts[5] = {nullptr, nullptr, nullptr, nullptr, nullptr};
    size_t sizes[5] = {0, 0, 0, 0, 0};
};

// Returns built-in trained Modern Web static dictionaries
const DictSet& builtin_web_dicts();

// Reusable decoder scratch context (zero mallocs per decode when reused!)
struct DecContext {
    std::vector<uint8_t> lit_buf;
    std::vector<uint8_t> cmd_buf;
    std::vector<uint8_t> xll_buf;
    std::vector<uint8_t> xml_buf;
    std::vector<uint8_t> off_buf;
    std::vector<uint8_t> block_tmp;

    DecContext() {
        lit_buf.reserve(131072 + 64);
        cmd_buf.reserve(65536 + 64);
        xll_buf.reserve(16384 + 64);
        xml_buf.reserve(16384 + 64);
        off_buf.reserve(131072 + 64);
    }
};

struct CompressOptions {
    int level = 5;                   // 1=fast dynamic, 5=balanced CDN, 9=2-pass optimal DP
    int dict_id = 0;                 // 0=none, 1..4=forced dict, -1=auto-select for <=64 KiB
    bool with_checksum = false;      // optional hardware CRC32C (off by default for TLS HTTP)
    bool independent_chunks = false; // true => independent 128 KiB chunks for parallel MT decode!
    bool turbo = false;              // true => BLK_TURBO (RegLUT4/5/6, >5.5 GiB/s, beats LZ4 speed + ratio!)
    bool hyper = false;              // true => BLK_HYPER (RegLUT4/5/6 + rep-off DP, ~19% at >4 GiB/s, zero Huffman!)
    const DictSet* dicts = nullptr;
};

// Compress `src[0..src_size)` into `dst` using options.
bool compress_ex(const uint8_t* src, size_t src_size, std::vector<uint8_t>& dst,
                 const CompressOptions& opts);

// Convenience overload preserving existing API.
bool compress(const uint8_t* src, size_t src_size, std::vector<uint8_t>& dst,
              int level = 5, int dict_id = 0, const DictSet* dicts = nullptr,
              bool with_checksum = false);

// Query exact original size from frame header without decompressing.
bool get_decompressed_size(const uint8_t* src, size_t src_size, size_t& out_size);

// Single-threaded full-frame decompress. Works on BOTH normal and independent-chunk frames.
size_t decompress(const uint8_t* src, size_t src_size, uint8_t* dst, size_t dst_cap,
                  DecContext* ctx = nullptr, const DictSet* dicts = nullptr);

// Multi-threaded parallel decompress for independent-chunk frames (falls back seamlessly to
// single-threaded decode on normal or small frames). `num_threads == 0` auto-picks core count (up to 8).
size_t decompress_mt(const uint8_t* src, size_t src_size, uint8_t* dst, size_t dst_cap,
                     int num_threads = 0, const DictSet* dicts = nullptr);

// Streaming partial decompress: decodes blocks until at least `target_bytes` are produced.
size_t decompress_prefix(const uint8_t* src, size_t src_size, uint8_t* dst, size_t dst_cap,
                         size_t target_bytes, DecContext* ctx = nullptr, const DictSet* dicts = nullptr);

// Incremental network-chunk streaming decoder (matches Chromium net::SourceStream / WebKit filter!).
enum StreamStatus : int {
    STREAM_OK = 0,          // Progress made; call again with more input or output space
    STREAM_DONE = 1,        // Entire frame decoded and verified!
    STREAM_NEED_INPUT = 2,  // Needs more compressed bytes before next block can be decoded
    STREAM_ERROR = -1,      // Corrupt / truncated / invalid bitstream
};

class StreamDecoder {
public:
    explicit StreamDecoder(const DictSet* dicts = nullptr);
    void reset();

    // Feed arbitrary compressed bytes (e.g. from HTTP/2 or HTTP/3 socket) and drain decoded output.
    StreamStatus feed(const uint8_t* in, size_t in_len, size_t* in_consumed,
                      uint8_t* out, size_t out_cap, size_t* out_written);

    bool is_done() const { return state_ == State::DONE; }
    size_t total_decoded() const { return total_written_; }

private:
    enum class State { HEADER, CHUNK_TABLE, BLOCK_HDR, BLOCK_BODY, CRC_TAIL, DONE, ERR };
    const DictSet* dicts_;
    DecContext ctx_;
    State state_ = State::HEADER;
    std::vector<uint8_t> in_buf_;
    size_t in_pos_ = 0;

    // Decoded output history (sliding window up to orig_size) + drain cursor
    std::vector<uint8_t> out_hist_;
    size_t hist_produced_ = 0;
    size_t hist_drained_ = 0;

    // Frame header fields
    int dict_id_ = 0;
    bool has_crc_ = false;
    bool is_chunked_ = false;
    uint32_t orig_size_ = 0;
    uint32_t cur_bsz_ = 0;
    uint32_t cur_csz_ = 0;
    uint32_t rep_[2] = {1, 4};
    size_t total_written_ = 0;

    void compact_in();
    bool try_parse_header();
    bool try_parse_chunk_table();
    bool try_parse_block_hdr();
    bool try_decode_block_body();
    bool try_verify_crc();
};

}  // namespace velo
