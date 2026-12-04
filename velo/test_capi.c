/* Pure C99 verification test for libvelo C ABI (one-shot, MT, prefix, streaming). */
#include "libvelo.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(void) {
    printf("libvelo version: %s\n", velo_version_string());

    /* Build a ~280 KiB HTML-like payload */
    const size_t raw_len = 280000;
    uint8_t* raw = (uint8_t*)malloc(raw_len);
    const char* tpl = "<div class=\"card\" data-id=\"12345\"><a href=\"https://velo.dev/docs\">Hello Velo!</a></div>\n";
    size_t tlen = strlen(tpl);
    for (size_t i = 0; i < raw_len; ++i) {
        raw[i] = (uint8_t)tpl[i % tlen];
        if ((i % 97) == 0) raw[i] = (uint8_t)('0' + (i % 10));
    }

    velo_compress_options_t opts;
    velo_default_options(&opts);
    opts.level = 5;
    opts.with_checksum = 1;
    opts.independent_chunks = 1;

    size_t bound = velo_compress_bound(raw_len);
    uint8_t* comp = (uint8_t*)malloc(bound);
    size_t comp_len = velo_compress(raw, raw_len, comp, bound, &opts);
    if (comp_len == VELO_ERROR) {
        fprintf(stderr, "FAIL: velo_compress\n");
        return 1;
    }

    size_t declared = 0;
    if (!velo_get_decompressed_size(comp, comp_len, &declared) || declared != raw_len) {
        fprintf(stderr, "FAIL: velo_get_decompressed_size\n");
        return 1;
    }

    uint8_t* dec = (uint8_t*)malloc(raw_len);
    size_t got = velo_decompress(comp, comp_len, dec, raw_len);
    if (got != raw_len || memcmp(dec, raw, raw_len) != 0) {
        fprintf(stderr, "FAIL: velo_decompress\n");
        return 1;
    }

    memset(dec, 0, raw_len);
    size_t got_mt = velo_decompress_mt(comp, comp_len, dec, raw_len, 4);
    if (got_mt != raw_len || memcmp(dec, raw, raw_len) != 0) {
        fprintf(stderr, "FAIL: velo_decompress_mt\n");
        return 1;
    }

    uint8_t pfx[4096];
    size_t got_pfx = velo_decompress_prefix(comp, comp_len, pfx, sizeof(pfx), 4096);
    if (got_pfx != 4096 || memcmp(pfx, raw, 4096) != 0) {
        fprintf(stderr, "FAIL: velo_decompress_prefix\n");
        return 1;
    }

    /* Incremental streaming decode in 37-byte input chunks and 512-byte output buffers */
    velo_stream_decoder_t* sd = velo_stream_create();
    if (!sd) {
        fprintf(stderr, "FAIL: velo_stream_create\n");
        return 1;
    }
    memset(dec, 0, raw_len);
    size_t pos = 0, out_pos = 0;
    velo_stream_status_t st = VELO_STREAM_NEED_INPUT;
    while (st != VELO_STREAM_DONE) {
        size_t take = (st == VELO_STREAM_OK) ? 0 : ((comp_len - pos < 37) ? (comp_len - pos) : 37);
        size_t consumed = 0, written = 0;
        size_t out_room = (raw_len - out_pos < 512) ? (raw_len - out_pos) : 512;
        st = velo_stream_feed(sd, take ? (comp + pos) : NULL, take, &consumed,
                              dec + out_pos, out_room, &written);
        pos += consumed;
        out_pos += written;
        if (st == VELO_STREAM_ERROR || (st == VELO_STREAM_NEED_INPUT && pos == comp_len)) {
            fprintf(stderr, "FAIL: velo_stream_feed status=%d pos=%zu/%zu\n", (int)st, pos, comp_len);
            return 1;
        }
    }
    if (out_pos != raw_len || velo_stream_total_written(sd) != raw_len || memcmp(dec, raw, raw_len) != 0) {
        fprintf(stderr, "FAIL: streaming content mismatch\n");
        return 1;
    }
    velo_stream_destroy(sd);

    /* Turbo & Hyper C99 ABI checks (VELO_LEVEL_TURBO_FAST, TURBO_MAX, HYPER) */
    const int fast_levels[3] = { VELO_LEVEL_TURBO_FAST, VELO_LEVEL_TURBO_MAX, VELO_LEVEL_HYPER };
    for (int ti = 0; ti < 3; ++ti) {
        velo_default_options(&opts);
        opts.level = fast_levels[ti];
        opts.with_checksum = 1;
        opts.independent_chunks = (ti >= 1) ? 1 : 0;
        size_t tlen_c = velo_compress(raw, raw_len, comp, bound, &opts);
        if (tlen_c == VELO_ERROR) {
            fprintf(stderr, "FAIL: velo_compress level=%d\n", fast_levels[ti]);
            return 1;
        }
        memset(dec, 0, raw_len);
        size_t tgot = (ti >= 1)
            ? velo_decompress_mt(comp, tlen_c, dec, raw_len, 4)
            : velo_decompress(comp, tlen_c, dec, raw_len);
        if (tgot != raw_len || memcmp(dec, raw, raw_len) != 0) {
            fprintf(stderr, "FAIL: velo_decompress level=%d\n", fast_levels[ti]);
            return 1;
        }
    }

    free(raw);
    free(comp);
    free(dec);
    printf("PURE C99 ABI TEST PASSED (280,000 -> %zu bytes, %.2f%%)\n",
           comp_len, 100.0 * (double)comp_len / (double)raw_len);
    return 0;
}
