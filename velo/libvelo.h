#ifndef VELO_LIBVELO_H
#define VELO_LIBVELO_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32)
  #if defined(VELO_BUILDING_SHARED)
    #define VELO_API __declspec(dllexport)
  #else
    #define VELO_API
  #endif
#else
  #define VELO_API __attribute__((visibility("default")))
#endif

#define VELO_VERSION_MAJOR 0
#define VELO_VERSION_MINOR 8
#define VELO_VERSION_PATCH 0

#define VELO_ERROR ((size_t)-1)

/* Built-in static web dictionary IDs */
#define VELO_DICT_AUTO (-1)
#define VELO_DICT_NONE 0
#define VELO_DICT_HTML 1
#define VELO_DICT_CSS  2
#define VELO_DICT_JS   3
#define VELO_DICT_JSON 4

/* Special level codes for zero-Huffman RegLUT SIMD modes:
   - VELO_LEVEL_TURBO_FAST / MAX : BLK_TURBO (~20.4% ratio, >5.5 GiB/s 1T, beats LZ4 speed + ratio)
   - VELO_LEVEL_HYPER            : BLK_HYPER (~19.1% ratio, >4.0 GiB/s 1T, beats gzip/zstd-1 ratio at 3-4x speed) */
#define VELO_LEVEL_TURBO_FAST (-1)
#define VELO_LEVEL_TURBO_MAX  (-2)
#define VELO_LEVEL_HYPER      (-3)

typedef struct velo_compress_options {
    int level;              /* 1 (fast dynamic) .. 5 (balanced) .. 9 (2-pass optimal DP) */
    int dict_id;            /* VELO_DICT_AUTO (-1), VELO_DICT_NONE (0), or 1..4 */
    int with_checksum;      /* 0 = omit CRC32C (TLS-protected HTTP), 1 = append CRC32C */
    int independent_chunks; /* 0 = single window, 1 = independent 128 KiB chunks for MT decode */
} velo_compress_options_t;

typedef enum velo_stream_status {
    VELO_STREAM_OK         = 0,  /* Output produced or buffered; call again to drain */
    VELO_STREAM_DONE       = 1,  /* Full frame decoded (and CRC verified if present) */
    VELO_STREAM_NEED_INPUT = 2,  /* Supply more compressed bytes */
    VELO_STREAM_ERROR      = -1  /* Malformed stream or CRC mismatch */
} velo_stream_status_t;

typedef struct velo_stream_decoder velo_stream_decoder_t;

/* Returns static version string (e.g. "0.8.0"). */
VELO_API const char* velo_version_string(void);

/* Initialize options struct to recommended defaults (L5, no dict, no CRC, single window). */
VELO_API void velo_default_options(velo_compress_options_t* opts);

/* Conservative upper bound on compressed size for buffer pre-allocation. */
VELO_API size_t velo_compress_bound(size_t src_size);

/* One-shot compress. If opts is NULL, uses velo_default_options().
   Returns compressed byte count, or VELO_ERROR if dst_cap is insufficient or on error. */
VELO_API size_t velo_compress(const uint8_t* src, size_t src_size,
                              uint8_t* dst, size_t dst_cap,
                              const velo_compress_options_t* opts);

/* Read exact uncompressed size from frame header (requires >= 6 bytes).
   Returns 1 on success, 0 if invalid or truncated. */
VELO_API int velo_get_decompressed_size(const uint8_t* src, size_t src_size,
                                        size_t* out_size);

/* One-shot single-threaded decompress (uses thread-local scratch context for zero-alloc reuse).
   Returns decompressed byte count, or VELO_ERROR on failure. */
VELO_API size_t velo_decompress(const uint8_t* src, size_t src_size,
                                uint8_t* dst, size_t dst_cap);

/* Multi-threaded decompress for independent-chunk frames (falls back to single-threaded automatically).
   num_threads == 0 auto-detects hardware threads (capped at 8).
   Returns decompressed byte count, or VELO_ERROR on failure. */
VELO_API size_t velo_decompress_mt(const uint8_t* src, size_t src_size,
                                   uint8_t* dst, size_t dst_cap,
                                   int num_threads);

/* Fast streaming prefix decompress: decodes at least target_bytes (e.g. 4096) and returns
   min(decoded, dst_cap), or VELO_ERROR on failure. */
VELO_API size_t velo_decompress_prefix(const uint8_t* src, size_t src_size,
                                       uint8_t* dst, size_t dst_cap,
                                       size_t target_bytes);

/* Incremental streaming decoder API (matches Chromium net::FilterSourceStream). */
VELO_API velo_stream_decoder_t* velo_stream_create(void);
VELO_API void velo_stream_reset(velo_stream_decoder_t* dec);
VELO_API velo_stream_status_t velo_stream_feed(velo_stream_decoder_t* dec,
                                               const uint8_t* in, size_t in_len,
                                               size_t* in_consumed,
                                               uint8_t* out, size_t out_cap,
                                               size_t* out_written);
VELO_API size_t velo_stream_total_written(const velo_stream_decoder_t* dec);
VELO_API void velo_stream_destroy(velo_stream_decoder_t* dec);

#ifdef __cplusplus
}
#endif

#endif /* VELO_LIBVELO_H */
