#!/usr/bin/env python3
"""Run the CSG-0 reference experiment over a collected public-web corpus."""

from __future__ import annotations

import argparse
import hashlib
import json
import subprocess
import tempfile
from collections import defaultdict
from pathlib import Path


def invoke(command: list[str], *, input: bytes | None = None) -> subprocess.CompletedProcess[bytes]:
    return subprocess.run(command, input=input, stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=True)


def brotli_size(body: bytes) -> int:
    return len(invoke(["brotli", "-q", "5", "-c"], input=body).stdout)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("corpus", type=Path, nargs="?", default=Path("/tmp/web-source-corpus-2026-10"))
    parser.add_argument("--binary", type=Path, default=Path("research/spikes/csg0/build/csg0"))
    parser.add_argument("--output", type=Path, default=Path("research/spikes/csg0/results-public-sample.json"))
    parser.add_argument("--force-csg", action="store_true", help="report CSG container even when raw is smaller")
    parser.add_argument("--templates", choices=("none", "exact", "skeleton", "both"), default="both")
    parser.add_argument("--benchmark-iterations", type=int, default=0)
    args = parser.parse_args()
    rows = [json.loads(line) for line in (args.corpus / "manifest.jsonl").read_text().splitlines()]
    unique: dict[str, dict] = {}
    for row in rows:
        if row.get("body_file") and row["relation"] in {"root", "css"}:
            unique.setdefault(row["url"], row)
    results: list[dict] = []
    totals = defaultdict(int)
    mode = "csg" if args.force_csg else "auto"
    with tempfile.TemporaryDirectory(prefix="csg0-spike-") as directory:
        temp = Path(directory)
        for number, row in enumerate(unique.values()):
            body = (args.corpus / row["body_file"]).read_bytes()
            original = temp / f"{number}.in"
            encoded = temp / f"{number}.csg"
            decoded = temp / f"{number}.out"
            original.write_bytes(body)
            kind = "html" if row["relation"] == "root" else "css"
            invoke([str(args.binary), "encode", "--kind", kind, "--mode", mode, "--templates", args.templates, str(original), str(encoded)])
            invoke([str(args.binary), "decode", str(encoded), str(decoded)])
            if decoded.read_bytes() != body:
                raise RuntimeError(f"round trip failed for {row['url']}")
            info = json.loads(invoke([str(args.binary), "inspect", str(encoded)]).stdout)
            benchmark = {}
            if args.benchmark_iterations:
                benchmark = json.loads(invoke([str(args.binary), "bench", str(original), str(encoded), str(args.benchmark_iterations)]).stdout)
            result = {
                "url": row["url"], "relation": row["relation"], "sha256": hashlib.sha256(body).hexdigest(),
                "original_bytes": len(body), "brotli_q5_bytes": brotli_size(body), **info, "benchmark": benchmark,
            }
            results.append(result)
            for key in ("original_bytes", "brotli_q5_bytes", "encoded_bytes", "template_count", "calls", "raw_bytes"):
                totals[key] += result[key]
    report = {
        "scope": "existing exploratory public sample; roots and CSS only; no held-out split",
        "mode": mode,
        "templates": args.templates,
        "resources": results,
        "totals": dict(totals),
        "csg_vs_brotli_ratio": round(totals["encoded_bytes"] / totals["brotli_q5_bytes"], 4) if totals["brotli_q5_bytes"] else None,
    }
    args.output.write_text(json.dumps(report, indent=2, sort_keys=True) + "\n")
    print(json.dumps({"resources": len(results), "totals": report["totals"], "csg_vs_brotli_ratio": report["csg_vs_brotli_ratio"]}, indent=2))


if __name__ == "__main__":
    main()
