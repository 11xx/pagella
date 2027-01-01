#!/usr/bin/env python3
"""Checks what the command line tool makes smaller, what it keeps and drops, what it leaves alone, and what it says."""

import os
import pathlib
import resource
import signal
import stat
import struct
import subprocess
import sys
import tempfile
import zlib

TOOL = os.path.abspath(sys.argv[1])  # tests run it in other places
WIDTH, HEIGHT = 90, 60
SAMPLES = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}
mistakes = []


def expect(what, holds):
    if not holds:
        mistakes.append(what)


def chunk(kind, data):
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))


def png(path, *before, behind=(), kind=2, depth=8, pixels=None, level=0):
    """A picture with these chunks around its pixels, which take far more room than they need at the usual level."""
    stride = WIDTH * SAMPLES[kind] * depth // 8
    pixels = pixels or bytes((i // 9 * 7 + i % 3 * 40) % 256 for i in range(stride * HEIGHT))
    rows = b"".join(b"\0" + pixels[y * stride : (y + 1) * stride] for y in range(HEIGHT))
    head = struct.pack(">IIBBBBB", WIDTH, HEIGHT, depth, kind, 0, 0, 0)
    path.write_bytes(
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", head)
        + b"".join(chunk(*c) for c in before)
        + chunk(b"IDAT", zlib.compress(rows, level))
        + b"".join(chunk(*c) for c in behind)
        + chunk(b"IEND", b"")
    )
    return path


def parts_of(path):
    """All chunks as names and contents, whose checksums have to be right."""
    data, at, parts = path.read_bytes(), 8, []
    while at < len(data):
        size, kind = struct.unpack(">I4s", data[at : at + 8])
        parts.append((kind, data[at + 8 : at + 8 + size]))
        expect(f"{path.name} has sound chunks", data[at : at + size + 12] == chunk(*parts[-1]))
        at += size + 12
    return parts


def raw_of(path):
    """The bytes of all rows with the filters undone."""
    parts = parts_of(path)
    depth, kind = dict(parts)[b"IHDR"][8:10]
    raw, rows = zlib.decompress(b"".join(d for k, d in parts if k == b"IDAT")), []
    step, stride = max(1, SAMPLES[kind] * depth // 8), (WIDTH * SAMPLES[kind] * depth + 7) // 8
    before = bytes(stride)
    for y in range(HEIGHT):
        way, row = raw[y * (stride + 1)], bytearray(raw[y * (stride + 1) + 1 : (y + 1) * (stride + 1)])
        for x in range(stride):
            left, up, corner = row[x - step] if x >= step else 0, before[x], before[x - step] if x >= step else 0
            guess = left + up - corner
            nearest = min((abs(guess - left), 0, left), (abs(guess - up), 1, up), (abs(guess - corner), 2, corner))[2]
            row[x] = (row[x] + (0, left, up, (left + up) // 2, nearest)[way]) % 256
        before = bytes(row)
        rows.append(before)
    return rows


def pixels_of(path):
    """Red, green, blue and alpha of a picture of 8 bits, or of indices of fewer."""
    chunks, out = dict(parts_of(path)), []
    depth, kind = chunks[b"IHDR"][8:10]
    clear = chunks.get(b"tRNS", b"")
    for row in raw_of(path):
        for x in range(WIDTH):
            i = row[x * depth // 8] >> (8 - depth - x * depth % 8) & (1 << depth) - 1
            if kind == 0:
                out.append((i * 255 // ((1 << depth) - 1),) * 3 + (0 if clear == bytes((0, i)) else 255,))
            elif kind == 3:
                out.append((*chunks[b"PLTE"][3 * i : 3 * i + 3], clear[i] if i < len(clear) else 255))
            else:
                p = tuple(row[x * SAMPLES[kind] : (x + 1) * SAMPLES[kind]])
                alpha = 0 if kind == 2 and clear[1::2] == bytes(p) else 255
                out.append((p[0],) * 3 + p[1:] if kind == 4 else (*p, alpha)[:4])
    return out


def moving(path, frames, *before, kind=2, depth=8, still=None):
    """An animation of full frames of one colour each, as (colour, time, times a second)."""
    size = WIDTH * SAMPLES[kind] * depth // 8

    def packed(value):
        return zlib.compress((b"\0" + bytes((value,)) * size) * HEIGHT, 0)

    parts, number = [], 0
    if still is not None:
        parts.append((b"IDAT", packed(still)))
    for i, (value, time, each) in enumerate(frames):
        parts.append((b"fcTL", struct.pack(">IIIIIHHBB", number, WIDTH, HEIGHT, 0, 0, time, each, 0, 0)))
        number += 1
        if i == 0 and still is None:
            parts.append((b"IDAT", packed(value)))
        else:
            parts.append((b"fdAT", struct.pack(">I", number) + packed(value)))
            number += 1
    head = struct.pack(">IIBBBBB", WIDTH, HEIGHT, depth, kind, 0, 0, 0)
    count = struct.pack(">II", len(frames), 3)
    path.write_bytes(
        b"\x89PNG\r\n\x1a\n"
        + b"".join(
            chunk(*c)
            for c in [(b"IHDR", head), (b"acTL", count), *before, *parts, (b"tEXt", b"a\0end"), (b"IEND", b"")]
        )
    )
    return path


def profile_for(space):
    """As much of a colour profile as programs look at."""
    return struct.pack(">I4sI4s4s4s12s4s", 132, b"none", 0x02100000, b"mntr", space, b"XYZ ", b"", b"acsp") + bytes(92)


def run(*args, **more):
    done = subprocess.run([TOOL, *args], stderr=subprocess.PIPE, check=False, **{"stdout": subprocess.PIPE, **more})
    return done.returncode, done.stdout, done.stderr.decode(errors="replace")


def check_usual(place):
    source, made = png(place / "plain.png"), place / "plain-smaller.png"
    before = source.read_bytes()
    code, told, said = run("-n", source)
    expect("-n tells", code == 0 and b"would become" in told and said == "")
    expect("and writes nothing", os.listdir(place) == ["plain.png"])
    code, told, said = run(source)
    expect("a picture is written beside", code == 0 and b"became" in told and said == "" and made.exists())
    expect("smaller", made.stat().st_size < len(before) and source.read_bytes() == before)
    expect("with the same pixels", pixels_of(made) == pixels_of(source))
    code, told, said = run(source)
    expect("but not over another file", code == 1 and "-f" in said)
    expect("which -n says too", run("-n", source)[0] == 1)
    made.write_bytes(b"other")
    expect("unless asked to", run("-f", source)[0] == 0 and pixels_of(made) == pixels_of(source))
    expect("a small one is left alone", run(made)[0] == 0 and not (place / "plain-smaller-smaller.png").exists())
    source.chmod(0o640)
    link = place / "link.png"
    link.symlink_to("plain.png")
    expect("-i replaces a picture", run("-i", link)[0] == 0 and source.read_bytes() == made.read_bytes())
    expect("behind its link and with its rights", link.is_symlink() and stat.S_IMODE(source.stat().st_mode) == 0o640)
    number = source.stat().st_ino
    expect("once", run("-i", source)[0] == 0 and source.stat().st_ino == number)
    expect("nothing is left behind", sorted(os.listdir(place)) == ["link.png", "plain-smaller.png", "plain.png"])


def check_read_often(place):
    source = png(place / "often.png", pixels=bytes((i * i // 700 + i % 7 * 9) % 256 for i in range(WIDTH * HEIGHT * 3)))
    quick, small = place / "quick.png", place / "small.png"
    expect("-r is taken", run("-o", quick, source)[0] == 0 and run("-r", "-o", small, source)[0] == 0)
    expect("and gives a smaller file", small.stat().st_size < quick.stat().st_size)
    expect("with the same pixels too", pixels_of(small) == pixels_of(source))
    frames = moving(place / "moving.png", [(7, 1, 10), (9, 1, 10)])
    code, told, _ = run("-r", "-i", frames)
    expect("also of an animation", code == 0 and b"became" in told)


def check_chunks(place):
    """Chunks beside the pixels are kept, named as dropped, or keep the file from being changed."""
    profile = (b"iCCP", b"some\0\0" + zlib.compress(b"p" * 500))
    colours = [
        profile,
        (b"sRGB", b"\0"),
        (b"gAMA", struct.pack(">I", 45455)),
        (b"cICP", bytes((9, 16, 0, 1))),
        (b"cHRM", bytes(32)),
        (b"mDCV", bytes(24)),
        (b"cLLI", bytes(8)),
    ]
    notes = [(b"pHYs", bytes(9)), (b"tEXt", b"Title\0one"), (b"eXIf", b"II*\0" + bytes(9)), (b"zzZz", b"unknown")]
    behind = [(b"tEXt", b"Title\0two"), (b"tIME", bytes(7)), (b"iTXt", b"more")]
    lost = [(b"abCD", b"tied to the pixels")]
    made = place / "made.png"
    photo = bytes((x * 2 + y * c) % 256 for y in range(HEIGHT) for x in range(WIDTH) for c in range(3))
    for name, pixels in (("few colours", None), ("many colours", photo)):
        source = png(place / "source.png", *colours, *lost, *notes, behind=behind, pixels=pixels)
        code, told, said = run("-f", "-o", made, source)
        parts = [p for p in parts_of(made) if p[0] not in (b"IHDR", b"PLTE", b"tRNS", b"piEC", b"IEND")]
        at = parts.index(next(p for p in parts if p[0] == b"IDAT"))
        expect(
            f"{name}: all that may be copied is",
            code == 0 and parts[:at] == colours + notes and [p for p in parts[at:] if p[0] != b"IDAT"] == behind,
        )
        expect(f"{name}: what is dropped is named", told.endswith(b"without abCD\n") and said == "")
        expect(f"{name}: the pixels are the same", pixels_of(made) == pixels_of(source))
    two = b"".join((b"\xc8\x0a\x1e", b"\x0a\xc8\x5a")[i * i % 7 % 2] for i in range(WIDTH * HEIGHT))
    run("-f", "-o", made, png(place / "few.png", *colours, pixels=two))
    order = [k for k, _ in parts_of(made)]
    expect("colours stand before the table", order.index(b"PLTE") > order.index(b"cLLI"))
    samples = [(b"sBIT", b"\5\6\5"), (b"bKGD", bytes(6))]
    run("-f", "-o", made, png(place / "bits.png", *samples, pixels=photo))
    expect("samples that still fit are kept", [p for p in parts_of(made) if p[0] in (b"sBIT", b"bKGD")] == samples)
    told = run("-f", "-o", made, png(place / "bits.png", *samples, pixels=two))[1]
    expect("and dropped otherwise", b"without sBIT, bKGD" in told and b"sBIT" not in dict(parts_of(made)))
    source = png(place / "late.png", (b"gAMA", struct.pack(">I", 45455)), behind=[(b"cICP", bytes((12, 13, 0, 1)))])
    told = run("-f", "-o", made, source)[1]
    expect("colours behind the pixels mean nothing", b"without cICP" in told and b"cICP" not in dict(parts_of(made)))
    grey = bytes(i // 9 % 200 for i in range(WIDTH * HEIGHT) for _ in range(3))
    sound = png(place / "sound.png", (b"tEXt", b"a\0b")).read_bytes()
    alone = {
        "a profile that would not fit": png(place / "a1.png", profile, pixels=grey).read_bytes(),
        "a damaged note": sound.replace(b"a\0b", b"a\0c"),
        "something behind the end": sound + b"more",
    }
    for what, data in alone.items():
        path = place / "alone.png"
        path.write_bytes(data)
        code, told, said = run("-i", path)
        expect(f"{what} is left alone", code == 0 and b"left alone" in told and path.read_bytes() == data)
        code = run("-f", "-o", made, path)[0]
        expect(f"{what} is copied to another place", code == 0 and made.read_bytes() == data)


def check_profiles(place):
    """A profile keeps its picture from being written as another kind."""
    grey = bytes(i // 9 % 200 for i in range(WIDTH * HEIGHT) for _ in range(3))
    made = place / "made.png"
    for space, form, wanted in (
        (b"RGB ", {"pixels": grey}, (2, 3)),
        (b"GRAY", {"kind": 0}, (0, 4)),
        (b"GRAY", {"kind": 4}, (0, 4)),
        (b"RGB ", {"kind": 6}, (2, 3, 6)),
    ):
        icc = (b"iCCP", b"some\0\0" + zlib.compress(profile_for(space)))
        source = png(place / "source.png", icc, **form)
        code, told, _ = run("-f", "-o", made, source)
        chunks = dict(parts_of(made))
        expect(
            f"a profile for {space} is kept with {form.get('kind')}",
            code == 0
            and b"became" in told
            and [c for c in parts_of(made) if c[0] == b"iCCP"] == [icc]
            and chunks[b"IHDR"][9] in wanted,
        )


def check_many_losses(place):
    names = [bytes((97 + i, 98, 67, 68)) for i in range(26)]
    code, told, _ = run(png(place / "many.png", *((n, b"") for n in names)))
    expect("a long list says that it is cut", code == 0 and told.endswith(b" and more\n"))


def check_deep(place):
    made = place / "made.png"
    for kind in (0, 2, 4, 6):
        stride = WIDTH * SAMPLES[kind] * 2
        source = png(
            place / "deep.png",
            kind=kind,
            depth=16,
            pixels=bytes((i // 48 * 7 + i % 8 * 31) % 256 for i in range(stride * HEIGHT)),
        )
        code, told, _ = run("-f", "-o", made, source)
        expect(
            f"16 bits of kind {kind} become smaller", code == 0 and b"became" in told and raw_of(made) == raw_of(source)
        )
    twice = bytes(i // 2 // 9 * 7 % 256 for i in range(WIDTH * 6 * HEIGHT))
    run("-f", "-o", made, png(place / "deep.png", (b"sBIT", b"\x08" * 3), depth=16, pixels=twice))
    expect("16 bits that say no more than 8 become those", dict(parts_of(made))[b"IHDR"][8] <= 8)


def check_moving(place):
    source, made = place / "moving.png", place / "made.png"
    moving(
        source,
        [(7, 100, 1000), (7, 50, 1000), (9, 1, 10), (30, 2, 0)],
        (b"pHYs", bytes(9)),
        (b"gAMA", bytes((0, 0, 9, 9))),
    )
    code, told, said = run("-f", "-o", made, source)
    parts = parts_of(made)
    times = [d[20] * 256 + d[21] for k, d in parts if k == b"fcTL"]
    each = [d[22] * 256 + d[23] for k, d in parts if k == b"fcTL"]
    expect("an animation becomes smaller", code == 0 and b"became" in told and b"without" not in told and said == "")
    expect(
        "with its times and loops",
        [t * 1000 // e for t, e in zip(times, each)] == [150, 100, 20]
        and dict(parts)[b"acTL"] == struct.pack(">II", 3, 3),
    )
    expect(
        "and its notes",
        dict(parts).get(b"pHYs") == bytes(9) and b"gAMA" in dict(parts) and parts[-2] == (b"tEXt", b"a\0end"),
    )
    code, told, _ = run("-f", "-o", made, moving(source, [(7, 1, 30), (9, 1, 30)]))
    expect("rounded times are told", code == 0 and b"without parts of milliseconds" in told)
    for what, file in (
        ("a still picture beside it", moving(source, [(7, 1, 10), (9, 1, 10)], still=200)),
        ("16 bits in it", moving(place / "deep.png", [(7, 1, 10), (9, 1, 10)], depth=16)),
        ("short frames that are alike", moving(place / "short.png", [(7, 1, 100), (7, 1, 100), (9, 1, 10)])),
    ):
        before = file.read_bytes()
        code, told, _ = run("-i", file)
        expect(
            f"an animation with {what} is left alone",
            code == 0 and b"left alone" in told and file.read_bytes() == before,
        )
    data = moving(source, [(7, 1, 10), (9, 1, 10)]).read_bytes()
    source.write_bytes(data.replace(*(chunk(b"acTL", struct.pack(">II", n, 3)) for n in (2, 0))))
    code, told, _ = run("-f", "-o", made, source)
    expect("one of no frames is a picture", code == 0 and told.endswith(b"without acTL, fcTL, fdAT\n"))
    whole = moving(source, [(7, 1, 10), (9, 1, 10), (11, 1, 10)]).read_bytes()
    source.write_bytes(whole[: -len(whole) // 4])
    expect(
        "one that is cut off is refused", run("-i", source)[0] == 1 and source.read_bytes() == whole[: -len(whole) // 4]
    )


def check_all_kinds(place):
    table = (b"PLTE", bytes(range(48)))
    cases = [
        (0, 1, []),
        (0, 2, []),
        (0, 4, []),
        (0, 8, []),
        (0, 8, [(b"tRNS", b"\0\7")]),
        (2, 8, []),
        (4, 8, []),
        (2, 8, [(b"tRNS", b"\0\7\0\7\0\7")]),
        (3, 4, [table]),
        (3, 4, [table, (b"tRNS", b"\0\7\x80")]),
        (6, 8, []),
    ]
    for kind, depth, chunks in cases:
        stride = (WIDTH * SAMPLES[kind] * depth + 7) // 8
        pixels = bytes((i // 9 * 7 + i % 3 * 40) % 256 for i in range(stride * HEIGHT))
        source = (
            png(place / "kind.png", *chunks, kind=kind, depth=depth, pixels=pixels)
            if depth == 8 or WIDTH * depth % 8 == 0
            else None
        )
        if source is None:
            continue
        made = place / "kind-smaller.png"
        code = run("-f", source)[0]
        same = pixels_of(made) == pixels_of(source)
        expect(f"kind {kind} with {depth} bits becomes smaller", code == 0 and same)


def check_damage(place):
    data = png(place / "whole.png", pixels=bytes(i % 251 for i in range(WIDTH * HEIGHT * 3))).read_bytes()
    broken = {
        "cut": data[: len(data) // 2],
        "empty": b"",
        "text": b"not a picture",
        "head": data[:20],
        "signature": data[:8],
        "end": data[:-12],
        "bit": data[:9000] + bytes((data[9000] ^ 1,)) + data[9001:],
        "huge": data[:16]
        + b"\x7f\xff\xff\xff" * 2
        + data[24:29]
        + struct.pack(">I", zlib.crc32(b"IHDR" + b"\x7f\xff\xff\xff" * 2 + data[24:29]))
        + data[33:],
    }
    for name, content in broken.items():
        path = place / f"{name}.png"
        path.write_bytes(content)
        code, told, said = run("-i", path)
        expect(
            f"a file that is broken ({name}) is refused",
            path.read_bytes() == content and ((code == 1 and f"{name}.png: " in said) or b"left alone" in told),
        )
    good = png(place / "good.png")
    code, told, said = run("-j", "3", "-i", place / "cut.png", good, place / "none.png", place)
    expect("others go on", code == 1 and b"good.png" in told and len(said.splitlines()) == 3)
    expect("nothing is left behind", not [n for n in os.listdir(place) if n.startswith(".")])


def check_places(place):
    folder, other = place / "to", place / "from"
    folder.mkdir()
    other.mkdir()
    names = [f"{i}.png" for i in range(20)]
    for i, name in enumerate(names):
        png(other / name, pixels=bytes((j // 9 * i) % 256 for j in range(WIDTH * HEIGHT * 3)))
    many = [other / n for n in names]
    code, told, _ = run("-j", "4", "-o", folder, *many)
    lines = told.decode().splitlines()
    expect("a folder takes many", code == 0 and sorted(os.listdir(folder)) == sorted(names))
    expect("told in order and summed up", [line.split(":")[0] for line in lines] == [*map(str, many), "all"])
    alone = [subprocess.run([TOOL, "-j", "1", "-o", "-", n], capture_output=True, check=True).stdout for n in many]
    expect("the files are those of one thread", alone == [(folder / n).read_bytes() for n in names])
    twin = png(place / "1.png")
    expect("two of a name are refused", run("-f", "-o", folder, twin, other / "1.png")[0] == 2)
    expect(
        "a source is no place",
        run("-f", "-o", twin, twin)[0] == 2 and run("-f", "-o", f"{place}/./1.png", twin)[0] == 1,
    )
    if os.geteuid() != 0:
        folder.chmod(0o500)
        before = (folder / "2.png").read_bytes()
        code, _, said = run("-o", folder / "new.png", twin)
        expect("a folder without rights is told", code == 1 and "cannot be written" in said)
        (folder / "2.png").chmod(0o400)
        folder.chmod(0o700)
        code, _, said = run("-f", "-o", folder / "2.png", twin)
        expect(
            "and so is a file", code == 1 and "cannot be written" in said and (folder / "2.png").read_bytes() == before
        )
        twin.chmod(0)
        expect("or one that cannot be read", run(twin)[0] == 1)
        twin.chmod(0o600)

    def little_room():
        signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
        resource.setrlimit(resource.RLIMIT_FSIZE, (200, 200))

    before = twin.read_bytes()
    code, _, said = run("-i", twin, preexec_fn=little_room)
    expect("a full disk leaves the picture", code == 1 and "cannot be written" in said and twin.read_bytes() == before)
    expect("nothing is left behind", not [n for n in os.listdir(place) if n.startswith(".")])


def check_names(place):
    names = [
        "with space.png",
        "-i.png",
        "two\nlines.png",
        "\x1b[31mred.png",
        "ünï.png",
        "'quote\".png",
        "no ending",
        "BIG.PNG",
        ".png",
        "a" * 240 + ".png",
        b"\xff\xfe.png",
    ]
    for name in names:
        try:
            png(pathlib.Path(os.fsdecode(os.fsencode(place) + b"/" + os.fsencode(name))))
        except OSError:  # some systems do not take all of them
            continue
        code, told, said = run("-i", "--", name, cwd=place)
        expect(
            f"{name!r} is a name", code == 0 and b"became" in told and told.count(b"\n") == 1 and b"\x1b" not in told
        )
    expect("the ending is found", run("-f", "BIG.PNG", cwd=place)[0] == 0)
    source = png(place / "in.png")
    with open(source, "rb") as start:
        code, out, said = run("-o", "-", "-", stdin=start)
    expect(
        "streams are files",
        code == 0 and said == "" and out.startswith(b"\x89PNG") and len(out) < source.stat().st_size,
    )
    with open(source, "rb") as start:
        code, told, _ = run("-o", place / "out.png", "-", stdin=start)
    expect("one at a time too", code == 0 and (place / "out.png").read_bytes() == out)
    with open("/dev/full", "wb") if os.path.exists("/dev/full") else open(os.devnull, "rb") as end:
        expect("a stream that is full is told", run("-o", "-", source, stdout=end)[0] == 1)
    for args in (
        (),
        ("-x", source),
        ("-j", "many", source),
        ("-i", "-o", place, source),
        ("-o",),
        ("-",),
        ("-i", "-"),
        ("-o", place / "one.png", source, source),
    ):
        code, _, said = run(*args)
        expect(f"{args} is a wrong call", code == 2 and said != "")
    expect("--help helps", run("--help")[0] == 0 and run("--help")[1].startswith(b"usage"))


for check in (
    check_usual,
    check_read_often,
    check_chunks,
    check_profiles,
    check_deep,
    check_many_losses,
    check_moving,
    check_all_kinds,
    check_damage,
    check_places,
    check_names,
):
    with tempfile.TemporaryDirectory() as made_folder:
        check(pathlib.Path(made_folder))
print("\n".join(mistakes) if mistakes else "the tool does what it should")
sys.exit(1 if mistakes else 0)
