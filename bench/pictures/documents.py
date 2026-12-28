#!/usr/bin/env python3
"""Draws pages of PDF files with poppler or mupdf: documents.py documents.tsv

Several pages are put side by side. The programs run in the sandbox of box.sh.
"""
import subprocess, sys, tempfile
from PIL import Image
from common import CACHE, HERE, begin, publish, rows, there

PROGRAMS = {
    "poppler": "pdftoppm -r {dpi} -f {page} -l {page} -png -singlefile /material/{file} /out/{page}",
    "mupdf": "mutool draw -q -r {dpi} -o /out/{page}.png /material/{file} {page}",
}

for row in rows(sys.argv[1]):
    if there(row["set"], row["name"]):
        continue
    begin(row["set"], row["name"])
    with tempfile.TemporaryDirectory(dir=CACHE) as folder:
        sheets = []
        for page in row["pages"].split(","):
            command = PROGRAMS[row["program"]].format(dpi=row["dpi"], page=page, file=row["file"])
            subprocess.run([HERE / "box.sh", folder, *command.split()], check=True)
            sheets.append(Image.open(f"{folder}/{page}.png").convert("RGB"))
    joined = Image.new("RGB", (sum(s.width for s in sheets), max(s.height for s in sheets)), "white")
    x = 0
    for s in sheets:
        joined.paste(s, (x, 0))
        x += s.width
    publish(row["set"], row["name"], joined, {
        "class": "document", "scale": f"{int(row['dpi']) / 96:.2f}", "theme": "light", "source": row["source"],
        "licence": row["licence"], "made": f"{row['program']} at {row['dpi']} dpi, page {row['pages']}",
        "programs": [row["program"]], "organisations": [row["organisation"]]})
