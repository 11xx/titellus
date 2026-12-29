#!/usr/bin/env python3
"""Checks what the command line tool keeps, what it refuses, and that it says so."""

import os
import pathlib
import resource
import signal
import struct
import subprocess
import sys
import tempfile
import zlib

TOOL = os.path.abspath(sys.argv[1])  # tests run it in other places
WIDTH, HEIGHT = 40, 30
SRGB_POINTS = (31270, 32900, 64000, 33000, 30000, 60000, 15000, 6000)
P3_POINTS = (31270, 32900, 68000, 32000, 26500, 69000, 15000, 6000)
mistakes = []


def expect(what, holds):
    if not holds:
        mistakes.append(what)


def chunk(kind, data):
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))


def png(path, *extra, pixels=None):
    """An RGB picture with these chunks before its pixels."""
    pixels = pixels or bytes(i * 7 % 256 for i in range(WIDTH * HEIGHT * 3))
    rows = b"".join(b"\0" + pixels[y * WIDTH * 3:(y + 1) * WIDTH * 3] for y in range(HEIGHT))
    head = struct.pack(">IIBBBBB", WIDTH, HEIGHT, 8, 2, 0, 0, 0)
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", head) + b"".join(chunk(*e) for e in extra)
                     + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))
    return path


def pixels_of(path):
    """The pixels of an RGB picture that libpng wrote, with its filters undone, and the names of its chunks."""
    data, at, names, packed = path.read_bytes(), 8, [], b""
    while at < len(data):
        size, kind = struct.unpack(">I4s", data[at:at + 8])
        names.append(kind)
        packed += data[at + 8:at + 8 + size] if kind == b"IDAT" else b""
        at += size + 12
    raw, stride, before, out = zlib.decompress(packed), WIDTH * 3, bytes(WIDTH * 3), b""
    for y in range(HEIGHT):
        way, row = raw[y * (stride + 1)], bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for x in range(stride):
            left, up, corner = row[x - 3] if x > 2 else 0, before[x], before[x - 3] if x > 2 else 0
            guess = left + up - corner
            nearest = min((abs(guess - left), 0, left), (abs(guess - up), 1, up), (abs(guess - corner), 2, corner))[2]
            row[x] = (row[x] + (0, left, up, (left + up) // 2, nearest)[way]) % 256
        before = bytes(row)
        out += before
    return out, names


def run(*args, **more):
    done = subprocess.run([TOOL, *map(str, args)], stderr=subprocess.PIPE, text=True, check=False,
                          **{"stdout": subprocess.PIPE, **more})
    return done.returncode, done.stdout, done.stderr


def check_round_trip(place):
    source, file, back = png(place / "plain.png"), place / "plain.jxl", place / "back.png"
    expect("a plain picture is written", run("write", "-j", 2, source, file) == (0, "", ""))
    expect("and read", run("read", file, back) == (0, "", ""))
    pixels, names = pixels_of(back)
    expect("with the same pixels", pixels == pixels_of(source)[0])
    expect("and marked as sRGB", b"sRGB" in names)
    expect("info names the size", run("info", file) == (0, f"{WIDTH}x{HEIGHT}\n", ""))


def check_colours(place):
    def points(values):
        return b"cHRM", struct.pack(">8I", *values)

    same = {
        "sRGB": [(b"sRGB", b"\0")],
        "the numbers of sRGB": [(b"gAMA", struct.pack(">I", 45455)), points(SRGB_POINTS)],
        "the code of sRGB": [(b"cICP", bytes((1, 13, 0, 1)))],
    }
    other = {
        "another gamma": [(b"gAMA", struct.pack(">I", 100000))],
        "other primaries": [(b"gAMA", struct.pack(">I", 45455)), points(P3_POINTS)],
        "the code of Display P3": [(b"cICP", bytes((12, 13, 0, 1)))],
        "a profile that is too long": [(b"iCCP", b"long\0\0" + zlib.compress(bytes(9_000_000)))],
        "a profile that is broken": [(b"iCCP", b"broken\0\0" + b"not packed")],
        "a code beside a mark of sRGB": [(b"cICP", bytes((9, 16, 0, 1))), (b"sRGB", b"\0")],
    }
    file = place / "colours.jxl"
    for name, chunks in same.items():
        expect(f"{name} is taken", run("write", png(place / "same.png", *chunks), file)[0] == 0)
    file.unlink()
    for name, chunks in other.items():
        status, _, said = run("write", png(place / "other.png", *chunks), file)
        expect(f"{name} is refused", status == 1 and "-s" in said and not file.exists())
        expect(f"{name} is taken with -s", run("write", "-s", place / "other.png", file) == (0, "", ""))
        file.unlink()


def name_colours(source):
    """A file of the library with Display P3 in the place of sRGB, which a single bit stands for in its header."""
    at = 16 + 1 + 11 + 3 + 11 + 2 + 3 + 1 + 2 + 1  # what comes before, for a small picture without alpha
    end = (at + 1 + 3 + 7) // 8  # three more bits, and then whole bytes
    bits = [source[i // 8] >> i % 8 & 1 for i in range(end * 8)]
    assert bits[at] == 1
    fields = ((0, 1), (0, 1), (0, 2), (1, 2), (2, 2), (9, 4), (0, 1), (2, 2), (11, 4), (1, 2))  # value and width
    named = [value >> i & 1 for value, width in fields for i in range(width)]
    bits = bits[:at] + named + bits[at + 1:at + 4]
    bits += [0] * (-len(bits) % 8)
    return bytes(sum(bits[i + k] << k for k in range(8)) for i in range(0, len(bits), 8)) + source[end:]


def check_other_files(place):
    """What a file says about its colours is told, and not lost."""
    ordinary, file, back = place / "plain.jxl", place / "p3.jxl", place / "p3.png"
    source = ordinary.read_bytes()
    expect("a plain file has no container", source[:2] == b"\xff\x0a")
    back.unlink(missing_ok=True)
    file.write_bytes(name_colours(source))
    expect("info tells other colours", "other colours than sRGB" in run("info", file)[1])
    status, _, said = run("read", file, back)
    expect("other colours are not read for sRGB", status == 1 and "-s" in said and not back.exists())
    expect("but with -s", run("read", "-s", file, back) == (0, "", ""))
    expect("with the same pixels", back.exists() and pixels_of(back)[0] == pixels_of(place / "plain.png")[0])


def check_streams(place):
    """The standard input and output stand for files, and a name may begin with a dash."""
    source, file, back = place / "plain.png", place / "piped.jxl", place / "piped.png"
    for args, given, got in ((("write", "-", "-"), source, file), (("read", "-", "-"), file, back)):
        with open(given, "rb") as start, open(got, "wb") as end:
            expect(f"{args} works", run(*args, stdin=start, stdout=end)[0] == 0)
    expect("a pipe gives the same file", file.read_bytes() == (place / "plain.jxl").read_bytes())
    expect("and the same pixels", pixels_of(back)[0] == pixels_of(source)[0])
    with open(file, "rb") as start:
        expect("info reads the standard input", run("info", "-", stdin=start) == (0, f"{WIDTH}x{HEIGHT}\n", ""))
    dashed = place / "-j"
    dashed.write_bytes(source.read_bytes())
    expect("behind -- all are files", run("write", "--", "-j", "-s", cwd=place)[0] == 0 and (place / "-s").exists())
    expect("help is no failure", run("--help")[0] == 0 and "usage" in run("--help")[1])


def check_old_files(place):
    """What was there before stays until the new file is complete."""
    def allow_little():
        signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
        resource.setrlimit(resource.RLIMIT_FSIZE, (64, 64))

    old = place / "old"
    old.mkdir()
    source, file = png(old / "a.png"), old / "a.jxl"
    file.write_bytes((place / "plain.jxl").read_bytes())
    (old / "hard.jxl").hardlink_to(file)
    (old / "soft.jxl").symlink_to(file)
    before = {path: path.read_bytes() for path in old.iterdir()}
    for args in (("write", source, source), ("write", source, file), ("write", source, old / "soft.jxl"),
                 ("read", file, file), ("read", file, old / "hard.jxl"), ("read", file, old / "new.png")):
        expect(f"{args[0]} without room fails", run(*args, preexec_fn=allow_little)[0] == 1)
    expect("and leaves all as it was", {path: path.read_bytes() for path in old.iterdir()} == before)
    file.chmod(0o600)
    expect("a file may take the place of its source", run("read", old / "soft.jxl", old / "soft.jxl")[0] == 0)
    expect("behind a link that stays", (old / "soft.jxl").is_symlink() and pixels_of(file)[0] == pixels_of(source)[0])
    expect("with the same rights", file.stat().st_mode & 0o777 == 0o600)
    file.chmod(0o400)
    expect("but not if nobody may write it", os.geteuid() == 0 or run("write", source, file)[0] == 1)


def check_troubles(place):
    broken, file = place / "broken.png", place / "none.jxl"
    broken.write_bytes((place / "plain.png").read_bytes()[:200])
    said = run("write", broken, file)
    expect("a broken picture is called so", said[0] == 1 and "sound" in said[2] and "disk" not in said[2])
    moving = png(place / "moving.png", (b"acTL", struct.pack(">II", 2, 0)))
    expect("an animated picture is refused", run("write", moving, file)[0] == 1)
    if pathlib.Path("/dev/full").exists():
        with open("/dev/full", "w", encoding="utf-8") as full:
            status, _, said = run("info", place / "plain.jxl", stdout=full)
        expect("info that nobody gets is a failure", status == 1 and "written" in said)
        status, _, said = run("read", place / "plain.jxl", "/dev/full")
        expect("a full disk is called so", status == 1 and "written" in said and "sound" not in said)
    for args in (["info", "-j", "2", "x"], ["read", "-j", "2,", "x", "y"], ["read", "-r", "1,2,3,4,", "x", "y"],
                 ["read", "-r", "1,2,3", "x", "y"], ["read", "-j"], ["write", "-r", "0,0,1,1", "x", "y"], []):
        expect(f"{args} is a wrong call", run(*args)[0] == 2)


def main():
    with tempfile.TemporaryDirectory() as directory:
        place = pathlib.Path(directory)
        check_round_trip(place)
        check_colours(place)
        check_other_files(place)
        check_streams(place)
        check_old_files(place)
        check_troubles(place)
    for mistake in mistakes:
        print(f"not so: {mistake}", file=sys.stderr)
    sys.exit(1 if mistakes else 0)


if __name__ == "__main__":
    main()
