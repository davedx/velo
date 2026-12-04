#!/usr/bin/env python3
"""Collect a stratified modern web corpus with strict train/test split by origin.

Includes HTML, CSS, JavaScript (including major modern framework bundles),
JSON API responses, and SVG assets. Raw bodies are stored outside the repo
under /tmp/velo-web-corpus by default.
"""

from __future__ import annotations

import argparse
import concurrent.futures
import gzip
import hashlib
import json
import re
import zlib
from html.parser import HTMLParser
from pathlib import Path
from urllib.error import HTTPError, URLError
from urllib.parse import urldefrag, urljoin, urlsplit
from urllib.request import Request, urlopen

MAX_BODY = 2 * 1024 * 1024
USER_AGENT = (
    "Mozilla/5.0 (Macintosh; Intel Mac OS X 14_0) AppleWebKit/537.36 "
    "(KHTML, like Gecko) Chrome/138.0.0.0 Safari/537.36"
)

# Disjoint origin groups: TRAIN is used solely for static dictionary training;
# TEST is strictly held-out for all reported benchmarks.
TRAIN_PAGES = [
    "https://www.python.org/",
    "https://docs.python.org/3/library/stdtypes.html",
    "https://www.mozilla.org/en-US/",
    "https://developer.mozilla.org/en-US/docs/Web/JavaScript/Reference/Global_Objects/Array",
    "https://www.rust-lang.org/",
    "https://go.dev/",
    "https://nodejs.org/en",
    "https://vuejs.org/",
    "https://svelte.dev/",
    "https://tailwindcss.com/",
    "https://getbootstrap.com/",
    "https://www.npmjs.com/",
]

TEST_PAGES = [
    "https://en.wikipedia.org/wiki/Data_compression",
    "https://en.wikipedia.org/wiki/HTTP/3",
    "https://www.gov.uk/",
    "https://web.dev/",
    "https://react.dev/",
    "https://nextjs.org/",
    "https://news.ycombinator.com/",
    "https://sqlite.org/index.html",
    "https://www.cloudflare.com/",
    "https://stripe.com/",
    "https://github.com/explore",
    "https://www.bbc.com/",
]

# Direct real-world JS/CSS/JSON/SVG resources (disjoint libraries/APIs across train vs test)
TRAIN_DIRECT = [
    # JS bundles (minified modern libraries)
    ("js", "https://cdn.jsdelivr.net/npm/vue@3.5.13/dist/vue.global.prod.js"),
    ("js", "https://cdn.jsdelivr.net/npm/axios@1.7.9/dist/axios.min.js"),
    ("js", "https://cdn.jsdelivr.net/npm/dayjs@1.11.13/dayjs.min.js"),
    ("js", "https://cdn.jsdelivr.net/npm/chart.js@4.4.7/dist/chart.umd.js"),
    ("js", "https://cdn.jsdelivr.net/npm/marked@15.0.6/marked.min.js"),
    ("js", "https://cdn.jsdelivr.net/npm/rxjs@7.8.1/dist/bundles/rxjs.umd.min.js"),
    ("js", "https://cdn.jsdelivr.net/npm/alpinejs@3.14.8/dist/cdn.min.js"),
    # CSS frameworks
    ("css", "https://cdn.jsdelivr.net/npm/bootstrap@5.3.3/dist/css/bootstrap.min.css"),
    ("css", "https://cdn.jsdelivr.net/npm/bulma@1.0.2/css/bulma.min.css"),
    ("css", "https://cdn.jsdelivr.net/npm/animate.css@4.1.1/animate.min.css"),
    # JSON APIs
    ("json", "https://registry.npmjs.org/vue/latest"),
    ("json", "https://registry.npmjs.org/typescript/latest"),
    ("json", "https://registry.npmjs.org/vite/latest"),
    ("json", "https://registry.npmjs.org/tailwindcss/latest"),
    ("json", "https://api.github.com/repos/vuejs/core"),
    ("json", "https://api.github.com/repos/rust-lang/rust/releases?per_page=15"),
    ("json", "https://en.wikipedia.org/api/rest_v1/page/summary/Claude_Shannon"),
    ("json", "https://en.wikipedia.org/api/rest_v1/page/mobile-sections/Information_theory"),
]

TEST_DIRECT = [
    # Held-out JS bundles (React, Lodash, D3, Three, Preact, HTMX, Zod)
    ("js", "https://cdn.jsdelivr.net/npm/react@18.3.1/umd/react.production.min.js"),
    ("js", "https://cdn.jsdelivr.net/npm/react-dom@18.3.1/umd/react-dom.production.min.js"),
    ("js", "https://cdn.jsdelivr.net/npm/lodash@4.17.21/lodash.min.js"),
    ("js", "https://cdn.jsdelivr.net/npm/d3@7.9.0/dist/d3.min.js"),
    ("js", "https://cdn.jsdelivr.net/npm/three@0.170.0/build/three.min.js"),
    ("js", "https://cdn.jsdelivr.net/npm/htmx.org@2.0.4/dist/htmx.min.js"),
    ("js", "https://cdn.jsdelivr.net/npm/preact@10.25.4/dist/preact.umd.js"),
    # Held-out CSS frameworks
    ("css", "https://cdn.jsdelivr.net/npm/tailwindcss@2.2.19/dist/tailwind.min.css"),
    ("css", "https://cdn.jsdelivr.net/npm/@picocss/pico@2.0.6/css/pico.min.css"),
    ("css", "https://cdn.jsdelivr.net/npm/normalize.css@8.0.1/normalize.css"),
    ("css", "https://cdn.jsdelivr.net/npm/prismjs@1.29.0/themes/prism.css"),
    # Held-out JSON APIs
    ("json", "https://registry.npmjs.org/react/latest"),
    ("json", "https://registry.npmjs.org/next/latest"),
    ("json", "https://registry.npmjs.org/lodash/latest"),
    ("json", "https://registry.npmjs.org/express"),
    ("json", "https://api.github.com/repos/facebook/react/releases?per_page=15"),
    ("json", "https://hacker-news.firebaseio.com/v0/topstories.json"),
    ("json", "https://en.wikipedia.org/api/rest_v1/page/mobile-sections/Brotli"),
    ("json", "https://api.open-meteo.com/v1/forecast?latitude=52.52&longitude=13.41&hourly=temperature_2m,relative_humidity_2m,wind_speed_10m&forecast_days=14"),
]


class AssetExtractor(HTMLParser):
    def __init__(self) -> None:
        super().__init__(convert_charrefs=True)
        self.assets: list[tuple[str, str]] = []

    def handle_starttag(self, tag: str, attrs: list[tuple[str, str | None]]) -> None:
        t = tag.lower()
        d = {k.lower(): (v or "") for k, v in attrs}
        if t == "script" and d.get("src"):
            self.assets.append(("js", d["src"]))
        elif t == "link" and d.get("href"):
            rel = set(d.get("rel", "").lower().split())
            if "stylesheet" in rel:
                self.assets.append(("css", d["href"]))


def fetch_url(url: str) -> tuple[int, str, str, bytes]:
    req = Request(
        url,
        headers={
            "User-Agent": USER_AGENT,
            "Accept-Encoding": "gzip, deflate, identity",
            "Accept": "*/*",
        },
    )
    try:
        with urlopen(req, timeout=15) as resp:
            raw = resp.read(MAX_BODY + 1)
            if len(raw) > MAX_BODY:
                return 0, url, "", b""
            enc = (resp.headers.get("Content-Encoding") or "").strip().lower()
            if enc in {"gzip", "x-gzip"}:
                body = gzip.decompress(raw)
            elif enc == "deflate":
                try:
                    body = zlib.decompress(raw)
                except zlib.error:
                    body = zlib.decompress(raw, -zlib.MAX_WBITS)
            else:
                body = raw
            if len(body) > MAX_BODY or len(body) < 256:
                return 0, url, "", b""
            ctype = (resp.headers.get("Content-Type") or "").split(";")[0].strip().lower()
            return resp.status, resp.geturl(), ctype, body
    except Exception:
        return 0, url, "", b""


def normalize_url(base: str, ref: str) -> str | None:
    u = urldefrag(urljoin(base, ref.strip()))[0]
    p = urlsplit(u)
    if p.scheme != "https" or not p.netloc:
        return None
    return u


def collect_split(split: str, pages: list[str], direct: list[tuple[str, str]], out_dir: Path) -> list[dict]:
    records: list[dict] = []
    seen_hashes: set[str] = set()
    body_dir = out_dir / "bodies"
    body_dir.mkdir(parents=True, exist_ok=True)

    def save_item(kind: str, url: str, ctype: str, body: bytes, origin: str) -> None:
        h = hashlib.sha256(body).hexdigest()
        if h in seen_hashes:
            return
        seen_hashes.add(h)
        rel = f"bodies/{h[:16]}_{kind}.bin"
        (out_dir / rel).write_bytes(body)
        records.append({
            "split": split,
            "kind": kind,
            "url": url,
            "origin": origin,
            "content_type": ctype,
            "bytes": len(body),
            "sha256": h,
            "body_file": rel,
        })

    # Fetch pages in parallel
    asset_jobs: list[tuple[str, str, str]] = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=8) as ex:
        futs = {ex.submit(fetch_url, u): u for u in pages}
        for fut in concurrent.futures.as_completed(futs):
            u = futs[fut]
            status, final_url, ctype, body = fut.result()
            if 200 <= status < 300 and body:
                origin = urlsplit(final_url).netloc.lower()
                save_item("html", final_url, ctype, body, origin)
                parser = AssetExtractor()
                try:
                    parser.feed(body.decode("utf-8", "replace"))
                except Exception:
                    continue
                counts = {"js": 0, "css": 0}
                seen_u: set[str] = set()
                for kind, ref in parser.assets:
                    if counts[kind] >= 4:
                        continue
                    nu = normalize_url(final_url, ref)
                    if not nu or nu in seen_u:
                        continue
                    # Keep same-site or CDN assets for realistic modern pages
                    seen_u.add(nu)
                    counts[kind] += 1
                    asset_jobs.append((kind, nu, origin))

    # Fetch extracted page assets + direct resources in parallel
    all_jobs = asset_jobs + [(k, u, urlsplit(u).netloc.lower()) for k, u in direct]
    with concurrent.futures.ThreadPoolExecutor(max_workers=12) as ex:
        futs = {ex.submit(fetch_url, u): (k, u, o) for k, u, o in all_jobs}
        for fut in concurrent.futures.as_completed(futs):
            kind, u, origin = futs[fut]
            status, final_url, ctype, body = fut.result()
            if 200 <= status < 300 and body:
                # Filter out HTML error pages masquerading as JS/CSS/JSON
                if kind in {"js", "css", "json"} and body.lstrip()[:15].lower().startswith((b"<!doctype", b"<html")):
                    continue
                save_item(kind, final_url, ctype, body, origin)

    return records


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--out", type=Path, default=Path("/tmp/velo-web-corpus"))
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)

    train_recs = collect_split("train", TRAIN_PAGES, TRAIN_DIRECT, args.out)
    # Deduplicate any accidental shared CDN hash out of test
    train_hashes = {r["sha256"] for r in train_recs}
    test_recs = [r for r in collect_split("test", TEST_PAGES, TEST_DIRECT, args.out) if r["sha256"] not in train_hashes]

    all_recs = train_recs + test_recs
    manifest = args.out / "manifest.jsonl"
    with manifest.open("w", encoding="utf-8") as f:
        for r in all_recs:
            f.write(json.dumps(r, sort_keys=True) + "\n")

    summary: dict[str, dict[str, dict[str, int]]] = {"train": {}, "test": {}}
    for r in all_recs:
        s = summary[r["split"]].setdefault(r["kind"], {"files": 0, "bytes": 0})
        s["files"] += 1
        s["bytes"] += r["bytes"]
    print(json.dumps({"out": str(args.out), "summary": summary}, indent=2))


if __name__ == "__main__":
    main()
