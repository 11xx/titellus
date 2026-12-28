"""What the scripts share: the cache folder, the lists, downloads and publishing a picture."""
import contextlib, fcntl, hashlib, json, os, pathlib, re, sys, tempfile, unicodedata, urllib.request

HERE = pathlib.Path(__file__).resolve().parent
CACHE = pathlib.Path(os.environ.get("XDG_CACHE_HOME") or pathlib.Path.home() / ".cache") / "titellus/pictures"
AGENT = {"User-Agent": "picture-set-builder/1.0"}
TEXTS = {"class", "scale", "theme", "source", "licence", "made", "sha256"}  # What a description holds,
LISTS = {"programs", "organisations"}  # of identifiers                     # sha256 being that of the PNG file.


def rows(path):
    """The lines of a list as dictionaries. Its first line names the columns."""
    lines = pathlib.Path(path).read_text(encoding="utf-8").splitlines()
    fields = lines[0].removeprefix("# ").split("\t")
    for line in lines[1:]:
        if line.strip() and not line.startswith("#"):
            values = line.split("\t")
            if len(values) != len(fields):
                sys.exit(f"{path}: {len(values)} columns instead of {len(fields)}: {line[:80]}")
            yield dict(zip(fields, values))


def download(address):
    with urllib.request.urlopen(urllib.request.Request(address, headers=AGENT), timeout=120) as answer:
        return answer.read()


def slug(name):
    """An identifier made of the name of a person or an organisation."""
    plain = unicodedata.normalize("NFKD", name).encode("ascii", "ignore").decode().lower()
    return re.sub(r"[^a-z0-9]+", "-", plain).strip("-")


@contextlib.contextmanager
def locked(set_):
    """Gives the folder of the pairs of a set, to one process at a time."""
    folder = CACHE / "work" / set_
    folder.mkdir(parents=True, exist_ok=True)
    with (folder / ".lock").open("w") as file:
        fcntl.flock(file, fcntl.LOCK_EX)
        yield folder


def begin(set_, name):
    """Announces a picture. From here on the set is not DONE, also when making it fails."""
    print(set_, name, flush=True)
    (CACHE / set_ / "DONE").unlink(missing_ok=True)


def publish(set_, name, picture, about):
    """Puts a picture and its description in work/SET/, both or neither. The set is not DONE then.

    The description goes away first and comes back last, so that a script that is killed
    leaves no picture beside the description of another one."""
    (CACHE / "work").mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=CACHE / "work") as stage:
        stage = pathlib.Path(stage)
        picture.save(stage / "picture.png", compress_level=1)
        about = dict(about, sha256=hashlib.sha256((stage / "picture.png").read_bytes()).hexdigest())
        (stage / "about.json").write_text(json.dumps(about, ensure_ascii=False), encoding="utf-8")
        with locked(set_) as folder:
            (CACHE / set_ / "DONE").unlink(missing_ok=True)
            (folder / f"{name}.json").unlink(missing_ok=True)
            os.replace(stage / "picture.png", folder / f"{name}.png")
            os.replace(stage / "about.json", folder / f"{name}.json")


def description(set_, name):
    """The description of a picture. A ValueError says why there is none that can be used."""
    path = CACHE / "work" / set_ / name
    try:
        about = json.loads(path.with_name(f"{name}.json").read_text(encoding="utf-8"))
        digest = hashlib.sha256(path.with_name(f"{name}.png").read_bytes()).hexdigest()
    except FileNotFoundError:
        raise ValueError("not made") from None
    if not (isinstance(about, dict) and all(isinstance(about.get(k), str) for k in TEXTS)
            and all(isinstance(about.get(k), list) and all(isinstance(i, str) for i in about[k]) for k in LISTS)):
        raise ValueError("its description has another form, make it again")
    if about["sha256"] != digest:
        raise ValueError("its description is that of another picture, make it again")
    return about


def there(set_, name):
    try:
        return bool(description(set_, name))
    except ValueError:
        return False


def scene_about(scene):
    """The description of a picture out of the settings of its scene."""
    shown = [line.split(" ", 2) for line in scene["shows"].splitlines()]
    manager = [] if scene["manager"] == "none" else [scene["manager"].removesuffix("-session")]
    return {
        "class": scene["class"], "scale": scene["scale"], "theme": scene["theme"],
        "programs": list(dict.fromkeys(scene["programs"].split() + manager)),
        "organisations": [who for ids, _, _ in shown for who in ids.split(",")],
        "source": " ; ".join(address for _, address, _ in shown) or "only the programs",
        "licence": " ; ".join(licence for _, _, licence in shown) or "only the programs",
        "made": f"drawn on an invisible X display (Xvfb) of {scene['size']}, window manager "
                f"{scene['manager']}, fonts {scene['fonts']}"}
