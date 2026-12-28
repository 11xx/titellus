#!/usr/bin/env python3
"""Draws two figures with matplotlib from the table of earthquakes: plots.py

Started again inside the sandbox of box.sh, where the table is /material/held-table.csv.
One figure has a white background, the other one none.
"""
import csv, os, subprocess, sys, tempfile

if len(sys.argv) == 1:
    from PIL import Image
    from common import CACHE, HERE, begin, publish
    fonts = dict(os.environ, FONTS="IBM Plex Sans;IBM Plex Serif;IBM Plex Mono;hintslight;none")
    for name in ("diagram-01", "clear-01"):
        begin("held", name)
    with tempfile.TemporaryDirectory(dir=CACHE) as out:
        subprocess.run([HERE / "box.sh", out, "python3", "/scripts/plots.py", "inside"], check=True, env=fonts)
        for name, theme, mode in (("diagram-01", "light", "RGB"), ("clear-01", "clear", "RGBA")):
            publish("held", name, Image.open(f"{out}/{name}.png").convert(mode), {
                "class": "diagram", "scale": "1", "theme": theme, "licence": "public domain (USGS)",
                "source": "https://earthquake.usgs.gov/fdsnws/event/1/", "programs": ["matplotlib"],
                "organisations": ["usgs"], "made": "matplotlib, drawn without a display"})
    sys.exit()

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt

plt.rcParams["font.family"] = "IBM Plex Sans"
rows = [r for r in csv.DictReader(open("/material/held-table.csv")) if r["mag"] and r["depth"]]
x, y, depth, size = ([float(r[k]) for r in rows] for k in ("longitude", "latitude", "depth", "mag"))

figure, axes = plt.subplots(2, 2, figsize=(16, 10), dpi=120, layout="constrained")
points = axes[0, 0].scatter(x, y, s=[2 ** (2 * m - 6) for m in size], c=depth, cmap="viridis", alpha=0.6)
figure.colorbar(points, ax=axes[0, 0], label="Depth (km)")
axes[0, 0].set(title="Where", xlabel="Longitude", ylabel="Latitude")
axes[0, 1].hist(size, bins=30, color="tab:orange", edgecolor="white")
axes[0, 1].set(title="How strong", xlabel="Magnitude", yscale="log")
axes[1, 0].hist2d(x, depth, bins=(60, 30), cmap="magma")
axes[1, 0].set(title="How deep", xlabel="Longitude", ylabel="Depth (km)")
axes[1, 1].plot(range(1, len(size) + 1), sorted(size, reverse=True), marker=".", lw=0.8)
axes[1, 1].set(title="By rank", xlabel="Rank", ylabel="Magnitude", xscale="log")
axes[1, 1].grid(True)
figure.savefig("/out/diagram-01.png")

figure, axis = plt.subplots(figsize=(10, 8), dpi=120)
axis.scatter(size, depth, c=y, cmap="coolwarm", s=40, alpha=0.5)
axis.set(title="Depth and magnitude", xlabel="Magnitude", ylabel="Depth (km)")
axis.invert_yaxis()
figure.savefig("/out/clear-01.png", transparent=True)
