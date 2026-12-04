#!/usr/bin/env python3
"""Reference HTTP/1.1 keep-alive server supporting Content-Encoding: velo, br, zstd, gzip.

Serves the held-out modern web corpus (or any static directory) with:
- Precompressed static CDN cache (velo -L9, velo-mt -L9 chunked, br -q9, zstd -9, gzip -6)
- Dynamic on-the-fly compression via ?dynamic=1 (velo -L5, br -q4, zstd -3, gzip -6)
- Proper HTTP content negotiation (Accept-Encoding + Vary: Accept-Encoding)
"""

import argparse
import hashlib
import json
import sys
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlparse

from native_codecs import BrotliNative, GzipNative, VeloNative, ZstdNative

MIME_BY_KIND = {
    "html": "text/html; charset=utf-8",
    "css": "text/css; charset=utf-8",
    "js": "application/javascript; charset=utf-8",
    "json": "application/json; charset=utf-8",
}


class CorpusStore:
    def __init__(self, corpus_dir: Path, split: str = "test", precompress: bool = True):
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
        with manifest.open() as f:
            for line in f:
                row = json.loads(line)
                if row.get("split") != split:
                    continue
                raw = (corpus_dir / row["body_file"]).read_bytes()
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
    prefs = ["velo-fast", "velo", "br", "zstd", "gzip"] if dynamic else ["velo-mt", "velo", "br", "zstd", "gzip"]
    for p in prefs:
        if p in tokens:
            return p
    return "identity"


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
                body = f"<!doctype html><html><body><h1>Velo HTTP Reference Server (v{store.velo.version})</h1><ul>{links}</ul></body></html>".encode()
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


def start_server_thread(store: CorpusStore, host: str = "127.0.0.1", port: int = 0, quiet: bool = True):
    import threading
    srv = ThreadingHTTPServer((host, port), make_handler(store, quiet=quiet))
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

    print(f"Loading corpus from {args.corpus} and precompressing assets...", file=sys.stderr)
    store = CorpusStore(Path(args.corpus), precompress=not args.no_precompress)
    total_raw = sum(len(a["raw"]) for a in store.assets.values())
    print(f"Serving {len(store.order)} held-out assets ({total_raw / 1048576:.2f} MiB) on http://{args.host}:{args.port}", file=sys.stderr)
    srv = ThreadingHTTPServer((args.host, args.port), make_handler(store, quiet=False))
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        srv.server_close()


if __name__ == "__main__":
    main()
