#include "velo.hpp"

#include <brotli/decode.h>
#include <brotli/encode.h>
#include <libdeflate.h>
#include <lz4.h>
#include <lz4hc.h>
#include <zstd.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <thread>
#include <vector>

struct FileItem {
    std::string kind;
    std::string path;
    std::vector<uint8_t> data;
};

static std::vector<FileItem> load_manifest(const std::string& corpus_dir, const std::string& split) {
    std::vector<FileItem> items;
    std::ifstream in(corpus_dir + "/manifest.jsonl");
    std::string line;
    auto extract_str = [](const std::string& s, const std::string& key) -> std::string {
        std::string pat = "\"" + key + "\": \"";
        size_t pos = s.find(pat);
        if (pos == std::string::npos) return "";
        pos += pat.size();
        size_t end = s.find('"', pos);
        return (end == std::string::npos) ? "" : s.substr(pos, end - pos);
    };
    while (std::getline(in, line)) {
        if (extract_str(line, "split") != split) continue;
        std::string kind = extract_str(line, "kind");
        std::string rel = extract_str(line, "body_file");
        std::string full = corpus_dir + "/" + rel;
        std::ifstream f(full, std::ios::binary | std::ios::ate);
        if (!f) continue;
        size_t sz = static_cast<size_t>(f.tellg());
        f.seekg(0);
        std::vector<uint8_t> buf(sz);
        f.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(sz));
        items.push_back({kind, full, std::move(buf)});
    }
    return items;
}

using Clock = std::chrono::steady_clock;

struct BenchResult {
    std::string name;
    size_t raw_bytes = 0;
    size_t comp_bytes = 0;
    double enc_sec = 0.0;
    double dec_sec = 0.0;
    double small_dec_us = 0.0;
    double first4k_us = 0.0;
    std::map<std::string, double> dec_mib_by_kind;
    std::map<std::string, double> ratio_by_kind;
};

template <typename EncFn, typename DecFn, typename First4kFn>
BenchResult run_codec(const std::string& name, const std::vector<FileItem>& items,
                      EncFn enc_fn, DecFn dec_fn, First4kFn first4k_fn, int dec_iters = 20) {
    BenchResult res;
    res.name = name;
    std::vector<std::vector<uint8_t>> compressed(items.size());

    auto t0 = Clock::now();
    for (size_t i = 0; i < items.size(); ++i) {
        compressed[i] = enc_fn(items[i].data);
        res.raw_bytes += items[i].data.size();
        res.comp_bytes += compressed[i].size();
    }
    res.enc_sec = std::chrono::duration<double>(Clock::now() - t0).count();

    std::vector<uint8_t> out;
    for (size_t i = 0; i < items.size(); ++i) {
        out.resize(items[i].data.size());
        size_t got = dec_fn(compressed[i], out);
        if (got != items[i].data.size() || std::memcmp(out.data(), items[i].data.data(), got) != 0) {
            std::fprintf(stderr, "FATAL: roundtrip mismatch in %s on file %zu\n", name.c_str(), i);
            std::exit(1);
        }
    }

    // Overall decode throughput (best of 3)
    double best_dec = 1e9;
    for (int rep = 0; rep < 3; ++rep) {
        auto d0 = Clock::now();
        for (int it = 0; it < dec_iters; ++it) {
            for (size_t i = 0; i < items.size(); ++i) {
                out.resize(items[i].data.size());
                volatile size_t got = dec_fn(compressed[i], out);
                (void)got;
            }
        }
        double dt = std::chrono::duration<double>(Clock::now() - d0).count() / dec_iters;
        if (dt < best_dec) best_dec = dt;
    }
    res.dec_sec = best_dec;

    // Per-resource-type decode throughput & ratio
    for (const char* kind_c : {"html", "css", "js", "json"}) {
        std::string kind(kind_c);
        std::vector<size_t> idxs;
        size_t k_raw = 0, k_comp = 0;
        for (size_t i = 0; i < items.size(); ++i) {
            if (items[i].kind == kind) {
                idxs.push_back(i);
                k_raw += items[i].data.size();
                k_comp += compressed[i].size();
            }
        }
        if (idxs.empty()) continue;
        res.ratio_by_kind[kind] = 100.0 * k_comp / k_raw;
        int kiters = (kind == "json") ? 60 : 25;
        double kbest = 1e9;
        for (int rep = 0; rep < 2; ++rep) {
            auto k0 = Clock::now();
            for (int it = 0; it < kiters; ++it) {
                for (size_t idx : idxs) {
                    out.resize(items[idx].data.size());
                    volatile size_t got = dec_fn(compressed[idx], out);
                    (void)got;
                }
            }
            double dt = std::chrono::duration<double>(Clock::now() - k0).count() / kiters;
            if (dt < kbest) kbest = dt;
        }
        res.dec_mib_by_kind[kind] = (k_raw / 1048576.0) / kbest;
    }

    // Small-file latency (<= 32 KiB)
    std::vector<size_t> small_idx;
    for (size_t i = 0; i < items.size(); ++i)
        if (items[i].data.size() <= 32768) small_idx.push_back(i);
    if (!small_idx.empty()) {
        int siters = 100;
        auto s0 = Clock::now();
        for (int it = 0; it < siters; ++it) {
            for (size_t idx : small_idx) {
                out.resize(items[idx].data.size());
                volatile size_t got = dec_fn(compressed[idx], out);
                (void)got;
            }
        }
        res.small_dec_us = std::chrono::duration<double, std::micro>(Clock::now() - s0).count() / (siters * small_idx.size());
    }

    // Streaming time-to-first-4KiB (>= 16 KiB)
    std::vector<size_t> large_idx;
    for (size_t i = 0; i < items.size(); ++i)
        if (items[i].data.size() >= 16384) large_idx.push_back(i);
    if (!large_idx.empty()) {
        int fiters = 50;
        uint8_t tmp[4096];
        auto f0 = Clock::now();
        for (int it = 0; it < fiters; ++it) {
            for (size_t idx : large_idx) {
                volatile size_t got = first4k_fn(compressed[idx], tmp, 4096);
                (void)got;
            }
        }
        res.first4k_us = std::chrono::duration<double, std::micro>(Clock::now() - f0).count() / (fiters * large_idx.size());
    }
    return res;
}

int main(int argc, char** argv) {
    std::string corpus = (argc > 1) ? argv[1] : "/tmp/velo-web-corpus";
    auto items = load_manifest(corpus, "test");
    if (items.empty()) return 1;

    std::vector<BenchResult> results;
    velo::DecContext vctx;

    auto bench_velo = [&](int lvl, int dict_id, bool chunked, int mt_threads,
                          bool turbo, bool hyper, const std::string& label) {
        return run_codec(
            label, items,
            [lvl, dict_id, chunked, turbo, hyper](const std::vector<uint8_t>& in) {
                std::vector<uint8_t> out;
                velo::CompressOptions opts;
                opts.level = lvl;
                opts.dict_id = dict_id;
                opts.with_checksum = false;
                opts.independent_chunks = chunked;
                opts.turbo = turbo;
                opts.hyper = hyper;
                velo::compress_ex(in.data(), in.size(), out, opts);
                return out;
            },
            [&vctx, mt_threads](const std::vector<uint8_t>& in, std::vector<uint8_t>& out) {
                if (mt_threads > 1) {
                    return velo::decompress_mt(in.data(), in.size(), out.data(), out.size(), mt_threads);
                }
                return velo::decompress(in.data(), in.size(), out.data(), out.size(), &vctx);
            },
            [&vctx](const std::vector<uint8_t>& in, uint8_t* dst, size_t dst_cap) {
                return velo::decompress_prefix(in.data(), in.size(), dst, dst_cap, 4096, &vctx);
            });
    };

    results.push_back(bench_velo(5,  0, false, 1, true,  false, "velo -T5 (turbo)"));
    results.push_back(bench_velo(9,  0, false, 1, true,  false, "velo -T9 (turbo)"));
    results.push_back(bench_velo(9, -1, false, 1, true,  false, "velo -T9 (dict)"));
    results.push_back(bench_velo(9,  0, true,  4, true,  false, "velo -T9 (MT4)"));
    results.push_back(bench_velo(9,  0, false, 1, false, true,  "velo -H9 (hyper)"));
    results.push_back(bench_velo(9, -1, false, 1, false, true,  "velo -H9 (dict)"));
    results.push_back(bench_velo(9,  0, true,  4, false, true,  "velo -H9 (MT4)"));
    results.push_back(bench_velo(1,  0, false, 1, false, false, "velo -L1"));
    results.push_back(bench_velo(5,  0, false, 1, false, false, "velo -L5"));
    results.push_back(bench_velo(9,  0, false, 1, false, false, "velo -L9"));
    results.push_back(bench_velo(9, -1, false, 1, false, false, "velo -L9 (dict)"));
    results.push_back(bench_velo(9,  0, true,  1, false, false, "velo -L9 (chk1)"));
    results.push_back(bench_velo(9,  0, true,  4, false, false, "velo -L9 (MT4)"));
    results.push_back(bench_velo(9,  0, true,  8, false, false, "velo -L9 (MT8)"));

    auto bench_brotli = [&](int q) {
        return run_codec(
            "brotli -q" + std::to_string(q), items,
            [q](const std::vector<uint8_t>& in) {
                size_t max_out = BrotliEncoderMaxCompressedSize(in.size());
                if (max_out == 0) max_out = in.size() + 1024;
                std::vector<uint8_t> out(max_out);
                size_t out_sz = max_out;
                BrotliEncoderCompress(q, BROTLI_DEFAULT_WINDOW, BROTLI_MODE_GENERIC,
                                      in.size(), in.data(), &out_sz, out.data());
                out.resize(out_sz);
                return out;
            },
            [](const std::vector<uint8_t>& in, std::vector<uint8_t>& out) {
                size_t out_sz = out.size();
                BrotliDecoderDecompress(in.size(), in.data(), &out_sz, out.data());
                return out_sz;
            },
            [](const std::vector<uint8_t>& in, uint8_t* dst, size_t dst_cap) {
                BrotliDecoderState* st = BrotliDecoderCreateInstance(nullptr, nullptr, nullptr);
                size_t avail_in = in.size();
                const uint8_t* next_in = in.data();
                size_t avail_out = dst_cap;
                uint8_t* next_out = dst;
                BrotliDecoderDecompressStream(st, &avail_in, &next_in, &avail_out, &next_out, nullptr);
                size_t got = dst_cap - avail_out;
                BrotliDecoderDestroyInstance(st);
                return got;
            });
    };

    results.push_back(bench_brotli(1));
    results.push_back(bench_brotli(4));
    results.push_back(bench_brotli(5));
    results.push_back(bench_brotli(9));
    results.push_back(bench_brotli(11));

    ZSTD_DCtx* dctx = ZSTD_createDCtx();
    auto bench_zstd = [&](int lvl) {
        return run_codec(
            "zstd -" + std::to_string(lvl), items,
            [lvl](const std::vector<uint8_t>& in) {
                size_t bound = ZSTD_compressBound(in.size());
                std::vector<uint8_t> out(bound);
                size_t sz = ZSTD_compress(out.data(), bound, in.data(), in.size(), lvl);
                out.resize(sz);
                return out;
            },
            [dctx](const std::vector<uint8_t>& in, std::vector<uint8_t>& out) {
                return ZSTD_decompressDCtx(dctx, out.data(), out.size(), in.data(), in.size());
            },
            [dctx](const std::vector<uint8_t>& in, uint8_t* dst, size_t dst_cap) {
                ZSTD_DCtx_reset(dctx, ZSTD_reset_session_only);
                ZSTD_inBuffer zin{in.data(), in.size(), 0};
                ZSTD_outBuffer zout{dst, dst_cap, 0};
                ZSTD_decompressStream(dctx, &zout, &zin);
                return zout.pos;
            });
    };
    results.push_back(bench_zstd(1));
    results.push_back(bench_zstd(3));
    results.push_back(bench_zstd(9));
    results.push_back(bench_zstd(19));
    ZSTD_freeDCtx(dctx);

    libdeflate_compressor* dcomp = libdeflate_alloc_compressor(6);
    libdeflate_decompressor* ddec = libdeflate_alloc_decompressor();
    results.push_back(run_codec(
        "libdeflate -6", items,
        [dcomp](const std::vector<uint8_t>& in) {
            size_t bound = libdeflate_gzip_compress_bound(dcomp, in.size());
            std::vector<uint8_t> out(bound);
            size_t sz = libdeflate_gzip_compress(dcomp, in.data(), in.size(), out.data(), bound);
            out.resize(sz);
            return out;
        },
        [ddec](const std::vector<uint8_t>& in, std::vector<uint8_t>& out) {
            size_t got = 0;
            libdeflate_gzip_decompress(ddec, in.data(), in.size(), out.data(), out.size(), &got);
            return got;
        },
        [ddec](const std::vector<uint8_t>& in, uint8_t* dst, size_t dst_cap) {
            (void)dst;
            static std::vector<uint8_t> tmp(2 * 1024 * 1024);
            size_t got = 0;
            libdeflate_gzip_decompress(ddec, in.data(), in.size(), tmp.data(), tmp.size(), &got);
            return std::min(got, dst_cap);
        }));
    libdeflate_free_compressor(dcomp);
    libdeflate_free_decompressor(ddec);

    results.push_back(run_codec(
        "lz4 -1", items,
        [](const std::vector<uint8_t>& in) {
            int bound = LZ4_compressBound(static_cast<int>(in.size()));
            std::vector<uint8_t> out(static_cast<size_t>(bound));
            int sz = LZ4_compress_default(reinterpret_cast<const char*>(in.data()),
                                          reinterpret_cast<char*>(out.data()),
                                          static_cast<int>(in.size()), bound);
            out.resize(static_cast<size_t>(sz));
            return out;
        },
        [](const std::vector<uint8_t>& in, std::vector<uint8_t>& out) {
            return static_cast<size_t>(LZ4_decompress_safe(
                reinterpret_cast<const char*>(in.data()),
                reinterpret_cast<char*>(out.data()),
                static_cast<int>(in.size()), static_cast<int>(out.size())));
        },
        [](const std::vector<uint8_t>& in, uint8_t* dst, size_t dst_cap) {
            return static_cast<size_t>(LZ4_decompress_safe_partial(
                reinterpret_cast<const char*>(in.data()),
                reinterpret_cast<char*>(dst),
                static_cast<int>(in.size()), static_cast<int>(dst_cap), static_cast<int>(dst_cap)));
        }));

    results.push_back(run_codec(
        "lz4-hc -9", items,
        [](const std::vector<uint8_t>& in) {
            int bound = LZ4_compressBound(static_cast<int>(in.size()));
            std::vector<uint8_t> out(static_cast<size_t>(bound));
            int sz = LZ4_compress_HC(reinterpret_cast<const char*>(in.data()),
                                     reinterpret_cast<char*>(out.data()),
                                     static_cast<int>(in.size()), bound, 9);
            out.resize(static_cast<size_t>(sz));
            return out;
        },
        [](const std::vector<uint8_t>& in, std::vector<uint8_t>& out) {
            return static_cast<size_t>(LZ4_decompress_safe(
                reinterpret_cast<const char*>(in.data()),
                reinterpret_cast<char*>(out.data()),
                static_cast<int>(in.size()), static_cast<int>(out.size())));
        },
        [](const std::vector<uint8_t>& in, uint8_t* dst, size_t dst_cap) {
            return static_cast<size_t>(LZ4_decompress_safe_partial(
                reinterpret_cast<const char*>(in.data()),
                reinterpret_cast<char*>(dst),
                static_cast<int>(in.size()), static_cast<int>(dst_cap), static_cast<int>(dst_cap)));
        }));

    results.push_back(run_codec(
        "lz4-hc -12", items,
        [](const std::vector<uint8_t>& in) {
            int bound = LZ4_compressBound(static_cast<int>(in.size()));
            std::vector<uint8_t> out(static_cast<size_t>(bound));
            int sz = LZ4_compress_HC(reinterpret_cast<const char*>(in.data()),
                                     reinterpret_cast<char*>(out.data()),
                                     static_cast<int>(in.size()), bound, 12);
            out.resize(static_cast<size_t>(sz));
            return out;
        },
        [](const std::vector<uint8_t>& in, std::vector<uint8_t>& out) {
            return static_cast<size_t>(LZ4_decompress_safe(
                reinterpret_cast<const char*>(in.data()),
                reinterpret_cast<char*>(out.data()),
                static_cast<int>(in.size()), static_cast<int>(out.size())));
        },
        [](const std::vector<uint8_t>& in, uint8_t* dst, size_t dst_cap) {
            return static_cast<size_t>(LZ4_decompress_safe_partial(
                reinterpret_cast<const char*>(in.data()),
                reinterpret_cast<char*>(dst),
                static_cast<int>(in.size()), static_cast<int>(dst_cap), static_cast<int>(dst_cap)));
        }));

#if defined(__x86_64__) || defined(_M_X64)
    const char* arch_label = "x86_64";
#elif defined(__aarch64__) || defined(__ARM_NEON)
    const char* arch_label = "ARM64";
#else
    const char* arch_label = "Portable";
#endif
    std::printf("\n=== 1. OVERALL HELD-OUT MODERN WEB BENCHMARK (%zu files, %.2f MiB, %s) ===\n",
                items.size(), results[0].raw_bytes / 1048576.0, arch_label);
    std::printf("%-16s | %10s | %6s | %9s | %9s | %10s | %10s\n",
                "Codec", "Comp Bytes", "Ratio", "Enc MiB/s", "Dec MiB/s", "Small(us)", "1st4K(us)");
    std::printf("-----------------+------------+--------+-----------+-----------+------------+-----------\n");
    for (const auto& r : results) {
        double mib = r.raw_bytes / (1024.0 * 1024.0);
        std::printf("%-16s | %10zu | %5.2f%% | %9.1f | %9.1f | %10.2f | %10.2f\n",
                    r.name.c_str(), r.comp_bytes, 100.0 * r.comp_bytes / r.raw_bytes,
                    mib / r.enc_sec, mib / r.dec_sec, r.small_dec_us, r.first4k_us);
    }

    std::printf("\n=== 2. PER-RESOURCE-TYPE DECODE THROUGHPUT (MiB/s) & RATIO ===\n");
    std::printf("%-16s | %14s | %14s | %14s | %14s\n",
                "Codec", "HTML (MiB/s/%)", "CSS (MiB/s/%)", "JS (MiB/s/%)", "JSON (MiB/s/%)");
    std::printf("-----------------+----------------+----------------+----------------+---------------\n");
    for (const auto& r : results) {
        std::printf("%-16s | %7.0f (%4.1f%%) | %7.0f (%4.1f%%) | %7.0f (%4.1f%%) | %7.0f (%4.1f%%)\n",
                    r.name.c_str(),
                    r.dec_mib_by_kind.at("html"), r.ratio_by_kind.at("html"),
                    r.dec_mib_by_kind.at("css"),  r.ratio_by_kind.at("css"),
                    r.dec_mib_by_kind.at("js"),   r.ratio_by_kind.at("js"),
                    r.dec_mib_by_kind.at("json"), r.ratio_by_kind.at("json"));
    }

    // 3. Dedicated Large-Asset (>= 256 KiB) Multi-Threaded Parallel Decode Benchmark
    std::vector<const FileItem*> big_items;
    size_t big_raw = 0;
    for (const auto& it : items) {
        if (it.data.size() >= 262144) { big_items.push_back(&it); big_raw += it.data.size(); }
    }
    if (!big_items.empty()) {
        std::vector<std::vector<uint8_t>> c_velo_chk(big_items.size()), c_br9(big_items.size());
        size_t velo_chk_sz = 0, br9_sz = 0;
        for (size_t i = 0; i < big_items.size(); ++i) {
            velo::CompressOptions opts;
            opts.level = 9; opts.dict_id = 0; opts.independent_chunks = true;
            velo::compress_ex(big_items[i]->data.data(), big_items[i]->data.size(), c_velo_chk[i], opts);
            velo_chk_sz += c_velo_chk[i].size();

            size_t m = BrotliEncoderMaxCompressedSize(big_items[i]->data.size());
            c_br9[i].resize(m);
            size_t os = m;
            BrotliEncoderCompress(9, BROTLI_DEFAULT_WINDOW, BROTLI_MODE_GENERIC,
                                  big_items[i]->data.size(), big_items[i]->data.data(), &os, c_br9[i].data());
            c_br9[i].resize(os);
            br9_sz += os;
        }
        std::vector<uint8_t> out;
        auto time_big = [&](auto fn, int iters) {
            double best = 1e9;
            for (int r = 0; r < 3; ++r) {
                auto t0 = Clock::now();
                for (int it = 0; it < iters; ++it) {
                    for (size_t i = 0; i < big_items.size(); ++i) {
                        out.resize(big_items[i]->data.size());
                        volatile size_t g = fn(i, out);
                        (void)g;
                    }
                }
                double dt = std::chrono::duration<double>(Clock::now() - t0).count() / iters;
                if (dt < best) best = dt;
            }
            return (big_raw / 1048576.0) / best;
        };
        double br9_mib = time_big([&](size_t i, std::vector<uint8_t>& o) {
            size_t os = o.size();
            BrotliDecoderDecompress(c_br9[i].size(), c_br9[i].data(), &os, o.data());
            return os;
        }, 10);
        double st_mib = time_big([&](size_t i, std::vector<uint8_t>& o) {
            return velo::decompress(c_velo_chk[i].data(), c_velo_chk[i].size(), o.data(), o.size(), &vctx);
        }, 25);
        double mt2_mib = time_big([&](size_t i, std::vector<uint8_t>& o) {
            return velo::decompress_mt(c_velo_chk[i].data(), c_velo_chk[i].size(), o.data(), o.size(), 2);
        }, 25);
        double mt4_mib = time_big([&](size_t i, std::vector<uint8_t>& o) {
            return velo::decompress_mt(c_velo_chk[i].data(), c_velo_chk[i].size(), o.data(), o.size(), 4);
        }, 25);
        double mt8_mib = time_big([&](size_t i, std::vector<uint8_t>& o) {
            return velo::decompress_mt(c_velo_chk[i].data(), c_velo_chk[i].size(), o.data(), o.size(), 8);
        }, 25);

        std::printf("\n=== 3. LARGE WEB BUNDLES (>= 256 KiB: %zu files, %.2f MiB) PARALLEL DECODE ===\n",
                    big_items.size(), big_raw / 1048576.0);
        std::printf("  brotli -q9       : %7.1f MiB/s (ratio %.2f%%) [sequential only]\n", br9_mib, 100.0 * br9_sz / big_raw);
        std::printf("  velo -L9 (1T)    : %7.1f MiB/s (ratio %.2f%%) [%.2fx Brotli q9]\n", st_mib, 100.0 * velo_chk_sz / big_raw, st_mib / br9_mib);
        std::printf("  velo -L9 (2T)    : %7.1f MiB/s (ratio %.2f%%) [%.2fx Brotli q9]\n", mt2_mib, 100.0 * velo_chk_sz / big_raw, mt2_mib / br9_mib);
        std::printf("  velo -L9 (4T)    : %7.1f MiB/s (ratio %.2f%%) [%.2fx Brotli q9]\n", mt4_mib, 100.0 * velo_chk_sz / big_raw, mt4_mib / br9_mib);
        std::printf("  velo -L9 (8T)    : %7.1f MiB/s (ratio %.2f%%) [%.2fx Brotli q9]\n", mt8_mib, 100.0 * velo_chk_sz / big_raw, mt8_mib / br9_mib);
    }

    return 0;
}
