#!/usr/bin/env python3
"""Takes pictures of web pages with Firefox and Chromium, both without a window.

    web.py LIST [NAME...]

LIST is a table (see pages.tsv). Each browser runs in the sandbox of box.sh with a
fresh profile. The theme is light, dark or clear (light, without a background, Chromium
only). Pictures and a small description of each go to work/SET/ in the cache.
"""
import base64, io, json, os, re, socket, subprocess, sys, time, urllib.request
import websocket
from PIL import Image
from common import CACHE, HERE, begin, publish, rows, there

TILE = 4000  # CSS pixels of height taken at a time from a long page

# Makes the page ready and gives its height, or a sentence that says why it is not the page.
# Notices that hide the page are not part of it.
TIDY = """(async () => {
  if (!/^https?:$/.test(location.protocol)) return 'the browser shows ' + location.href;
  const status = performance.getEntriesByType('navigation')[0]?.responseStatus;
  if (!(status >= 200 && status < 300)) return 'the site answered ' + status;
  document.querySelectorAll('#centralNotice,#siteNotice,.cookie-banner,#cookie-banner,.usa-banner')
    .forEach(e => e.remove());
  if (DARK) document.documentElement.classList.replace('skin-theme-clientpref-day', 'skin-theme-clientpref-night');
  if (LONG) {
    const step = innerHeight, end = Math.min(document.documentElement.scrollHeight, LONG);
    for (let y = 0; y < end; y += step) { scrollTo(0, y); await new Promise(r => setTimeout(r, 120)); }
    scrollTo(0, 0);
    document.querySelectorAll('body *').forEach(e => {
      const p = getComputedStyle(e).position;
      if (p == 'fixed' || p == 'sticky') e.style.setProperty('position', p == 'fixed' ? 'absolute' : 'static', 'important');
    });
  }
  await document.fonts.ready;
  window.takenForAPicture = document.readyState == 'complete';
  return Math.max(document.documentElement.scrollHeight, (document.body || document.documentElement).scrollHeight);
})()"""
# Gone when the browser shows another document than the one that was checked.
SAME = "window.takenForAPicture === true"
MOVED = "the page went on to another one while it was taken"


class Socket:
    def __init__(self, address):
        self.ws = websocket.create_connection(address, timeout=120, suppress_origin=True, max_size=None)
        self.count = 0

    def call(self, method, params=None, **extra):
        self.count += 1
        self.ws.send(json.dumps({"id": self.count, "method": method, "params": params or {}, **extra}))
        while True:
            answer = json.loads(self.ws.recv())
            if answer.get("id") == self.count:
                if "error" in answer:
                    raise RuntimeError(f"{method}: {answer.get('message') or answer['error']}")
                return answer["result"]


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def start(command, page, port):
    env = dict(os.environ, FONTS=page["fonts"]) if page["fonts"] != "-" else dict(os.environ)
    out = CACHE / "work/profiles"
    process = subprocess.Popen([HERE / "box.sh", "--net", out, *command], env=env,
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    for _ in range(200):
        time.sleep(0.2)
        try:
            socket.create_connection(("127.0.0.1", port), 1).close()
            return process
        except OSError:
            if process.poll() is not None:
                raise RuntimeError("the browser stopped")
    process.kill()
    raise RuntimeError("the browser does not answer")


def pieces(page, total):
    """The parts of the page to take, as (top, height) in CSS pixels."""
    if isinstance(total, str):
        raise RuntimeError(total)
    if page["length"] == "view":
        return [(0, int(page["height"]))]
    end = total if page["length"] == "all" else min(total, int(page["length"]))
    return [(y, min(TILE, end - y)) for y in range(0, end, TILE)]


def join(parts, mode="RGB"):
    pictures = [Image.open(io.BytesIO(base64.b64decode(p))).convert(mode) for p in parts]
    joined = Image.new(mode, (pictures[0].width, sum(p.height for p in pictures)))
    y = 0
    for p in pictures:
        joined.paste(p, (0, y))
        y += p.height
    return joined


def tidy(page):
    length = page["length"]
    return TIDY.replace("DARK", str(page["theme"] == "dark").lower()).replace("LONG", "0" if length == "view" else "1e9" if length == "all" else length)


def firefox(page):
    port, scale = free_port(), float(page["scale"])
    prefs = {
        "layout.css.devPixelsPerPx": f'"{scale}"',
        "layout.css.prefers-color-scheme.content-override": "0" if page["theme"] == "dark" else "1",
        "ui.systemUsesDarkTheme": "1" if page["theme"] == "dark" else "0",
        "datareporting.policy.dataSubmissionEnabled": "false",
        "browser.shell.checkDefaultBrowser": "false",
        "app.normandy.enabled": "false",
        "remote.active-protocols": "1",
        "browser.sessionhistory.max_total_viewers": "0",  # Coming back to a page makes a new document.
    }
    text = "".join(f'user_pref("{k}", {v});\\n' for k, v in prefs.items())
    process = start(["bash", "-c", f"mkdir /tmp/p; printf '%b' '{text}' > /tmp/p/user.js; exec firefox --headless "
                     f"--no-remote --profile /tmp/p --remote-debugging-port {port} about:blank"], page, port)
    try:
        for _ in range(50):
            try:
                bidi = Socket(f"ws://127.0.0.1:{port}/session")
                break
            except Exception:
                time.sleep(0.3)
        bidi.call("session.new", {"capabilities": {}})
        tab = bidi.call("browsingContext.getTree")["contexts"][0]["context"]
        size = {"width": int(page["width"]), "height": int(page["height"])}
        bidi.call("browsingContext.setViewport", {"context": tab, "viewport": size})
        try:
            bidi.ws.settimeout(60)
            bidi.call("browsingContext.navigate", {"context": tab, "url": page["url"], "wait": "complete"})
        except websocket.WebSocketTimeoutException:
            raise RuntimeError("still loading after a minute") from None
        bidi.ws.settimeout(180)
        time.sleep(3)
        total = bidi.call("script.evaluate", {"expression": tidy(page), "target": {"context": tab},
                                              "awaitPromise": True})["result"]["value"]
        time.sleep(1)
        parts = []
        for top, height in pieces(page, total):
            clip = {"type": "box", "x": 0, "y": top, "width": size["width"], "height": height}
            parts.append(bidi.call("browsingContext.captureScreenshot",
                                   {"context": tab, "origin": "document", "clip": clip})["data"])
        same = bidi.call("script.evaluate", {"expression": SAME, "target": {"context": tab}, "awaitPromise": False})
        if same["result"]["value"] is not True:
            raise RuntimeError(MOVED)
        return join(parts)
    finally:
        process.terminate()
        process.wait()


def chromium(page):
    port = free_port()
    process = start(["/chrome/chrome-headless-shell-linux64/chrome-headless-shell", "--no-sandbox",
                     f"--remote-debugging-port={port}", "--user-data-dir=/tmp/p", "--hide-scrollbars",
                     "--disable-gpu", "--use-angle=swiftshader", "--enable-unsafe-swiftshader", "about:blank"], page, port)
    try:
        tabs = json.load(urllib.request.urlopen(f"http://127.0.0.1:{port}/json"))
        cdp = Socket(next(t for t in tabs if t["type"] == "page")["webSocketDebuggerUrl"])
        cdp.call("Page.enable")
        view = {"width": int(page["width"]), "height": int(page["height"]),
                "deviceScaleFactor": float(page["scale"]), "mobile": False}
        cdp.call("Emulation.setDeviceMetricsOverride", view)
        cdp.call("Emulation.setEmulatedMedia",
                 {"features": [{"name": "prefers-color-scheme", "value": page["theme"].replace("clear", "light")}]})
        if page["theme"] == "clear":
            cdp.call("Emulation.setDefaultBackgroundColorOverride", {"color": {"r": 0, "g": 0, "b": 0, "a": 0}})
        problem = cdp.call("Page.navigate", {"url": page["url"]}).get("errorText")
        if problem:
            raise RuntimeError(problem)
        for _ in range(120):
            time.sleep(0.5)
            state = cdp.call("Runtime.evaluate", {"expression": "location.href + document.readyState"})
            value = state["result"].get("value", "")
            if value.endswith("complete") and not value.startswith("about:"):
                break
        else:
            raise RuntimeError("still loading after a minute")
        time.sleep(3)
        total = cdp.call("Runtime.evaluate", {"expression": tidy(page), "awaitPromise": True,
                                              "returnByValue": True})["result"]["value"]
        time.sleep(1)
        parts = []
        for top, height in pieces(page, total):
            clip = {"x": 0, "y": top, "width": view["width"], "height": height, "scale": 1}
            parts.append(cdp.call("Page.captureScreenshot",
                                  {"format": "png", "clip": clip, "captureBeyondViewport": True})["data"])
        if cdp.call("Runtime.evaluate", {"expression": SAME})["result"]["value"] is not True:
            raise RuntimeError(MOVED)
        return join(parts, "RGBA" if page["theme"] == "clear" else "RGB")
    finally:
        process.terminate()
        process.wait()


def main():
    wanted, failed = sys.argv[2:], []
    for page in rows(sys.argv[1]):
        if page["name"] not in wanted if wanted else there(page["set"], page["name"]):
            continue
        begin(page["set"], page["name"])
        try:
            picture = (firefox if page["browser"] == "firefox" else chromium)(page)
            if picture.convert("RGB").getcolors(8):
                raise RuntimeError("the picture is nearly empty")
        except Exception as problem:
            print("   FAILED:", re.sub(r"\s+", " ", str(problem))[:300], flush=True)
            failed.append(page["name"])
            continue
        length = "" if page["length"] == "view" else ", the scrolled page joined from tiles"
        # A drawing opened by itself has one licence, a page only one for what the site wrote.
        licence = page["licence"]
        if page["class"] != "diagram":
            licence += " (the text or program); pictures on the page have their own licences"
        made = f"{page['browser']} without a window, viewport {page['width']}x{page['height']}{length}"
        publish(page["set"], page["name"], picture, {
            "class": page["class"], "scale": page["scale"], "theme": page["theme"], "source": page["url"],
            "licence": licence, "made": made, "programs": [page["browser"]],
            "organisations": page["organisation"].split()})
    if failed:
        sys.exit("not made: " + " ".join(failed))


main()
