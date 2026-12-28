#!/usr/bin/env python3
"""Checks that the bench and its summary notice what goes wrong, with a library that misbehaves on purpose."""

import fcntl
import glob
import os
import pathlib
import re
import signal
import struct
import subprocess
import sys
import tempfile
import time

HERE = pathlib.Path(__file__).resolve().parent
BENCH, ODD, CUT, THREADS = sys.argv[1:5]
CHECKED = ("libpng", "libspng", "fpng", "image-png", "pnjet", "zenpng", "mtpng", "pngenc", "rotulus", "libjxl",
           "fast-lossless", "zune", "jixel", "jxl-encoder", "jpxl", "titellus")
# Its reader has no way to ask for them.
NO_CHECKSUMS = ("fpng@", "fpng-")
# The caller waits while others work, so they may be as many as the entry may use.
WAITING = ("libjxl", "jxl-encoder", "jpxl")
# Threads that have done their work still live for a moment while others start.
LINGERING = ("zune", "jpxl")
# These may need more time than the count of threads gives.
SLOW = ("libjxl-e10", "jixel-slow", "jixel-extraslow", "jpxl-e9", "nbli-ga")
mistakes = []


def expect(what, want, got):
    if want != got:
        mistakes.append(f"{what}: {got!r} and not {want!r}")


def picture(path, width=40, height=30, channels=3, start=0):
    pixels = bytes((start + i * 7) % 256 for i in range(width * height * channels))
    path.write_bytes(b"TPIC" + struct.pack("<3I", width, height, channels) + pixels)
    return path


class Place:
    """A cache of its own, so the checks neither wait for another bench nor touch the results that it kept."""

    def __init__(self, directory):
        self.path = pathlib.Path(directory)
        (self.path / "titellus").mkdir()
        self.log = self.path / "log"
        self.out = self.path / "out.tsv"

    def start(self, *args, odd=""):
        self.log.write_text("")
        env = dict(os.environ, XDG_CACHE_HOME=str(self.path), ODD=odd, ODD_LOG=str(self.log))
        return subprocess.Popen([BENCH, *map(str, args)], env=env, text=True, stdout=subprocess.PIPE,
                                stderr=subprocess.PIPE)

    def run(self, *args, odd=""):
        job = self.start(*args, odd=odd)
        out, err = job.communicate(timeout=60)
        return job.returncode, out, err

    def rows(self, *args, odd="", ends=0):
        code, _, err = self.run("-o", self.out, *args, odd=odd)
        expect(f"exit of {odd or args}", ends, code)
        lines = [line.split("\t") for line in self.out.read_text().splitlines() if not line.startswith("#")]
        return [dict(zip(lines[0], line)) for line in lines[1:]]


def check_library(place, raw):
    library = ("-L", f"odd={ODD}", "-x", "*", raw)

    def seen(*args, odd="", ends=0):
        return [(row["status"], int(row["rounds"])) for row in place.rows(*args, *library, odd=odd, ends=ends)]

    expect("a right library", [("ok", 3)] * 2, seen("-r", 3))
    expect("pixels that go wrong later", [("wrong-pixels", 0)] * 2, seen("-r", 3, odd="wrong-later", ends=1))
    expect("a writer that changes the picture", [("crashed", 0)] * 2, seen("-r", 1, odd="changes-input", ends=1))
    expect("slow loading", [("ok", 1)] * 2, seen("-r", 1, "-t", 0.1, odd="slow-loading"))
    expect("slow writing", [("too-slow", 0)] * 2, seen("-r", 1, "-t", 0.05, odd="slow-writing"))
    expect("long rounds beyond the others", [("ok", 2)] * 2, seen("-r", 1, "-R", 2, odd="long-writing"))
    seen("-r", 4)
    order = place.log.read_text().split()
    expect("order of two entries", ["1", "8", "1", "8", "8", "1", "1", "8", "8", "1"], order)


def check_lock(place, raw):
    env = dict(os.environ, XDG_CACHE_HOME=str(place.path))
    run = [BENCH, "-e", "qoi", "-r", "1", raw]
    try:
        done = subprocess.run(["flock", place.path / "titellus/bench.lock", *run], env=env, capture_output=True, timeout=20)
        expect("exit under a lock of its own", 0, done.returncode)
    except subprocess.TimeoutExpired:
        mistakes.append("the bench waits for the lock that its own caller holds")
    with open(place.path / "titellus/bench.lock") as idle, open(place.path / "titellus/bench.lock") as held:
        fcntl.flock(held, fcntl.LOCK_EX)
        far = fcntl.fcntl(held, fcntl.F_DUPFD, 300)
        for passed, want in (((idle.fileno(), far), 0), ((idle.fileno(),), "waits")):
            try:
                got = subprocess.run(run, env=env, capture_output=True, timeout=5, pass_fds=passed).returncode
            except subprocess.TimeoutExpired:
                got = "waits"
            expect(f"a lock among {len(passed)} inherited files", want, got)
        os.close(far)


def left_behind():
    return set(glob.glob("/dev/shm/titellus-bench-*/turn"))


def check_files(place, raw):
    args = ("-L", f"odd={ODD}", "-x", "*", "-r", 1, "-t", 0.05, raw)
    before = left_behind()
    place.rows(*args, odd="files")
    expect("files after a time limit", set(), left_behind() - before)
    for how in (signal.SIGTERM, signal.SIGKILL):
        job = place.start(*args[:-2], 30, raw, odd="files")
        end = time.monotonic() + 10
        while not (mine := [path for path in left_behind() - before if os.path.exists(f"{path}/spill")]):
            if time.monotonic() > end:
                break
            time.sleep(0.01)
        expect(f"files before {how.name}", 1, len(mine))
        job.send_signal(how)
        job.communicate()
        while any(map(os.path.exists, mine)) and time.monotonic() < end:
            time.sleep(0.01)
        expect(f"files after {how.name}", [], [path for path in mine if os.path.exists(path)])


def check_ends(place, raw):
    empty = place.path / "empty.lst"
    empty.write_text("")
    expect("exit without entries", 2, place.run("-e", "nonexistent", raw)[0])
    expect("exit with an empty list", 1, place.run("-e", "qoi", "-r", 1, "-l", empty, "-o", place.out, raw)[0])
    expect("results that tell of an empty list", True, "# missing 1 " in place.out.read_text())
    expect("exit with a directory as list", 1, place.run("-e", "qoi", "-l", place.path)[0])
    expect("exit with a full disk", 1, place.run("-e", "qoi", "-r", 1, "-o", "/dev/full", raw)[0])
    expect("exit with a long list of names", 0, place.run("-r", 1, "-e", "none," * 1000 + "qoi", raw)[0])
    many = [arg for i in range(130) for arg in ("-L", f"l{i}={ODD}")]
    expect("exit with too many entries", 2, place.run(*many, raw)[0])


def check_kept(place, raw):
    def once(*args):
        row, = place.rows("-e", "webp-z9@1", *args, raw)
        return row["status"], row["kept"]

    expect("a slow entry", ("ok", "0"), once())
    expect("the same again", ("ok", "1"), once())
    expect("a limit it breaks", ("too-slow", "0"), once("-t", 0.0001))
    expect("another limit of memory", ("ok", "0"), once("-m", 7))
    expect("a limit of memory that differs by one byte", ("ok", "0"), once("-m", 7.000000001))
    expect("the first conditions again", ("ok", "1"), once())
    expect("a limit far below a microsecond", ("too-slow", "0"), once("-m", 6, "-t", 4e-8))
    expect("the same short limit again", ("too-slow", "1"), once("-m", 6, "-t", 4e-8))

    kept = place.path / "titellus/kept.tsv"
    before = kept.read_text()
    one = next(line.split("\t") for line in before.splitlines() if line.split("\t")[7] == "0")
    kept.write_text(before + "\t".join(one[:7] + ["1"] + one[8:]) + "\n")
    expect("a result before a later failure", "0", once()[1])
    kept.write_text(before)

    # Name, version, revision, reader, threads, memory, picture, status, limit, bytes, four times, load.
    lines = [line.split("\t") for line in kept.read_text().splitlines()]
    expect("fields of a kept result", {15}, set(map(len, lines)))
    kept.write_text("".join("\t".join(line[:14] + ["77.25"]) + "\n" for line in lines))
    row, = place.rows("-e", "webp-z9@1", raw)
    expect("the load of a kept result", ("1", "77.25"), (row["kept"], row["load"]))
    kept.write_text("".join("\t".join(line[:3] + ["another"] + line[4:]) + "\n" for line in lines))
    expect("a result of another reader", ("ok", "0"), once())


def check_versions(place):
    """The version of titellus changes with its sources, and a file is read by a library that has a version too."""
    source = place.path / "source"
    for name, text in {"VERSION": "1", "include/titellus.h": "", "src/write.c": "", "src/more.h": ""}.items():
        (source / name).parent.mkdir(parents=True, exist_ok=True)
        (source / name).write_text(text)
    env = {name: value for name, value in os.environ.items() if name not in ("MAKEFLAGS", "MAKEOVERRIDES")}

    def version():
        return subprocess.run(["make", "-s", "-C", HERE.parent, "titellus-version", f"TITELLUS_SRC={source}"],
                              env=env, capture_output=True, text=True).stdout.strip()

    seen = [version()]
    for name in ("src/write.c", "src/more.h", "include/titellus.h"):
        (source / name).write_text("/* changed */")
        seen.append(version())
    expect("versions of four states of the sources", 4, len(set(seen)))
    expect("start of these versions", {"1+"}, {text[:2] for text in seen})
    expect("version of unchanged sources", seen[-1], version())
    outer = ["git", "-C", place.path, "-c", "user.name=check", "-c", "user.email=check@localhost"]
    subprocess.run([*outer, "init", "-q"], check=True)
    subprocess.run([*outer, "commit", "-q", "--allow-empty", "--no-gpg-sign", "-m", "outer"], check=True)
    expect("version of an export inside another repository", seen[-1], version())
    raw = picture(place.path / "readers.raw")
    readers = {row["codec"]: row["reader"] for row in place.rows("-r", 1, "-e", "jixel-fast,mtpng-1,qoi", raw)}
    expect("readers", ["libjxl", "libspng", "own"], [readers[name].split("-")[0] for name in
                                                      ("jixel-fast", "mtpng-1", "qoi")])


def check_edges(place):
    raws = [picture(place.path / "wide.raw", 262144, 1, 4), picture(place.path / "tiny.raw", 1, 1, 4)]
    noise = place.path / "noise.raw"
    picture(noise, 128, 97)
    state, pixels = 1, bytearray()
    for _ in range(128 * 97 * 3):
        state = state * 6364136223846793005 % 2**64 + 1442695040888963407 & 2**64 - 1
        pixels.append(state >> 56)
    noise.write_bytes(noise.read_bytes()[:16] + pixels)
    for row in place.rows("-r", 1, "-e", "pngenc-*,charls*,rotulus*,openjph,webp-z0,l1c-0,palic,qoi,phf*",
                          *raws, noise):
        if row["status"] not in ("ok", "unsupported"):
            mistakes.append(f"{row['codec']}@{row['threads']} on {row['picture']}: {row['status']}")


def check_names(place):
    """Lines that begin with # are comments, so no picture may have such a name."""
    for name in ("#one.raw", "o\tne.raw", "o\nne.raw"):
        raw = picture(place.path / name)
        code, out, err = place.run("-r", 1, "-e", "qoi", raw)
        rows = [line for line in out.splitlines() if not line.startswith(("# ", "picture\t"))]
        expect(f"a picture called {name!r}", (1, [], True), (code, rows, "begins with #" in err))


def names_of(place):
    return [line.split("\t")[0] for line in place.run("--names")[1].splitlines()]


def check_cut_files(place):
    """A file of PNG or JPEG XL that lacks its end is wrong, even when its pixels are there."""
    done = subprocess.run([CUT, place.path], capture_output=True, text=True, timeout=60)
    lines = [line.split("\t") for line in done.stdout.splitlines()]
    expect("exit of the damaged files", 0, done.returncode)
    expect("entries that read damaged files", names_of(place), [line[0] for line in lines])
    for entry, whole, byte, chunk, crc, adler in lines:
        if not whole.startswith("right"):
            mistakes.append(f"{entry} cannot read its own file")
        if entry.startswith(CHECKED) and (byte, chunk) != ("refused", "refused"):
            mistakes.append(f"{entry} reads files without their end: {byte}, {chunk}")
        # pngenc ends its stream with an empty block, where libspng stops before it compares the Adler-32 it has.
        if entry.startswith("pngenc"):
            adler = "refused"
        if not entry.startswith(NO_CHECKSUMS) and {crc, adler} - {"refused", "absent"}:
            mistakes.append(f"{entry} reads files with a wrong checksum: {crc}, {adler}")
        if entry.startswith("zenpng") and whole != "right 3":
            mistakes.append(f"{entry} reads RGB as {whole}")


def check_threads(place):
    done = subprocess.run([THREADS, place.path], capture_output=True, text=True, timeout=120)
    lines = [line.split("\t") for line in done.stdout.splitlines()]
    expect("exit of the count of threads", 0, done.returncode)
    names = set(names_of(place))
    expect("entries whose threads were not counted", set(), names - {line[0] for line in lines})
    slow = {line[0] for line in lines if line[1:] == ["slow"]}
    expect("entries too slow to be counted", set(), {entry for entry in slow if not entry.startswith(SLOW)})
    lines = [line for line in lines if line[0] not in slow]
    for entry, writers, writing, readers, reading in lines:
        is_jxl = entry.startswith(CHECKED[CHECKED.index("libjxl"):]) and not entry.startswith("titellus")
        spare = 0 if entry.startswith(WAITING) else 1
        if not entry.startswith(LINGERING) and int(writing) > max(int(writers) - spare, 0 if spare else 1):
            mistakes.append(f"{entry} writes with {writing} threads beside the caller and may use {writers}")
        spare = 0 if is_jxl or entry.startswith("rotulus-jxl") else 1
        if int(reading) > (int(readers) - spare if int(readers) > 1 else 0):
            mistakes.append(f"{entry} reads with {reading} threads beside the caller and may use {readers}")


def summary(place, rows, *args, front=("# start",), back=("# end",)):
    names = ("picture class width height channels hash codec version revision threads write_threads read_threads reader status "
             "rounds kept bytes write write_q1 write_q3 write_cpu write_cpu_q1 write_cpu_q3 read read_q1 read_q3 "
             "read_cpu read_cpu_q1 read_cpu_q3 load").split()
    plain = dict.fromkeys(names, "1") | {"status": "ok", "class": "a", "version": "1"}
    table = place.path / "table.tsv"
    lines = ["\t".join(names)] + ["\t".join(str((plain | row)[name]) for name in names) for row in rows]
    table.write_text("\n".join([*front, *lines, *back]) + "\n")
    done = subprocess.run([sys.executable, HERE.parent / "summary.py", table, *args], capture_output=True, text=True)
    return done.returncode, done.stdout + done.stderr


def check_summary(place):
    claim = "it is faster and smaller than"

    def row(codec, name="p", size=10, time=10, **more):
        return {"codec": codec, "picture": name, "bytes": size, "write": time, **more}

    def says(what, rows, *args, claims=False, has=()):
        code, text = summary(place, rows, "--codec", "me@1", *args)
        expect(f"exit of the summary, {what}", 0, code)
        expect(f"claim of the summary, {what}", claims, claim in text)
        for part in has:
            if part not in text:
                mistakes.append(f"summary, {what}: does not say {part!r}")

    says("a clear win", [row("me", size=1, time=1), row("other")], claims=True)
    says("both crashed", [row("me", status="crashed"), row("other", status="crashed")])
    says("own failure", [row("me", status="wrong-pixels"), row("other")])
    says("rival without a result", [row("me", size=1, time=1), row("other", status="failed")], has=["other@1"])
    says("rival without a row", [row("me", size=1, time=1), row("me", "q", 1, 1), row("other")], has=["1/2"])
    says("a tie", [row("me"), row("other")], has=["as fast, as small"])
    parts = [row(codec, name, time=time) for codec, times in (("me", (0.1, 0.2)), ("other", (0.15, 0.15)))
             for name, time in zip("pq", times)]
    says("a tie of sums", parts, has=["as fast, as small"])
    named = [row(codec, name, size, size, **{"class": "class"})
             for codec, name, size in (("me", "p", 1), ("other", "p", 2), ("me", "picture", 9), ("other", "picture", 1))]
    says("a picture named like a field", named, has=["all: 2 pictures", "1/2"])
    whole = [row("me", size=1, time=1), row("other")]
    expect("exit without the end of a file", False, summary(place, whole, back=())[0] == 0)
    expect("exit without a picture", False, summary(place, whole, back=("# missing q.raw: why", "# end"))[0] == 0)
    expect("exit with a part that is asked for", 0, summary(place, whole, "--partial", back=())[0])
    long = [row(codec, name, time=29500 + 1e-6 * (1 if codec == "me" else name % 2 * 2))
            for codec in ("me", "other") for name in range(1000)]
    says("a tie of long sums", long, has=["as fast, as small"])
    says("a tie in size", [row("me", time=1), row("other")], has=["slower, as small"])
    text = summary(place, [row("me"), row("other"), row("third", size=9, time=11), row("fourth", time=11)])[1]
    named = text.split("not matched in write time")[1].split("\n\n")[0].splitlines()[1:]
    expect("equal entries that nothing matches", ["me@1", "other@1", "third@1"], [line.split()[0] for line in named])
    graph = place.path / "graph.svg"
    short = [row("me", size=9, time=1e-4), row("other", size=5, time=2e-4), row("third", size=3, time=5e-4)]
    expect("exit of the graph", 0, summary(place, short, "--svg", graph)[0])
    line = re.search('<polyline points="([^"]*)"', graph.read_text())
    expect("points on the line of a graph of very short times", 3, len(line[1].split()) if line else None)
    graph.unlink()
    failed = [row("me"), row("me", "q", status="failed"), row("other"), row("other", "q")]
    expect("exit of a graph without the codec it is about", False,
           summary(place, failed, "--codec", "me@1", "--svg", graph)[0] == 0 or graph.exists())
    same = [row(codec, name, **{"class": name}) for codec in ("me", "other") for name in ("red", "map")]
    code, text = summary(place, same)
    expect("pictures with the same pixels", True, code == 0 and "all: 2 pictures" in text)
    mixed = [row("me"), row("me", "q", version="2")]
    expect("exit with two versions", False, summary(place, mixed)[0] == 0)
    expect("exit with two readers", False, summary(place, [row("me"), row("me", "q", reader="2")])[0] == 0)
    expect("exit with a replaced version", 0, summary(place, mixed, "--replace")[0])
    changed = [row("me"), row("other", hash="2")]
    expect("exit with a changed picture", False, summary(place, changed)[0] == 0)


def main():
    with tempfile.TemporaryDirectory() as directory:
        place = Place(directory)
        raw = picture(place.path / "small.raw")
        check_library(place, raw)
        check_files(place, raw)
        check_ends(place, raw)
        check_lock(place, raw)
        check_kept(place, raw)
        check_versions(place)
        check_edges(place)
        check_names(place)
        check_cut_files(place)
        check_threads(place)
        check_summary(place)
    print("".join(f"{line}\n" for line in mistakes) + f"check of the bench: {len(mistakes)} mistakes")
    sys.exit(1 if mistakes else 0)


if __name__ == "__main__":
    main()
