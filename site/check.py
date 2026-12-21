#!/usr/bin/env python3
"""Checks for site/: menu equals the live part of sitemap.json, no dead local anchor, no script, colour contrast (WCAG AA)."""
import json, re, sys, pathlib, subprocess
here = pathlib.Path(__file__).parent
M = json.loads((here / "sitemap.json").read_text())
page = (here / "index.html").read_text()
bad = []
# 1. page is current
subprocess.run([sys.executable, str(here / "build.py")], check=True, stdout=subprocess.DEVNULL)
if (here / "index.html").read_text() != page: bad.append("index.html is not up to date: run site/build.py")
hrefs = set(re.findall(r'href="([^"]+)"', page))
# 2. every live entry is drawn, every non-live one is not
for g in M["groups"]:
    for i in g["items"]:
        if i["live"] and i["url"] not in hrefs: bad.append("live but not drawn: " + i["title"])
        if not i["live"] and i["url"] in hrefs: bad.append("not live but drawn: " + i["title"])
for i in M["top_links"]:
    if not i["live"] and i["url"] in hrefs: bad.append("not live but drawn: " + i["title"])
# 3. local links must point at a real id
for h in hrefs:
    if h.startswith("#") and f'id="{h[1:]}"' not in page: bad.append("dead anchor " + h)
    if h.startswith("/") and h != "/": bad.append("local page that does not exist: " + h)
# 4. each site links to the others (and back): all four sites appear in the footer/menu/cards
for k, s in M["sites"].items():
    if k != "chain" and s.get("live", True) and s["url"] not in hrefs: bad.append("no link to " + k)
    if not s.get("live", True) and s["url"] in hrefs: bad.append("site not live but linked: " + k)
# 4b. one inline script only (the language switch); no script from outside
scripts = re.findall(r"<script\b([^>]*)>", page, re.I)
if len(scripts) != 1 or "src" in scripts[0].lower(): bad.append("expected exactly one inline script, found %r" % scripts)
# 4c. every English text has a Hindi twin, and the Hindi is real Devanagari unless it is a name
en = re.findall(r'<span lang="en">(.*?)</span><span lang="hi">(.*?)</span>', page)
if len(en) != page.count('<span lang="en">') or len(en) != page.count('<span lang="hi">'): bad.append("English/Hindi spans are not paired")
for a, h in en:
    if not h.strip(): bad.append("empty Hindi for: " + a)
    elif not re.search(r"[\u0900-\u097F]", h) and h != a and not re.fullmatch(r"[\w\-/ .]+", h): bad.append("Hindi without Devanagari: " + h)
for need in ("closeAll(this)", 'e.key==="Escape"', 'e.target.closest(".dd")'):
    if need not in page: bad.append("menu: only one panel may be open (missing %s)" % need)
if 'localStorage.setItem' not in page or 'try{localStorage.setItem' not in page: bad.append("language choice is not remembered inside try/catch")
if "EN</button>" not in page or "हिं</button>" not in page: bad.append("language switch missing")
# 4e. the logo on the page is the owner's file (site/logo.svg): same three paths, at least 44 px wide on phones
logo = (here / "logo.svg").read_text()
for d in re.findall(r' d="([^"]+)"', logo):
    if d not in page: bad.append("logo path not on the page (page logo differs from site/logo.svg)")
if not re.search(r"\.brand svg\{width:(4[4-9]|[5-9]\d)px", page): bad.append("mark smaller than 44 px")
for f in ("favicon.svg", "apple-touch-icon.png"):
    if not (here / f).exists(): bad.append("missing " + f)
if 'href="favicon.svg"' not in page: bad.append("favicon not linked")
# 4d. fonts: all from our own folder, each with its licence, the agreed families only
urls = re.findall(r"url\(([^)]+)\)", page)
for u in urls:
    if not u.startswith("fonts/") or not (here / u).exists(): bad.append("font not in site/fonts: " + u)
if re.search(r"https?://[^\"' )]*(fonts\.g|gstatic|typekit)", page): bad.append("font from an outside server")
for fam in re.findall(r'font-family:"([^"]+)"', page):
    if fam not in ("Space Grotesk", "Unbounded", "IBM Plex Mono", "Mukta"): bad.append("font family not agreed: " + fam)
if re.search(r"poppins|orbitron", page, re.I): bad.append("Poppins/Orbitron used")
for lic in ("unbounded", "spacegrotesk", "ibmplexmono", "mukta"):
    if not (here / "fonts" / ("OFL-%s.txt" % lic)).exists(): bad.append("licence file missing: " + lic)
if not re.search(r"\.brand span\{font:700 22px/1 var\(--brand\)", page): bad.append("wordmark is not set in Unbounded")
# 5. contrast
def lum(c):
    r = [int(c[i:i+2], 16) / 255 for i in (1, 3, 5)]
    r = [x / 12.92 if x <= .03928 else ((x + .055) / 1.055) ** 2.4 for x in r]
    return .2126 * r[0] + .7152 * r[1] + .0722 * r[2]
def ratio(a, b):
    x, y = sorted((lum(a), lum(b)), reverse=True); return (x + .05) / (y + .05)
css = re.search(r"<style>(.*)</style>", page, re.S).group(1)
tok = dict(re.findall(r"--([\w-]+):(#[0-9A-Fa-f]{6})", css.split("}")[ [k for k, x in enumerate(css.split("}")) if "--bg:" in x][0] ]))
for fg, bg in (("white", "bg"), ("white", "surface"), ("muted", "bg"), ("muted", "surface"), ("orange", "bg"), ("orange", "surface"), ("glow", "bg"), ("glow", "surface")):
    r = ratio(tok[fg], tok[bg])
    if r < 4.5: bad.append(f"{fg} on {bg} = {r:.2f}")
    print(f"{fg:7} on {bg:8} {r:5.2f}")
print("\n".join(bad) or "site checks passed")
sys.exit(1 if bad else 0)
