# Velo (`VL08`)

**High-velocity lossless compression engineered for the modern web, ARM64 (NEON), and x86_64 (AVX2 + BMI2 + SSE4.2) — beating Brotli by 2.5×–48× in Standard mode and beating LZ4-HC on both speed and compression ratio in Turbo mode.**

![Velo vs. Brotli live HTTP/1.1 end-to-end transfer and decompression race](docs/velo-vs-brotli-demo.png)

> **What you are seeing above:** A live, real-time HTTP/1.1 race between **Brotli (`Content-Encoding: br`, `-q9`)** and **Velo (`Content-Encoding: velo`, `-L9` MT-4)** transferring **254.76 MiB** of real modern web assets (20× a 12.74 MiB held-out HTML/CSS/JS/JSON corpus) over local TCP sockets and decoding natively with `libbrotlidec` and `libvelo` on Apple M1 Pro (ARM64). Velo finishes **3.25× faster end-to-end** (`210.9 ms` vs. `685.5 ms`), decodes **9.39× faster** (`4,652 MiB/s` vs. `495 MiB/s`), delivers the first 4 KiB **21.4× sooner**, saves **89.4% decode CPU**, and passes **100% SHA-256 byte-exact verification**.

---

## What Is Velo?

Every time you open a web page, call a JSON API, or read a compressed cache block, your CPU has to decompress every byte before anything can parse or render. Traditional web codecs like **Brotli** prioritize wire size at the expense of a complex, strictly sequential bit-level decoder, while ultra-fast codecs like **LZ4** trade away compression ratio (64 KiB window) and hit a 6-cycle serial token-to-pointer dependency wall in their inner loop.

**Velo** is a clean-slate lossless compression algorithm and zero-dependency C99/C++20 library (`libvelo`) with native **ARM64 NEON** and **x86_64 AVX2/BMI2/SSE4.2** SIMD backends and **two seamless modes inside a single `VL08` wire format**:

1. **Standard Mode (`-L1` / `-L5` / `-L9`) — Web & HTTP Delivery (vs. Brotli / Zstd)**:
   - **2.5×–7.4× faster decompression than Brotli** across ARM64 (`2,191 MiB/s` 1T; up to `5,627 MiB/s` MT8 on large bundles) and bare-metal x86_64 Zen 5 (`2,186 MiB/s` 1T; up to `4,364 MiB/s` MT4).
   - **37×–48× faster time-to-first-4KiB** (`7–8 µs` vs. `259–405 µs` for Brotli), because large files open with an 8 KiB fast-start block.
   - **Brotli `-q4` / Zstd `-9` class compression ratio** (`16.81%–16.99%` on held-out web assets) with **60%–89% less decode CPU**.
2. **Turbo Mode (`-T5` / `-T9` / `BLK_TURBO`) — Extreme Decode Speed (Beats LZ4-HC on Both Speed & Ratio)**:
   - **Faster single-threaded decode than every LZ4 level (`lz4 -1`, `lz4-hc -9`, `lz4-hc -12`)** on both ARM64 (`4,954 MiB/s` vs. `4,078 MiB/s`, **+21.5%**) and bare-metal x86_64 Zen 5 (`5,574 MiB/s` vs. `5,021 MiB/s`, **+11.0%**; up to **7,600 MiB/s** MT4 and **19.4 GiB/s** 1T on JSON).
   - **Strictly smaller compressed output than `lz4-hc -12`** (`22.91%` vs. `23.94%` on ARM64; `23.08%` vs. `23.93%` on x86_64) thanks to a 4 MiB sliding window and decode-cost-aware optimal DP.
   - **Sub-microsecond 1st-4KiB latency** (`0.53–0.90 µs`) and **100% compatible** with the same `velo_decompress()`, `velo_decompress_mt()`, `velo_stream_feed()`, dictionaries, and hardware CRC32C APIs.

---

## Who Is It For?

- **Browser & Web-Engine Engineers** experimenting with next-generation `Content-Encoding` schemes (`Content-Encoding: velo`) to cut First Contentful Paint (FCP) and decode CPU on mobile ARM64 and desktop x86_64 devices.
- **CDN, Reverse Proxy & Edge Platform Teams** looking for a precompressed static-asset format (`-L9`) and fast dynamic origin encoder (`-L1` at `410–499 MiB/s`, `-L5` at `137–147 MiB/s`) that delivers faster page loads on 5G/Wi-Fi than Brotli.
- **Mobile App & Embedded WebView Developers (iOS / Android / macOS)** shipping custom transport layers, in-app asset bundles, OTA JS/JSON updates, or hybrid `WKWebView` apps where both server and client are under your control—so you can adopt Velo **today** without waiting for browser standardization.
- **Database, Cache, IPC & High-Throughput Pipeline Teams** currently using **LZ4 / LZ4-HC** where **Velo Turbo (`-T5` / `-T9`)** delivers **11%–26% faster decompression** *and* **smaller payloads** (including up to **19.4 GiB/s** single-core JSON decode) through a drop-in C99 API.

---

## Running the Live End-to-End Browser Test

This repository includes a complete, **zero-mock end-to-end test** consisting of:
1. A real HTTP/1.1 server ([`server/velo_server.py`](server/velo_server.py)) serving both `Content-Encoding: br` and `Content-Encoding: velo`.
2. A **native macOS Velo-enabled browser** ([`browser/velo_browser/VeloBrowser.swift`](browser/velo_browser/VeloBrowser.swift)) built on `WKWebView` and linked directly to `libvelo.dylib` + `libbrotlidec.dylib`.
3. A real-time animated race webpage ([`server/demo.html`](server/demo.html)) that works inside **VeloBrowser** *or* any standard browser (Chrome, Safari, Firefox).

### Prerequisites

- **Compiler**: C++20 compiler (`g++-16` via Homebrew on macOS, or `g++` 12+ on Linux). On macOS, `swiftc` (Xcode Command Line Tools) is used to build `VeloBrowser`.
- **Baseline libraries**: `pkg-config`, `brotli`, `zstd`, `lz4`, `libdeflate`, and `python3`:
  ```bash
  # macOS (Homebrew)
  brew install gcc pkg-config brotli zstd lz4 libdeflate python3

  # Ubuntu / Debian (x86_64 or ARM64 Linux)
  sudo apt-get install -y g++ gcc make pkg-config python3 \
    libbrotli-dev libzstd-dev liblz4-dev libdeflate-dev
  ```
- **Held-out modern web corpus** (collected once into `/tmp/velo-web-corpus` so raw third-party web pages stay outside the repo):
  ```bash
  python3 tools/collect_web_corpus.py --out /tmp/velo-web-corpus
  ```

### Option A: One-Command Native VeloBrowser Launch (macOS — Recommended)

Builds `libvelo.dylib` and `VeloBrowser`, starts the HTTP/1.1 server, and opens the native browser window directly on the live race page:

```bash
./scripts/run_demo.sh
```

Click **Start Live Race** to watch both progress bars and live MiB/s sparklines race in real time. Every single byte received over TCP is decompressed natively and verified against its expected SHA-256 checksum.

### Option B: Run in Any Browser (Chrome / Safari / Firefox / Linux)

```bash
# 1. Build libvelo shared library (libvelo.dylib on macOS, libvelo.so on Linux)
make -C velo all

# 2. Start the HTTP/1.1 server (serves both Brotli and Velo)
python3 server/velo_server.py --corpus /tmp/velo-web-corpus --port 8080
```

Open **`http://127.0.0.1:8080/demo`** in your browser and click **Start Live Race**.

> **Controls you can test live:**
> - **Payload Size**: `1×` (12.7 MiB) up to `32×` (407.7 MiB) of individually compressed real web bundles (no cross-copy LZ cheating).
> - **Velo Encoding**: `velo -L9 (1T Stream)` (apples-to-apples single-core) vs. `velo -L9 (MT-4 Parallel)` (4-core independent-chunk parallel decode).
> - **Brotli Encoding**: `brotli -q9 (Stream)` vs. `brotli -q11 (Max Compression)`.
> - **Server Link Pacing**: `Localhost Unlimited` (pure decode + TCP), or real server-side TCP token-bucket pacing for `Wi-Fi 6 (300 Mbps)`, `5G (100 Mbps)`, and `4G LTE (50 Mbps)`.

### Option C: Automated CLI End-to-End HTTP/1.1 Benchmark

Runs the full 82-file held-out corpus over real HTTP/1.1 keep-alive sockets in both static CDN mode (`16 KiB` TLS-sized chunks) and dynamic on-the-fly origin mode, verifying SHA-256 on all 82 responses:

```bash
python3 server/http_bench.py --corpus /tmp/velo-web-corpus
```

---

## How to Integrate Velo

### 1. C / C++ / Rust / Go / Python / Swift (via `libvelo` C99 ABI)

Build the shared (`libvelo.dylib` / `libvelo.so`) and static (`libvelo.a`) libraries:

```bash
cd velo
make all test
```

Include [`velo/libvelo.h`](velo/libvelo.h) and link `-lvelo`:

```c
#include "libvelo.h"
#include <stdlib.h>

// 1. One-shot compress (enable independent_chunks for multi-core decode on large assets)
velo_compress_options_t opts;
velo_default_options(&opts);
opts.level = 9;              // 1..9 = HUFF8+LZ (~16.8%), VELO_LEVEL_TURBO_FAST (-1) / VELO_LEVEL_TURBO_MAX (-2) = >5 GiB/s Turbo
opts.independent_chunks = 1; // Optional: enables multi-threaded decompression

size_t bound = velo_compress_bound(raw_len);
uint8_t* comp = malloc(bound);
size_t comp_len = velo_compress(raw, raw_len, comp, bound, &opts);

// 2. One-shot or multi-threaded decompress (auto-falls back to 1T on small/non-chunked frames)
size_t orig_len = 0;
velo_get_decompressed_size(comp, comp_len, &orig_len);
uint8_t* plain = malloc(orig_len);
size_t got = velo_decompress_mt(comp, comp_len, plain, orig_len, 4);

// 3. Incremental streaming decode (for HTTP/2, HTTP/3, or network socket callbacks)
velo_stream_decoder_t* sd = velo_stream_create();
size_t in_consumed = 0, out_written = 0;
velo_stream_status_t st = velo_stream_feed(
    sd, net_chunk, net_len, &in_consumed, out_buf, out_cap, &out_written);
// Repeat while st == VELO_STREAM_OK (drain) or VELO_STREAM_NEED_INPUT (feed next packet)
velo_stream_destroy(sd);
```

Python `ctypes` bindings are ready to drop in from [`server/native_codecs.py`](server/native_codecs.py).

### 2. HTTP Servers, CDNs & Reverse Proxies

Follow standard RFC 9110 content negotiation (see [`server/velo_server.py`](server/velo_server.py) for a complete working reference):

1. Check the incoming `Accept-Encoding` header for `velo`.
2. Serve precompressed static assets encoded at `-L9` (optionally with `independent_chunks = 1` for bundles ≥ 256 KiB), or compress dynamic API/HTML responses on the fly at `-L1` (`410 MiB/s`) or `-L5` (`137 MiB/s`).
3. Return response headers:
   ```http
   Content-Encoding: velo
   Vary: Accept-Encoding
   ```
4. Fall back seamlessly to `br`, `zstd`, or `gzip` for clients that do not advertise `velo`.

### 3. Chromium (Desktop & Android ARM64)

A drop-in `net::FilterSourceStream` implementation (`VeloSourceStream`) wrapping `libvelo.h` is provided in [`browser/chromium/`](browser/chromium/):
- [`browser/chromium/velo_source_stream.h`](browser/chromium/velo_source_stream.h)
- [`browser/chromium/velo_source_stream.cc`](browser/chromium/velo_source_stream.cc)
- [`browser/chromium/README.md`](browser/chromium/README.md) — exact 5-file Chromium wiring patch, `BUILD.gn`, Android ARM64 `gn args`, and `simpleperf` / Perfetto smartphone profiling protocol.

### 4. Native macOS / iOS Apps (`WKWebView`)

Register a `WKURLSchemeHandler` that advertises `Accept-Encoding: velo` and pipes incoming chunks through `velo_stream_feed()` before calling `urlSchemeTask.didReceive(_:)`. See [`browser/velo_browser/VeloBrowser.swift`](browser/velo_browser/VeloBrowser.swift) (`VeloSchemeHandler`) for a complete working Swift example.

---

## Headline Benchmarks

### ARM64 — Apple M1 Pro (82 Held-Out Web Files, 12.74 MiB, GCC 16 `-mcpu=native`)

| Benchmark | Velo v0.8 | Brotli (`-q9` / `-q11`) | Speedup vs. Brotli | vs. Zstd (`-9` / `-19`) |
|---|---:|---:|---:|---:|
| **Single-Thread Decode (`-L9`)** | **2,190.9 MiB/s** | 694.5 / 590.6 MiB/s | **3.15× – 3.71×** | **1.24× – 1.40×** |
| **Multi-Thread Decode (All files, `MT8`)** | **3,400.3 MiB/s** | 694.5 / 590.6 MiB/s | **4.90× – 5.76×** | **1.92× – 2.17×** |
| **Large Bundles ≥ 256 KiB (`MT8`)** | **5,626.7 MiB/s** | 763.7 MiB/s *(seq only)* | **7.37×** | — |
| **Small-File Latency (≤ 32 KiB)** | **7.35 µs** | 26.61 / 31.92 µs | **3.62× – 4.34×** | **1.31× – 1.40×** |
| **Streaming Time-to-First-4KiB** | **8.34 µs** | 353.79 / 404.57 µs | **42.4× – 48.5×** | **4.45× – 6.97×** |
| **Dynamic Encode (`-L1` / `-L5`)** | **410.0 / 136.6 MiB/s** | 354.6 (`-q1`) / 82.4 (`-q5`) | **1.16× / 1.66×** | — |
| **HTTP/1.1 Stream Decode (16 KiB TCP chunks)** | **1,638.0 MiB/s** (`MT4`: **2,537.8**) | 608.0 MiB/s | **2.69×** (`MT4`: **4.17×**) | **1.24×** (`MT4`: **1.92×**) |
| **Compression Ratio (`-L9` / `-L9 dict`)** | **16.85% / 16.81%** | 17.18% (`-q4`) / 15.55% (`-q9`) | **Smaller than `-q4`** | +0.53% vs. Zstd `-9` |

### x86_64 — Bare-Metal AMD EPYC 9V45 Zen 5 (4 vCPU, AVX2 + BMI2 + SSE4.2, GCC `-march=native`)

Verified automatically in CI via [`.github/workflows/x86-bench.yml`](.github/workflows/x86-bench.yml) (80 held-out web files, 11.87 MiB):

| Benchmark | Velo v0.8 (x86_64) | Brotli (`-q9` / `-q11`) | Speedup vs. Brotli | vs. Zstd (`-9` / `-19`) |
|---|---:|---:|---:|---:|
| **Single-Thread Decode (`-L9` / `-L9 dict`)** | **2,185.8 / 2,192.2 MiB/s** | 891.4 / 756.4 MiB/s | **2.46× – 2.90×** | 0.91× / **1.06×** |
| **Multi-Thread Decode (All files, `MT4`)** | **3,214.5 MiB/s** | 891.4 / 756.4 MiB/s | **3.61× – 4.25×** | **1.34× – 1.56×** |
| **Large Bundles ≥ 256 KiB (`MT4`)** | **4,363.9 MiB/s** | 990.5 MiB/s *(seq only)* | **4.41×** | — |
| **Small-File Latency (≤ 32 KiB)** | **5.66 µs** | 20.51 / 25.26 µs | **3.62× – 4.46×** | **1.03× – 1.16×** |
| **Streaming Time-to-First-4KiB** | **7.02 µs** | 259.35 / 309.41 µs | **36.9× – 44.1×** | **3.92× – 5.90×** |
| **Dynamic Encode (`-L1` / `-L5`)** | **499.2 / 142.0 MiB/s** | 421.0 (`-q1`) / 96.0 (`-q5`) | **1.19× / 1.48×** | — |
| **Per-Type 1T Decode (HTML / CSS / JS / JSON)** | **2,551 / 2,623 / 1,482 / 4,214 MiB/s** | 1,053 / 1,212 / 537 / 1,467 | **2.16× – 2.87×** | Faster on CSS (`2,623` vs `2,532`) |
| **Compression Ratio (`-L9` / `-L9 dict`)** | **17.04% / 16.99%** | 17.35% (`-q4`) / 15.72% (`-q9`) | **Smaller than `-q4`** | +0.54% vs. Zstd `-9` |

### Velo Turbo (`-T5` / `-T9`) vs. LZ4 — Faster Than LZ4 *and* Better Compression

Velo's `BLK_TURBO` mode (`opts.turbo = true` in C++, or `VELO_LEVEL_TURBO_FAST` / `VELO_LEVEL_TURBO_MAX` in C99) uses a **constant 3-byte stride split-record layout** (`[xll][xml][far][seqs][lits]`) with a **100% branchless extra-match-length decoder**, **4 MiB sliding window**, and **decode-cost-aware optimal DP**. By breaking LZ4's 6-cycle serial input-pointer dependency chain (`ip += 1 + ll + 2`) and pruning unprofitable 4-byte matches, Velo Turbo beats every LZ4 level (`lz4 -1`, `lz4-hc -9`, `lz4-hc -12`) on **both decode throughput and compression ratio** across both ARM64 and bare-metal x86_64:

| Architecture & Codec | Comp Bytes | Ratio | Enc MiB/s | **Dec MiB/s (1T / MT4)** | Small µs | 1st-4KiB µs | JSON 1T |
|---|---:|---:|---:|---:|---:|---:|---:|
| **ARM64 M1 Pro — `velo -T9`** | **3,060,435** | **22.91%** | 4.6 | **4,953.6** (`MT4`: **6,114.2**) | 1.98–3.28 | 0.90–0.94 | **11,947** |
| **ARM64 M1 Pro — `velo -T5`** | **3,181,072** | **23.82%** | **85.4** | **4,187.1** | 2.49 | **0.81** | 8,779 |
| ARM64 M1 Pro — `lz4-hc -12` | 3,197,898 | 23.94% | 15.0 | 4,078.3 | 2.48 | 1.13 | 11,116 |
| ARM64 M1 Pro — `lz4-hc -9` | 3,228,603 | 24.17% | 59.0 | 4,110.9 | 2.55 | 0.73 | 11,627 |
| ARM64 M1 Pro — `lz4 -1` | 4,177,258 | 31.27% | 642.7 | 3,909.3 | 3.32 | 0.85 | 8,816 |
| **x86_64 Zen 5 — `velo -T9`** | **2,960,689** | **23.08%** | 7.8 | **5,574.2** (`MT4`: **7,599.5**) | **1.31** | 0.53 | **19,371** |
| **x86_64 Zen 5 — `velo -T5`** | **3,076,086** | **23.98%** | **96.8** | **4,643.4** | 1.42 | 0.57 | 16,961 |
| x86_64 Zen 5 — `lz4-hc -12` | 3,069,088 | 23.93% | 22.2 | 5,021.1 | 1.37 | 0.51 | 18,456 |
| x86_64 Zen 5 — `lz4-hc -9` | 3,098,757 | 24.16% | 67.6 | 4,583.5 | 1.32 | 0.51 | 19,738 |
| x86_64 Zen 5 — `lz4 -1` | 4,008,268 | 31.25% | 800.2 | 4,422.7 | 1.61 | 0.49 | 18,024 |

> - On **Apple M1 Pro (ARM64)**: `velo -T9` is **+21.5% faster** to decode than `lz4-hc -12` (`4,953.6` vs. `4,078.3 MiB/s`) while producing **4.3% smaller** output (`22.91%` vs. `23.94%`, `-137.5 KiB`). Even fast `velo -T5` (`85.4 MiB/s` encode — **5.7× faster to encode** than `lz4-hc -12`) beats `lz4-hc -9` and `lz4-hc -12` on both decode speed and compression ratio.
> - On **bare-metal AMD EPYC 9V45 Zen 5 (x86_64, CI run `47383877225`)**: `velo -T9` is **+11.0% faster** than `lz4-hc -12` (`5,574.2` vs. `5,021.1 MiB/s`) and **+21.6% faster** than `lz4-hc -9` (`4,583.5 MiB/s`) while producing **3.5%–4.5% smaller** output (`23.08%`, or `22.99%` with dict), peaking at **19.4 GiB/s** single-threaded on JSON and **7.60 GiB/s** overall with `MT4`.

See [`VELO_REPORT.md`](VELO_REPORT.md) for the full benchmark tables, per-resource-type breakdowns, dynamic origin E2E latency, and mobile ARM64 page delivery projections.

---

## Architecture Highlights

- **`HUFF8` — 8-Way Round-Robin Interleaved 10-Bit Canonical MSB Huffman** ([`velo/velo_huff.hpp`](velo/velo_huff.hpp)):
  Breaks serial bit-reader dependencies across 8 interleaved streams (`1,949 MiB/s` standalone on ARM64; AVX2/BMI2 `shlx`/`tzcnt` dual-4-way unrolled decode with `store_u32` on x86_64), keeps all 8 streams balanced to ±1% with a single output pointer, and builds a 2 KiB L1-resident LUT via NEON `vst1q_u16` / AVX2 `_mm256_storeu_si256` in **~0.44 µs**.
- **Branchless ARM64 NEON & x86_64 AVX2/SSSE3 LZ Execution Engine** ([`velo/velo.cpp`](velo/velo.cpp)):
  Compact 8-bit `CMD` token (`off_mode:2 | ll:2 | ml:4`) + byte-aligned `OFF_RAW` + Huffman-coded `LIT`/`CMD`/`XLL`/`XML` streams. Repeat offsets (`r0`, `r1`) and extra lengths resolve branchlessly (ARM64 GP masks / x86_64 `cmove`); distance-tiered SIMD copy kernels (`wild_copy32` NEON `ldp`/`stp` & AVX2 `vmovdqu`, `wild_copy16`, and `vqtbl1q_u8` / `pshufb` overlap tile-shuffle) eliminate store-forwarding stalls. Optional SIMD sub-literal delta mode (`BLK_LZ_SUB`) activates automatically per block when beneficial.
- **Branchless Split-Record `BLK_TURBO` Engine (`-T5` / `-T9`)** ([`velo/velo.cpp`](velo/velo.cpp)):
  Replaces LZ4's serial interleaved token-literal-offset chain (`ip += 1 + ll + 2`) with a **constant 3-byte stride sequence stream** (`[xll][xml][far][seqs][lits]`), **100% branchless extra match length (`xml`) decoding**, a **4 MiB sliding window** (`off == 0` 3-byte `u24` escape), and **decode-cost-aware optimal DP** (`TURBO_SEQ_PEN = 30`), cutting sequence count by ~28% vs. `lz4-hc -12` while beating every LZ4 level on both decode throughput and compression ratio.
- **2-Pass Exact-Entropy Decode-Cost-Aware Optimal DP (`-L9`)**:
  Pass 1 caches hash-chain candidates; empirical `LIT`/`CMD` Huffman bit costs are built from Pass 1; Pass 2 sweeps cached candidates minimizing `exact_bits + λ · decode_work`.
- **Fast-Start Streaming Blocks + Independent-Chunk Multi-Core Framing**:
  Files open with an 8 KiB (Standard) or 4 KiB (Turbo) first block for instant Time-to-First-4KiB. Enabling `independent_chunks` writes a chunk index table (`FLAG_CHUNKED = 0x10`) allowing lock-free parallel decode across up to 8 cores (`velo_decompress_mt`).
- **Cross-Architecture Hardware CRC32C & Incremental `StreamDecoder`**:
  Bit-identical Castagnoli CRC32C (`0x82F63B78`) using ARMv8 `__crc32cd` and x86_64 SSE4.2 `_mm_crc32_u64` (plus software fallback). `StreamDecoder` handles arbitrary network input/output chunk sizes (down to 1 byte at a time) with `256 MiB` OOM protection and malformed-block hardening.
- **4 × 16 KiB Typed Static Web Dictionaries** ([`velo/velo_web_dicts.hpp`](velo/velo_web_dicts.hpp)):
  Trained strictly on the disjoint train split (`HTML`, `CSS`, `JS`, `JSON`) via [`velo/train_dicts.cpp`](velo/train_dicts.cpp).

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
  [BlockType: 1B]  (0=RAW, 1=RLE, 2=LZ, 3=LZ_SUB, 4=TURBO)
  # For LZ / LZ_SUB:
  [StreamModes: 1B] (2 bits each for LIT, CMD, XLL, XML: RAW / RLE / HUFF8)
  [num_seqs, num_lits, off_raw_sz, num_xll, num_xml: varints]
  [LIT stream][CMD stream][OFF_RAW stream][XLL stream][XML stream]
  # For TURBO (4):
  [num_seqs, num_lits, num_xll, num_xml, far_sz: varints]
  [XLL][XML][FAR u24 offsets][SEQS (num_seqs * 3B: tok+off_u16)][LITS]
[Optional CRC32C: uint32_le (if FLAG_CRC32)]
```

---

## Testing & Verification

```bash
cd velo
make all test
```

- **ASan + UBSan Suite** ([`velo/test_velo.cpp`](velo/test_velo.cpp)): **588 roundtrip checks** (standard + Turbo modes, edge sizes 0 B–600 KiB, periods 1–31, random, HTML/CSS/JS/JSON, normal/dict/CRC/chunked MT 1/2/4/8T, 1-byte and arbitrary-chunk streaming) + **2,504 adversarial fuzz tests** across `decompress`, `decompress_mt`, and `StreamDecoder` — 0 warnings, 0 sanitizer errors on both ARM64 and bare-metal x86_64.
- **Pure C99 ABI Suite** ([`velo/test_capi.c`](velo/test_capi.c)): Compiled with `gcc -std=c99 -Wall -Wextra -Werror` against `libvelo`.

---

## Repository Structure

```text
.
├── README.md                    # Overview, live demo screenshot, quick start, integration guide
├── VELO_REPORT.md               # Full benchmark & engineering report
├── DESIGN.md                    # Original project charter and target goals
├── RESEARCH.md                  # Phase-1 research program and empirical discipline
├── docs/
│   └── velo-vs-brotli-demo.png  # Full-page screenshot of live HTTP/1.1 race
├── .github/workflows/
│   └── x86-bench.yml            # Bare-metal x86_64 (AVX2/BMI2/SSE4.2) CI test & benchmark workflow
├── velo/
│   ├── velo.hpp / velo.cpp      # Core C++20 codec (ARM64 NEON + x86_64 AVX2/BMI2, Standard + BLK_TURBO, MT, StreamDecoder)
│   ├── velo_huff.hpp            # 8-way interleaved 10-bit canonical MSB Huffman (HUFF8, NEON + AVX2/BMI2)
│   ├── velo_web_dicts.hpp       # 4 x 16 KiB static web dictionaries (trained on train split)
│   ├── libvelo.h / libvelo.cpp  # Clean C99 ABI wrapper (builds libvelo.dylib/.so & libvelo.a)
│   ├── train_dicts.cpp          # Corpus dictionary trainer
│   ├── test_velo.cpp            # ASan/UBSan roundtrip + streaming + adversarial fuzz suite
│   ├── test_capi.c              # Pure C99 ABI test
│   ├── bench_full.cpp           # Comparative codec benchmark harness
│   └── Makefile
├── server/
│   ├── native_codecs.py         # Zero-dependency ctypes bindings to libvelo, brotli, zstd, gzip
│   ├── velo_server.py           # HTTP/1.1 keep-alive server + /bundle + /demo + /api/race
│   ├── demo.html                # Real-time animated side-by-side Brotli vs. Velo race UI
│   └── http_bench.py            # Real TCP/HTTP streaming & dynamic origin E2E benchmark
├── browser/
│   ├── velo_browser/            # Native macOS Velo-enabled browser (WKWebView + libvelo + libbrotlidec)
│   └── chromium/                # Chromium net::FilterSourceStream adapter & Android ARM64 build guide
├── scripts/
│   └── run_demo.sh              # One-command launcher for HTTP server + native VeloBrowser live race
├── tools/
│   └── collect_web_corpus.py    # Stratified origin-disjoint web corpus collector
└── research/                    # Phase-1 literature survey, deep-dive analyses, and early CSG-0 spike
```
