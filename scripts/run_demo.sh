#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PORT="${1:-8080}"
CORPUS="${2:-/tmp/velo-web-corpus}"

echo "[1/3] Ensuring libvelo and VeloBrowser are built..."
make -C "$ROOT/velo" build/libvelo.dylib >/dev/null
make -C "$ROOT/browser/velo_browser" all >/dev/null

echo "[2/3] Starting Velo HTTP/1.1 reference server on http://127.0.0.1:$PORT ..."
python3 "$ROOT/server/velo_server.py" --corpus "$CORPUS" --port "$PORT" &
SRV_PID=$!
trap 'kill "$SRV_PID" 2>/dev/null || true' EXIT

# Wait until server responds on /api/info
for _ in $(seq 1 60); do
  if curl -fsS "http://127.0.0.1:$PORT/api/info" >/dev/null 2>&1; then
    break
  fi
  sleep 0.25
done

echo "[3/3] Launching native VeloBrowser -> http://127.0.0.1:$PORT/demo"
"$ROOT/browser/velo_browser/build/VeloBrowser" "http://127.0.0.1:$PORT/demo"
