#!/usr/bin/env python3
"""Gives every reader right files, which it must accept, and wrong ones, which it must refuse."""

import pathlib
import subprocess
import sys
import tempfile


def make(maker, place):
    """The cases as (name, file, raw picture, whether it is right)."""
    subprocess.run([maker, place], check=True)
    files = {path.stem: path.read_bytes() for path in place.glob("*.jxl")}
    cases = [(name, name, name in ("rgb", "rgba", "boxes")) for name in sorted(files)]

    def add(name, data, raw, right=False):
        (place / f"{name}.jxl").write_bytes(data)
        cases.append((name, raw, right))

    # A cut animation can show its first picture whole, so every length counts.
    for length in range(1, len(files["animation"])):
        add(f"animation-cut-{length}", files["animation"][:length], "animation")
    for name in ("rgb", "rgba", "boxes"):
        add(f"{name}-cut", files[name][:-1], name)

    boxed = files["boxes"]
    codestream = files["rgba"]
    head = boxed[:32]
    assert codestream[:2] == b"\xff\x0a" and head[4:8] == b"JXL " and head[16:24] == b"ftypjxl "

    def box(kind, content, beyond=0):
        return (8 + len(content) + beyond).to_bytes(4, "big") + kind + content

    def part(number, content):
        return box(b"jxlp", number.to_bytes(4, "big") + content)

    middle, last = len(codestream) // 2, 1 << 31
    first, second = codestream[:middle], codestream[middle:]
    add("made-boxes", head + box(b"jxlc", codestream) + box(b"xml ", b"<a/>"), "rgba", right=True)
    add("made-parts", head + part(0, first) + part(1 | last, second), "rgba", right=True)
    add("box-too-long", head + box(b"jxlc", codestream, beyond=1), "rgba")
    add("trailing-box-cut", head + box(b"jxlc", codestream) + box(b"xml ", b"<a/>")[:-1], "rgba")
    add("trailing-bytes", head + box(b"jxlc", codestream) + b"\0\0\0", "rgba")
    add("parts-without-end", head + part(0, first) + part(1, second), "rgba")
    add("parts-out-of-order", head + part(1, first) + part(2 | last, second), "rgba")

    raw = bytearray((place / "rgba.raw").read_bytes())
    raw[-2] ^= 1
    (place / "wrong-pixel.raw").write_bytes(raw)
    add("wrong-pixel", codestream, "wrong-pixel")
    raw = bytearray((place / "rgba.raw").read_bytes())
    raw[16] ^= 1  # below an alpha of 0
    (place / "wrong-hidden-pixel.raw").write_bytes(raw)
    add("wrong-hidden-pixel", codestream, "wrong-hidden-pixel")
    return [(name, place / f"{name}.jxl", place / f"{raw}.raw", right) for name, raw, right in cases]


def check(reader, cases, place):
    wrong = []
    (place / "right.lst").write_text("".join(f"{f}\t{r}\n" for _, f, r, right in cases if right))
    (place / "bad.lst").write_text("".join(f"{f}\t{r}\n" for _, f, r, right in cases if not right))
    (place / "empty.lst").write_text("")

    def run(*args):
        return subprocess.run([reader, *map(str, args)], capture_output=True, text=True)

    for threads in (1, 4):
        done = run("-t", threads, "-l", place / "right.lst", "-l", place / "bad.lst")
        verdicts = {line.split("\t")[1]: line.split("\t") for line in done.stdout.splitlines()}
        for name, file, _, right in cases:
            verdict = verdicts.get(str(file), ["nothing", "", "no line"])
            if verdict[0] != ("OK" if right else "FAIL"):
                wrong.append(f"{name} with {threads} threads: {verdict[0]} {verdict[2]}")
    ends = {
        "right files": (0, run("-l", place / "right.lst")),
        "two lists, the first with wrong files": (1, run("-l", place / "bad.lst", "-l", place / "right.lst")),
        "an empty list": (2, run("-l", place / "empty.lst")),
        "nothing": (2, run()),
    }
    wrong += [f"{what}: ends with {done.returncode} and not {want}"
              for what, (want, done) in ends.items() if done.returncode != want]
    return wrong


def main():
    maker, *readers = sys.argv[1:]
    failed = False
    with tempfile.TemporaryDirectory() as directory:
        place = pathlib.Path(directory)
        cases = make(maker, place)
        for reader in readers:
            wrong = check(reader, cases, place)
            failed = failed or bool(wrong)
            print(f"{pathlib.Path(reader).name}: {len(cases)} files, {len(wrong)} mistakes")
            print("".join(f"  {line}\n" for line in wrong), end="")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
