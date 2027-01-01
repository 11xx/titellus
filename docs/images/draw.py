"""Draws the pictures of the README, for light and dark pages and for wide and narrow ones.

    python3 docs/images/draw.py EBGaramond[wght].ttf Inter[opsz,wght].ttf

Both fonts are in github.com/google/fonts, under the Open Font License. Letters become outlines, so that they look the
same everywhere, and each one is stored once in a picture. Needs fontTools. The numbers are those of bench/README.md.
"""

import math
import random
import re
import sys
from pathlib import Path

from fontTools.pens.svgPathPen import SVGPathPen
from fontTools.pens.transformPen import TransformPen
from fontTools.ttLib import TTFont
from fontTools.varLib.instancer import instantiateVariableFont

THEMES = {
    "light": dict(page="#ffffff", ink="#1f2328", quiet="#59636e", line="#e4e7eb", dot="#6e7781", pale="#b6bdc5",
                  faint="#cdd2d8", red="#c8321a", wash=0.055),
    "dark": dict(page="#0d1117", ink="#e6edf3", quiet="#9198a1", line="#262c34", dot="#8b949e", pale="#565e68",
                 faint="#444c56", red="#ff6a4d", wash=0.075),
}

# The letters in brackets are red.
LETTERS = (
    "I[n] old bo[o]ks, a titellus is [t]he small stroke t[h]at a scr[i]be drew over a word. It mea[n]t that somethin[g] "
    "was m[i]ssing. Parchment was dear, and most word[s] cou[l]d still b[e] read with a [f]ew let[t]ers gone. The "
    "reader w[o]uld p[u]t [t]hem back."
)

# Name, size in kB, milliseconds to save and open, whether it writes JPEG XL, and where its label stands.
PROGRAMS = [
    ("jixel", 191, 5435, True, "below"),
    ("libwebp", 254, 367, False, "above"),
    ("libjxl, effort 7", 426, 531, True, "above"),
    ("zpng", 461, 37.2, False, "right"),
    ("libpng", 611, 108.7, False, "right"),
    ("fast-lossless", 630, 27.7, True, "below"),
    ("libjxl, effort 1", 630, 29.3, True, "right"),
    ("qoir", 679, 23.0, False, "upper right"),
    ("tcom", 730, 12.4, False, "above"),
    ("fpnge", 1193, 15.2, False, "right"),
]
TITELLUS = (190, 16.8)
TITELLUS_ONE_THREAD = 30.4
LABELS = {"above": (0, -14, "middle"), "below": (0, 25, "middle"), "right": (12, 5, "start"),
          "upper right": (11, -7, "start")}

LONG_PAGE = [("titellus", 174, "52 ms"), ("jixel", 279, "40 s"), ("zpng", 1152, "166 ms"),
             ("libjxl, effort 7", 1573, "4.5 s"), ("fast-lossless", 1995, "151 ms"), ("libpng", 2314, "789 ms")]

# In kB: titellus, H.264 at quality 23 and AV1 at quality 30.
RECORDINGS = [("Terminal", 119, 933, 663), ("Editor", 71, 179, 332), ("Browser", 617, 750, 1262),
              ("Moving windows", 331, 278, 381), ("Film", 126191, 550, 1050)]
RECORDINGS_END = 1262


class Font:
    def __init__(self, name, path, **axes):
        self.name = name
        font = instantiateVariableFont(TTFont(path), axes)
        self.glyphs = font.getGlyphSet()
        self.names = font.getBestCmap()
        self.unit = font["head"].unitsPerEm

    def width(self, text, size):
        return sum(self.glyphs[self.names[ord(c)]].width for c in text) * size / self.unit

    def outline(self, letter):
        pen = SVGPathPen(self.glyphs, ntos=lambda v: str(round(v)))
        scale = 1000 / self.unit
        self.glyphs[self.names[ord(letter)]].draw(TransformPen(pen, (scale, 0, 0, -scale, 0, 0)))
        return pen.getCommands()


class Picture:
    def __init__(self, width, height, theme):
        self.width, self.height = width, height
        self.colour = THEMES[theme]
        self.outlines = {}
        self.parts = []

    def add(self, part):
        self.parts.append(part)

    def letters(self, font, size, fill, places):
        """Puts letters where they are told to stand, each with its x and y."""
        uses = []
        for letter, x, y in places:
            if letter == " ":
                continue
            key = f"{font.name}{ord(letter)}"
            if key not in self.outlines:
                self.outlines[key] = font.outline(letter)
            uses.append(f'<use href="#{key}" x="{x / size * 1000:.0f}" y="{y / size * 1000:.0f}"/>')
        self.add(f'<g fill="{fill}" transform="scale({size / 1000:g})">{"".join(uses)}</g>')

    def text(self, font, text, x, y, size, fill, anchor="start"):
        x -= {"start": 0, "middle": 0.5, "end": 1}[anchor] * font.width(text, size)
        places = []
        for letter in text:
            places.append((letter, x, y))
            x += font.width(letter, size)
        self.letters(font, size, fill, places)

    def bar(self, x, y, width, height, fill):
        flat = width - 4
        self.add(f'<path fill="{fill}" d="M{x} {y}h{flat:.1f}a4 4 0 0 1 4 4v{height - 8}a4 4 0 0 1 -4 4h{-flat:.1f}z"/>')

    def save(self, path):
        outlines = "".join(f'<path id="{key}" d="{d}"/>' for key, d in self.outlines.items())
        path.write_text(
            f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {self.width} {self.height:g}" width="{self.width}" '
            f'height="{self.height:g}"><defs>{outlines}</defs>{"".join(self.parts)}</svg>\n')


def broken_lines(font, text, size, width):
    lines = [[]]
    for word in text.split():
        if font.width(" ".join(lines[-1] + [word]), size) > width:
            lines.append([])
        lines[-1].append(word)
    return lines


def draw_letters(theme, narrow, serif, regular, bold):
    width = 400 if narrow else 840
    inner = width - 8
    text = re.sub(r"[\[\]]", "", LETTERS)

    def widest_gap(size):
        *lines, last = broken_lines(serif, text, size, inner)
        if len(last) < 3:
            return math.inf
        return max((inner - serif.width(" ".join(line), size)) / (len(line) - 1) for line in lines) / size

    sizes = [27 + i / 10 for i in range(40)] if narrow else [41 + i / 10 for i in range(14)]
    size = min(sizes, key=widest_gap)
    lines = broken_lines(serif, text, size, inner)
    leading = size * 1.42
    picture = Picture(width, round(size * 1.2 + leading * (len(lines) - 1) + size * 0.42), theme)

    marks = iter(re.findall(r"\[?[^\[\]\s]\]?", LETTERS))
    faint, ink, red = [], [], []
    y = size * 1.2
    for line in lines:
        gap = (inner - serif.width(" ".join(line), size)) / (len(line) - 1) if line is not lines[-1] else 0
        x = 4
        for word in line:
            start = x
            for letter in word:
                marked = next(marks).startswith("[")
                (red if marked else ink if word == "titellus" else faint).append((letter, x, y))
                x += serif.width(letter, size)
            if word == "titellus":
                a, b, top, unit = start + 2, x - 2, y - size * 0.8, size / 41
                picture.add(
                    f'<path fill="{picture.colour["red"]}" d="M{a:.1f} {top + 2.2 * unit:.1f}'
                    f'C{a + 30 * unit:.1f} {top - 5 * unit:.1f} {b - 42 * unit:.1f} {top + 3.5 * unit:.1f} '
                    f'{b:.1f} {top - 3.6 * unit:.1f}C{b - 30 * unit:.1f} {top + 7.5 * unit:.1f} '
                    f'{a + 42 * unit:.1f} {top - 0.5 * unit:.1f} {a:.1f} {top + 2.2 * unit:.1f}Z"/>')
            x += serif.width(" ", size) + gap
        y += leading
    for name, places in (("faint", faint), ("ink", ink), ("red", red)):
        picture.letters(serif, size, picture.colour[name], places)
    return picture


TIME = "time to save + time to open"


def draw_speed(theme, narrow, serif, regular, bold):
    width, height = (400, 400) if narrow else (840, 440)
    left, right, top, bottom = (44, 4, 14, 50) if narrow else (78, 4, 18, 54)
    small, label = (11, 11.5) if narrow else (13, 14)
    picture = Picture(width, height, theme)
    colour = picture.colour

    def across(ms):
        return left + math.log(ms / 9) / math.log(7500 / 9) * (width - left - right)

    def down(kb):
        return height - bottom - kb / 1280 * (height - top - bottom)

    x, y = across(TITELLUS[1]), down(TITELLUS[0])
    picture.add(f'<rect x="{x:.1f}" y="{top}" width="{width - right - x:.1f}" height="{y - top:.1f}" '
                f'fill="{colour["red"]}" fill-opacity="{colour["wash"]}"/>')
    for kb in range(0, 1251, 250):
        picture.add(f'<path stroke="{colour["line"]}" d="M{left} {down(kb):.1f}H{width - right}"/>')
        name = f"{kb:,} kB" if kb == 1250 and not narrow else f"{kb:,}"
        picture.text(regular, name, left - (6 if narrow else 10), down(kb) + 5, small, colour["quiet"], "end")
    for ms, name in ((10, "10 ms"), (100, "100 ms"), (1000, "1 second")):
        picture.add(f'<path stroke="{colour["quiet"]}" d="M{across(ms):.1f} {down(0):.1f}v5"/>')
        picture.text(regular, name, across(ms), down(0) + 20, small, colour["quiet"], "middle")
    picture.text(regular, TIME, width - right, height - 8, label, colour["ink"], "end")
    if narrow:
        picture.text(regular, "size in kB", 0, height - 8, small, colour["quiet"])

    edge = width - right - (8 if narrow else 14)
    picture.text(regular, "bigger and slower than titellus", edge, top + 26, label, colour["red"], "end")
    row = top + (46 if narrow else 52)
    picture.text(regular, "other formats", edge, row, small, colour["quiet"], "end")
    edge -= regular.width("other formats", small) + 12
    picture.add(f'<circle cx="{edge:.1f}" cy="{row - 4.5}" r="4.5" fill="none" stroke="{colour["dot"]}" '
                'stroke-width="2"/>')
    edge -= 18 if narrow else 22
    picture.text(regular, "JPEG XL", edge, row, small, colour["quiet"], "end")
    edge -= regular.width("JPEG XL", small) + 12
    picture.add(f'<circle cx="{edge:.1f}" cy="{row - 4.5}" r="5.5" fill="{colour["dot"]}"/>')

    for name, kb, ms, is_jxl, place in PROGRAMS:
        px, py = across(ms), down(kb)
        fill, ring, radius = (colour["dot"], colour["page"], 6.5) if is_jxl else (colour["page"], colour["dot"], 5)
        picture.add(f'<circle cx="{px:.1f}" cy="{py:.1f}" r="{radius}" fill="{fill}" stroke="{ring}" '
                    'stroke-width="2"/>')
        dx, dy, anchor = LABELS[place]
        lx = px + dx
        if anchor == "middle":   # keep the name inside the picture
            half = regular.width(name, label) / 2
            lx = min(max(lx, left + half + 2), width - right - half)
        picture.text(regular, name.replace(", effort", "") if narrow else name, lx, py + dy, label, colour["ink"], anchor)
    one = across(TITELLUS_ONE_THREAD)
    picture.add(f'<circle cx="{one:.1f}" cy="{y:.1f}" r="5.5" fill="{colour["red"]}"/>')
    picture.text(regular, "on one thread", one + 11, y + (15 if narrow else 5), small, colour["quiet"])
    picture.add(f'<circle cx="{x:.1f}" cy="{y:.1f}" r="{8 if narrow else 10}" fill="{colour["red"]}"/>')
    size = 16 if narrow else 20
    picture.text(bold, "titellus", max(x, left + bold.width("titellus", size) / 2 + 2), y + (29 if narrow else 36), size,
                 colour["ink"], "middle")
    return picture


def draw_long_page(theme, narrow, serif, regular, bold):
    width, row, top = 400 if narrow else 840, 34 if narrow else 42, 8
    rows = top + row * len(LONG_PAGE) + 4
    height = rows + (24 if narrow else 28)
    name_size, size, thick = (12, 11.5, 16) if narrow else (15, 14, 20)
    left, room = (130, 118) if narrow else (186, 170)
    picture = Picture(width, height, theme)
    colour = picture.colour

    page = (rows - 8, (rows - 8) * 1920 / 20958)   # to scale
    lengths = random.Random(4)
    lines, y = "", 8
    while y < page[0]:
        lines += f"M4 {y:.1f}h{lengths.uniform(6, page[1] - 6):.1f}"
        y += 2.6 if lengths.random() > 0.13 else 5.2
    picture.add(f'<rect x="1" y="4" width="{page[1]:.1f}" height="{page[0]}" fill="none" stroke="{colour["dot"]}"/>'
                f'<path stroke="{colour["pale"]}" d="{lines}"/>')

    for i, (name, kb, time) in enumerate(LONG_PAGE):
        own = name == "titellus"
        font = bold if own else regular
        y = top + i * row + row / 2
        long = kb / LONG_PAGE[-1][1] * (width - left - room)
        picture.text(font, name, left - 10, y + 5, name_size, colour["ink"], "end")
        picture.bar(left, y - thick / 2, long, thick, colour["red" if own else "pale"])
        picture.text(font, f"{kb:,} kB", left + long + 8, y + 5, size, colour["ink"])
        picture.text(font, time, width - 2, y + 5, size, colour["ink" if own else "quiet"], "end")
    picture.text(regular, TIME, width - 2, height - 8, size, colour["ink"], "end")
    return picture


def draw_recordings(theme, narrow, serif, regular, bold):
    width, top, row, thick = (400, 36, 76, 14) if narrow else (840, 40, 72, 17)
    left, room = (0, 62) if narrow else (136, 80)
    name_size, size = (12.5, 11.5) if narrow else (15, 13)
    picture = Picture(width, top + row * len(RECORDINGS) - (6 if narrow else 8), theme)
    colour = picture.colour
    fills = (colour["red"], colour["dot"], colour["pale"])

    x, key = left, 11.5 if narrow else 14
    for name, fill, font in zip(("titellus, lossless", "H.264, lossy", "AV1, lossy"), fills, (bold, regular, regular)):
        picture.add(f'<rect x="{x:.1f}" y="6" width="12" height="12" rx="3" fill="{fill}"/>')
        picture.text(font, name, x + 18, 17, key, colour["ink"])
        x += 18 + font.width(name, key) + (16 if narrow else 28)

    for i, (name, *sizes) in enumerate(RECORDINGS):
        y = top + i * row
        if narrow:
            picture.text(regular, name, 0, y + 11, name_size, colour["ink"])
            y += 18
        else:
            picture.text(regular, name, left - 14, y + thick * 1.5 + 6, name_size, colour["ink"], "end")
        for j, kb in enumerate(sizes):
            at = y + j * (thick + 2)
            base = at + thick / 2 + size * 0.38
            if kb > RECORDINGS_END:   # runs off the picture, with a break in it
                picture.add(f'<path fill="{fills[j]}" d="M{left} {at}H{width}v{thick}H{left}z"/>')
                cut = width - bold.width(f"{kb:,} kB", size) - 32
                for slash in (cut - 11, cut):
                    picture.add(f'<path stroke="{colour["page"]}" stroke-width="4" d="M{slash - 4:.1f} {at + thick + 2}'
                                f'L{slash + 5:.1f} {at - 2}"/>')
                picture.text(bold, f"{kb:,} kB", width - 12, base, size, colour["page"], "end")
                continue
            long = kb / RECORDINGS_END * (width - left - room)
            picture.bar(left, at, long, thick, fills[j])
            picture.text(regular if j else bold, f"{kb:,} kB", left + long + 9, base, size, colour["quiet" if j else "ink"])
    return picture


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    serif = Font("s", sys.argv[1], wght=440)
    regular = Font("r", sys.argv[2], wght=450, opsz=14)
    bold = Font("b", sys.argv[2], wght=680, opsz=14)
    pictures = {"letters": draw_letters, "speed": draw_speed, "long-page": draw_long_page, "recordings": draw_recordings}
    for name, draw in pictures.items():
        for theme in THEMES:
            for narrow in (False, True):
                path = Path(__file__).with_name(f"{name}-{'narrow-' if narrow else ''}{theme}.svg")
                draw(theme, narrow, serif, regular, bold).save(path)


main()
