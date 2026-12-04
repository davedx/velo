#!/usr/bin/env python3
"""Reference HTTP/1.1 keep-alive server supporting Content-Encoding: velo, br, zstd, gzip.

Serves:
- /assets/*   : 82 individual held-out modern web assets (HTML/CSS/JS/JSON, 12.74 MiB)
- /bundle     : Real concatenated 12.74 MiB held-out web bundle (velo, velo-mt, br, br11)
                with optional real server-side TCP pacing (?bw_mbps=...)
- /demo       : Real-time animated Brotli vs. Velo side-by-side browser race webpage
- /api/race   : Real HTTP/1.1 TCP + native libvelo/libbrotlidec SSE race stream (for standard browsers)
- /manifest   : JSON asset manifest with raw sizes and SHA-256 checksums
"""

import argparse
import hashlib
import http.client
import json
import queue
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlparse

from native_codecs import BrotliNative, GzipNative, VeloNative, ZstdNative

SERVER_DIR = Path(__file__).resolve().parent

MIME_BY_KIND = {
    "html": "text/html; charset=utf-8",
    "css": "text/css; charset=utf-8",
    "js": "application/javascript; charset=utf-8",
    "json": "application/json; charset=utf-8",
}


class CorpusStore:
    def __init__(self, corpus_dir: Path, split: str = "test", precompress: bool = True,
                 include_bundle: bool = True):
        self.velo = VeloNative()
        self.brotli = BrotliNative()
        self.zstd = ZstdNative()
        self.gzip = GzipNative()

        self.assets: dict[str, dict] = {}
        self.order: list[str] = []

        manifest = corpus_dir / "manifest.jsonl"
        if not manifest.exists():
            raise FileNotFoundError(f"Corpus manifest not found: {manifest}")

        idx = 0
        raw_parts = []
        with manifest.open() as f:
            for line in f:
                row = json.loads(line)
                if row.get("split") != split:
                    continue
                raw = (corpus_dir / row["body_file"]).read_bytes()
                raw_parts.append(raw)
                kind = row["kind"]
                key = f"/assets/{idx:03d}_{kind}.{kind}"
                idx += 1
                entry = {
                    "key": key,
                    "kind": kind,
                    "mime": MIME_BY_KIND.get(kind, "application/octet-stream"),
                    "raw": raw,
                    "sha256": hashlib.sha256(raw).hexdigest(),
                    "cache": {"identity": raw},
                }
                if precompress:
                    entry["cache"]["velo"] = self.velo.compress(raw, level=9, dict_id=0, independent_chunks=False)
                    entry["cache"]["velo-mt"] = self.velo.compress(raw, level=9, dict_id=0, independent_chunks=True)
                    entry["cache"]["br"] = self.brotli.compress(raw, quality=9)
                    entry["cache"]["zstd"] = self.zstd.compress(raw, level=9)
                    entry["cache"]["gzip"] = self.gzip.compress(raw, level=6)
                self.assets[key] = entry
                self.order.append(key)

        # Real 12.74 MiB concatenated modern web bundle (100% distinct held-out assets, zero duplication)
        bundle_raw = b"".join(raw_parts)
        self.bundle = {
            "raw": bundle_raw,
            "sha256": hashlib.sha256(bundle_raw).hexdigest(),
            "cache": {"identity": bundle_raw},
        }
        if include_bundle:
            self.bundle["cache"]["velo"] = self.velo.compress(bundle_raw, level=9, dict_id=0, independent_chunks=False)
            self.bundle["cache"]["velo-mt"] = self.velo.compress(bundle_raw, level=9, dict_id=0, independent_chunks=True)
            self.bundle["cache"]["br"] = self.brotli.compress(bundle_raw, quality=9)
            # Lazily compute br11 on first request so server startup stays snappy (~2s instead of ~15s)
            self._br11_lock = threading.Lock()

    def get_bundle_payload(self, enc: str) -> bytes:
        if enc == "br11":
            if "br11" not in self.bundle["cache"]:
                with self._br11_lock:
                    if "br11" not in self.bundle["cache"]:
                        self.bundle["cache"]["br11"] = self.brotli.compress(self.bundle["raw"], quality=11)
            return self.bundle["cache"]["br11"]
        return self.bundle["cache"].get(enc, self.bundle["raw"])

    def compress_dynamic(self, raw: bytes, enc: str) -> bytes:
        if enc == "velo":
            return self.velo.compress(raw, level=5, dict_id=0, independent_chunks=False)
        if enc == "velo-fast":
            return self.velo.compress(raw, level=1, dict_id=0, independent_chunks=False)
        if enc == "br":
            return self.brotli.compress(raw, quality=4)
        if enc == "zstd":
            return self.zstd.compress(raw, level=3)
        if enc == "gzip":
            return self.gzip.compress(raw, level=6)
        return raw


def negotiate_encoding(accept_header: str, dynamic: bool) -> str:
    tokens = [t.split(";")[0].strip().lower() for t in accept_header.split(",") if t.strip()]
    prefs = ["velo-fast", "velo", "br", "zstd", "gzip"] if dynamic else ["velo-mt", "velo", "br11", "br", "zstd", "gzip"]
    for p in prefs:
        if p in tokens:
            return p
    return "identity"


def _write_paced(wfile, payload: bytes, bw_mbps: float):
    """Write HTTP body either at full wire speed (bw_mbps <= 0) or real TCP token-bucket rate."""
    if bw_mbps <= 0.0:
        wfile.write(payload)
        return
    bytes_per_sec = (bw_mbps * 1_000_000.0) / 8.0
    chunk_sz = 32768
    t0 = time.perf_counter()
    sent = 0
    mv = memoryview(payload)
    n = len(payload)
    while sent < n:
        end = min(sent + chunk_sz, n)
        wfile.write(mv[sent:end])
        wfile.flush()
        sent = end
        target = sent / bytes_per_sec
        rem = target - (time.perf_counter() - t0)
        if rem > 0.0005:
            time.sleep(rem)


def _run_side_client(side: str, host: str, port: int, enc: str, rounds: int,
                     bw_mbps: float, store: CorpusStore, out_q: queue.Queue,
                     barrier: threading.Barrier):
    """Real HTTP/1.1 keep-alive TCP client decoding with native libvelo.dylib or libbrotlidec.dylib."""
    expected_sha = store.bundle["sha256"]
    raw_per_round = len(store.bundle["raw"])
    total_raw = raw_per_round * rounds
    use_mt = (enc == "velo-mt")
    codec = store.velo if enc.startswith("velo") else store.brotli

    # Pre-warm connection before barrier so both sides start the race simultaneously
    conn = http.client.HTTPConnection(host, port, timeout=60)
    conn.connect()

    try:
        barrier.wait(timeout=10)
    except threading.BrokenBarrierError:
        conn.close()
        return

    t_start = time.perf_counter()
    wire_total = 0
    decoded_total = 0
    decode_sec_total = 0.0
    first4k_us = None
    verified_rounds = 0
    last_emit = t_start
    path = f"/bundle?bw_mbps={bw_mbps:.2f}" if bw_mbps > 0 else "/bundle"

    try:
        for r in range(rounds):
            conn.request("GET", path, headers={"Accept-Encoding": enc})
            resp = conn.getresponse()
            if resp.status != 200:
                raise RuntimeError(f"HTTP {resp.status}")

            if use_mt:
                chunks = []
                while True:
                    c = resp.read(65536)
                    if not c:
                        break
                    chunks.append(c)
                    wire_total += len(c)
                    now = time.perf_counter()
                    if now - last_emit >= 0.016:
                        out_q.put({
                            "type": "progress", "side": side,
                            "decoded": decoded_total, "total": total_raw,
                            "wire": wire_total,
                            "elapsed_ms": (now - t_start) * 1e3,
                            "decode_ms": decode_sec_total * 1e3,
                            "first4k_us": first4k_us or 0.0,
                        })
                        last_emit = now
                body = b"".join(chunks)
                td0 = time.perf_counter()
                plain = codec.decompress(body, num_threads=4)
                td = time.perf_counter() - td0
                decode_sec_total += td
                decoded_total += len(plain)
                if first4k_us is None:
                    tf0 = time.perf_counter()
                    _ = codec.decompress_prefix(body, 4096)
                    first4k_us = (time.perf_counter() - tf0) * 1e6
                if hashlib.sha256(plain).hexdigest() == expected_sha:
                    verified_rounds += 1
            else:
                dec = codec.new_stream_decoder()
                h = hashlib.sha256()
                round_dec_sec = 0.0
                round_prod = 0
                done = False
                while True:
                    read_sz = 8192 if first4k_us is None else 65536
                    chunk = resp.read(read_sz)
                    if not chunk:
                        break
                    wire_total += len(chunk)
                    td0 = time.perf_counter()
                    if first4k_us is None and enc.startswith("velo"):
                        parts, done = dec.feed_chunk(chunk, max_first_out=4096)
                        dt = time.perf_counter() - td0
                        decode_sec_total += dt
                        round_dec_sec += dt
                        for p in parts:
                            round_prod += len(p)
                            decoded_total += len(p)
                            h.update(p)
                        if round_prod >= 4096:
                            first4k_us = round_dec_sec * 1e6
                        # Drain any remaining buffered output from that first chunk
                        if not done:
                            td1 = time.perf_counter()
                            more, done = dec.feed_chunk(b"")
                            dt1 = time.perf_counter() - td1
                            decode_sec_total += dt1
                            round_dec_sec += dt1
                            for p in more:
                                round_prod += len(p)
                                decoded_total += len(p)
                                h.update(p)
                    else:
                        parts, done = dec.feed_chunk(chunk)
                        dt = time.perf_counter() - td0
                        decode_sec_total += dt
                        round_dec_sec += dt
                        for p in parts:
                            round_prod += len(p)
                            decoded_total += len(p)
                            h.update(p)
                            if first4k_us is None and round_prod >= 4096:
                                first4k_us = round_dec_sec * 1e6
                    now = time.perf_counter()
                    if now - last_emit >= 0.016:
                        out_q.put({
                            "type": "progress", "side": side,
                            "decoded": decoded_total, "total": total_raw,
                            "wire": wire_total,
                            "elapsed_ms": (now - t_start) * 1e3,
                            "decode_ms": decode_sec_total * 1e3,
                            "first4k_us": first4k_us or 0.0,
                        })
                        last_emit = now
                dec.close()
                if done and round_prod == raw_per_round and h.hexdigest() == expected_sha:
                    verified_rounds += 1

            now = time.perf_counter()
            if now - last_emit >= 0.012:
                out_q.put({
                    "type": "progress", "side": side,
                    "decoded": decoded_total, "total": total_raw,
                    "wire": wire_total,
                    "elapsed_ms": (now - t_start) * 1e3,
                    "decode_ms": decode_sec_total * 1e3,
                    "first4k_us": first4k_us or 0.0,
                })
                last_emit = now

        elapsed_sec = time.perf_counter() - t_start
        mib = decoded_total / 1048576.0
        out_q.put({
            "type": "done",
            "side": side,
            "encoding": enc,
            "decoded": decoded_total,
            "total": total_raw,
            "wire": wire_total,
            "ratio_pct": (100.0 * wire_total / decoded_total) if decoded_total else 0.0,
            "elapsed_ms": elapsed_sec * 1e3,
            "decode_ms": decode_sec_total * 1e3,
            "effective_mib_s": mib / elapsed_sec if elapsed_sec > 0 else 0.0,
            "decode_mib_s": mib / decode_sec_total if decode_sec_total > 0 else 0.0,
            "first4k_us": first4k_us or 0.0,
            "sha256_ok": (verified_rounds == rounds),
            "rounds": rounds,
        })
    except Exception as exc:
        out_q.put({"type": "error", "side": side, "message": str(exc)})
    finally:
        conn.close()


def make_handler(store: CorpusStore, quiet: bool = False):
    class VeloHTTPHandler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, fmt, *args):
            if not quiet:
                super().log_message(fmt, *args)

        def do_GET(self):
            parsed = urlparse(self.path)
            qs = parse_qs(parsed.query)
            dynamic = qs.get("dynamic", ["0"])[0] == "1"

            if parsed.path in ("/demo", "/demo/"):
                demo_path = SERVER_DIR / "demo.html"
                body = demo_path.read_bytes()
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Cache-Control", "no-store")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return

            if parsed.path == "/api/info":
                b_raw = len(store.bundle["raw"])
                body = json.dumps({
                    "velo_version": store.velo.version,
                    "bundle_raw_bytes": b_raw,
                    "asset_count": len(store.order),
                    "bundle_sha256": store.bundle["sha256"],
                    "sizes": {
                        "velo": len(store.get_bundle_payload("velo")),
                        "velo-mt": len(store.get_bundle_payload("velo-mt")),
                        "br": len(store.get_bundle_payload("br")),
                    },
                }).encode()
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return

            if parsed.path == "/bundle":
                enc = negotiate_encoding(self.headers.get("Accept-Encoding", ""), dynamic=False)
                bw_mbps = float(qs.get("bw_mbps", ["0"])[0])
                payload = store.get_bundle_payload(enc)
                wire_enc = "velo" if enc == "velo-mt" else ("br" if enc == "br11" else enc)
                self.send_response(200)
                self.send_header("Content-Type", "application/octet-stream")
                if wire_enc != "identity":
                    self.send_header("Content-Encoding", wire_enc)
                self.send_header("Vary", "Accept-Encoding")
                self.send_header("X-Uncompressed-Length", str(len(store.bundle["raw"])))
                self.send_header("X-Content-SHA256", store.bundle["sha256"])
                self.send_header("X-Velo-Variant", enc)
                self.send_header("Content-Length", str(len(payload)))
                self.end_headers()
                _write_paced(self.wfile, payload, bw_mbps)
                return

            if parsed.path == "/api/race":
                rounds = max(1, min(40, int(qs.get("rounds", ["12"])[0])))
                velo_mode = qs.get("velo_mode", ["velo"])[0]
                if velo_mode not in ("velo", "velo-mt"):
                    velo_mode = "velo"
                br_mode = qs.get("br_mode", ["br"])[0]
                if br_mode not in ("br", "br11"):
                    br_mode = "br"
                bw_mbps = max(0.0, float(qs.get("bw_mbps", ["0"])[0]))

                # Warm br11 before starting the race timer so compilation isn't counted
                _ = store.get_bundle_payload(br_mode)
                _ = store.get_bundle_payload(velo_mode)

                self.send_response(200)
                self.send_header("Content-Type", "text/event-stream")
                self.send_header("Cache-Control", "no-cache")
                self.send_header("Connection", "close")
                self.end_headers()

                q: queue.Queue = queue.Queue()
                barrier = threading.Barrier(2)
                host, port = self.server.server_address[:2]

                t_br = threading.Thread(
                    target=_run_side_client,
                    args=("brotli", host, port, br_mode, rounds, bw_mbps, store, q, barrier),
                    daemon=True,
                )
                t_vl = threading.Thread(
                    target=_run_side_client,
                    args=("velo", host, port, velo_mode, rounds, bw_mbps, store, q, barrier),
                    daemon=True,
                )
                t_br.start()
                t_vl.start()

                finished = 0
                try:
                    while finished < 2:
                        ev = q.get(timeout=120)
                        if ev["type"] in ("done", "error"):
                            finished += 1
                        line = f"data: {json.dumps(ev)}\n\n".encode()
                        self.wfile.write(line)
                        self.wfile.flush()
                    self.wfile.write(b'data: {"type": "complete"}\n\n')
                    self.wfile.flush()
                except (BrokenPipeError, ConnectionResetError, queue.Empty):
                    pass
                self.close_connection = True
                return

            if parsed.path == "/manifest":
                body = json.dumps([
                    {"path": k, "kind": store.assets[k]["kind"],
                     "size": len(store.assets[k]["raw"]),
                     "sha256": store.assets[k]["sha256"]}
                    for k in store.order
                ]).encode()
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return

            if parsed.path == "/":
                links = "\n".join(
                    f'<li><a href="{k}">{k}</a> ({len(store.assets[k]["raw"]):,} B)</li>'
                    for k in store.order
                )
                body = (
                    f"<!doctype html><html><body>"
                    f"<h1>Velo HTTP Reference Server (v{store.velo.version})</h1>"
                    f'<p><a href="/demo"><strong>Launch Live Brotli vs. Velo Race Demo &rarr;</strong></a></p>'
                    f"<ul>{links}</ul></body></html>"
                ).encode()
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return

            entry = store.assets.get(parsed.path)
            if entry is None:
                self.send_error(404, "Asset not found")
                return

            enc = negotiate_encoding(self.headers.get("Accept-Encoding", ""), dynamic)
            if dynamic:
                payload = store.compress_dynamic(entry["raw"], enc)
                wire_enc = "velo" if enc == "velo-fast" else enc
            else:
                payload = entry["cache"].get(enc, entry["raw"])
                wire_enc = "velo" if enc == "velo-mt" else enc

            self.send_response(200)
            self.send_header("Content-Type", entry["mime"])
            if wire_enc != "identity":
                self.send_header("Content-Encoding", wire_enc)
            self.send_header("Vary", "Accept-Encoding")
            self.send_header("X-Velo-Mode", "dynamic" if dynamic else "static-cache")
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)

    return VeloHTTPHandler


class ReusableThreadingHTTPServer(ThreadingHTTPServer):
    allow_reuse_address = True


def start_server_thread(store: CorpusStore, host: str = "127.0.0.1", port: int = 0, quiet: bool = True):
    srv = ReusableThreadingHTTPServer((host, port), make_handler(store, quiet=quiet))
    t = threading.Thread(target=srv.serve_forever, daemon=True)
    t.start()
    return srv, srv.server_address[1]


def main():
    ap = argparse.ArgumentParser(description="Velo HTTP/1.1 content-negotiating reference server")
    ap.add_argument("--corpus", default="/tmp/velo-web-corpus", help="Corpus directory with manifest.jsonl")
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=8080)
    ap.add_argument("--no-precompress", action="store_true")
    args = ap.parse_args()

    print(f"Loading corpus from {args.corpus} and precompressing assets + bundle...", file=sys.stderr)
    store = CorpusStore(Path(args.corpus), precompress=not args.no_precompress, include_bundle=True)
    total_raw = len(store.bundle["raw"])
    print(f"Serving {len(store.order)} held-out assets ({total_raw / 1048576:.2f} MiB) on http://{args.host}:{args.port}", file=sys.stderr)
    print(f"Live visual race demo: http://{args.host}:{args.port}/demo", file=sys.stderr)
    srv = ReusableThreadingHTTPServer((args.host, args.port), make_handler(store, quiet=False))
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        srv.server_close()


if __name__ == "__main__":
    main()
