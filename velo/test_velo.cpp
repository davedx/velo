#include "velo.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

static void check_streaming(const char* name, const std::vector<uint8_t>& src,
                            const std::vector<uint8_t>& comp, size_t in_chunk, size_t out_chunk) {
    velo::StreamDecoder sd;
    std::vector<uint8_t> out;
    out.reserve(src.size());
    std::vector<uint8_t> tmp(out_chunk);
    size_t pos = 0;
    int guard = 0;
    velo::StreamStatus st = velo::STREAM_NEED_INPUT;
    while (st != velo::STREAM_DONE) {
        if (++guard > 2000000) {
            std::fprintf(stderr, "FAIL stream infinite loop: %s (in=%zu out=%zu)\n", name, in_chunk, out_chunk);
            std::exit(1);
        }
        size_t take = (st == velo::STREAM_OK) ? 0 : std::min(in_chunk, comp.size() - pos);
        size_t consumed = 0, written = 0;
        st = sd.feed(take ? (comp.data() + pos) : nullptr, take, &consumed,
                     tmp.data(), tmp.size(), &written);
        pos += consumed;
        if (written > 0) out.insert(out.end(), tmp.data(), tmp.data() + written);
        if (st == velo::STREAM_ERROR) {
            std::fprintf(stderr, "FAIL stream error: %s (in=%zu out=%zu pos=%zu/%zu)\n",
                         name, in_chunk, out_chunk, pos, comp.size());
            std::exit(1);
        }
        if (st == velo::STREAM_NEED_INPUT && pos == comp.size()) {
            std::fprintf(stderr, "FAIL stream premature EOF: %s (in=%zu out=%zu)\n", name, in_chunk, out_chunk);
            std::exit(1);
        }
    }
    if (out.size() != src.size() || (src.size() > 0 && std::memcmp(out.data(), src.data(), src.size()) != 0)) {
        std::fprintf(stderr, "FAIL stream mismatch: %s (expected=%zu got=%zu)\n", name, src.size(), out.size());
        std::exit(1);
    }
}

static void check_roundtrip(const char* name, const std::vector<uint8_t>& src,
                            int level, int dict_id, bool with_crc, bool chunked = false,
                            bool turbo = false, bool hyper = false) {
    velo::CompressOptions opts;
    opts.level = level;
    opts.dict_id = dict_id;
    opts.with_checksum = with_crc;
    opts.independent_chunks = chunked;
    opts.turbo = turbo;
    opts.hyper = hyper;

    std::vector<uint8_t> comp;
    if (!velo::compress_ex(src.data(), src.size(), comp, opts)) {
        std::fprintf(stderr, "FAIL compress: %s (L%d d=%d crc=%d chk=%d)\n", name, level, dict_id, with_crc, chunked);
        std::exit(1);
    }
    size_t declared = 0;
    if (!velo::get_decompressed_size(comp.data(), comp.size(), declared) || declared != src.size()) {
        std::fprintf(stderr, "FAIL size query: %s\n", name);
        std::exit(1);
    }
    std::vector<uint8_t> dec(src.size());
    velo::DecContext ctx;
    size_t got = velo::decompress(comp.data(), comp.size(), dec.data(), dec.size(), &ctx);
    if (got != src.size() || (src.size() > 0 && std::memcmp(dec.data(), src.data(), src.size()) != 0)) {
        std::fprintf(stderr, "FAIL roundtrip: %s (L%d d=%d crc=%d chk=%d raw=%zu got=%zu)\n",
                     name, level, dict_id, with_crc, chunked, src.size(), got);
        std::exit(1);
    }

    // Verify multi-threaded decode on chunked frames
    if (chunked) {
        for (int nt : {1, 2, 4, 8}) {
            std::fill(dec.begin(), dec.end(), 0);
            size_t mt_got = velo::decompress_mt(comp.data(), comp.size(), dec.data(), dec.size(), nt);
            if (mt_got != src.size() || (src.size() > 0 && std::memcmp(dec.data(), src.data(), src.size()) != 0)) {
                std::fprintf(stderr, "FAIL MT(%d): %s (raw=%zu got=%zu)\n", nt, name, src.size(), mt_got);
                std::exit(1);
            }
        }
    }

    // Verify prefix streaming decode on files >= 4096
    if (src.size() >= 4096) {
        uint8_t pfx[4096];
        size_t pgot = velo::decompress_prefix(comp.data(), comp.size(), pfx, 4096, 4096, &ctx);
        if (pgot != 4096 || std::memcmp(pfx, src.data(), 4096) != 0) {
            std::fprintf(stderr, "FAIL prefix 4KiB: %s (got=%zu)\n", name, pgot);
            std::exit(1);
        }
    }

    // Verify incremental StreamDecoder on representative chunk sizes
    if (src.size() <= 4096 || (src.size() >= 30000 && level == 5)) {
        check_streaming(name, src, comp, 13, 257);
        check_streaming(name, src, comp, 4096, 4096);
    }

    // Verify CRC corruption detection when enabled
    if (with_crc && comp.size() > 6) {
        std::vector<uint8_t> bad = comp;
        bad.back() ^= 0x01;
        size_t bad_got = velo::decompress(bad.data(), bad.size(), dec.data(), dec.size(), &ctx);
        if (bad_got != static_cast<size_t>(-1)) {
            std::fprintf(stderr, "FAIL CRC corruption accepted: %s\n", name);
            std::exit(1);
        }
        if (chunked) {
            size_t bad_mt = velo::decompress_mt(bad.data(), bad.size(), dec.data(), dec.size(), 4);
            if (bad_mt != static_cast<size_t>(-1)) {
                std::fprintf(stderr, "FAIL MT CRC corruption accepted: %s\n", name);
                std::exit(1);
            }
        }
    }
}

int main() {
    std::mt19937_64 rng(0xC0FFEE2026ull);
    std::vector<std::pair<std::string, std::vector<uint8_t>>> cases;

    // 1. Edge sizes
    for (size_t sz : {0, 1, 2, 3, 4, 7, 15, 16, 17, 31, 32, 33, 63, 64, 65, 128, 511, 512, 513,
                      4095, 4096, 4097, 8191, 8192, 8193, 32767, 32768, 32769, 65536, 131072, 140000}) {
        std::vector<uint8_t> b(sz);
        for (size_t i = 0; i < sz; ++i) b[i] = static_cast<uint8_t>((i * 131 + (i >> 3)) & 0xFF);
        cases.push_back({"pattern_" + std::to_string(sz), std::move(b)});
    }

    // 2. All 256 byte values & incompressible random
    {
        std::vector<uint8_t> all256(256);
        for (int i = 0; i < 256; ++i) all256[i] = static_cast<uint8_t>(i);
        cases.push_back({"all256", std::move(all256)});

        std::vector<uint8_t> rnd(40000);
        for (auto& x : rnd) x = static_cast<uint8_t>(rng());
        cases.push_back({"random_40k", std::move(rnd)});
    }

    // 3. Pure RLE & every small-offset overlap period 1..31!
    for (int period = 1; period <= 31; ++period) {
        std::vector<uint8_t> b(10000);
        for (size_t i = 0; i < b.size(); ++i) {
            b[i] = static_cast<uint8_t>('A' + (i % static_cast<size_t>(period)));
        }
        cases.push_back({"period_" + std::to_string(period), std::move(b)});
    }

    // 4. Synthetic HTML, CSS, JS, JSON (including malformed HTML and >64KB far offsets!)
    {
        std::string html;
        for (int i = 0; i < 800; ++i) {
            html += "<div class=\"card item-" + std::to_string(i) + "\" data-id=\"" + std::to_string(i * 17) +
                    "\"><a href=\"https://example.com/p/" + std::to_string(i) + "\">Item " + std::to_string(i) +
                    "</a><span class='unclosed>broken\x00\xff</span></div>\n";
        }
        cases.push_back({"html_malformed_100k", std::vector<uint8_t>(html.begin(), html.end())});

        std::string css;
        for (int i = 0; i < 600; ++i) {
            css += ".btn-" + std::to_string(i) + "{display:flex;padding:8px 16px;border-radius:4px;color:#" +
                   std::to_string(100 + (i % 899)) + ";}\n";
        }
        cases.push_back({"css_40k", std::vector<uint8_t>(css.begin(), css.end())});

        std::string js;
        for (int i = 0; i < 500; ++i) {
            js += "function handler_" + std::to_string(i) + "(e){return e&&e.target?e.target.value:" +
                  std::to_string(i) + ";}\n";
        }
        cases.push_back({"js_35k", std::vector<uint8_t>(js.begin(), js.end())});

        std::string js_json = "[";
        for (int i = 0; i < 500; ++i) {
            if (i) js_json += ",";
            js_json += "{\"id\":" + std::to_string(i) + ",\"name\":\"user_" + std::to_string(i) +
                       "\",\"active\":true,\"score\":" + std::to_string((i * 37) % 1000) + "}";
        }
        js_json += "]";
        cases.push_back({"json_30k", std::vector<uint8_t>(js_json.begin(), js_json.end())});
    }

    // 4b. Large multi-chunk asset (~600 KiB) for multi-threaded chunked decode & 1-byte streaming
    {
        std::string big_js;
        big_js.reserve(600000);
        for (int i = 0; i < 8000; ++i) {
            big_js += "export function component_" + std::to_string(i) +
                      "(props){const v=props.items.map(x=>x.id+" + std::to_string(i % 97) +
                      ");return v.join(',');}\n";
        }
        cases.push_back({"big_js_600k", std::vector<uint8_t>(big_js.begin(), big_js.end())});
    }

    int total_checks = 0;
    for (const auto& [name, data] : cases) {
        for (int lvl : {1, 5, 9}) {
            check_roundtrip(name.c_str(), data, lvl, 0, false, false, false);
            check_roundtrip(name.c_str(), data, lvl, -1, true, false, false);
            total_checks += 2;
            if (data.size() >= 30000) {
                check_roundtrip(name.c_str(), data, lvl, 0, true, true, false);
                total_checks++;
            }
        }
        // Verify BLK_TURBO (RegLUT4/5/6, fast & DP, normal, dict, CRC, chunked MT, streaming!)
        check_roundtrip(name.c_str(), data, 5, 0, false, false, true, false);
        check_roundtrip(name.c_str(), data, 9, -1, true, data.size() >= 30000, true, false);
        // Verify BLK_HYPER (RegLUT4/5/6 + rep-off DP, normal, dict, CRC, chunked MT, streaming!)
        check_roundtrip(name.c_str(), data, 9, 0, false, false, false, true);
        check_roundtrip(name.c_str(), data, 9, -1, true, data.size() >= 30000, false, true);
        total_checks += 4;
    }

    // 4c. Extreme 1-byte-at-a-time streaming check on empty, small, normal, and chunked frames
    {
        std::vector<uint8_t> comp;
        velo::compress(cases[0].second.data(), cases[0].second.size(), comp, 5, 0, nullptr, true);
        check_streaming("empty_1byte", cases[0].second, comp, 1, 1);

        const auto& html_case = cases[cases.size() - 5].second;
        velo::compress(html_case.data(), html_case.size(), comp, 9, -1, nullptr, true);
        check_streaming("html_1byte", html_case, comp, 1, 17);

        velo::CompressOptions copts;
        copts.level = 5;
        copts.with_checksum = true;
        copts.independent_chunks = true;
        velo::compress_ex(cases.back().second.data(), cases.back().second.size(), comp, copts);
        check_streaming("big_chunked_64b", cases.back().second, comp, 64, 513);
        total_checks += 3;
    }

    // 5. Fuzz malformed / truncated / mutated compressed streams (must NEVER crash or UB!)
    std::vector<uint8_t> sample_comp;
    velo::CompressOptions fopts;
    fopts.level = 5; fopts.dict_id = -1; fopts.with_checksum = true; fopts.independent_chunks = true;
    velo::compress_ex(cases.back().second.data(), cases.back().second.size(), sample_comp, fopts);
    std::vector<uint8_t> sink(cases.back().second.size() + 1024);
    velo::DecContext ctx;
    velo::StreamDecoder sd;
    int fuzz_ok = 0;
    for (size_t cut = 0; cut < sample_comp.size(); cut += std::max<size_t>(1, sample_comp.size() / 200)) {
        (void)velo::decompress(sample_comp.data(), cut, sink.data(), sink.size(), &ctx);
        (void)velo::decompress_mt(sample_comp.data(), cut, sink.data(), sink.size(), 4);
        fuzz_ok += 2;
    }
    for (int trial = 0; trial < 500; ++trial) {
        std::vector<uint8_t> mut = sample_comp;
        int nflips = 1 + static_cast<int>(rng() % 5);
        for (int f = 0; f < nflips; ++f) {
            mut[rng() % mut.size()] ^= static_cast<uint8_t>(1u << (rng() & 7));
        }
        (void)velo::decompress(mut.data(), mut.size(), sink.data(), sink.size(), &ctx);
        (void)velo::decompress_mt(mut.data(), mut.size(), sink.data(), sink.size(), 4);
        sd.reset();
        size_t ic = 0, ow = 0;
        (void)sd.feed(mut.data(), mut.size(), &ic, sink.data(), sink.size(), &ow);
        fuzz_ok += 3;
    }
    // Pure random garbage streams with valid VL08 magic
    for (int trial = 0; trial < 200; ++trial) {
        std::vector<uint8_t> garbage(64 + (rng() % 512));
        for (auto& b : garbage) b = static_cast<uint8_t>(rng());
        garbage[0] = 'V'; garbage[1] = 'L'; garbage[2] = '0'; garbage[3] = '8';
        (void)velo::decompress(garbage.data(), garbage.size(), sink.data(), sink.size(), &ctx);
        (void)velo::decompress_mt(garbage.data(), garbage.size(), sink.data(), sink.size(), 4);
        sd.reset();
        size_t ic = 0, ow = 0;
        (void)sd.feed(garbage.data(), garbage.size(), &ic, sink.data(), sink.size(), &ow);
        fuzz_ok += 3;
    }

    std::printf("ALL %d ROUNDTRIP CHECKS + %d ADVERSARIAL FUZZ TESTS PASSED!\n", total_checks, fuzz_ok);
    return 0;
}
