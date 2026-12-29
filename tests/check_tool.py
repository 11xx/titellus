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
import time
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


def png(path, *extra, pixels=None, kind=2, depth=8):
    """A picture with these chunks before its pixels, of RGB unless its kind is another one."""
    stride = WIDTH * {0: 1, 2: 3, 4: 2, 6: 4}[kind] * depth // 8
    pixels = pixels or bytes(i * 7 % 256 for i in range(stride * HEIGHT))
    rows = b"".join(b"\0" + pixels[y * stride:(y + 1) * stride] for y in range(HEIGHT))
    head = struct.pack(">IIBBBBB", WIDTH, HEIGHT, depth, kind, 0, 0, 0)
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", head) + b"".join(chunk(*e) for e in extra)
                     + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))
    return path


def pixels_of(path):
    """The pixels of a picture that libpng wrote, with its filters undone, and its chunks by their names."""
    data, at, chunks = path.read_bytes(), 8, {}
    while at < len(data):
        size, kind = struct.unpack(">I4s", data[at:at + 8])
        chunks[kind] = chunks.get(kind, b"") + data[at + 8:at + 8 + size]
        at += size + 12
    step = {0: 1, 2: 3, 4: 2, 6: 4}[chunks[b"IHDR"][9]] * chunks[b"IHDR"][8] // 8
    raw, stride, before, out = zlib.decompress(chunks[b"IDAT"]), WIDTH * step, bytes(WIDTH * step), b""
    for y in range(HEIGHT):
        way, row = raw[y * (stride + 1)], bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for x in range(stride):
            left, up, corner = row[x - step] if x >= step else 0, before[x], before[x - step] if x >= step else 0
            guess = left + up - corner
            nearest = min((abs(guess - left), 0, left), (abs(guess - up), 1, up), (abs(guess - corner), 2, corner))[2]
            row[x] = (row[x] + (0, left, up, (left + up) // 2, nearest)[way]) % 256
        before = bytes(row)
        out += before
    return out, chunks


def run(*args, **more):
    done = subprocess.run([TOOL, *map(str, args)], stderr=subprocess.PIPE, text=True, check=False,
                          **{"stdout": subprocess.PIPE, **more})
    return done.returncode, done.stdout, done.stderr


def check_round_trip(place):
    source, file, back = png(place / "plain.png"), place / "plain.jxl", place / "back.png"
    expect("a plain picture is written", run("write", "-j", 2, source, file) == (0, "", ""))
    expect("and read", run("read", file, back) == (0, "", ""))
    pixels, chunks = pixels_of(back)
    expect("with the same pixels", pixels == pixels_of(source)[0])
    expect("and marked as sRGB", b"sRGB" in chunks)
    expect("info names the size", run("info", file) == (0, f"{WIDTH}x{HEIGHT}\n", ""))


def check_recording(place):
    folder, file, back = place / "frames", place / "frames.jxl", place / "back"
    folder.mkdir()
    first = bytes(i * 7 % 256 for i in range(WIDTH * HEIGHT * 3))
    second = bytes(9) + first[9:]
    for name, pixels in (("a.png", first), ("b.png", first), ("c-5.png", second)):
        png(folder / name, pixels=pixels)
    expect("a folder is recorded", run("record", "-f", 30, folder, file) == (0, "", ""))
    expect("info knows a recording", run("info", file) == (0, f"{WIDTH}x{HEIGHT}, recording, 30 ticks in 1 s\n", ""))
    expect("and it is played", run("play", file, back) == (0, "", ""))
    names = sorted(p.name for p in back.iterdir())
    expect("with frames as long as they were", names == ["00000001-2.png", "00000002-5.png"])
    expect("and the same pixels", [pixels_of(back / n)[0] for n in names] == [first, second])
    expect("the frames give the same file again", run("record", "-f", 30, back, place / "again.jxl") == (0, "", "")
           and (place / "again.jxl").read_bytes() == file.read_bytes())
    expect("so does a list of them", run("record", "-f", 30, *(back / n for n in names), place / "list.jxl")
           == (0, "", "") and (place / "list.jxl").read_bytes() == file.read_bytes())
    code, _, said = run("read", file, place / "still.png")
    expect("a recording is no picture", code == 1 and said != "")
    code, _, said = run("play", png(place / "no.png"), place / "none")
    expect("and a picture no recording", code == 1 and said != "")
    grey, coloured = bytes(range(256)) * 5, bytes(i % 256 for i in range(1280) for _ in range(3))
    expect("grey and opaque pictures are recorded in colour", run(
        "record", png(place / "grey.png", pixels=grey[:WIDTH * HEIGHT], kind=0),
        png(place / "clear.png", pixels=bytes(v for g in grey[:WIDTH * HEIGHT] for v in (255 - g, g, 0, 255)), kind=6),
        place / "grey.jxl") == (0, "", "") and run("play", place / "grey.jxl", place / "grey") == (0, "", "")
        and pixels_of(place / "grey" / "00000001-1.png")[0] == coloured[:WIDTH * HEIGHT * 3])
    for what, picture in (("deep", png(place / "deep.png", depth=16)),
                          ("deep grey", png(place / "g16.png", kind=0, depth=16)),
                          ("clear", png(place / "alpha.png", kind=6)),
                          ("coloured", png(place / "p3.png", (b"cICP", bytes((12, 13, 0, 1)))))):
        code, _, said = run("record", picture, place / "refused.jxl")
        expect(f"a {what} picture is no frame", code == 1 and said != "" and not (place / "refused.jxl").exists())
    expect("other colours can be taken for sRGB",
           run("record", "-s", place / "p3.png", place / "p3.jxl") == (0, "", ""))
    expect("an empty folder is refused", run("record", place / "none", place / "none.jxl")[0] == 1)


def check_raw_recording(place):
    """Raw frames go into a recording through one pipe and come out of another, also at another rate."""
    size = WIDTH * HEIGHT * 4
    frames = [bytes((i * (n + 1) // 9 + c) % 251 if c < 3 else 0 for i in range(size // 4) for c in range(4))
              for n in range(3)]
    order = [0, 0, 1, 2, 2, 2]
    raw, file, back = place / "raw.bgr0", place / "raw.jxl", place / "back.bgr0"
    raw.write_bytes(b"".join(frames[n] for n in order) + b"cut")
    sizes = ("-v", f"{WIDTH}x{HEIGHT}")

    def play(*args):
        with open(back, "wb") as end:
            expect(f"{args} plays", run("play", *args, file, "-", stdout=end)[0] == 0)
        return back.read_bytes()

    def like(got, want):
        return len(got) == len(want) and all(got[c::4] == want[c::4] for c in range(3))

    with open(raw, "rb") as start:
        expect("raw frames are recorded", run("record", "-f", "20", *sizes, "-", file, stdin=start) == (0, "", ""))
    expect("with their rate", run("info", file)[1] == f"{WIDTH}x{HEIGHT}, recording, 20 ticks in 1 s\n")
    expect("each is given as often as it was there", like(play(), b"".join(frames[n] for n in order)))
    expect("twice at twice the rate", like(play("-f", "40"), b"".join(frames[n] * 2 for n in order)))
    expect("and every second one at half of it", like(play("-f", "10"), b"".join(frames[n] for n in order[::2])))
    begin = time.monotonic()
    play("-t")
    expect("-t takes the time that it shows", 0.25 <= time.monotonic() - begin)
    expect("without the fourth byte", play("-p", "rgb24")[:3] == frames[0][2::-1])
    back.write_bytes(b"".join(frames[n] for n in order))
    expect("a file will do for a pipe", run("record", "-f", "20", "-p", "bgr0", *sizes, back, place / "again.jxl")
           == (0, "", "") and (place / "again.jxl").read_bytes() == file.read_bytes())
    raw.write_bytes(b"cut")
    code, _, said = run("record", *sizes, raw, place / "nothing.jxl")
    expect("less than a frame is refused", code == 1 and said != "" and not (place / "nothing.jxl").exists())
    for args in (("record", "-p", "bgr0", raw, file), ("record", "-v", "3x", raw, file), ("play", "-t", file, "x"),
                 ("record", *sizes, "-p", "yuv", raw, file), ("record", *sizes, raw, raw, file),
                 ("play", *sizes, file, "-")):
        expect(f"{args} is a wrong call", run(*args)[0] == 2)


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
        "a code without a name": [(b"cICP", bytes((3, 13, 0, 1)))],
        "a code of video samples": [(b"cICP", bytes((9, 16, 0, 0)))],
        "a profile that is too long": [(b"iCCP", b"long\0\0" + zlib.compress(bytes(9_000_000)))],
        "a profile that is broken": [(b"iCCP", b"broken\0\0" + b"not packed")],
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


def make_profile(space):
    """As much of a colour profile as libpng asks for: a header, and the white point as its only part."""
    white = struct.pack(">III", 0xF6D6, 0x10000, 0xD32D)
    head = struct.pack(">I4sI4s4s4s12s4s28s12s48s", 164, b"none", 0x02100000, b"mntr", space, b"XYZ ", b"", b"acsp",
                       b"", white, b"")
    return head + struct.pack(">I4sII4sI", 1, b"wtpt", 144, 20, b"XYZ ", 0) + white


def check_kept(place):
    """Depth, grey and the names of colours come back as they were."""
    file, back = place / "kept.jxl", place / "kept.png"
    ten = b"".join(struct.pack(">H", (i * 7 % 1024 * 65535 + 511) // 1023) for i in range(WIDTH * HEIGHT * 3))
    cases = {
        "grey": ((), {"kind": 0}, ", grey"),
        "grey with alpha": ((), {"kind": 4}, ", grey, alpha"),
        "16 bits": ((), {"depth": 16}, ", 16 bits"),
        "16 bits with alpha": ((), {"kind": 6, "depth": 16}, ", alpha, 16 bits"),
        "16 bits of grey": ((), {"kind": 0, "depth": 16}, ", grey, 16 bits"),
        "10 bits": (((b"sBIT", b"\x0a" * 3),), {"depth": 16, "pixels": ten}, ", 10 bits"),
        "10 bits that are more": (((b"sBIT", b"\x0a" * 3),), {"depth": 16}, ", 16 bits"),
        "Display P3": (((b"cICP", bytes((12, 13, 0, 1))),), {},
                       ", other colours than sRGB (primaries 12, transfer 13)"),
        "a code beside a mark of sRGB": (((b"cICP", bytes((9, 16, 0, 1))), (b"sRGB", b"\0")), {"depth": 16},
                                         ", 16 bits, other colours than sRGB (primaries 9, transfer 16)"),
        "a profile": (((b"iCCP", b"some\0\0" + zlib.compress(make_profile(b"RGB "), 0)),), {}, ", a colour profile"),
        "a profile of grey": (((b"iCCP", b"some\0\0" + zlib.compress(make_profile(b"GRAY"), 0)),), {"kind": 0},
                              ", grey, a colour profile"),
    }
    for name, (chunks, form, told) in cases.items():
        source = png(place / "source.png", *chunks, **form)
        expect(f"{name} is written", run("write", source, file) == (0, "", ""))
        expect(f"{name} is told", run("info", file) == (0, f"{WIDTH}x{HEIGHT}{told}\n", ""))
        expect(f"{name} is read", run("read", file, back) == (0, "", ""))
        (pixels, found), (wanted, asked) = pixels_of(back), pixels_of(source)
        expect(f"{name} is the same", pixels == wanted and found[b"IHDR"] == asked[b"IHDR"])
        if b"iCCP" in asked and b"iCCP" in found:
            unpacked = [zlib.decompress(c[b"iCCP"].split(b"\0", 1)[1][1:]) for c in (found, asked)]
            expect(f"{name} stays to the byte", unpacked[0] == unpacked[1])
        expect(f"{name} has the same kind of name", (b"iCCP" in found) == (b"iCCP" in asked))
        expect(f"{name} has the same code", found.get(b"cICP") == asked.get(b"cICP"))
        expect(f"{name} is taken with -s", run("read", "-s", file, back) == (0, "", ""))
        expect(f"{name} is sRGB then", b"sRGB" in pixels_of(back)[1])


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
        check_recording(place)
        check_raw_recording(place)
        check_colours(place)
        check_kept(place)
        check_streams(place)
        check_old_files(place)
        check_troubles(place)
    for mistake in mistakes:
        print(f"not so: {mistake}", file=sys.stderr)
    sys.exit(1 if mistakes else 0)


if __name__ == "__main__":
    main()
