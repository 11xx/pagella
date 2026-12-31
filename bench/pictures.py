#!/usr/bin/env python3
"""Fetches the pictures of pictures.tsv, which are freely licensed, and stores their pixels for tuning and measuring.

    pictures.py            fetches what is missing, checks every sum and writes the .tpic files and the lists
    pictures.py --sums     also fills in the sums of sources that have none yet
    pictures.py --offline  fetches nothing and lists only what is there

A source is tuned on, checked with or held back by a hash of its series, which is its author or the set that it
belongs to. So pictures that look alike are never on two sides, and nobody chooses the side of a picture.

"as" says what the web does to a source before it shows it: nothing (-), scaling a photograph down so that its longer
side has N pixels (scale=N), or drawing a vector so that its longer side has N pixels (draw=N).
"""
import concurrent.futures, hashlib, io, os, pathlib, struct, subprocess, sys, time, urllib.error, urllib.request
from PIL import Image

LIST = pathlib.Path(__file__).resolve().with_suffix(".tsv")
CACHE = pathlib.Path(os.environ.get("XDG_CACHE_HOME") or pathlib.Path.home() / ".cache") / "titellus"
FOLDER, RESULTS = CACHE / "pictures/web", CACHE / "results"
SIDES = ("tune", "check", "held")
PAUSES = {"upload.wikimedia.org": 5, "live.staticflickr.com": 1}  # Seconds between two files of a site, else 0.2.
AGENT = {"User-Agent": "picture-set-builder/1.0"}


def side(series):
    """Half of all series are for tuning, a quarter for checking and a quarter is held back."""
    first = hashlib.sha256(b"web-pictures:" + series.encode()).digest()[0]
    return SIDES[0 if first < 128 else 1 if first < 192 else 2]


def download(address):
    with urllib.request.urlopen(urllib.request.Request(address, headers=AGENT), timeout=60) as answer:
        return answer.read()


def original(row):
    """The path of a source as it was fetched."""
    return FOLDER / "originals" / (row["name"] + pathlib.PurePosixPath(row["address"]).suffix.lower())


def fetch(site, rows):
    """Gets the missing files of one site, one after the other. Gives what went wrong."""
    wrong = []
    for row in rows:
        path = original(row)
        if path.exists():
            continue
        try:
            path.with_suffix(".part").write_bytes(download(row["address"]))
            path.with_suffix(".part").replace(path)
        except urllib.error.HTTPError as problem:
            wrong.append(f"{row['name']}: {problem}")
            if problem.code in (403, 429):  # The site refuses, and asking on would be rude.
                wrong.append(f"{site}: no more files, it asks to wait {problem.headers.get('Retry-After', '?')} seconds")
                break
        except OSError as problem:
            wrong.append(f"{row['name']}: {problem}")
        time.sleep(PAUSES.get(site, 0.2))
    return wrong


def pixels(row):
    """The picture as the web shows it: RGB when nothing shines through, else RGBA."""
    path = original(row)
    how, _, longest = row["as"].partition("=")
    if how == "draw":
        command = ["rsvg-convert", "--keep-aspect-ratio", "-w", longest, "-h", longest, path]
        picture = Image.open(io.BytesIO(subprocess.run(command, check=True, capture_output=True).stdout))
    else:
        picture = Image.open(path)
    if picture.mode not in ("1", "L", "LA", "P", "RGB", "RGBA"):
        raise ValueError(f"{row['name']} has the form {picture.mode}")
    clear = "A" in picture.getbands() or "transparency" in picture.info
    picture = picture.convert("RGBA" if clear else "RGB")
    if clear and picture.getextrema()[3][0] == 255:
        picture = picture.convert("RGB")
    if how == "scale":
        factor = max(picture.size) / int(longest)
        if factor < 1.5:
            raise ValueError(f"{row['name']} is too small to be scaled, only {factor:.2f} times")
        picture = picture.resize([max(1, round(n / factor)) for n in picture.size], Image.LANCZOS)
    return picture


def main():
    lines = [line.split("\t") for line in LIST.read_text(encoding="utf-8").splitlines()]
    rows = [dict(zip(lines[0], line, strict=True)) for line in lines[1:]]
    if len({row["name"] for row in rows}) != len(rows):
        sys.exit("two sources have the same name")
    for folder in ("originals", *SIDES):
        (FOLDER / folder).mkdir(parents=True, exist_ok=True)
    sites = {}
    for row in rows:
        sites.setdefault(row["address"].split("/")[2], []).append(row)
    wrong = []
    if "--offline" not in sys.argv:
        with concurrent.futures.ThreadPoolExecutor(8) as pool:
            wrong = sum(pool.map(fetch, sites, sites.values()), [])

    lists = {s: [] for s in SIDES}
    for row in rows:
        row["side"] = side(row["series"])
        if not original(row).exists():
            continue
        found = hashlib.sha256(original(row).read_bytes()).hexdigest()
        if row["sum"] == "-" and "--sums" in sys.argv:
            row["sum"] = found
        if row["sum"] != found:
            wrong.append(f"{row['name']}: the file has another sum")
            continue
        target = FOLDER / row["side"] / (row["name"] + ".tpic")
        try:
            picture = pixels(row)
        except (OSError, ValueError, subprocess.CalledProcessError) as problem:
            wrong.append(f"{row['name']}: {problem}")
            continue
        target.with_suffix(".part").write_bytes(
            struct.pack("<4sIII", b"TPIC", *picture.size, len(picture.getbands())) + picture.tobytes())
        target.with_suffix(".part").replace(target)
        lists[row["side"]].append(f"{target}\t{row['kind']}\n")
    if "--sums" in sys.argv:
        text = "\n".join("\t".join(line) for line in [lines[0], *([row[c] for c in lines[0]] for row in rows)]) + "\n"
        LIST.write_text(text, encoding="utf-8")
    for s in SIDES:
        listed = {line.split("\t")[0] for line in lists[s]}
        for old in (FOLDER / s).glob("*.tpic"):
            if str(old) not in listed:
                old.unlink()
        (RESULTS / f"web-{s}-list.txt").write_text("".join(lists[s]))
        print(s, len(lists[s]))
    if wrong:
        sys.exit("\n".join(wrong))


if __name__ == "__main__":
    main()
