#!/usr/bin/env python3
"""Export the movies and the streamed sound of YOUR disc to ordinary files (for upscaling,
listening, archiving). Needs ffmpeg. Nothing is written inside the repository by default.

  tools/export_media.py extracted/files --out media-export            # everything
  tools/export_media.py extracted/files --out media-export --only video

  video:  A2STR.STR  -> video/A2STR.mp4 (320x240 MDEC video, audio tracks mixed in 1st track)
  audio:  STEREO.XA / MONO.XA -> audio/<name>_chNN.wav, one file per XA channel
"""
import argparse
import re
import subprocess
import sys
from pathlib import Path


def ffmpeg(*args):
    cmd = ["ffmpeg", "-hide_banner", "-loglevel", "error", "-y", *args]
    subprocess.run(cmd, check=True)


def streams(path):
    """(index, kind) of every stream the PlayStation-stream demuxer finds in the file."""
    r = subprocess.run(["ffprobe", "-hide_banner", "-f", "psxstr", str(path)], capture_output=True, text=True)
    return [(int(m.group(1)), m.group(2)) for m in re.finditer(r"Stream #0:(\d+).*?: (Video|Audio)", r.stderr)]


def export_video(src, out):
    out.mkdir(parents=True, exist_ok=True)
    for f in sorted(src.glob("*.STR")):
        info = streams(f)
        has_audio = any(k == "Audio" for _, k in info)
        dst = out / (f.stem + ".mp4")
        args = ["-f", "psxstr", "-i", str(f), "-map", "0:v:0"]
        if has_audio:
            args += ["-map", "0:a:0", "-c:a", "aac"]
        args += ["-c:v", "libx264", "-crf", "12", "-pix_fmt", "yuv420p", str(dst)]
        print("video:", f.name, "->", dst)
        ffmpeg(*args)


def export_audio(src, out):
    out.mkdir(parents=True, exist_ok=True)
    for f in sorted(src.glob("*.XA")):
        for idx, kind in streams(f):
            if kind != "Audio":
                continue
            dst = out / f"{f.stem}_ch{idx:02d}.wav"
            print("audio:", f.name, "stream", idx, "->", dst)
            ffmpeg("-f", "psxstr", "-i", str(f), "-map", f"0:{idx}", str(dst))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("files", type=Path, help="folder with the disc's files (extracted/files)")
    ap.add_argument("--out", type=Path, default=Path("media-export"))
    ap.add_argument("--only", choices=["video", "audio"])
    a = ap.parse_args()
    if not a.files.is_dir():
        sys.exit(f"{a.files}: not a folder")
    if a.only != "audio":
        export_video(a.files, a.out / "video")
    if a.only != "video":
        export_audio(a.files, a.out / "audio")


if __name__ == "__main__":
    main()
