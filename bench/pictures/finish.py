#!/usr/bin/env python3
"""Turns the pictures in work/SET/ into the finished set SET/.

    finish.py SET [--sheet FILE]

Writes for each picture an 8-bit RGB PNG (RGBA where transparency is really used), a raw
file (16 bytes: "TPIC", width, height, channels as little-endian uint32, then the rows
without padding) and a line of manifest.tsv. --sheet also draws a page of small copies.

The set is not DONE from the start of this script until somebody has looked at it.
It refuses, and changes nothing else, when a picture of the lists is missing or its
description has another form or belongs to another picture, when a program has no line in
programs.tsv, or when a program or an organisation is in two sets and not in shared.tsv.
"""
import os, re, struct, sys
from PIL import Image, ImageDraw
from common import CACHE, HERE, description, locked, rows

Image.MAX_IMAGE_PIXELS = None
SETS = ("tune", "check", "held")
COLUMNS = ("file class width height channels scale theme source licence made "
           "programs program_sources organisations use work_sha256").split()


def wanted():
    """The names of the pictures that the lists and scenes ask for, by set."""
    names = {s: {} for s in SETS}
    names["held"].update({"diagram-01": 0, "clear-01": 0})  # by plots.py
    for table in ("pages", "documents", "maps", "photos"):
        for row in rows(HERE / f"{table}.tsv"):
            if row["set"] != "material":
                names[row["set"]][row["name"]] = 0
    for scene in (HERE / "scenes").glob("*.sh"):
        names[re.match(r"set=(\w+)", scene.read_text()).group(1)][scene.stem] = 0
    return names


def describe(set_, names):
    """The descriptions of the pictures of a set, and what is wrong with them."""
    found, wrong = {}, []
    for name in names:
        try:
            found[name] = description(set_, name)
        except ValueError as problem:
            wrong.append(f"{set_}/{name}: {problem}")
    return found, wrong


def overlaps(everything):
    """Identifiers that are in more than one set and not allowed to be."""
    allowed = {row["identifier"] for row in rows(HERE / "shared.tsv")}
    seen = {}
    for set_, found in everything.items():
        for name, about in found.items():
            for who in about["programs"] + about["organisations"]:
                seen.setdefault(who, {}).setdefault(set_, []).append(name)
    return [f"{who} is in " + " and ".join(f"{s} ({', '.join(n)})" for s, n in sets.items())
            for who, sets in sorted(seen.items()) if len(sets) > 1 and who not in allowed]


def load(path):
    picture = Image.open(path)
    if "A" in picture.getbands() or "transparency" in picture.info:
        picture = picture.convert("RGBA")
        if picture.getextrema()[3][0] < 255:
            return picture
    return picture.convert("RGB")


def convert(path, png, raw, current):
    """Writes both files unless they are there and current. Gives width, height, channels."""
    if not (current and png.exists() and raw.exists()):
        picture = load(path)
        header = struct.pack("<4sIII", b"TPIC", *picture.size, len(picture.getbands()))
        for target in (png, raw):
            part = target.with_suffix(".tmp")
            if target is png:
                picture.save(part, format="PNG", compress_level=6)
            else:
                part.write_bytes(header + picture.tobytes())
            os.replace(part, target)
    with raw.open("rb") as file:
        return struct.unpack("<III", file.read(16)[4:])


def main(set_):
    (CACHE / set_ / "DONE").unlink(missing_ok=True)
    names = wanted()
    everything, wrong = {}, []
    for s in SETS:
        everything[s], missing = describe(s, names[s])
        wrong += missing if s == set_ else []
    programs = {row["id"]: row for row in rows(HERE / "programs.tsv")}
    for name, about in everything[set_].items():
        wrong += [f"{set_}/{name}: {p} is not in programs.tsv" for p in about["programs"] if p not in programs]
    wrong += overlaps(everything)
    if wrong:
        sys.exit("\n".join(wrong))

    done = CACHE / set_
    done.mkdir(parents=True, exist_ok=True)
    # The manifest tells which picture the files were made from. It is away while they change.
    manifest, made_from = done / "manifest.tsv", {}
    if manifest.exists():
        if manifest.stat().st_size > 0:
            made_from = {row["file"]: row.get("work_sha256") for row in rows(manifest)}
        manifest.unlink()
    lines = []
    for name, about in everything[set_].items():
        size = convert(CACHE / "work" / set_ / f"{name}.png", done / f"{name}.png", done / f"{name}.tpic",
                       made_from.get(f"{name}.png") == about["sha256"])
        about.update(zip(("width", "height", "channels"), size), file=f"{name}.png")
        about["work_sha256"] = about["sha256"]
        about["use"] = "for measuring only, not passed on"
        about["program_sources"] = " ; ".join(
            f"{p}: {programs[p]['address']} ({programs[p]['licence']})" for p in about["programs"]) or "-"
        for column in ("programs", "organisations"):
            about[column] = " ".join(about[column]) or "-"
        lines.append([str(about[c]) for c in COLUMNS])
    lines.sort(key=lambda line: (line[1], line[0]))
    (done / "manifest.tmp").write_text(
        "\n".join("\t".join(line) for line in [COLUMNS, *lines]) + "\n", encoding="utf-8")
    os.replace(done / "manifest.tmp", manifest)
    for old in [*done.glob("*.png"), *done.glob("*.tpic")]:
        if old.stem not in names[set_]:
            print("removed", old.name)
            old.unlink()
    count = {}
    for line in lines:
        count[line[1]] = count.get(line[1], 0) + 1
    print(set_, len(lines), count)
    if "--sheet" in sys.argv:
        sheet(done, [line[0] for line in lines], sys.argv[sys.argv.index("--sheet") + 1])


def sheet(work, names, target, across=4, box=(480, 320)):
    rows = -(-len(names) // across)
    page = Image.new("RGB", (across * box[0], rows * (box[1] + 16)), "white")
    draw = ImageDraw.Draw(page)
    for i, name in enumerate(names):
        x, y = i % across * box[0], i // across * (box[1] + 16)
        picture = Image.open(work / name).convert("RGB")
        if picture.height > 2 * picture.width:  # A long page: its beginning, middle and end.
            part = picture.width * 2
            joined = Image.new("RGB", (picture.width * 3, part))
            for k, top in enumerate((0, (picture.height - part) // 2, picture.height - part)):
                joined.paste(picture.crop((0, top, picture.width, top + part)), (k * picture.width, 0))
            picture = joined
        picture.thumbnail((box[0] - 4, box[1] - 2))
        page.paste(picture, (x, y + 14))
        draw.text((x + 2, y + 1), name, fill="black")
    page.save(target)


(CACHE / sys.argv[1] / "DONE").unlink(missing_ok=True)
with locked(sys.argv[1]):  # No picture may change between its check and its copy.
    main(sys.argv[1])
