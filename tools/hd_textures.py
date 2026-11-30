#!/usr/bin/env python3
"""Make HD textures from YOUR game's textures, locally (nothing here is committed).

1. Dump the textures the game uses while you play:
       alundra2 --dump-textures hd-src          (play; more screens = more textures)
2. Enlarge them with a neural upscaler (Real-ESRGAN, downloaded once into ~/.cache):
       tools/hd_textures.py hd-src --out hd-textures [--scale 4] [--model realesrgan-x4plus-anime]
3. Put the result where the game looks for it, or point at it:
       alundra2 --textures hd-textures          (or copy it to <user folder>/hd/textures)

Transparent texels (color 0 on the PlayStation) are handled apart: their color is filled in
from the neighbours before the upscaling, so no dark halo appears at the edges, and the
transparency itself is enlarged smoothly. Existing outputs are skipped (resumable).
"""
import argparse
import os
import platform
import shutil
import subprocess
import sys
import tempfile
import urllib.request
import zipfile
from pathlib import Path

from PIL import Image, ImageFilter

CACHE = Path.home() / ".cache" / "alundra2-hd"
RELEASE = "https://github.com/xinntao/Real-ESRGAN/releases/download/v0.2.5.0/realesrgan-ncnn-vulkan-20220424-{}.zip"
PLATFORM = {"Darwin": "macos", "Windows": "windows", "Linux": "ubuntu"}


def tool():
    exe = CACHE / ("realesrgan-ncnn-vulkan.exe" if platform.system() == "Windows" else "realesrgan-ncnn-vulkan")
    if not exe.exists():
        CACHE.mkdir(parents=True, exist_ok=True)
        url = RELEASE.format(PLATFORM[platform.system()])
        print("downloading", url)
        z = CACHE / "realesrgan.zip"
        urllib.request.urlretrieve(url, z)
        zipfile.ZipFile(z).extractall(CACHE)
        exe.chmod(0o755)
    return exe


def bleed(rgb, alpha):
    """Fill transparent pixels with the color of the nearest opaque ones (repeated dilation)."""
    px = rgb.load()
    mask = alpha.point(lambda a: 255 if a >= 128 else 0)
    if mask.getbbox() is None:
        return rgb
    out = rgb.copy()
    known = mask.copy()
    for _ in range(max(rgb.size)):
        if known.getextrema()[0] == 255:
            break
        grown = out.filter(ImageFilter.MaxFilter(3))
        grown_known = known.filter(ImageFilter.MaxFilter(3))
        # take the dilated color only where the pixel was unknown
        out = Image.composite(out, grown, known)
        known = grown_known
    return out


def upscale(exe, model, scale, src, dst):
    im = Image.open(src).convert("RGBA")
    rgb, alpha = im.convert("RGB"), im.getchannel("A")
    with tempfile.TemporaryDirectory() as tmp:
        a, b = Path(tmp) / "in.png", Path(tmp) / "out.png"
        bleed(rgb, alpha).save(a)
        subprocess.run([str(exe), "-i", str(a), "-o", str(b), "-n", model, "-s", str(scale), "-f", "png"],
                       check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, cwd=CACHE)
        big = Image.open(b).convert("RGB")
    size = (im.width * scale, im.height * scale)
    if big.size != size:
        big = big.resize(size, Image.LANCZOS)
    big_alpha = alpha.resize(size, Image.BICUBIC)
    out = big.copy()
    out.putalpha(big_alpha)
    out.save(dst)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("source", type=Path, help="folder written by alundra2 --dump-textures")
    ap.add_argument("--out", type=Path, default=Path("hd-textures"))
    ap.add_argument("--scale", type=int, default=4, choices=[2, 3, 4])
    ap.add_argument("--model", default="realesrgan-x4plus-anime",
                    help="realesrgan-x4plus, realesrgan-x4plus-anime or realesr-animevideov3")
    a = ap.parse_args()
    exe = tool()
    args_files = sorted(a.source.glob("*.png"))
    a.out.mkdir(parents=True, exist_ok=True)
    todo = [f for f in args_files if not (a.out / f.name).exists()]
    print(f"{len(args_files)} textures, {len(todo)} to do")
    for n, f in enumerate(todo, 1):
        upscale(exe, a.model, a.scale, f, a.out / f.name)
        if n % 10 == 0 or n == len(todo):
            print(f"  {n}/{len(todo)}")


if __name__ == "__main__":
    sys.exit(main())
