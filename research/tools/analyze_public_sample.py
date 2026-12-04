#!/usr/bin/env python3
"""Summarize the exploratory corpus gathered by collect_public_sample.py."""

from __future__ import annotations

import argparse
import collections
import gzip
import hashlib
import json
import re
import subprocess
from pathlib import Path


def compress(command: list[str], data: bytes) -> int:
    result = subprocess.run(command, input=data, stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=True)
    return len(result.stdout)


def grams(data: bytes, width: int = 32) -> set[bytes]:
    if len(data) < width:
        return {data} if data else set()
    return {data[i : i + width] for i in range(len(data) - width + 1)}


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("corpus", type=Path, nargs="?", default=Path("/tmp/web-source-corpus-2026-10"))
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    rows = [json.loads(line) for line in (args.corpus / "manifest.jsonl").read_text(encoding="utf-8").splitlines()]
    unique: dict[str, dict] = {}
    for row in rows:
        if row.get("body_file"):
            unique.setdefault(row["url"], row)
    bodies = {url: (args.corpus / row["body_file"]).read_bytes() for url, row in unique.items()}
    host_of = lambda row: row["page"].split("/")[2]
    grouped: dict[str, list[tuple[dict, bytes]]] = collections.defaultdict(list)
    type_group: dict[str, list[bytes]] = collections.defaultdict(list)
    for url, row in unique.items():
        body = bodies[url]
        grouped[host_of(row)].append((row, body))
        type_group[row["relation"]].append(body)

    def compression_totals(files: list[bytes]) -> dict[str, int]:
        return {
            "raw": sum(map(len, files)),
            "gzip_6": sum(len(gzip.compress(data, compresslevel=6, mtime=0)) for data in files),
            "brotli_5": sum(compress(["brotli", "-q", "5", "-c"], data) for data in files),
            "zstd_3": sum(compress(["zstd", "-q", "-3", "-c"], data) for data in files),
        }

    sites = {}
    duplicate_hashes: collections.Counter[str] = collections.Counter()
    for host, items in grouped.items():
        files = [body for _, body in items]
        separate = compression_totals(files)
        joined = b"".join(files)
        combined = {
            "raw": len(joined),
            "gzip_6": len(gzip.compress(joined, compresslevel=6, mtime=0)),
            "brotli_5": compress(["brotli", "-q", "5", "-c"], joined),
            "zstd_3": compress(["zstd", "-q", "-3", "-c"], joined),
        }
        count_by_type = collections.Counter(row["relation"] for row, _ in items)
        shared_shingles: collections.Counter[bytes] = collections.Counter()
        for body in files:
            shared_shingles.update(grams(body))
        repeated = sum(count > 1 for count in shared_shingles.values())
        html_text = "\n".join(body.decode("utf-8", "replace") for row, body in items if row["relation"] == "root")
        css_text = "\n".join(body.decode("utf-8", "replace") for row, body in items if row["relation"] == "css")
        inline_css = "\n".join(re.findall(r"<style\b[^>]*>(.*?)</style\s*>", html_text, re.I | re.S))
        html_classes = {
            token
            for quote, value in re.findall(r"\bclass\s*=\s*([\"'])(.*?)\1", html_text, re.I | re.S)
            for token in re.findall(r"[A-Za-z_-][\w-]*", value)
        }
        css_classes = set(re.findall(r"\.([A-Za-z_-][\w-]*)", css_text + "\n" + inline_css))
        common_classes = html_classes & css_classes
        sizes = sorted((len(body), row["relation"], row["url"]) for row, body in items)
        sites[host] = {
            "resources": len(items),
            "resource_types": dict(count_by_type),
            "raw_bytes": separate["raw"],
            "separate_streams": separate,
            "single_joined_stream_no_boundary_cost": combined,
            "repeated_32_byte_shingles_across_files": repeated,
            "html_css_class_token_overlap": {
                "html_class_tokens": len(html_classes),
                "css_selector_tokens": len(css_classes),
                "shared_tokens": len(common_classes),
                "html_token_coverage_percent": round(100 * len(common_classes) / len(html_classes), 2) if html_classes else 0.0,
            },
            "resource_sizes_smallest": sizes[:2],
            "resource_sizes_largest": sizes[-2:],
        }
        duplicate_hashes.update(hashlib.sha256(body).hexdigest() for body in files)

    types = {kind: compression_totals(files) for kind, files in type_group.items()}
    failures = [
        {key: row.get(key) for key in ("page", "url", "status", "headers")}
        for row in rows
        if not row.get("body_file")
    ]
    header_counts = collections.Counter()
    for row in unique.values():
        encoding = row.get("headers", {}).get("content-encoding", "identity or absent")
        header_counts[encoding.lower() or "identity or absent"] += 1
    report = {
        "pages_attempted": len({row["page"] for row in rows}),
        "page_resource_rows": len(rows),
        "unique_bodies": len(unique),
        "raw_bytes": sum(map(len, bodies.values())),
        "content_encoding_headers": dict(header_counts),
        "identical_body_hashes_reused": {k: v for k, v in duplicate_hashes.items() if v > 1},
        "per_type_separate_streams": types,
        "per_site": sites,
        "failed_or_oversize": failures,
    }
    output = json.dumps(report, indent=2, sort_keys=True)
    if args.output:
        args.output.write_text(output + "\n", encoding="utf-8")
    print(output)


if __name__ == "__main__":
    main()
