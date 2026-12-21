#!/usr/bin/env python3
"""docs-site checks: pages are current, every local link lands on a real page, every page links back to the main site, no script."""
import re, sys, pathlib, subprocess
here = pathlib.Path(__file__).parent
before = {p.name: p.read_text() for p in here.glob("*.html")}
subprocess.run([sys.executable, str(here / "build.py")], check=True, stdout=subprocess.DEVNULL)
after = {p.name: p.read_text() for p in here.glob("*.html")}
bad = []
if before != after: bad.append("docs-site is not up to date: run docs-site/build.py")
for name, page in after.items():
    if "<script" in page.lower(): bad.append(name + ": script")
    for u in re.findall(r"url\(([^)]+)\)", page):
        if not (here / u).exists(): bad.append(name + ": font missing " + u)
    if "https://tazvera.com/" not in page: bad.append(name + ": no link back to tazvera.com")
    for h in re.findall(r'href="([^"]+)"', page):
        if re.match(r"(https?:|mailto:)", h): continue
        f, _, frag = h.partition("#")
        if f and f not in after and not (here / f).exists(): bad.append("%s: broken link %s" % (name, h))
        elif frag:
            t = after[f] if f else page
            if 'id="%s"' % frag not in t: bad.append("%s: broken anchor %s" % (name, h))
logo = (here / "logo.svg").read_text()
for d in re.findall(r' d="([^"]+)"', logo):
    if d not in after["index.html"]: bad.append("page logo differs from docs-site/logo.svg")
for f in ("favicon.svg", "apple-touch-icon.png", "logo.svg"):
    if not (here / f).exists(): bad.append("missing " + f)
print("\n".join(bad[:40]) or "docs-site checks passed (%d pages)" % len(after))
sys.exit(1 if bad else 0)
