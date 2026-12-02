#!/usr/bin/env python3
"""Convert an owner-local SFD (or equivalent MPEG source) to a Vita AVC/AAC probe.
No original media is shipped, copied into Git, or modified. Decoder metadata
is inspected before publishing an atomic MP4 output.
"""
from __future__ import annotations
import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile

def probe(path: Path, ffprobe: str) -> dict:
    return json.loads(subprocess.check_output(
        [ffprobe, "-v", "error", "-show_streams", "-show_format", "-of", "json", str(path)], text=True))

def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("source", type=Path)
    ap.add_argument("output", type=Path)
    ap.add_argument("--audio", type=Path, help="optional separately demuxed owner-local ADX/SFA audio")
    ap.add_argument("--allow-silent", action="store_true", help="explicitly permit a genuinely silent source")
    ap.add_argument("--ffmpeg", default="ffmpeg")
    ap.add_argument("--ffprobe", default="ffprobe")
    a = ap.parse_args()
    source = a.source.resolve()
    output = a.output.resolve()
    if output.suffix.lower() != ".mp4" or output.exists() or output == source:
        ap.error("output must be a new .mp4 file (no overwrite)")
    if not source.is_file():
        ap.error("source must be an existing local file")
    source_info = probe(source, a.ffprobe)
    if not any(s["codec_type"] == "video" for s in source_info["streams"]):
        ap.error("input has no readable video stream")
    audio_file = a.audio.resolve() if a.audio else source
    audio_info = probe(audio_file, a.ffprobe) if a.audio else source_info
    has_audio = any(s["codec_type"] == "audio" for s in audio_info["streams"])
    if not has_audio and not a.allow_silent:
        ap.error("no FFmpeg-readable audio stream; provide separately demuxed --audio or explicitly --allow-silent")
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".vita-avc-", dir=output.parent) as tmp:
        candidate = Path(tmp) / "prepared.mp4"
        cmd = [a.ffmpeg, "-nostdin", "-hide_banner", "-loglevel", "error", "-i", str(source)]
        if a.audio:
            cmd += ["-i", str(audio_file)]
        cmd += ["-map", "0:v:0"]
        if has_audio:
            cmd += ["-map", ("1" if a.audio else "0")+":a:0",
                    "-c:a", "aac", "-ar", "48000", "-ac", "2", "-b:a", "128k"]
        else:
            cmd += ["-an"]
        cmd += ["-vf", "scale=640:480:force_original_aspect_ratio=decrease:force_divisible_by=2,pad=640:480:(ow-iw)/2:(oh-ih)/2,setsar=1,fps=30",
                "-c:v", "libx264", "-profile:v", "baseline", "-level:v", "3.1",
                "-pix_fmt", "yuv420p", "-color_range", "tv", "-colorspace", "smpte170m",
                "-color_primaries", "smpte170m", "-color_trc", "smpte170m",
                "-crf", "20", "-maxrate", "4000k", "-bufsize", "4000k",
                "-movflags", "+faststart", str(candidate)]
        subprocess.run(cmd, check=True)
        metadata = probe(candidate, a.ffprobe)
        videos = [s for s in metadata["streams"] if s["codec_type"] == "video"]
        audios = [s for s in metadata["streams"] if s["codec_type"] == "audio"]
        if len(videos) != 1 or any(videos[0].get(k) != v for k,v in {
            "codec_name":"h264", "width":640, "height":480, "pix_fmt":"yuv420p"}.items()):
            raise RuntimeError("unexpected encoded video profile")
        if has_audio and (len(audios)!=1 or audios[0].get("codec_name")!="aac" or
                          audios[0].get("sample_rate")!="48000" or audios[0].get("channels")!=2):
            raise RuntimeError("unexpected encoded audio profile")
        if output.exists():
            raise FileExistsError(output)
        # Hardlink is exclusive and atomic on the same local filesystem.
        os.link(candidate, output)
        print(f"Prepared {output}: {metadata['format'].get('duration','?')} seconds; AVC 640x480, {'AAC stereo 48kHz' if has_audio else 'silent'}")
        print("Copy this owner-local file to ux0:data/vita-recomp-probe/opening-native.mp4.")
if __name__ == "__main__":
    main()
