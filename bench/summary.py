#!/usr/bin/env python3
"""Tables, a comparison for one codec and a graph from the results of bench."""

import argparse
import collections
import fnmatch
import html
import math
import sys

MEASURES = ("write", "write_cpu", "read", "read_cpu")
GROUPS = (
    ("JPEG XL", "#257de0", ("libjxl", "fast-lossless", "zune", "jixel", "jxl", "jpxl", "rotulus-jxl", "titellus")),
    ("PNG", "#f47230", ("libpng", "libspng", "fpnge", "fpng", "image-png", "pnjet", "zenpng", "mtpng", "pngenc",
                        "rotulus-png")),
    ("other formats", "#00b894", ()),
)
SHORTEST = 1e-3  # milliseconds, where the axis of the graph starts at the latest

TEXTS = {"picture", "class", "hash", "codec", "version", "revision", "reader", "status"}


def read_rows(path):
    """The lines that start with # and the rows of one file."""
    names, notes, rows = [], [], []
    with open(path, encoding="utf-8") as lines:
        for line in lines:
            line = line.rstrip("\n")
            if line.startswith("#"):
                notes.append(line)
                continue
            fields = line.split("\t")
            if fields[:3] == ["picture", "class", "width"]:  # a row has a number there
                names = fields
                continue
            if len(fields) != len(names):
                sys.exit(f"{path}: a line with {len(fields)} fields and not {len(names)}")
            row = dict(zip(names, fields))
            for key in row.keys() - TEXTS:
                row[key] = float(row[key])
            rows.append(row)
    return notes, rows


def lacks_pictures(notes):
    """Whether a bench was stopped before its end, or could not load a picture."""
    kinds = [note.split()[1:2] for note in notes]
    return kinds.count(["start"]) != kinds.count(["end"]) or ["start"] not in kinds or ["missing"] in kinds


def load(paths, replace, partial):
    """Rows by codec, then by class and name of the picture. A later row replaces an earlier one of the same pair."""
    rows = collections.defaultdict(dict)
    notes, versions, hashes = [], {}, {}
    for path in paths:
        more, found = read_rows(path)
        if lacks_pictures(more) and not partial:
            sys.exit(f"{path}: the bench stopped early or could not load a picture: --partial takes what is there")
        notes += more
        for row in found:
            codec = f"{row['codec']}@{int(row['threads'])}"
            version = (row["version"], row.get("revision"), row.get("reader"))
            picture = (row["class"], row["picture"])
            if versions.setdefault(codec, version) != version:
                if not replace:
                    now, before = (f"{v} revision {r} reader {by}" for v, r, by in (version, versions[codec]))
                    sys.exit(f"{path}: {codec} has version {now}, and {before} before: --replace drops the earlier one")
                versions[codec] = version
                rows[codec] = {}
            if hashes.setdefault(picture, row["hash"]) != row["hash"]:
                sys.exit(f"{path}: {'/'.join(picture)} has other pixels than before")
            rows[codec][picture] = row
    return rows, notes


def pictures_of(rows):
    found = {}
    for done in rows.values():
        for key, row in done.items():
            found.setdefault(key, row)
    return found


def good(rows, codec, pictures):
    return {key: rows[codec][key] for key in pictures if rows[codec].get(key, {}).get("status") == "ok"}


def total(done, measure, keys=None):
    # The results have six places, and equal sums of them have to be equal.
    return sum(round(done[key][measure] * 1e6) for key in (done if keys is None else keys)) / 1e6


def raw_bytes(row):
    return row["width"] * row["height"] * row["channels"]


def print_table(title, rows, pictures):
    raw = sum(raw_bytes(row) for row in pictures.values())
    print(f"\n{title}: {len(pictures)} pictures, {raw / 1e6:.1f} MB of pixels")
    print(f"{'codec@threads':<20}{'done':>8}{'MB':>9}{'% of raw':>9}{'write ms':>11}{'cpu ms':>11}{'MB/s':>8}"
          f"{'read ms':>10}{'cpu ms':>10}  ")
    lines = []
    for codec in rows:
        done = good(rows, codec, pictures)
        if not done:
            continue
        own_raw = sum(raw_bytes(row) for row in done.values())
        size = total(done, "bytes")
        times = [total(done, measure) for measure in MEASURES]
        marks = " once" if any(row["rounds"] == 1 for row in done.values()) else ""
        marks += " partly" if len(done) < len(pictures) else ""
        lines.append((size / own_raw, codec, len(done), size, own_raw, times, marks))
    for share, codec, count, size, own_raw, times, marks in sorted(lines):
        speed = own_raw / 1e3 / times[0] if times[0] > 0 else 0
        print(f"{codec:<20}{count:>4}/{len(pictures):<3}{size / 1e6:>9.3f}{share * 100:>9.3f}{times[0]:>11.1f}"
              f"{times[1]:>11.1f}{speed:>8.0f}{times[2]:>10.1f}{times[3]:>10.1f} {marks}")


def print_front(rows, pictures, measure):
    """The entries that no other one matches in time and size at once, of those with a result for every picture."""
    whole = {codec: done for codec in rows if len(done := good(rows, codec, pictures)) == len(pictures)}
    edge = front((total(done, measure), total(done, "bytes"), codec) for codec, done in whole.items())
    print(f"\nnot matched in {measure} time and size at once, of {len(whole)} entries with every picture")
    for time, size, codec in edge:
        print(f"{codec:<20}{size / 1e6:>9.3f} MB{time:>11.1f} ms")


def compare(rows, chosen, other, keys, measure):
    """Time and size of the other as multiples of the chosen codec, on the same pictures."""
    mine, theirs = rows[chosen], rows[other]
    return (total(theirs, measure, keys) / max(total(mine, measure, keys), 1e-9),
            total(theirs, "bytes", keys) / max(total(mine, "bytes", keys), 1))


def beats(time, size):
    """Whether the chosen codec wins both, when these are what the other needs as multiples."""
    return time > 1 and size > 1


def verdict(time, size):
    def word(ratio, less, same, more):
        return less if ratio < 1 else same if ratio == 1 else more
    return f"{word(time, 'faster', 'as fast', 'slower')}, {word(size, 'smaller', 'as small', 'larger')}"


def print_unbeaten(title, rows, chosen, pictures, measure, others):
    """A comparison covers the pictures that both could write, and a claim about all of them needs every picture."""
    mine = good(rows, chosen, pictures)
    found, partial = [], []
    others = [other for other in others if other != chosen]
    for other in others:
        keys = [key for key in good(rows, other, pictures) if key in mine]
        if len(keys) < len(pictures):
            partial.append(f"{other} {len(keys)}/{len(pictures)}")
        if not keys:
            continue
        time, size = compare(rows, chosen, other, keys, measure)
        single = [compare(rows, chosen, other, [key], measure) for key in keys]
        lost = sum(not beats(*one) for one in single)
        both = sum(t < 1 and s < 1 for t, s in single)
        if lost or not beats(time, size):
            found.append((beats(time, size), time, size, other, len(keys), lost, both))
    print(f"\n{title}: what {chosen} does not beat in {measure} time and size at once")
    if len(mine) < len(pictures):
        print(f"{chosen} has a result for {len(mine)} of {len(pictures)} pictures, and only these count")
    if found:
        print(f"{'codec@threads':<20}{'time':>8}{'size':>8}  {'in total':<20}{'not beaten on':>14}{'behind both on':>16}")
    for _, time, size, other, count, lost, both in sorted(found):
        print(f"{other:<20}{time:>7.3f}x{size:>7.3f}x  {verdict(time, size):<20}{f'{lost}/{count}':>14}"
              f"{f'{both}/{count}':>16}")
    if not found and not partial and others:
        print(f"nothing: it is faster and smaller than all {len(others)} others on every picture")
    elif not found:
        print("nothing among the pairs that can be compared")
    if partial:
        print("compared on a part of the pictures: " + ", ".join(partial))


def print_each_picture(rows, chosen, pictures, measure, others):
    for key, about in sorted(pictures.items(), key=lambda item: (item[1]["class"], item[1]["picture"])):
        if key not in good(rows, chosen, pictures):
            continue
        better = []
        for other in others:
            if other != chosen and key in good(rows, other, [key]):
                time, size = compare(rows, chosen, other, [key], measure)
                if not beats(time, size):
                    better.append((time > 1 or size > 1, time, f"{other} {time:.2f}x {size:.2f}x"))
        absent = sum(1 for other in others if not good(rows, other, [key]))
        print(f"\n{about['class']}/{about['picture']}: {len(better)} not beaten (time, size), {absent} without a result")
        for _, _, text in sorted(better):
            print(f"  {text}")


def group_of(codec):
    for i, (_, _, starts) in enumerate(GROUPS):
        if codec.startswith(starts):
            return i
    return len(GROUPS) - 1


def ticks(low, high):
    return [m * 10.0**e for e in range(-3, 9) for m in (1, 2, 5) if low <= m * 10.0**e <= high]


def number(value):
    return f"{value:g}" if value < 1e5 else f"{value:.0f}"


def front(points):
    """The points that no other one matches in both. Points that are equal in both stay together."""
    best, chosen = math.inf, []
    for time, size, codec in sorted(points):
        if size < best or chosen and (time, size) == chosen[-1][:2]:
            best = size
            chosen.append((time, size, codec))
    return chosen


def draw(path, rows, pictures, measure, chosen, others):
    """Time against size on logarithmic axes. Only codecs that did every picture can be drawn on one scale."""
    points, alone = [], set()
    for codec in others:
        done = good(rows, codec, pictures)
        if len(done) == len(pictures):
            threads = "write_threads" if measure.startswith("write") else "read_threads"
            alone.update({codec} if all(row[threads] == 1 for row in done.values()) else {})
            points.append((total(done, measure), total(done, "bytes") / 1e6, codec))
    if not points:
        sys.exit("summary: no codec did every picture, so there is nothing to draw")
    if chosen and chosen not in (codec for _, _, codec in points):
        sys.exit(f"summary: {chosen} did not do every picture, so there is nothing to compare the others with")
    left, right, top, bottom, width, height = 76, 40, 84, 60, 1100, 720
    x_low = max(min(p[0] for p in points), SHORTEST) / 1.3
    x_high = max(max(p[0] for p in points), SHORTEST) * 1.6
    y_low, y_high = min(p[1] for p in points) / 1.1, max(p[1] for p in points) * 1.1

    def place(time, size):
        time = max(time, SHORTEST)
        x = left + (width - left - right) * math.log(time / x_low) / math.log(x_high / x_low)
        y = height - bottom - (height - top - bottom) * math.log(size / y_low) / math.log(y_high / y_low)
        return x, y

    out = [f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {width} {height}" width="{width}" height="{height}" '
           'font-family="system-ui, sans-serif" font-size="13" fill="#666666">',
           f'<rect width="{width}" height="{height}" fill="#ffffff"/>',
           f'<text x="{left}" y="28" font-size="17" font-weight="600" fill="#191919">'
           f'Total {html.escape(measure.replace("_", " "))} time and size of {len(pictures)} pictures</text>']
    omitted = len(others) - len(points)
    if omitted:
        out.append(f'<text x="{width - right}" y="28" text-anchor="end">'
                   f'{omitted} entries without a result for every picture are left out</text>')
    x = left
    for i, (name, _, _) in enumerate(GROUPS):
        out.append(f'<circle cx="{x + 5}" cy="50" r="5" fill="{GROUPS[i][1]}"/><text x="{x + 16}" y="54">{name}</text>')
        x += 40 + 8 * len(name)
    out.append(f'<circle cx="{x + 5}" cy="50" r="4" fill="#ffffff" stroke="#666666" stroke-width="2"/>'
               f'<text x="{x + 16}" y="54">one thread (filled: several)</text>')
    for time in ticks(x_low, x_high):
        px = place(time, y_low)[0]
        out.append(f'<path d="M{px:.1f} {top}V{height - bottom}" stroke="#e7e7e7"/>'
                   f'<text x="{px:.1f}" y="{height - bottom + 20}" text-anchor="middle">{number(time)}</text>')
    for size in ticks(y_low, y_high):
        py = place(x_low, size)[1]
        out.append(f'<path d="M{left} {py:.1f}H{width - right}" stroke="#e7e7e7"/>'
                   f'<text x="{left - 8}" y="{py + 4:.1f}" text-anchor="end">{number(size)}</text>')
    out.append(f'<text x="{(left + width - right) / 2}" y="{height - 14}" text-anchor="middle">milliseconds</text>'
               f'<text x="18" y="{(top + height - bottom) / 2}" text-anchor="middle" '
               f'transform="rotate(-90 18 {(top + height - bottom) / 2})">megabytes</text>')
    edge = front(points)
    line = " ".join(f"{x:.1f},{y:.1f}" for x, y in (place(t, s) for t, s, _ in edge))
    out.append(f'<polyline points="{line}" fill="none" stroke="#9c9c9c" stroke-width="1.5" stroke-dasharray="4 4"/>')
    named = {codec for _, _, codec in edge} | {chosen}
    boxes = []
    for time, size, codec in sorted(points, key=lambda p: p[2] not in named):
        px, py = place(time, size)
        colour = GROUPS[group_of(codec)][1]
        fill = "#ffffff" if codec in alone else colour
        ring = '<circle cx="{:.1f}" cy="{:.1f}" r="10" fill="none" stroke="#191919"/>'.format(px, py)
        out.append(f'<g><title>{html.escape(codec)}: {time:.1f} ms, {size:.3f} MB</title>'
                   f'<circle cx="{px:.1f}" cy="{py:.1f}" r="12" fill="transparent"/>'
                   f'<circle cx="{px:.1f}" cy="{py:.1f}" r="4" fill="{fill}" stroke="{colour}" stroke-width="2"/>'
                   f'{ring if codec == chosen else ""}</g>')
        boxes.append((px - 6, py - 6, px + 6, py + 6))
    for time, size, codec in sorted(points, key=lambda p: (p[2] != chosen, p[2] not in named)):
        px, py = place(time, size)
        wide = 7 * len(codec)
        away = 14 if codec == chosen else 9
        sides = ((away, 4, "start"), (-away, 4, "end"), (0, -away - 1, "middle"), (0, away + 11, "middle"))
        for dx, dy, anchor in sides:
            start = px + dx - {"start": 0, "end": wide, "middle": wide / 2}[anchor]
            box = (start, py + dy - 11, start + wide, py + dy + 3)
            free = all(box[2] < b[0] or box[0] > b[2] or box[3] < b[1] or box[1] > b[3] for b in boxes)
            if free and box[0] > left and box[2] < width and box[3] < height - bottom:
                weight = ' font-weight="600"' if codec == chosen else ""
                ink = "#191919" if codec in named else "#666666"
                out.append(f'<text x="{px + dx:.1f}" y="{py + dy:.1f}" text-anchor="{anchor}" font-size="12" '
                           f'fill="{ink}"{weight}>{html.escape(codec)}</text>')
                boxes.append(box)
                break
    out.append("</svg>\n")
    with open(path, "w", encoding="utf-8") as file:
        file.write("\n".join(out))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("results", nargs="+", help="files written by bench")
    parser.add_argument("--codec", help="codec@threads: list what it does not beat in time and size at once")
    parser.add_argument("--time", choices=MEASURES, default="write", help="the time that counts (write)")
    parser.add_argument("--only", help="codecs to take, with * and ?, separated by commas")
    parser.add_argument("--leave-out", metavar="PICTURES", default="",
                        help="class/picture, with * and ?, separated by commas")
    parser.add_argument("--replace", action="store_true",
                        help="when a codec comes with another version, drop what the earlier files say about it")
    parser.add_argument("--partial", action="store_true",
                        help="take results of a bench that stopped early or could not load a picture")
    parser.add_argument("--pictures", action="store_true", help="with --codec, also list every picture")
    parser.add_argument("--svg", help="draw time against size into this file")
    args = parser.parse_args()

    rows, notes = load(args.results, args.replace, args.partial)
    unwanted = args.leave_out.split(",")
    rows = {codec: {key: row for key, row in done.items()
                    if not any(fnmatch.fnmatch("/".join(key), pattern) for pattern in unwanted)}
            for codec, done in rows.items()}
    patterns = args.only.split(",") if args.only else ["*"]
    others = [codec for codec in rows
              if codec == args.codec or any(fnmatch.fnmatch(codec, pattern) for pattern in patterns)]
    rows = {codec: rows[codec] for codec in others}
    if args.codec and args.codec not in rows:
        sys.exit(f"summary: no results for {args.codec}, there are {', '.join(sorted(rows))}")
    pictures = pictures_of(rows)
    if not pictures:
        sys.exit("summary: no pictures are left")
    classes = sorted({row["class"] for row in pictures.values()})
    parts = [(name, {k: r for k, r in pictures.items() if r["class"] == name}) for name in classes]
    parts.append(("all", pictures))

    print("\n".join(notes))
    for name, part in parts:
        print_table(name, rows, part)
        print_front(rows, part, args.time)
        if args.codec:
            print_unbeaten(name, rows, args.codec, part, args.time, others)
    if args.codec and args.pictures:
        print_each_picture(rows, args.codec, pictures, args.time, others)
    troubles = [(codec, row) for codec in rows for row in rows[codec].values() if row["status"] != "ok"]
    if troubles:
        print("\nwithout a result")
        for codec, row in troubles:
            print(f"{codec:<20}{row['class']}/{row['picture']}: {row['status']}")
    absent = {codec: len(pictures) - len(done) for codec, done in rows.items() if len(done) < len(pictures)}
    if absent:
        print("\nnot measured")
        for codec, count in absent.items():
            print(f"{codec:<20}{count} of {len(pictures)} pictures")
    if args.svg:
        draw(args.svg, rows, pictures, args.time, args.codec, others)


if __name__ == "__main__":
    main()
