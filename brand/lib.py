"""The one place that knows the logo, fonts, colours, spacing and card types. Products import this; they never hold their own copy.
Change something in brand/ and run python3 brand/build.py."""
import json, html, pathlib, re, shutil, subprocess
BRAND = pathlib.Path(__file__).parent
def _j(*p): return json.loads(BRAND.joinpath(*p).read_text())
COLORS, TYPE, SPACE = _j("tokens", "colors.json"), _j("tokens", "type.json"), _j("tokens", "space.json")
TILES, CARDS, MENU = _j("logo", "tiles.json"), _j("components", "cards.json"), _j("components", "menu.json")
e = html.escape

# ---- colours / type
def vars_css(theme): return "".join("--%s:%s;" % (k, v) for k, v in COLORS["themes"][theme].items())
def stack(name): return TYPE["families"][name]["css"]
def font_vars(): return "--mono:%s;--sans:%s;--brand:%s;--display:%s;" % (stack("mono"), stack("sans"), stack("brand"), stack("display"))
def font_faces(prefix="fonts/"):
    out = ""
    for fam in TYPE["families"].values():
        for f in fam["faces"]:
            out += '@font-face{font-family:"%s";src:url(%s%s) format("%s");font-weight:%d;font-display:swap%s}\n' % (
                f["family"], prefix, f["file"], f["file"].rsplit(".", 1)[1], f["weight"], (";unicode-range:" + f["range"]) if "range" in f else "")
    return out
def font_files(): return sorted({f["file"] for fam in TYPE["families"].values() for f in fam["faces"]} | set(TYPE["licences"]))

# ---- logo
def mark_paths(): return re.findall(r' d="([^"]+)"', (BRAND / "logo" / "mark.svg").read_text())
def mark_svg(cls="logo", fill="currentColor"):
    return '<svg class="%s" viewBox="96 111 361 346" aria-hidden="true" fill="%s">%s</svg>' % (cls, fill, "".join('<path d="%s"/>' % d for d in mark_paths()))
SIZES = _j("logo", "sizes.json")
def tile_svg(product, safe=1.0):
    t, c = TILES["tile"], TILES["products"][product]
    tr = t["transform"]
    if safe != 1.0:  # shrink the mark around the tile centre
        h = t["size"] / 2
        tr = "translate(%g %g) scale(%g) translate(%g %g) %s" % (h, h, safe, -h, -h, tr)
    g = "".join('\n    <path fill="%s" d="%s"/>' % (c["fg"], d) for d in mark_paths())
    return ('<svg xmlns="http://www.w3.org/2000/svg" width="%d" height="%d" viewBox="0 0 %d %d">\n  <rect width="%d" height="%d" fill="%s"/>\n  <g transform="%s">%s\n  </g>\n</svg>\n'
            % (t["size"], t["size"], t["size"], t["size"], t["size"], t["size"], c["bg"], tr, g))

def export_size(dest, product, name):
    """Write one PNG at exactly the size its place needs."""
    spec = SIZES["sizes"][name]; dest = pathlib.Path(dest)
    svg = dest / (".%s.svg" % name); svg.write_text(tile_svg(product, spec["safe"]))
    subprocess.run(["rsvg-convert", "-w", str(spec["px"]), "-h", str(spec["px"]), str(svg), "-o", str(dest / (name + ".png"))], check=True)
    svg.unlink()

# ---- writing into a product folder
def sync(dest, product, fonts=True, icons=True):
    dest = pathlib.Path(dest)
    if fonts:
        (dest / "fonts").mkdir(exist_ok=True)
        want = set(font_files())
        for f in (dest / "fonts").iterdir():
            if f.name not in want: f.unlink()
        for n in want: shutil.copyfile(BRAND / "fonts" / n, dest / "fonts" / n)
    if icons:
        (dest / "logo.svg").write_text(tile_svg(product)); (dest / "favicon.svg").write_text(tile_svg(product, SIZES["sizes"]["favicon-32"]["safe"]))
        for n in SIZES["web_set"]: export_size(dest, product, n)

# ---- cards (renderer used by every menu panel and section)
def card_css():
    k = CARDS["tokens"]
    return (".card2{display:flex;align-items:center;gap:%dpx;padding:%dpx;border:1px solid var(--grey-line);border-radius:%dpx;text-align:left}"
            ".card2 .body{flex:1;min-width:0;display:flex;flex-direction:column}.card2 .t{font-weight:700}.card2 .n{font-size:14px;color:var(--muted)}"
            ".card2 .arrow{flex:0 0 auto;margin-left:auto}.card2 .ic{flex:0 0 %dpx;width:%dpx;height:%dpx}"
            ".card2 .badge{margin-left:8px;font:400 11px var(--mono);color:var(--orange);border:1px solid var(--orange-line);border-radius:999px;padding:1px 8px}"
            % (k["gap"] + 4, k["padding"], k["radius"], k["icon"], k["icon"], k["icon"]))
def validate_card(kind, **f):
    """Refuse a card that does not follow its type (fields, note length, stat source)."""
    spec = CARDS["types"][kind]
    missing = [x for x in spec["fields"] if x not in f]
    extra = [x for x in f if x not in spec["fields"] + spec["optional"] and not x.endswith("_hi")]
    assert not missing and not extra, "card %s: missing %s extra %s" % (kind, missing, extra)
    if "note" in f: assert len(f["note"]) <= spec["note_max"], "note too long: " + f["note"]
    if kind == "stat": assert f["source"], "a stat needs its source"
    return f
