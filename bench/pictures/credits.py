#!/usr/bin/env python3
"""Lists who made the pictures on the pages of Wikimedia, and under which licence.

    credits.py pages.tsv SET

Writes SET/credits.tsv from what the sites tell about the files a page uses at the moment.
A capture may show only a part of them.
"""
import html, json, os, re, sys, time, urllib.parse
from common import CACHE, download, rows

SITES = ("wikipedia.org", "wikivoyage.org", "commons.wikimedia.org")


def files(site, title):
    """Name, author, licence and address of each file that a page uses."""
    query = {"action": "query", "format": "json", "formatversion": 2, "titles": title, "redirects": 1,
             "generator": "images", "gimlimit": 50, "prop": "imageinfo", "iiprop": "extmetadata|url",
             "iiextmetadatafilter": "Artist|LicenseShortName"}
    more = {}
    while more is not None:
        time.sleep(8)  # The sites refuse whoever asks faster.
        answer = json.loads(download(f"https://{site}/w/api.php?" + urllib.parse.urlencode(query | more)))
        more = answer.get("continue")
        for file in answer["query"]["pages"]:
            for info in file.get("imageinfo", []):
                about = {k: " ".join(html.unescape(re.sub(r"<[^>]*>", " ", str(v["value"]))).split())
                         for k, v in info["extmetadata"].items()}
                yield (file["title"].split(":", 1)[1], about.get("Artist") or "not named",
                       about.get("LicenseShortName") or "not named", info["descriptionurl"])


lines = [("picture", "file", "author", "licence", "address")]
for page in rows(sys.argv[1]):
    address = urllib.parse.urlsplit(page["url"])
    if page["set"] == sys.argv[2] and address.netloc.endswith(SITES) and address.path.startswith("/wiki/"):
        print(page["name"], flush=True)
        title = urllib.parse.unquote(address.path.removeprefix("/wiki/"))
        lines += [(page["name"], *file) for file in sorted(set(files(address.netloc, title)))]
target = CACHE / sys.argv[2] / "credits.tsv"
target.parent.mkdir(parents=True, exist_ok=True)
target.with_suffix(".tmp").write_text("\n".join("\t".join(line) for line in lines) + "\n", encoding="utf-8")
os.replace(target.with_suffix(".tmp"), target)
