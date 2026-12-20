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
if 'localStorage.setItem' not in page or 'try{localStorage.setItem' not in page: bad.append("language choice is not remembered inside try/catch")
if "EN</button>" not in page or "हिं</button>" not in page: bad.append("language switch missing")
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
if not re.search(r"\.brand span\{font:700 17px/1 var\(--brand\)", page): bad.append("wordmark is not set in Unbounded")
# 5. contrast
def lum(c):
    r = [int(c[i:i+2], 16) / 255 for i in (1, 3, 5)]
    r = [x / 12.92 if x <= .03928 else ((x + .055) / 1.055) ** 2.4 for x in r]
    return .2126 * r[0] + .7152 * r[1] + .0722 * r[2]
def ratio(a, b):
    x, y = sorted((lum(a), lum(b)), reverse=True); return (x + .05) / (y + .05)
css = re.search(r"<style>(.*)</style>", page, re.S).group(1)
dark = dict(re.findall(r"--(\w[\w-]*):(#[0-9A-Fa-f]{6})", css.split("@media")[0]))
light = dict(dark); light.update(dict(re.findall(r"--(\w[\w-]*):(#[0-9A-Fa-f]{6})", re.search(r"prefers-color-scheme:light\)\{:root\{(.*?)\}\}", css).group(1))))
for name, t in (("dark", dark), ("light", light)):
    for fg, bg in (("ink", "bg"), ("mute", "bg"), ("mute", "bg2"), ("accent", "bg"), ("accent", "bg2"), ("on-accent", "accent")):
        r = ratio(t[fg], t[bg])
        if r < 4.5: bad.append(f"{name}: {fg} on {bg} = {r:.2f}")
        print(f"{name:5} {fg:9} on {bg:6} {r:5.2f}")
print("\n".join(bad) or "site checks passed")
sys.exit(1 if bad else 0)
