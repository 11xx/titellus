#!/usr/bin/env python3
"""Fetches free photographs, most of them from Wikimedia Commons, and scales them down.

    photos.py photos.tsv

"scaled" cuts the largest original to the wanted shape and scales it down by at least 2 with
a Lanczos filter, so that no mark of JPEG is left. "preview" does the same to the preview of
3840 pixels width, which Commons gives out more freely than originals. "decoded" cuts the
middle out of the decoded JPEG and changes nothing. The set "material" only stores the original for scenes.
"""
import sys, time, urllib.parse
from PIL import Image
from common import CACHE, begin, download, publish, rows, slug, there

Image.MAX_IMAGE_PIXELS = None


def fetch(file, preview):
    """The original or its preview, asked for once and then kept."""
    kept = CACHE / ("previews" if preview else "originals") / file.replace("/", "_")[-200:]
    if not kept.exists():
        kept.parent.mkdir(parents=True, exist_ok=True)
        address = file
        if not file.startswith("https:"):
            address = "https://commons.wikimedia.org/wiki/Special:FilePath/" + urllib.parse.quote(file)
            address += "?width=3840" if preview else ""
        for attempt in range(4):
            time.sleep((10 if preview else 90) + 240 * attempt)  # Commons slows down whoever takes originals faster.
            try:
                kept.write_bytes(download(address))
                break
            except OSError as problem:
                print("   ", problem, flush=True)
        else:
            raise SystemExit("cannot fetch " + file)
    return kept


def cut(picture, width, height):
    x, y = (picture.width - width) // 2, (picture.height - height) // 2
    return picture.crop((x, y, x + width, y + height))


for row in rows(sys.argv[1]):
    stored = CACHE / "material" / (row["name"] + ".jpg")
    if stored.exists() if row["set"] == "material" else there(row["set"], row["name"]):
        continue
    begin(row["set"], row["name"])
    original = fetch(row["file"], row["mode"] == "preview")
    if row["set"] == "material":
        stored.parent.mkdir(parents=True, exist_ok=True)
        stored.write_bytes(original.read_bytes())
        continue
    picture = Image.open(original).convert("RGB")
    width, height = int(row["width"]), int(row["height"])
    if row["mode"] != "decoded":
        factor = min(picture.width / width, picture.height / height)
        if factor < 2:
            raise SystemExit(f"{row['file']} is too small: only {factor:.2f} times the wanted size")
        size = picture.size
        picture = cut(picture, round(width * factor), round(height * factor))
        picture = picture.resize((width, height), Image.LANCZOS)
        kind = "preview" if row["mode"] == "preview" else "original"
        made = f"JPEG {kind} of {size[0]}x{size[1]}, cut to shape and scaled down {factor:.2f} times (Lanczos)"
    else:
        made = f"cut out of the decoded JPEG of {picture.width}x{picture.height}, not scaled: marks of JPEG remain"
        picture = cut(picture, width, height)
    page = row["file"]
    if not page.startswith("https:"):
        page = "https://commons.wikimedia.org/wiki/File:" + urllib.parse.quote(page.replace(" ", "_"))
    publish(row["set"], row["name"], picture, {
        "class": "photo", "scale": "1", "theme": "-", "source": page, "made": made, "programs": [],
        "licence": f"{row['licence']}, {row['photographer']}",
        "organisations": [slug(who) for who in row["photographer"].split(", ")]})
