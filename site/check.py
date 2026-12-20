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
    if k != "chain" and s["url"] not in hrefs: bad.append("no link to " + k)
if "<script" in page.lower(): bad.append("script tag")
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
