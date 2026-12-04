#!/usr/bin/env python3
"""Collect a small, first-party-only web text sample for source-structure research.

Raw bodies are written outside the repository by default. This is an exploratory
corpus, not a representative crawl or a benchmark suite.
"""

from __future__ import annotations

import argparse
import gzip
import hashlib
import json
import re
import time
import zlib
from datetime import datetime, timezone
from html.parser import HTMLParser
from pathlib import Path
from urllib.error import HTTPError, URLError
from urllib.parse import urljoin, urlsplit, urldefrag
from urllib.request import Request, urlopen


PAGES = [
    "https://www.wikipedia.org/",
    "https://www.python.org/",
    "https://www.gov.uk/",
    "https://www.mozilla.org/en-US/",
    "https://developer.mozilla.org/en-US/",
    "https://www.w3.org/",
    "https://web.dev/",
]
MAX_BODY = 2 * 1024 * 1024
MAX_ASSETS_PER_PAGE = 12
DELAY_SECONDS = 0.35
USER_AGENT = (
    "Mozilla/5.0 (Macintosh; Intel Mac OS X 14_0) AppleWebKit/537.36 "
    "(KHTML, like Gecko) Chrome/138.0.0.0 Safari/537.36"
)


class ResourceParser(HTMLParser):
    def __init__(self) -> None:
        super().__init__(convert_charrefs=True)
        self.resources: list[tuple[str, str]] = []

    def handle_starttag(self, tag: str, attrs: list[tuple[str, str | None]]) -> None:
        values = {key.lower(): (value or "") for key, value in attrs}
        if tag.lower() == "script" and values.get("src"):
            self.resources.append((values["src"], "script"))
        elif tag.lower() == "link" and values.get("href"):
            rel = {part.lower() for part in values.get("rel", "").split()}
            as_type = values.get("as", "").lower()
            if "stylesheet" in rel:
                self.resources.append((values["href"], "css"))
            elif "preload" in rel and as_type in {"script", "style"}:
                self.resources.append((values["href"], "script" if as_type == "script" else "css"))


def normalized_url(base: str, ref: str) -> str | None:
    value = urldefrag(urljoin(base, ref.strip()))[0]
    parts = urlsplit(value)
    if parts.scheme != "https" or not parts.netloc or parts.username or parts.password:
        return None
    return value


def selected_headers(headers) -> dict[str, str]:
    keys = ("content-type", "content-encoding", "content-length", "cache-control", "last-modified")
    return {key: headers.get(key, "") for key in keys}


def fetch(url: str) -> tuple[int, str, dict[str, str], bytes, int] | None:
    request = Request(
        url,
        headers={"User-Agent": USER_AGENT, "Accept-Encoding": "identity", "Accept": "*/*"},
    )
    try:
        with urlopen(request, timeout=20) as response:
            wire_body = response.read(MAX_BODY + 1)
            headers = selected_headers(response.headers)
            if len(wire_body) > MAX_BODY:
                headers["collection_error"] = "wire body exceeded size cap"
                return response.status, response.geturl(), headers, b"", len(wire_body)
            body = wire_body
            try:
                encodings = [part.strip().lower() for part in headers.get("content-encoding", "").split(",") if part.strip()]
                for encoding in reversed(encodings):
                    if encoding in {"gzip", "x-gzip"}:
                        body = gzip.decompress(body)
                    elif encoding == "deflate":
                        try:
                            body = zlib.decompress(body)
                        except zlib.error:
                            body = zlib.decompress(body, -zlib.MAX_WBITS)
                    elif encoding != "identity":
                        raise ValueError(f"unsupported content-encoding: {encoding}")
                if len(body) > MAX_BODY:
                    headers["collection_error"] = "decoded body exceeded size cap"
                    body = b""
            except (OSError, ValueError, zlib.error) as exc:
                headers["collection_error"] = f"could not normalize response body: {exc}"[:240]
                body = b""
            return response.status, response.geturl(), headers, body, len(wire_body)
    except (HTTPError, URLError, TimeoutError, OSError) as exc:
        status = exc.code if isinstance(exc, HTTPError) else 0
        return status, url, {"error": str(exc)[:240]}, b"", 0


def resource_candidates(body: bytes, kind: str, base: str) -> list[tuple[str, str]]:
    if kind == "html":
        parser = ResourceParser()
        try:
            parser.feed(body.decode("utf-8", "replace"))
        except Exception:
            return []
        candidates = parser.resources
    elif kind == "css":
        text = body.decode("utf-8", "replace")
        candidates = [(match, "css") for match in re.findall(r"@import\s+(?:url\()?['\"]?([^'\")\s;]+)", text, re.I)]
    else:
        return []

    allowed_host = urlsplit(base).netloc.lower()
    result: list[tuple[str, str]] = []
    seen: set[str] = set()
    for ref, child_kind in candidates:
        resolved = normalized_url(base, ref)
        if not resolved or urlsplit(resolved).netloc.lower() != allowed_host or resolved in seen:
            continue
        seen.add(resolved)
        result.append((resolved, child_kind))
    return result


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--out", type=Path, default=Path("/tmp/web-source-corpus-2026-10"))
    parser.add_argument("--pages", type=int, default=len(PAGES))
    args = parser.parse_args()
    body_dir = args.out / "bodies"
    body_dir.mkdir(parents=True, exist_ok=True)
    fetched: dict[str, dict] = {}
    manifest_path = args.out / "manifest.jsonl"
    records: list[dict] = []
    last_request = 0.0

    def get_record(url: str, kind: str) -> dict:
        nonlocal last_request
        if url in fetched:
            record = fetched[url]
            record["kinds"].add(kind)
            return record
        delay = DELAY_SECONDS - (time.monotonic() - last_request)
        if delay > 0:
            time.sleep(delay)
        result = fetch(url)
        last_request = time.monotonic()
        if result is None:
            status, final_url, headers, body, wire_bytes = 0, url, {}, b"", 0
        else:
            status, final_url, headers, body, wire_bytes = result
        digest = hashlib.sha256(body).hexdigest() if body else ""
        relative = ""
        if body:
            relative = f"bodies/{digest}.bin"
            path = args.out / relative
            if not path.exists():
                path.write_bytes(body)
        record = {
            "url": url,
            "final_url": final_url,
            "status": status,
            "kind": kind,
            "kinds": {kind},
            "headers": headers,
            "bytes": len(body),
            "wire_bytes": wire_bytes,
            "sha256": digest,
            "body_file": relative,
            "fetched_utc": datetime.now(timezone.utc).isoformat(),
            "body": body,
        }
        fetched[url] = record
        return record

    for page_url in PAGES[: max(0, args.pages)]:
        root = get_record(page_url, "html")
        if root["status"] < 200 or root["status"] >= 300 or not root["body"]:
            records.append({key: value for key, value in root.items() if key != "body"} | {"page": page_url, "relation": "root"})
            continue
        page_records = [{key: value for key, value in root.items() if key != "body"} | {"page": page_url, "relation": "root"}]
        candidates = resource_candidates(root["body"], "html", root["final_url"])
        quotas = {"script": MAX_ASSETS_PER_PAGE // 2, "css": MAX_ASSETS_PER_PAGE // 2}
        selected: list[tuple[str, str]] = []
        selected_urls: set[str] = set()
        for candidate in candidates:
            candidate_url, kind = candidate
            if quotas.get(kind, 0) <= 0 or candidate_url in selected_urls:
                continue
            selected.append(candidate)
            selected_urls.add(candidate_url)
            quotas[kind] -= 1
            if len(selected) >= MAX_ASSETS_PER_PAGE:
                break
        for asset_url, kind in selected:
            asset = get_record(asset_url, kind)
            page_records.append({key: value for key, value in asset.items() if key != "body"} | {"page": page_url, "relation": kind})
        records.extend(page_records)

    with manifest_path.open("w", encoding="utf-8") as stream:
        for record in records:
            record["kinds"] = sorted(record.get("kinds", []))
            stream.write(json.dumps(record, sort_keys=True) + "\n")

    summary = {
        "out": str(args.out),
        "pages_requested": min(args.pages, len(PAGES)),
        "page_resource_rows": len(records),
        "unique_urls_fetched": len(fetched),
        "successful_bodies": sum(bool(row["body_file"]) for row in fetched.values()),
        "total_body_bytes": sum(row["bytes"] for row in fetched.values()),
        "manifest": str(manifest_path),
    }
    print(json.dumps(summary, indent=2))


if __name__ == "__main__":
    main()
