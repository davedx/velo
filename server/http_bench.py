#!/usr/bin/env python3
"""End-to-end HTTP/1.1 socket + incremental streaming decode benchmark.

Spins up velo_server.py on localhost, fetches all 82 held-out modern web assets
(12.74 MiB) over real HTTP/1.1 keep-alive TCP connections, decodes incrementally
in 16 KiB network chunks (matching TLS record framing), verifies SHA-256 on every
response, and reports wire bytes, streaming decode CPU time, 1st-4KiB latency,
dynamic origin E2E time, and mobile page delivery projections.
"""

import argparse
import hashlib
import http.client
import json
import time
from pathlib import Path

from native_codecs import BrotliNative, GzipNative, VeloNative, ZstdNative
from velo_server import CorpusStore, start_server_thread


def run_http_pass(host: str, port: int, manifest: list[dict], accept_encoding: str,
                  codec_obj, dynamic: bool = False, verify: bool = True,
                  one_shot_mt_threads: int = 0) -> dict:
    conn = http.client.HTTPConnection(host, port, timeout=30)
    wire_bytes = 0
    raw_bytes = 0
    decode_cpu_sec = 0.0
    first4k_latencies_us = []

    t_wall_start = time.perf_counter()
    for item in manifest:
        path = item["path"] + ("?dynamic=1" if dynamic else "")
        conn.request("GET", path, headers={"Accept-Encoding": accept_encoding})
        resp = conn.getresponse()
        if resp.status != 200:
            raise RuntimeError(f"HTTP {resp.status} for {path}")

        if one_shot_mt_threads > 1:
            body = resp.read()
            wire_bytes += len(body)
            t0 = time.perf_counter()
            plain = codec_obj.decompress(body, num_threads=one_shot_mt_threads)
            decode_cpu_sec += time.perf_counter() - t0
            raw_bytes += len(plain)
            if verify:
                if hashlib.sha256(plain).hexdigest() != item["sha256"]:
                    raise RuntimeError(f"SHA-256 mismatch on {path} ({accept_encoding})")
            continue

        dec = codec_obj.new_stream_decoder()
        h = hashlib.sha256() if verify else None
        produced_total = 0
        got_first4k = False
        file_dec_sec = 0.0
        done = False

        while True:
            chunk = resp.read(16384)  # 16 KiB = standard TLS 1.3 record size
            if not chunk:
                break
            wire_bytes += len(chunk)
            t0 = time.perf_counter()
            parts, done = dec.feed_chunk(chunk)
            dt = time.perf_counter() - t0
            decode_cpu_sec += dt
            file_dec_sec += dt
            for p in parts:
                produced_total += len(p)
                if verify:
                    h.update(p)
                if not got_first4k and produced_total >= 4096 and item["size"] >= 16384:
                    first4k_latencies_us.append(file_dec_sec * 1e6)
                    got_first4k = True

        dec.close()
        raw_bytes += produced_total
        if not done or produced_total != item["size"]:
            raise RuntimeError(f"Incomplete stream for {path} ({accept_encoding}): {produced_total}/{item['size']} done={done}")
        if verify and h.hexdigest() != item["sha256"]:
            raise RuntimeError(f"SHA-256 mismatch on {path} ({accept_encoding})")

    wall_sec = time.perf_counter() - t_wall_start
    conn.close()
    avg_first4k = (sum(first4k_latencies_us) / len(first4k_latencies_us)) if first4k_latencies_us else 0.0
    return {
        "wire_bytes": wire_bytes,
        "raw_bytes": raw_bytes,
        "wall_sec": wall_sec,
        "decode_sec": decode_cpu_sec,
        "first4k_us": avg_first4k,
    }


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--corpus", default="/tmp/velo-web-corpus")
    ap.add_argument("--iters", type=int, default=5, help="Timing iterations for static HTTP workload")
    args = ap.parse_args()

    print(f"Precompressing held-out corpus ({args.corpus}) for HTTP reference server...")
    t0 = time.perf_counter()
    store = CorpusStore(Path(args.corpus), precompress=True)
    print(f"Server ready in {time.perf_counter() - t0:.2f}s ({len(store.order)} assets, libvelo v{store.velo.version}).")

    srv, port = start_server_thread(store, quiet=True)
    try:
        conn = http.client.HTTPConnection("127.0.0.1", port, timeout=10)
        conn.request("GET", "/manifest")
        manifest = json.loads(conn.getresponse().read().decode())
        conn.close()

        velo = store.velo
        brotli = store.brotli
        zstd = store.zstd
        gzip_c = store.gzip

        # ------------------------------------------------------------------
        # WORKLOAD A: Static CDN Assets (Precompressed, Streaming 16 KiB TLS chunks)
        # ------------------------------------------------------------------
        static_configs = [
            ("velo -L9 (stream)",      "velo",    velo,   0),
            ("velo -L9 (MT4)",         "velo-mt", velo,   4),
            ("brotli -q9 (stream)",    "br",      brotli, 0),
            ("zstd -9 (stream)",       "zstd",    zstd,   0),
            ("gzip -6 (stream)",       "gzip",    gzip_c, 0),
        ]

        print("\n=== A. REAL HTTP/1.1 STATIC CDN BENCHMARK (82 files, 12.74 MiB, 16 KiB TCP chunks, SHA-256 verified) ===")
        print(f"{'Encoding':<22} | {'Wire Bytes':>10} | {'Ratio':>6} | {'HTTP+Dec(ms)':>12} | {'Dec CPU(ms)':>11} | {'Dec MiB/s':>9} | {'1st4K(us)':>9}")
        print("-" * 96)

        static_results = {}
        for label, ae, codec, mt in static_configs:
            # Warmup + full SHA-256 verification pass
            r_ver = run_http_pass("127.0.0.1", port, manifest, ae, codec, dynamic=False, verify=True, one_shot_mt_threads=mt)
            best = None
            for _ in range(args.iters):
                r = run_http_pass("127.0.0.1", port, manifest, ae, codec, dynamic=False, verify=False, one_shot_mt_threads=mt)
                if best is None or r["decode_sec"] < best["decode_sec"]:
                    best = r
            mib = best["raw_bytes"] / 1048576.0
            ratio = 100.0 * best["wire_bytes"] / best["raw_bytes"]
            print(f"{label:<22} | {best['wire_bytes']:>10,} | {ratio:>5.2f}% | {best['wall_sec']*1e3:>11.2f}  | {best['decode_sec']*1e3:>10.2f}  | {mib/best['decode_sec']:>9.1f} | {best['first4k_us']:>9.2f}")
            static_results[label] = best

        # ------------------------------------------------------------------
        # WORKLOAD B: Dynamic Origin Compression (Server Encode + HTTP + Client Stream Decode)
        # ------------------------------------------------------------------
        dyn_configs = [
            ("velo -L1 (dynamic)",   "velo-fast", velo),
            ("velo -L5 (dynamic)",   "velo",      velo),
            ("brotli -q4 (dynamic)", "br",        brotli),
            ("zstd -3 (dynamic)",    "zstd",      zstd),
            ("gzip -6 (dynamic)",    "gzip",      gzip_c),
        ]
        print("\n=== B. REAL HTTP/1.1 DYNAMIC ORIGIN BENCHMARK (On-the-fly Server Compress + TCP + Client Stream Decode) ===")
        print(f"{'Encoding':<22} | {'Wire Bytes':>10} | {'Ratio':>6} | {'Total E2E(ms)':>13} | {'Client Dec(ms)':>14} | {'E2E MiB/s':>9}")
        print("-" * 90)
        for label, ae, codec in dyn_configs:
            r_ver = run_http_pass("127.0.0.1", port, manifest, ae, codec, dynamic=True, verify=True)
            best = r_ver
            for _ in range(2):
                r = run_http_pass("127.0.0.1", port, manifest, ae, codec, dynamic=True, verify=False)
                if r["wall_sec"] < best["wall_sec"]:
                    best = r
            mib = best["raw_bytes"] / 1048576.0
            ratio = 100.0 * best["wire_bytes"] / best["raw_bytes"]
            print(f"{label:<22} | {best['wire_bytes']:>10,} | {ratio:>5.2f}% | {best['wall_sec']*1e3:>12.2f}  | {best['decode_sec']*1e3:>13.2f}  | {mib/best['wall_sec']:>9.1f}")

        # ------------------------------------------------------------------
        # C. End-to-End Mobile Page Delivery Model (Derived from measured bytes + ARM64 decode)
        #    Typical heavy modern web page = 3.0 MiB raw HTML+CSS+JS+JSON
        #    Mid-range smartphone ARM64 Cortex-A55/A76 decode ~ 0.30x M1 Pro single-core
        # ------------------------------------------------------------------
        print("\n=== C. MOBILE ARM64 PAGE DELIVERY MODEL (3.0 MiB page, mid-range phone ~0.30x M1 Pro core) ===")
        v = static_results["velo -L9 (stream)"]
        b = static_results["brotli -q9 (stream)"]
        z = static_results["zstd -9 (stream)"]
        scale = 3.0 / (v["raw_bytes"] / 1048576.0)
        phone_cpu_mult = 1.0 / 0.30

        print(f"{'Network / Metric':<26} | {'velo -L9':>11} | {'brotli -q9':>11} | {'zstd -9':>11} | {'Velo vs Br':>11}")
        print("-" * 82)
        for net_name, mbps in [("Wi-Fi 6 (300 Mbps)", 300.0), ("5G (100 Mbps)", 100.0), ("Fast 4G (50 Mbps)", 50.0), ("Mid 4G (20 Mbps)", 20.0)]:
            def total_ms(rec):
                wire_ms = (rec["wire_bytes"] * scale * 8.0) / (mbps * 1e3)
                cpu_ms = rec["decode_sec"] * scale * phone_cpu_mult * 1e3
                return wire_ms + cpu_ms
            tv, tb, tz = total_ms(v), total_ms(b), total_ms(z)
            diff = tb - tv
            print(f"{net_name + ' (wire+CPU)':<26} | {tv:>8.1f} ms | {tb:>8.1f} ms | {tz:>8.1f} ms | {diff:>+8.1f} ms")
        cpu_v = v["decode_sec"] * scale * phone_cpu_mult * 1e3
        cpu_b = b["decode_sec"] * scale * phone_cpu_mult * 1e3
        cpu_z = z["decode_sec"] * scale * phone_cpu_mult * 1e3
        print(f"{'Phone Decode CPU only':<26} | {cpu_v:>8.1f} ms | {cpu_b:>8.1f} ms | {cpu_z:>8.1f} ms | {cpu_b/cpu_v:>9.2f}x")
    finally:
        srv.shutdown()
        srv.server_close()


if __name__ == "__main__":
    main()
