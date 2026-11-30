#!/usr/bin/env python3
"""HD movie frames from YOUR disc's movie (A2STR.STR), locally (nothing here is committed).

    tools/hd_video.py extracted/files/A2STR.STR --out hd-video [--scale 2] [--limit N]
    alundra2 --video hd-video          (or copy the folder to <user folder>/hd/video)

Frames are numbered like the movie's own frame counter (00001.png, 00002.png...), which the
game's drive reports while the movie plays, so each frame replaces the same one on screen.
Needs ffmpeg; the upscaler (Real-ESRGAN) is the one tools/hd_textures.py downloads.
Resumable: frames already done are skipped.
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
from hd_textures import tool, upscale  # noqa: E402


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("movie", type=Path, help="A2STR.STR from the extracted disc files")
    ap.add_argument("--out", type=Path, default=Path("hd-video"))
    ap.add_argument("--scale", type=int, default=2, choices=[2, 3, 4], help="2 = 640x480, 4 = 1280x960")
    ap.add_argument("--model", default="realesr-animevideov3", help="a model that keeps frames steady in time")
    ap.add_argument("--limit", type=int, default=0, help="only the first N frames (test)")
    a = ap.parse_args()
    exe = tool()
    a.out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp:
        cmd = ["ffmpeg", "-hide_banner", "-loglevel", "error", "-y", "-f", "psxstr", "-i", str(a.movie),
               "-map", "0:v:0", "-start_number", "1"]
        if a.limit:
            cmd += ["-frames:v", str(a.limit)]
        subprocess.run(cmd + [str(Path(tmp) / "%05d.png")], check=True)
        frames = sorted(Path(tmp).glob("*.png"))
        todo = [f for f in frames if not (a.out / f.name).exists()]
        print(f"{len(frames)} frames, {len(todo)} to do")
        for n, f in enumerate(todo, 1):
            upscale(exe, a.model, a.scale, f, a.out / f.name)
            if n % 25 == 0 or n == len(todo):
                print(f"  {n}/{len(todo)}")


if __name__ == "__main__":
    main()
