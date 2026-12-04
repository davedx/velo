#include "libvelo.h"
#include "velo.hpp"

#include <cstring>
#include <new>
#include <vector>

struct velo_stream_decoder {
    velo::StreamDecoder impl;
};

static thread_local velo::DecContext tls_dec_ctx;
static thread_local std::vector<uint8_t> tls_comp_buf;

extern "C" {

const char* velo_version_string(void) {
    return "0.8.0";
}

void velo_default_options(velo_compress_options_t* opts) {
    if (!opts) return;
    opts->level = 5;
    opts->dict_id = VELO_DICT_NONE;
    opts->with_checksum = 0;
    opts->independent_chunks = 0;
}

size_t velo_compress_bound(size_t src_size) {
    // Raw fallback overhead: header + chunk table + per-block framing (~16B per 128 KiB) + CRC
    return src_size + (src_size / 8192) * 32 + 1024;
}

size_t velo_compress(const uint8_t* src, size_t src_size,
                     uint8_t* dst, size_t dst_cap,
                     const velo_compress_options_t* opts) {
    if ((!src && src_size > 0) || (!dst && dst_cap > 0)) return VELO_ERROR;
    try {
        velo::CompressOptions co;
        if (opts) {
            if (opts->level <= VELO_LEVEL_HYPER) {
                co.hyper = true;
                co.level = 9;
            } else if (opts->level < 0) {
                co.turbo = true;
                co.level = (opts->level <= VELO_LEVEL_TURBO_MAX) ? 9 : 5;
            } else {
                co.level = opts->level;
            }
            co.dict_id = opts->dict_id;
            co.with_checksum = (opts->with_checksum != 0);
            co.independent_chunks = (opts->independent_chunks != 0);
        }
        tls_comp_buf.clear();
        if (!velo::compress_ex(src, src_size, tls_comp_buf, co)) return VELO_ERROR;
        if (tls_comp_buf.size() > dst_cap) return VELO_ERROR;
        if (!tls_comp_buf.empty()) {
            std::memcpy(dst, tls_comp_buf.data(), tls_comp_buf.size());
        }
        return tls_comp_buf.size();
    } catch (...) {
        return VELO_ERROR;
    }
}

int velo_get_decompressed_size(const uint8_t* src, size_t src_size, size_t* out_size) {
    if (!src || !out_size) return 0;
    size_t sz = 0;
    if (!velo::get_decompressed_size(src, src_size, sz)) return 0;
    *out_size = sz;
    return 1;
}

size_t velo_decompress(const uint8_t* src, size_t src_size,
                       uint8_t* dst, size_t dst_cap) {
    if (!src || (!dst && dst_cap > 0)) return VELO_ERROR;
    try {
        return velo::decompress(src, src_size, dst, dst_cap, &tls_dec_ctx);
    } catch (...) {
        return VELO_ERROR;
    }
}

size_t velo_decompress_mt(const uint8_t* src, size_t src_size,
                          uint8_t* dst, size_t dst_cap,
                          int num_threads) {
    if (!src || (!dst && dst_cap > 0)) return VELO_ERROR;
    try {
        return velo::decompress_mt(src, src_size, dst, dst_cap, num_threads);
    } catch (...) {
        return VELO_ERROR;
    }
}

size_t velo_decompress_prefix(const uint8_t* src, size_t src_size,
                              uint8_t* dst, size_t dst_cap,
                              size_t target_bytes) {
    if (!src || (!dst && dst_cap > 0)) return VELO_ERROR;
    try {
        return velo::decompress_prefix(src, src_size, dst, dst_cap, target_bytes, &tls_dec_ctx);
    } catch (...) {
        return VELO_ERROR;
    }
}

velo_stream_decoder_t* velo_stream_create(void) {
    return new (std::nothrow) velo_stream_decoder();
}

void velo_stream_reset(velo_stream_decoder_t* dec) {
    if (!dec) return;
    dec->impl.reset();
}

velo_stream_status_t velo_stream_feed(velo_stream_decoder_t* dec,
                                      const uint8_t* in, size_t in_len,
                                      size_t* in_consumed,
                                      uint8_t* out, size_t out_cap,
                                      size_t* out_written) {
    if (!dec) return VELO_STREAM_ERROR;
    try {
        velo::StreamStatus st = dec->impl.feed(in, in_len, in_consumed, out, out_cap, out_written);
        switch (st) {
            case velo::STREAM_OK:         return VELO_STREAM_OK;
            case velo::STREAM_DONE:       return VELO_STREAM_DONE;
            case velo::STREAM_NEED_INPUT: return VELO_STREAM_NEED_INPUT;
            default:                      return VELO_STREAM_ERROR;
        }
    } catch (...) {
        return VELO_STREAM_ERROR;
    }
}

size_t velo_stream_total_written(const velo_stream_decoder_t* dec) {
    return dec ? dec->impl.total_decoded() : 0;
}

void velo_stream_destroy(velo_stream_decoder_t* dec) {
    delete dec;
}

}  // extern "C"
