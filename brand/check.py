#!/usr/bin/env python3
"""Brand check: products hold only what brand/ gives them (logo, fonts, colours)."""
import pathlib, re, sys
here = pathlib.Path(__file__).parent; root = here.parent
sys.path.insert(0, str(here)); import lib
bad = []
PRODUCTS = {"site": "chain", "docs-site": "docs", "explorer": None}
for d, prod in PRODUCTS.items():
    p = root / d
    if prod:  # tile icons must equal the brand tile
        for n, sf in (("logo.svg", 1.0), ("favicon.svg", lib.SIZES["sizes"]["favicon-32"]["safe"])):
            if (p / n).read_text() != lib.tile_svg(prod, sf): bad.append("%s/%s differs from brand tile" % (d, n))
    if (p / "logo.svg").read_text() != lib.tile_svg(prod or "explorer"): bad.append("%s/logo.svg differs from brand" % d)
    if prod:
        have = {f.name for f in (p / "fonts").iterdir()}
        if have != set(lib.font_files()): bad.append("%s/fonts differs from brand/fonts: %s" % (d, sorted(have ^ set(lib.font_files()))))
        for f in have:
            if (p / "fonts" / f).read_bytes() != (here / "fonts" / f).read_bytes(): bad.append("%s/fonts/%s differs" % (d, f))
# builders must take colours / logo / fonts from brand, not carry their own
for b in ("site/build.py", "docs-site/build.py", "explorer/build.py"):
    s = (root / b).read_text()
    if "import lib" not in s: bad.append(b + " does not use brand/lib.py")
    if re.search(r'url\(fonts/', s): bad.append(b + " holds its own logo or font face")
for b in ("site/build.py", "docs-site/build.py", "explorer/page.src.html"):
    s = (root / b).read_text()
    for name, v in lib.COLORS["themes"]["site"].items():
        if re.match(r"^#[0-9A-Fa-f]{6}$", v) and name in ("bg", "orange") and v.lower() in s.lower() and b != "explorer/page.src.html":
            bad.append("%s repeats brand colour %s=%s" % (b, name, v))
# logo path: one copy only
marks = lib.mark_paths()
for f in list((root / "site").glob("*.py")) + list((root / "docs-site").glob("*.py")) + [root / "explorer/build.py", root / "explorer/page.src.html"]:
    if any(m[:40] in f.read_text() for m in marks): bad.append("%s holds a copy of the logo path" % f.relative_to(root))
# icon sizes: each PNG has exactly the size its place needs; maskable marks stay inside Android's safe circle
import tempfile
from PIL import Image
with tempfile.TemporaryDirectory() as tmp:
    for name, spec in lib.SIZES["sizes"].items():
        lib.export_size(tmp, "chain", name)
        im = Image.open(pathlib.Path(tmp) / (name + ".png")).convert("RGB")
        if im.size != (spec["px"], spec["px"]): bad.append("%s is %s, needs %d" % (name, im.size, spec["px"]))
        if name != "logo-400":  # every place except the master keeps a visible margin of background on all four sides
            bgc, n = im.getpixel((0, 0)), im.size[0]
            xs = [x for x in range(n) for y in range(n) if im.getpixel((x, y)) != bgc]
            ys = [y for x in range(n) for y in range(n) if im.getpixel((x, y)) != bgc]
            m = min(min(xs), min(ys), n - 1 - max(xs), n - 1 - max(ys)) / n
            if m < 0.12: bad.append("%s: margin %.1f%% is under 12%%" % (name, m * 100))
        if spec.get("crop"):
            bg, n, far = im.getpixel((0, 0)), im.size[0], 0
            for x in range(n):
                for y in range(n):
                    if im.getpixel((x, y)) != bg and ((x - n / 2) ** 2 + (y - n / 2) ** 2) ** .5 > 0.4 * n: far += 1
            if far > 4: bad.append("%s: mark leaves the safe circle (%d px)" % (name, far))
for d, prod in (("site", "chain"), ("docs-site", "docs")):
    for n in lib.SIZES["web_set"]:
        if Image.open(root / d / (n + ".png")).size != (lib.SIZES["sizes"][n]["px"],) * 2: bad.append("%s/%s.png has the wrong size" % (d, n))
# card rules
for kind, f in (("link", dict(title="t", note="n", url="#")),):
    lib.validate_card(kind, **f)
for kind, f, ok in (("stat", dict(label="x", value="1", source=""), False), ("link", dict(title="t", note="x" * 500, url="#"), False)):
    try: lib.validate_card(kind, **f); r = True
    except (AssertionError, KeyError): r = False
    if r != ok: bad.append("card rule %s not enforced" % kind)
if bad: print("\n".join(bad)); sys.exit(1)
print("brand checks passed")
