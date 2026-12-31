#!/usr/bin/env python3
"""Races the rivals on one side of the pictures that pictures.py fetched, and keeps the results as web-rivals-SIDE.tsv.

    rivals.py SIDE RACE FOLDER [SECONDS]

RACE is rivals.c, built, and FOLDER holds its plug-ins. Pictures that have their results already are left out, so that
the work can be done in parts of SECONDS. oxipng, a program, is measured for its size alone. Results of pictures that
are no longer in the list go away.
"""
import pathlib, struct, subprocess, sys, tempfile, time
from PIL import Image
from pictures import RESULTS

ROUNDS = "3"


def oxipng(path, like):
    """A line for what oxipng makes of a picture, in the form of another codec's line."""
    raw = pathlib.Path(path).read_bytes()
    width, height, channels = struct.unpack("<III", raw[4:16])
    with tempfile.TemporaryDirectory() as folder:
        file = pathlib.Path(folder) / "picture.png"
        Image.frombytes("RGBA" if channels == 4 else "RGB", (width, height), raw[16:]).save(file, compress_level=1)
        subprocess.run(["oxipng", "-q", "-o", "4", "-t", "1", "--strip", "all", file], check=True)
        size = file.stat().st_size
    version = subprocess.run(["oxipng", "--version"], capture_output=True, text=True).stdout.split()[1]
    return [*like[:6], "oxipng-4", version, "1", "1", "1", "1", "-", "ok", "1", "0", str(size), *["nan"] * 12, like[-1]]


def main():
    side, race, folder = sys.argv[1:4]
    if side not in ("tune", "check"):
        sys.exit("held pictures are for releases")
    until = time.monotonic() + float(sys.argv[4] if len(sys.argv) > 4 else 1e9)
    target, header, done = RESULTS / f"web-rivals-{side}.tsv", None, {}
    if target.exists():
        header, *lines = target.read_text().splitlines()
        for line in lines:
            done.setdefault(line.split("\t")[0], []).append(line)
    listed = (RESULTS / f"web-{side}-list.txt").read_text().splitlines()
    left = 0
    for entry in listed:
        path = entry.split("\t")[0]
        name = pathlib.Path(path).name
        if name in done:
            continue
        if time.monotonic() > until:
            left += 1
            continue
        with tempfile.NamedTemporaryFile("w", suffix=".txt") as one:
            one.write(entry + "\n")
            one.flush()
            header, *lines = subprocess.run(
                [race, ROUNDS, folder, one.name], check=True, capture_output=True, text=True).stdout.splitlines()
        done[name] = [*lines, "\t".join(oxipng(path, lines[0].split("\t")))]
    names = [pathlib.Path(entry.split("\t")[0]).name for entry in listed]
    part = target.with_suffix(".part")
    part.write_text("\n".join([header, *(line for name in names for line in done.get(name, []))]) + "\n")
    part.replace(target)
    print(side, len(done), "done,", left, "left")


if __name__ == "__main__":
    main()
