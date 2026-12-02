#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
mkdir -p "$tmp/DBZ3/us"
cxx=${CXX:-g++}
"$cxx" -std=c++17 -O2 -Wall -Wextra -Werror -I vita/include vita/src/movie_install.cpp vita/src/disc_io.cpp vita/tests/test_movie_install.cpp -o "$tmp/check"
"$tmp/check" "$tmp/DBZ3" missing
ffmpeg -v error -y -f lavfi -i testsrc2=size=160x120:rate=30 -f lavfi -i sine=frequency=440:sample_rate=32000 -t 1 -c:v mpeg2video -bf 2 -c:a mp2 -f mpeg "$tmp/DBZ3/us/opening.sfd"
"$tmp/check" "$tmp/DBZ3" original
original=$(sha256sum "$tmp/DBZ3/us/opening.sfd")
python3 tools/vita/prepare-installed-movies.py "$tmp/DBZ3"
"$tmp/check" "$tmp/DBZ3" verified
python3 tools/vita/prepare-installed-movies.py "$tmp/DBZ3" | grep 'opening: already verified'
test "$original" = "$(sha256sum "$tmp/DBZ3/us/opening.sfd")"
# Preserve length, corrupt one byte; candidate must not verify.
python3 - "$tmp/DBZ3/native-movies/opening.mp4" <<'PY'
from pathlib import Path
import sys
p=Path(sys.argv[1]); b=bytearray(p.read_bytes()); b[-1]^=255;p.write_bytes(b)
PY
"$tmp/check" "$tmp/DBZ3" stale
python3 tools/vita/prepare-installed-movies.py "$tmp/DBZ3"
"$tmp/check" "$tmp/DBZ3" verified
test "$original" = "$(sha256sum "$tmp/DBZ3/us/opening.sfd")"
echo "Existing-install movie discovery, preparation, idempotence and stale cache recovery PASS"
