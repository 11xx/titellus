#!/usr/bin/env python3
"""Makes maps out of files and services that allow it: maps.py maps.tsv

Every map comes from one file or from one request to a service that draws maps, never from
tiles. `terms` is the page that allows it. A file is cut at the pixel (left, top). For a
service, left and top are metres in the projection EPSG:3857 and step is metres a pixel.
{year} in a licence is the year of the download, which some providers want in their credit.
"""
import datetime, io, sys
from PIL import Image
from common import CACHE, begin, download, publish, rows, there

Image.MAX_IMAGE_PIXELS = None

for row in rows(sys.argv[1]):
    if there(row["set"], row["name"]):
        continue
    begin(row["set"], row["name"])
    width, height = int(row["width"]), int(row["height"])
    left, top, step = (float(row[k]) for k in ("left", "top", "step"))
    if "{" in row["address"]:
        source = row["address"].format(width=width, height=height, west=left, north=top,
                                       east=left + width * step, south=top - height * step)
        picture = Image.open(io.BytesIO(download(source))).convert("RGB")
        day = datetime.date.today()
        made = f"drawn by the service in one request, {step} m a pixel"
    else:
        source = row["address"]
        kept = CACHE / "originals" / source.rsplit("/", 1)[1]
        if not kept.exists():
            kept.parent.mkdir(parents=True, exist_ok=True)
            kept.write_bytes(download(source))
        day = datetime.date.fromtimestamp(kept.stat().st_mtime)
        whole = Image.open(kept)
        picture = whole.crop((int(left), int(top), int(left) + width, int(top) + height)).convert("RGB")
        made = f"cut out of the lossless file of {whole.width}x{whole.height} at {int(left)},{int(top)}"
    if picture.size != (width, height) or picture.getcolors(16):
        sys.exit(f"{row['name']}: not a map of {width}x{height}")
    publish(row["set"], row["name"], picture, {
        "class": "map", "scale": "1", "theme": "light", "source": source, "programs": [],
        "made": f"{made}, downloaded on {day}",
        "organisations": [row["organisation"]], "licence": f"{row['licence'].format(year=day.year)}; terms: {row['terms']}"})
