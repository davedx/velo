# Velo (`VL08`)

**High-velocity lossless compression engineered for the modern web and ARM64 consumer/mobile devices.**

Velo is a clean-slate C++20/ARM64 NEON lossless compression codec with a C99 shared/static library (`libvelo`), incremental HTTP streaming decoder, independent-chunk multi-core parallel decompression, HTTP/1.1 reference server, and Chromium `net::FilterSourceStream` integration kit.

On a stratified, origin-disjoint **82-file, 12.74 MiB held-out modern web corpus** (HTML, CSS, JS, JSON) measured on Apple M1 Pro (ARM64), Velo v0.8 beats Brotli by **2.7×–48×** across decode throughput, small-file latency, streaming time-to-first-4KiB, multi-core bundle decode, and HTTP/1.1 end-to-end streaming — while matching or beating Brotli `-q4` compression ratio.

---

## Headline Benchmarks (Held-Out Web Corpus, Apple M1 Pro ARM64)

| Benchmark | Velo v0.8 | Brotli (`-q9` / `-q11`) | Speedup vs. Brotli | vs. Zstd (`-9` / `-19`) |
|---|---:|---:|---:|---:|
| **Single-Thread Decode (`-L9`)** | **2,190.9 MiB/s** | 694.5 / 590.6 MiB/s | **3.15× – 3.71×** | **1.24× – 1.40×** |
| **Multi-Thread Decode (82 files, `MT8`)** | **3,400.3 MiB/s** | 694.5 / 590.6 MiB/s | **4.90× – 5.76×** | **1.92× – 2.17×** |
| **Large Bundles ≥ 256 KiB (`MT8`)** | **5,626.7 MiB/s** | 763.7 MiB/s *(seq only)* | **7.37×** | — |
| **Small-File Latency (≤ 32 KiB)** | **7.35 µs** | 26.61 / 31.92 µs | **3.62× – 4.34×** | **1.31× – 1.40×** |
| **Streaming Time-to-First-4KiB** | **8.34 µs** | 353.79 / 404.57 µs | **42.4× – 48.5×** | **4.45× – 6.97×** |
| **Dynamic Encode (`-L1` / `-L5`)** | **410.0 / 136.6 MiB/s** | 354.6 (`-q1`) / 82.4 (`-q5`) | **1.16× / 1.66×** | — |
| **HTTP/1.1 Stream Decode (16 KiB TCP chunks)** | **1,638.0 MiB/s** (`MT4`: **2,537.8**) | 608.0 MiB/s | **2.69×** (`MT4`: **4.17×**) | **1.24×** (`MT4`: **1.92×**) |
| **Compression Ratio (`-L9` / `-L9 dict`)** | **16.85% / 16.81%** | 17.18% (`-q4`) / 15.55% (`-q9`) | **Smaller than `-q4`** | +0.53% vs. Zstd `-9` |

See [VELO_REPORT.md](VELO_REPORT.md) for the complete benchmark tables (including per-resource-type HTML/CSS/JS/JSON breakdowns, dynamic origin E2E latency, and mobile ARM64 page delivery projections).

---

## Architecture Highlights

- **`HUFF8` — 8-Way Round-Robin Interleaved 10-Bit Canonical MSB Huffman** ([`velo/velo_huff.hpp`](velo/velo_huff.hpp)):
  Breaks serial bit-reader dependencies across 8 interleaved streams (`1,949 MiB/s` standalone), keeps all 8 streams balanced to ±1% with a single output pointer, and builds a single 2 KiB L1-resident LUT via ARM64 NEON `vst1q_u16` in **0.44 µs**.
- **Branchless ARM64 NEON LZ Execution Engine** ([`velo/velo.cpp`](velo/velo.cpp)):
  Compact 8-bit `CMD` token (`off_mode:2 | ll:2 | ml:4`) + byte-aligned `OFF_RAW` + Huffman-coded `LIT`/`CMD`/`XLL`/`XML` streams. Repeat offsets (`r0`, `r1`) and extra lengths resolve branchlessly in GP registers; distance-tiered NEON copy kernels (`wild_copy32`, `wild_copy16`, `vqtbl1q_u8` tile-shuffle) eliminate partial-overlap store-forwarding stalls. Optional NEON `vaddq_u8` sub-literal delta mode activates automatically per block when beneficial.
- **2-Pass Exact-Entropy Decode-Cost-Aware Optimal DP (`-L9`)**:
  Pass 1 caches hash-chain candidates; empirical `LIT`/`CMD` Huffman bit costs are built from Pass 1; Pass 2 sweeps cached candidates minimizing `exact_bits + λ · decode_work`.
- **8 KiB Fast-Start Block + Independent-Chunk Multi-Core Framing**:
  Files > 32 KiB open with an 8 KiB first block so browsers can parse HTML/CSS/JS within ~8 µs. Enabling `independent_chunks` writes a chunk index table (`FLAG_CHUNKED = 0x10`) allowing lock-free parallel decode across up to 8 cores (`velo_decompress_mt`).
- **True Incremental `StreamDecoder`**:
  Handles arbitrary network input/output chunk sizes (down to 1 byte at a time) with `256 MiB` frame OOM protection and malformed-block rejection.
- **4 × 16 KiB Typed Static Web Dictionaries** ([`velo/velo_web_dicts.hpp`](velo/velo_web_dicts.hpp)):
  Trained strictly on the disjoint train split (`HTML`, `CSS`, `JS`, `JSON`) via [`velo/train_dicts.cpp`](velo/train_dicts.cpp).

---

## Quick Start

### Prerequisites
- C++20 compiler (`g++` 12+ or `g++-16` on macOS Homebrew; ARM64 NEON + CRC32C accelerated, portable C++ fallback on x86-64).
- For running the comparative benchmark (`bench_full` / `http_bench.py`): `pkg-config`, `brotli`, `zstd`, `lz4`, `libdeflate`, and `python3`.

### Build & Run Verification Suite

```bash
cd velo
make all test
```

This builds:
- `velo/build/libvelo.dylib` (or `.so` on Linux) and `velo/build/libvelo.a`
- `velo/build/test_velo` — compiled with `-fsanitize=address,undefined` (**450 roundtrip checks + 2,504 adversarial fuzz tests**)
- `velo/build/test_capi` — pure C99 (`-std=c99 -Wall -Wextra -Werror`) ABI verification against `libvelo`
- `velo/build/bench_full` — full corpus benchmark against Brotli, Zstd, libdeflate, and LZ4-HC

### Collect Held-Out Modern Web Corpus & Run Benchmarks

```bash
# 1. Collect stratified, origin-disjoint web corpus (stored outside repo in /tmp)
python3 tools/collect_web_corpus.py --out /tmp/velo-web-corpus

# 2. Run C++ codec benchmark (overall, per-type HTML/CSS/JS/JSON, MT scaling)
cd velo && make bench

# 3. Run real HTTP/1.1 keep-alive TCP + 16 KiB streaming benchmark (82/82 SHA-256 verified)
python3 ../server/http_bench.py --corpus /tmp/velo-web-corpus
```

### Launch the Interactive Live Browser Race (Brotli vs. Velo)

Runs a real HTTP/1.1 server (`Content-Encoding: br` & `Content-Encoding: velo`), compiles the native macOS **VeloBrowser** (`WKWebView` + `libvelo.dylib` + `libbrotlidec.dylib` + native `velo-http://` scheme handler), and opens the real-time animated side-by-side loading race:

```bash
./scripts/run_demo.sh
```

You can also open `http://127.0.0.1:8080/demo` in any standard browser while `server/velo_server.py` is running.

### Run Standalone HTTP/1.1 Reference Server

```bash
python3 server/velo_server.py --corpus /tmp/velo-web-corpus --port 8080
# Negotiates Accept-Encoding: velo, velo-mt, br, zstd, gzip (static cache or ?dynamic=1)
```

---

## C99 API Example ([`velo/libvelo.h`](velo/libvelo.h))

```c
#include "libvelo.h"
#include <stdlib.h>

// One-shot compress (with independent chunks for parallel decode)
velo_compress_options_t opts;
velo_default_options(&opts);
opts.level = 9;
opts.independent_chunks = 1;

size_t bound = velo_compress_bound(raw_len);
uint8_t* comp = malloc(bound);
size_t comp_len = velo_compress(raw, raw_len, comp, bound, &opts);

// Multi-threaded decompress (auto-falls back to 1T on small/non-chunked frames)
size_t orig_len = 0;
velo_get_decompressed_size(comp, comp_len, &orig_len);
uint8_t* plain = malloc(orig_len);
size_t got = velo_decompress_mt(comp, comp_len, plain, orig_len, 4);

// Incremental network-chunk streaming decode
velo_stream_decoder_t* sd = velo_stream_create();
velo_stream_status_t st = velo_stream_feed(
    sd, net_chunk, net_len, &in_consumed, out_buf, out_cap, &out_written);
velo_stream_destroy(sd);
```

---

## Wire Format (`VL08`) Overview

```text
[Magic: "VL08" (4B)]
[Flags: 1B]  bits 0..2: dict_id (0=none, 1=HTML, 2=CSS, 3=JS, 4=JSON)
             bit  3   : FLAG_CRC32 (0x08, hardware CRC32C trailer present)
             bit  4   : FLAG_CHUNKED (0x10, independent chunks + index table)
[OrigSize: varint]
[Optional Chunk Table (if FLAG_CHUNKED): num_chunks:varint, (raw_sz:varint, comp_sz:varint)*]
[Blocks...]:
  [BlockRawSize: varint][BlockCompSize: varint]
  [BlockType: 1B]  (0=RAW, 1=RLE, 2=LZ, 3=LZ_SUB)
  [StreamModes: 1B] (2 bits each for LIT, CMD, XLL, XML: RAW / RLE / HUFF8)
  [num_seqs, num_lits, off_raw_sz, num_xll, num_xml: varints]
  [LIT stream][CMD stream][OFF_RAW stream][XLL stream][XML stream]
[Optional CRC32C: uint32_le (if FLAG_CRC32)]
```

---

## Repository Structure

```text
.
├── README.md                  # Project overview, benchmarks, quick start, wire format
├── VELO_REPORT.md             # Full benchmark & engineering report
├── DESIGN.md                  # Original project charter and target goals
├── RESEARCH.md                # Phase-1 research program and empirical discipline
├── velo/
│   ├── velo.hpp / velo.cpp    # Core C++20/ARM64 NEON codec, 2-pass DP, MT pool, StreamDecoder
│   ├── velo_huff.hpp          # 8-way interleaved 10-bit canonical MSB Huffman (HUFF8)
│   ├── velo_web_dicts.hpp     # 4 x 16 KiB static web dictionaries (trained on train split)
│   ├── libvelo.h / libvelo.cpp# Clean C99 ABI wrapper (builds libvelo.dylib & libvelo.a)
│   ├── train_dicts.cpp        # Corpus dictionary trainer
│   ├── test_velo.cpp          # ASan/UBSan roundtrip + streaming + adversarial fuzz suite
│   ├── test_capi.c            # Pure C99 ABI test
│   ├── bench_full.cpp         # Comparative codec benchmark harness
│   └── Makefile
├── server/
│   ├── native_codecs.py       # Zero-dependency ctypes bindings to libvelo, brotli, zstd, gzip
│   ├── velo_server.py         # HTTP/1.1 keep-alive content-negotiating server + /bundle + /demo + /api/race
│   ├── demo.html              # Real-time animated side-by-side Brotli vs. Velo race UI
│   └── http_bench.py          # Real TCP/HTTP streaming & dynamic origin E2E benchmark
├── browser/
│   ├── velo_browser/          # Native macOS Velo-enabled browser (WKWebView + libvelo + libbrotlidec)
│   └── chromium/              # Chromium net::FilterSourceStream adapter & Android ARM64 build guide
├── scripts/
│   └── run_demo.sh            # One-command launcher for HTTP server + native VeloBrowser live race
├── tools/
│   └── collect_web_corpus.py  # Stratified origin-disjoint web corpus collector
└── research/                  # Phase-1 literature survey, deep-dive analyses, and early CSG-0 spike
```
