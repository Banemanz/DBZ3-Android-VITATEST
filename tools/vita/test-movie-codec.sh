#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
: "${VITA_MOVIE_FFMPEG:?Pinned host FFmpeg built with VITA_NATIVE_MOVIE=1}"
ff="$VITA_MOVIE_FFMPEG"
out="${VITA_TEST_OUT:-out/vita/movie}"
mkdir -p "$out"
ffmpeg -hide_banner -loglevel error -y -f lavfi -i testsrc2=size=160x120:rate=30 -t 1 -c:v mpeg2video -bf 2 -f mpeg "$out/synthetic.sfd"
"${CXX:-g++}" -std=c++17 -O2 -Wall -Wextra -Werror -Wno-deprecated-declarations -I vita/include -isystem "$ff" -isystem "$ff/src" \
  vita/src/movie_codec.cpp vita/tests/test_movie_codec.cpp "$ff/libavformat/libavformat.a" "$ff/libavcodec/libavcodec.a" "$ff/libavutil/libavutil.a" -lm -pthread -o "$out/test-movie"
VITA_MOVIE_FRAME_PPM="$out/movie-presentation.ppm" "$out/test-movie" "$out/synthetic.sfd"
# Emulate the literal Vita mount syntax. Passing ux0: directly to FFmpeg
# attempts to resolve an unknown URL protocol before opening a local file.
cp "$out/synthetic.sfd" "$out/ux0:synthetic.sfd"
(cd "$out" && ./test-movie 'ux0:synthetic.sfd')
# Real cinematic-sized MPEG2 with B-frames: compare all three planes,
# timestamps, drain order and independent 1/2 slice-worker runs.
ffmpeg -hide_banner -loglevel error -y -f lavfi -i testsrc2=size=960x720:rate=30 -t 3 -c:v mpeg2video -bf 2 -slices 8 -f mpeg "$out/slices.sfd"
"${CXX:-g++}" -std=c++17 -O2 -Wall -Wextra -Werror -Wno-deprecated-declarations -I vita/include -isystem "$ff" -isystem "$ff/src" \
  vita/src/movie_codec.cpp vita/tests/test_movie_workers.cpp "$ff/libavformat/libavformat.a" "$ff/libavcodec/libavcodec.a" "$ff/libavutil/libavutil.a" -lm -pthread -o "$out/test-movie-workers"
"$out/test-movie-workers" "$out/slices.sfd"
"${CXX:-g++}" -std=c++17 -O2 -Wall -Wextra -Werror -Wno-deprecated-declarations -I vita/include -isystem "$ff" -isystem "$ff/src" \
  vita/src/movie_codec.cpp vita/tests/test_movie_lowres.cpp "$ff/libavformat/libavformat.a" "$ff/libavcodec/libavcodec.a" "$ff/libavutil/libavutil.a" -lm -pthread -o "$out/test-movie-lowres"
"$out/test-movie-lowres" "$out/slices.sfd"
# Independent synthetic Sofdec-compatible MPEG PS + ADX PES fixture.
# No external muxer or title streams required for audio parity.
ffmpeg -hide_banner -loglevel error -y -f lavfi -i sine=frequency=440:sample_rate=32000 -t 1 -c:a adpcm_adx "$out/tone.adx"
python3 - "$out" <<'PYFIXTURE'
import sys
from pathlib import Path
p=Path(sys.argv[1])
a=(p/'tone.adx').read_bytes()
video=(p/'synthetic.sfd').read_bytes()
packets=[]
for i in range(0,len(a),1800):
    payload=bytes([0x80,0,0])+a[i:i+1800]
    packets.append(bytes([0,0,1,0xc0])+len(payload).to_bytes(2,'big')+payload)
(p/'mixed-synthetic.sfd').write_bytes(b'Sofdec'+b''.join(packets)+video)
PYFIXTURE
"$out/test-movie" "$out/mixed-synthetic.sfd" mixed
"$out/test-movie-workers" "$out/mixed-synthetic.sfd"
"$out/test-movie-lowres" "$out/mixed-synthetic.sfd"
# Optional user-supplied open source muxer, no original title streams.
if [[ -n "${VITA_SFD_MUXER:-}" ]]; then
  ffmpeg -hide_banner -loglevel error -y -f lavfi -i testsrc2=size=160x120:rate=30 -t 1 -c:v mpeg2video -bf 2 -f mpeg2video "$out/test.m2v"
  ffmpeg -hide_banner -loglevel error -y -f lavfi -i sine=frequency=440:sample_rate=32000 -t 1 -c:a adpcm_adx "$out/tone.adx"
  # SFA is an ADX stream with an extended header. Preserve all coded blocks.
  python3 - "$out/tone.adx" "$out/tone.sfa" <<'PYFIXTURE'
import sys
from pathlib import Path
d=Path(sys.argv[1]).read_bytes()
end=int.from_bytes(d[2:4],"big")+4
assert d[end-6:end]==b"(c)CRI"
h=bytearray(0x120)
h[:end-6]=d[:end-6]
h[2:4]=(len(h)-4).to_bytes(2,"big")
h[-6:]=b"(c)CRI"
Path(sys.argv[2]).write_bytes(h+d[end:])
PYFIXTURE
  for version in 1 2; do
    "$VITA_SFD_MUXER" -y -v "$out/test.m2v" -a "$out/tone.sfa" -o "$out/mixed$version.sfd" -M "$version"
    "$out/test-movie" "$out/mixed$version.sfd" mixed
  done
fi
