#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
ffmpeg -nostdin -hide_banner -loglevel error -f lavfi -i testsrc2=size=320x240:rate=30:duration=1 \
  -f lavfi -i sine=frequency=440:sample_rate=32000:duration=1 -c:v mpeg2video -c:a mp2 -f mpeg "$tmp/fixture.mpg"
python3 tools/vita/prepare-native-movie.py "$tmp/fixture.mpg" "$tmp/prepared.mp4"
before=$(sha256sum "$tmp/prepared.mp4")
if python3 tools/vita/prepare-native-movie.py "$tmp/fixture.mpg" "$tmp/prepared.mp4" 2>/dev/null; then exit 1; fi
test "$before" = "$(sha256sum "$tmp/prepared.mp4")"
ffmpeg -nostdin -hide_banner -loglevel error -i "$tmp/fixture.mpg" -map 0:v:0 -c:v copy "$tmp/silent.m2v"
if python3 tools/vita/prepare-native-movie.py "$tmp/silent.m2v" "$tmp/unapproved.mp4" 2>/dev/null; then exit 1; fi
test ! -e "$tmp/unapproved.mp4"
ffmpeg -nostdin -hide_banner -loglevel error -i "$tmp/fixture.mpg" -map 0:a:0 -c:a pcm_s16le "$tmp/audio.wav"
python3 tools/vita/prepare-native-movie.py "$tmp/silent.m2v" "$tmp/separate.mp4" --audio "$tmp/audio.wav"
python3 tools/vita/prepare-native-movie.py "$tmp/silent.m2v" "$tmp/silent.mp4" --allow-silent
ffmpeg -nostdin -hide_banner -loglevel error -i "$tmp/prepared.mp4" -f null -
ffmpeg -nostdin -hide_banner -loglevel error -i "$tmp/separate.mp4" -f null -
ffmpeg -nostdin -hide_banner -loglevel error -i "$tmp/silent.mp4" -f null -
echo "Native AVC preparation PASS: multiplexed, separate audio, explicit silent, no-overwrite; all decoded on Linux"
