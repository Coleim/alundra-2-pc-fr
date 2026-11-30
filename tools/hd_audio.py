#!/usr/bin/env python3
"""HD sound for the streamed music and voices (STEREO.XA, MONO.XA, and the sound of the movie in A2STR.STR) of YOUR disc, locally.

    tools/hd_audio.py extracted/files --out hd-audio [--rate 48000] [--filter AFILTER]
    alundra2 --audio hd-audio          (or copy the folder to <user folder>/hd/audio)

Each XA channel is decoded and resampled with ffmpeg (a careful decoder and resampler, 48 kHz
by default) into hd-audio/<file>_chNN.wav, and index.bin tells the game which sector of the
original is which part of which WAV (by the CRC of the sector's payload). --filter adds an
ffmpeg audio filter chain, e.g. a bandwidth extension or a denoiser. You can also replace
the WAV files with your own enhanced versions as long as they keep the same length.
"""
import argparse
import re
import struct
import subprocess
import sys
import zlib
from pathlib import Path

SECTOR = 2352


def scan(path):
    """channel -> list of (coding, key) in disc order, and the channels in order of first appearance"""
    data = path.read_bytes()
    chans, order = {}, []
    for i in range(len(data) // SECTOR):
        raw = data[i * SECTOR:(i + 1) * SECTOR]
        if not raw[18] & 0x04:                      # not an audio sector
            continue
        ch, coding = raw[17], raw[19]
        payload = raw[24:24 + 2304]
        key = (zlib.crc32(payload, 0) << 32) | (zlib.crc32(payload, 0x12345678) ^ coding)
        if ch not in chans:
            chans[ch] = []
            order.append(ch)
        chans[ch].append((coding, key))
    return chans, order


def stream_count(path):
    """ffmpeg's PlayStation-stream demuxer numbers its audio streams by XA channel"""
    r = subprocess.run(["ffprobe", "-hide_banner", "-f", "psxstr", str(path)], capture_output=True, text=True)
    return {int(m.group(1)) for m in re.finditer(r"Stream #0:(\d+).*Audio", r.stderr)}


def sector_samples(coding):
    stereo, half, eight = coding & 1, (coding >> 2) & 1, (coding >> 4) & 1
    units = 4 if eight else 8
    count = 18 * units * 28 // (2 if stereo else 1)         # samples per channel of the sector
    return count, 18900 if half else 37800


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("files", type=Path, help="folder with STEREO.XA and MONO.XA (extracted/files)")
    ap.add_argument("--out", type=Path, default=Path("hd-audio"))
    ap.add_argument("--rate", type=int, default=48000)
    ap.add_argument("--filter", default="", help="extra ffmpeg audio filter chain")
    a = ap.parse_args()
    a.out.mkdir(parents=True, exist_ok=True)
    names, entries = [], {}
    for xa in sorted(list(a.files.glob("*.XA")) + list(a.files.glob("*.STR"))):
        chans, order = scan(xa)
        known = stream_count(xa)
        for ch in [c for c in order if c not in known]:
            print(f"  channel {ch}: {len(chans[ch])} sectors, not an audio stream for ffmpeg, left as is")
        order = [c for c in order if c in known]
        print(f"{xa.name}: {len(order)} channels, {sum(len(v) for v in chans.values())} audio sectors")
        for k, ch in enumerate(order):
            wav = f"{xa.stem}_ch{ch:02d}.wav"
            af = f"aresample={a.rate}" + ("," + a.filter if a.filter else "")
            if not (a.out / wav).exists():
                subprocess.run(["ffmpeg", "-hide_banner", "-loglevel", "error", "-y", "-f", "psxstr", "-i", str(xa),
                                "-map", f"0:{ch}", "-af", af, "-c:a", "pcm_s16le", str(a.out / wav)], check=True)
            sid = len(names)
            names.append(wav)
            for n, (coding, key) in enumerate(chans[ch]):
                count, rate = sector_samples(coding)
                off = round(n * count * a.rate / rate)
                end = round((n + 1) * count * a.rate / rate)
                entries.setdefault(key, (sid, off, end - off))
    with open(a.out / "index.bin", "wb") as f:
        f.write(b"A2XI" + struct.pack("<I", len(names)))
        for n in names:
            b = n.encode()
            f.write(struct.pack("<H", len(b)) + b)
        f.write(struct.pack("<I", len(entries)))
        for key, (sid, off, length) in sorted(entries.items()):
            f.write(struct.pack("<QHII", key, sid, off, length))
    print(f"{len(names)} files, {len(entries)} sectors indexed in {a.out}")


if __name__ == "__main__":
    sys.exit(main())
