#!/usr/bin/env bash
# Rebuild only the credit cards from credits.txt, in seconds.   tools/giant/build_credits.sh [progs/titan folder]
set -euo pipefail
cd "$(dirname "$0")/../.."
out=${1:-run/id1/progs/titan}
[[ -d "$out" ]] || { echo "no $out: run tests/build-duel.sh first" >&2; exit 1; }
PYTHONDONTWRITEBYTECODE=1 uv run --no-project --with numpy --with pillow python tools/giant/duel_sky.py "$out"
echo "$(ls "$out"/roll*.spr | wc -l) cards in $out"
