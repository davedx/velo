#!/usr/bin/env python3
"""Byte-exact and malformed-input checks for the CSG-0 reference format."""

from __future__ import annotations

import argparse
import subprocess
import tempfile
from pathlib import Path


CASES = {
    "empty": b"",
    "arbitrary_bytes": bytes(range(256)) + b"\x00\xff",
    "malformed_html": b"<div class='unterminated><span data-x=??>\x00\xff",
    "html_slots": b"".join(
        f'<div class="card-{i}" data-id="{i}">item</div>\n'.encode() for i in range(20)
    ),
    "css_slots": b"".join(
        f"  --color-{i}: rgb({i}, {i}, {i});\n".encode() for i in range(20)
    ),
}


def run(command: list[str], *, check: bool = True) -> subprocess.CompletedProcess[bytes]:
    return subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=check)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--binary", type=Path, default=Path("build/csg0"))
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="csg0-tests-") as directory:
        root = Path(directory)
        for name, body in CASES.items():
            kind = "css" if name == "css_slots" else "html"
            source, encoded, decoded = (root / f"{name}.{suffix}" for suffix in ("in", "csg", "out"))
            source.write_bytes(body)
            run([str(args.binary), "encode", "--kind", kind, "--mode", "csg", "--templates", "both", str(source), str(encoded)])
            run([str(args.binary), "decode", str(encoded), str(decoded)])
            if decoded.read_bytes() != body:
                raise AssertionError(f"round trip failed: {name}")
            damaged = bytearray(encoded.read_bytes())
            if damaged:
                damaged[-1] ^= 1
                corrupt = root / f"{name}.corrupt"
                corrupt.write_bytes(damaged)
                if run([str(args.binary), "decode", str(corrupt), str(root / f"{name}.bad")], check=False).returncode == 0:
                    raise AssertionError(f"checksum corruption accepted: {name}")
    print(f"passed {len(CASES)} CSG-0 byte-exact cases")


if __name__ == "__main__":
    main()
