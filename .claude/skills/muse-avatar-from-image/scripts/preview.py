#!/usr/bin/env python3
"""Host check + contact sheet for a muse_pixel.c avatar.

    python3 preview.py SRC OUT_DIR [--no-sanitize] [--size 128] [--per 8] [clip ...]

Run from anywhere. Builds esp32/tools/muse/anim.c against SRC with -Wall -Werror
(plus ASan/UBSan unless --no-sanitize), plays every clip, and writes
OUT_DIR/frames/<clip>/NNN.ppm and OUT_DIR/sheet.png: one row per clip, PER evenly
spaced frames, each SIZE px. Exit status 1 if the build or the run fails.
Needs a C compiler and Pillow.
"""
import argparse
import os
import shutil
import subprocess
import sys

ESP32 = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", "..", "..", "esp32"))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("src")
    ap.add_argument("out")
    ap.add_argument("clips", nargs="*")
    ap.add_argument("--no-sanitize", action="store_true")
    ap.add_argument("--size", type=int, default=128)
    ap.add_argument("--per", type=int, default=8)
    a = ap.parse_args()

    src = os.path.abspath(a.src)
    out = os.path.abspath(a.out)
    frames = os.path.join(out, "frames")
    shutil.rmtree(frames, ignore_errors=True)
    os.makedirs(frames)
    exe = os.path.join(out, "muse_anim")

    cmd = ["cc", "-O1", "-g", "-Wall", "-Werror",
           "-I", "components/muse", "tools/muse/anim.c", src, "-lm", "-o", exe]
    if not a.no_sanitize:
        cmd[1:1] = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"]
    r = subprocess.run(cmd, cwd=ESP32, capture_output=True, text=True)
    if r.returncode:
        sys.stderr.write(r.stdout + r.stderr)
        print("BUILD FAILED")
        return 1
    r = subprocess.run([exe, frames], cwd=ESP32, capture_output=True, text=True)
    if r.returncode:
        sys.stderr.write(r.stdout + r.stderr)
        print("RUN FAILED (sanitizer or crash)")
        return 1
    print("host check OK" + ("" if a.no_sanitize else " (ASan/UBSan)"))

    from PIL import Image, ImageDraw

    clips = a.clips or sorted(os.listdir(frames))
    S, PER, LABEL = a.size, a.per, 14
    sheet = Image.new("RGB", (PER * S, len(clips) * (S + LABEL)), (40, 40, 40))
    dr = ImageDraw.Draw(sheet)
    for row, c in enumerate(clips):
        fs = sorted(os.listdir(os.path.join(frames, c)))
        y = row * (S + LABEL)
        dr.text((4, y), c, fill=(255, 255, 0))
        for i in range(PER):
            f = fs[int(i * (len(fs) - 1) / max(PER - 1, 1))]
            im = Image.open(os.path.join(frames, c, f)).convert("RGB")
            sheet.paste(im.resize((S, S), Image.NEAREST), (i * S, y + LABEL))
    path = os.path.join(out, "sheet.png")
    sheet.save(path)
    print(path, sheet.size)
    return 0


if __name__ == "__main__":
    sys.exit(main())
