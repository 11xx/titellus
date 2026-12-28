# Real pictures

These scripts make three sets of pictures for measuring titellus: real screens,
drawn by real programs, and photographs. The pictures themselves are never stored
here. They go to `$XDG_CACHE_HOME/titellus/pictures` (or `~/.cache/...`).

- `tune/`: to try ideas on.
- `check/`: to see whether an idea that helped `tune/` helps elsewhere too.
- `held/`: held out. Measure it rarely, and do not look at it, or at the lines of
  the lists that begin with `held`, while tuning.

The sets are split by source and not by picture. Every program that is seen and every
organisation or person whose work is shown has an identifier, written in the manifest.
`finish.py` refuses a set when one of its identifiers is also in another set. The only
exceptions are in `shared.tsv`, with the reason: the two browser engines and the two
engines that draw PDF files. Toolkits (GTK with its Adwaita look, Qt with its icons),
generators of web pages such as Sphinx, and the fonts that scripts such as Chinese and
Arabic fall back to are shared as well and have no identifier.

## What is in a set

| Class | What it is |
| --- | --- |
| web | public pages in Firefox and Chromium, light and dark, scale 1 to 2 |
| long | whole scrolled pages, from about 12000 to 114000 pixels high; most are cut at a limit in `pages.tsv` |
| document | pages of PDF files through poppler, mupdf and real viewers |
| code | editors and terminals, with grey and with coloured (LCD) text edges |
| interface | single programs and web applications |
| desktop | several windows over a wallpaper |
| map, diagram | maps of national agencies, SVG drawings, figures; some with transparency |
| photo | photographs scaled down by 2 or more; names ending in `decoded` still carry the marks of JPEG |

Each set is a folder with

- `NAME.png`: 8 bits, RGB, or RGBA where a picture really has transparency;
- `NAME.tpic`: the same pixels for programs without a PNG reader. 16 bytes come
  first: `TPIC`, then width, height and channels as little-endian 32-bit numbers.
  The rows follow without padding;
- `manifest.tsv`: for each picture its class, size, scale, theme and how it was made.
  `source` and `licence` are about what is shown, `program_sources` has the address and
  the licence of each program that drew it, `programs` and `organisations` are the
  identifiers, `use` is the same everywhere: for measuring only, not passed on.
  `work_sha256` is the SHA-256 of the PNG file in `work/` that both files were made from;
- `credits.tsv`, in a set with pages of Wikimedia: author and licence of each file that
  those pages use, as the sites tell them, with `not named` where they tell none: look
  at the page of the file then. A capture may show only a part of them;
- `DONE`: there once the set is complete.

## Licences

The captures are for measuring on the machine that made them, and are not passed on.
What is shown keeps its own licence. For a web page the manifest names the licence of
the text or program only. The pictures on a page have their own authors and licences, which
are listed for the pages of Wikimedia alone. Whoever wants to publish a capture has to
clear each of them first.

## Making the sets

This needs Arch Linux. `./needs.sh` lists the programs, fonts and Python modules that are
missing, with their packages. Other programs are unpacked into the cache folder by
`programs.sh` and never installed, so run `needs.sh` again after it.

```sh
./programs.sh                 # other programs, and Chromium without a window
./needs.sh
./material.sh                 # source code, papers and tables to show
python3 photos.py photos.tsv  # slow on purpose, and first: scenes use some of them
python3 maps.py maps.tsv
python3 documents.py documents.tsv
python3 plots.py
python3 web.py pages.tsv
python3 credits.py pages.tsv tune  # some minutes, with pauses between requests
./screens.sh
for set in tune check held; do python3 finish.py $set --sheet /tmp/$set.png; done
```

A picture that exists is not made again by the Python scripts: delete it from
`work/SET/` first, or name it (`python3 web.py pages.tsv NAME`, `./screens.sh NAME`).

A picture replaces the one before it only together with its description, and only when
all checks passed. Otherwise the script names what failed and ends with an error.

- `web.py`: the site answered with success, the page loaded within a minute, it was the
  same document from the check to the last shot, and the picture is not nearly empty.
- `screens.sh`: the scene ran to its end, each of its windows was there with the right
  size, and the picture has the size of the scene and is not nearly empty. Of a browser
  in a scene only the title of the window is checked. This keeps out most pages about
  errors, but does not show that the site answered with success or that the page had
  finished loading.

`finish.py` refuses a set in which a picture is missing, or stands beside a description of
another form or of another picture: each description holds the SHA-256 of its PNG file.
On a busy machine a program may crash while it starts (Geany does so when its loader of
icons fails): play that scene again.

`DONE` goes away as soon as a picture is begun, also when making it fails, and whenever
`finish.py` runs. So look at the sheets each time, the scenes with a browser above all: a
page may have changed, be half loaded, or show an error. Then `touch SET/DONE`.

Web pages change, so a set made again is alike but not equal. Compare results only
between runs on the same files.

## How the machine stays out of the pictures

`box.sh` runs every program in a sandbox with an empty home, the user `user`, the
host `desk`, its own processes and its own temporary files. It has no way to the real
display. Most scenes have no network either. Fonts, their hinting and their coloured
edges come from the `fonts` setting of each picture, not from the machine.

Requests carry a plain name and nothing about the person who runs the scripts, whose
settings for curl and git are not read. They go out one at a time, with pauses for
originals of photographs.

Maps come only from providers whose terms allow it, linked in `maps.tsv`, and as one file
or one request for each map. Never take them from tile servers such as
tile.openstreetmap.org: their terms forbid fetching tiles that nobody is looking at.
