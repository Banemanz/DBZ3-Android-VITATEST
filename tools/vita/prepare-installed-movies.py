#!/usr/bin/env python3
"""Optional automated PC-side AVC cache for an existing unpacked owner install.
Run once on the existing DBZ3 directory (including a mounted Vita SD card).
No manual renaming, demuxing, asset replacement or destructive overwrite.
Original SFDs remain directly playable when cache preparation is unavailable.
"""
import argparse
import hashlib
import os
from pathlib import Path
import subprocess
import shutil
import sys
import tempfile

def digest(path):
    h=hashlib.sha256()
    with path.open("rb") as f:
        for data in iter(lambda:f.read(1024*1024),b""):
            h.update(data)
    return h.hexdigest()

def receipt(source,output):
    return (f"vita-avc-cache-v1\n{source.stat().st_size}\n{digest(source)}\n"
            f"{output.stat().st_size}\n{digest(output)}\n")

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("directory",type=Path)
    p.add_argument("--ffmpeg",default="ffmpeg")
    p.add_argument("--ffprobe",default="ffprobe")
    args=p.parse_args()
    root=args.directory.resolve()
    if not (root/"us").is_dir():
        p.error("expected unpacked directory containing us/")
    dst=root/"native-movies"
    dst.mkdir(exist_ok=True)
    converter=Path(__file__).with_name("prepare-native-movie.py")
    results={}
    for name in ("opening","Ending00","Ending01"):
        source=root/"us"/(name+".sfd")
        out=dst/(name+".mp4")
        rec=out.with_suffix(".mp4.receipt")
        if not source.is_file():
            results[name]="missing";continue
        try:
            if out.is_file() and rec.is_file() and rec.read_text()==receipt(source,out):
                results[name]="already verified";continue
            # Stale/incomplete files are derived cache only. Publish using
            # replace of the generated cache and receipt; never touch source.
            # During the small two-file transaction reader rejects mismatches.
            # Encode on the host temporary filesystem (hardlinks are
            # not supported by many FAT/exFAT Vita memory cards), then
            # copy to a same-filesystem staging directory for publication.
            before=digest(source)
            with tempfile.TemporaryDirectory(prefix="vita-avc-host-") as host:
                candidate=Path(host)/"candidate.mp4"
                subprocess.run([sys.executable,str(converter),str(source),str(candidate),
                    "--ffmpeg",args.ffmpeg,"--ffprobe",args.ffprobe],check=True)
                if digest(source)!=before:
                    raise ValueError("source changed during preparation")
                with tempfile.TemporaryDirectory(prefix=".movie-cache-",dir=dst) as tmp:
                    staged=Path(tmp)/"movie.mp4";shutil.copyfile(candidate,staged)
                    report=Path(tmp)/"receipt"
                    report.write_text(receipt(source,staged),encoding="ascii")
                    for path in (staged,report):
                        with path.open("rb") as f:os.fsync(f.fileno())
                    if out.is_symlink() or rec.is_symlink():
                        raise ValueError("cache path is a symlink")
                    os.replace(staged,out);os.replace(report,rec)
            results[name]="prepared"
        except (OSError,subprocess.CalledProcessError,ValueError) as e:
            results[name]=f"native SFD fallback ({e})"
    for name,s in results.items():print(f"{name}: {s}")
    return 0
if __name__=="__main__":raise SystemExit(main())
