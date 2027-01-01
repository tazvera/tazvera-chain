#!/usr/bin/env python3
"""Checks for site/: menu equals the live part of sitemap.json, no dead local anchor, no script, colour contrast (WCAG AA)."""
import json, re, sys, pathlib, subprocess
here = pathlib.Path(__file__).parent
M = json.loads((here / "sitemap.json").read_text())
page = (here / "index.html").read_text()
bad = []
# 1. page is current
STUBS = tuple(i["page"].strip("/") + ".html" for g in M["architecture"]["groups"] for i in g["items"] if i["status"] != "ready")
GEN = ("privacy.html", "terms.html", "wallet.html", "sitemap.xml", "robots.txt") + STUBS
before = {n: (here / n).read_text() if (here / n).exists() else "" for n in GEN}
subprocess.run([sys.executable, str(here / "build.py")], check=True, stdout=subprocess.DEVNULL)
if (here / "index.html").read_text() != page: bad.append("index.html is not up to date: run site/build.py")
for n in GEN:
    if (here / n).read_text() != before[n]: bad.append(n + " is not up to date: run site/build.py")
hrefs = set(re.findall(r'href="([^"]+)"', page))
# 2. every button of the architecture map is drawn, and leads to a page of ours (a ready page, or the page we built for it)
for g in M["architecture"]["groups"]:
    for i in g["items"]:
        h = i["url"] if i["status"] == "ready" else i["page"]
        if h not in hrefs: bad.append("button not drawn: " + i["title"])
        if i["status"] != "ready" and "docs.tazvera.com" in h: bad.append("button leads to a site that does not answer yet: " + i["title"])
# 3. local links must point at a real id
for h in hrefs:
    if h.startswith("#") and f'id="{h[1:]}"' not in page: bad.append("dead anchor " + h)
    if h.startswith("/") and h != "/":
        slug = h.split("#")[0].strip("/")
        redirected = any(r["source"] == "/" + slug and r["destination"] == "/" + slug + ".html" for r in json.loads((here / "vercel.json").read_text())["redirects"])
        if not ((here / (slug + ".html")).exists() and redirected): bad.append("local page that does not exist: " + h)
    if re.fullmatch(r"[\w-]+\.html", h) and not (here / h).exists(): bad.append("linked page missing: " + h)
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
    if fam not in ("General Sans", "Clash Display", "Britney", "IBM Plex Mono", "Noto Sans Devanagari"): bad.append("font family not agreed: " + fam)
if re.search(r"poppins|orbitron", page, re.I): bad.append("Poppins/Orbitron used")
for lic in ("GeneralSans-ITF-FFL", "ClashDisplay-ITF-FFL", "Britney-ITF-FFL", "NotoSansDevanagari-OFL", "IBMPlexMono-OFL"):
    if not (here / "fonts" / (lic + ".txt")).exists(): bad.append("licence file missing: " + lic)
if not (here / "icons" / "LICENSE-Apache-2.0.txt").exists(): bad.append("icon licence missing")
for svg in re.findall(r'<svg[^>]*class="icon".*?</svg>', page, re.S):
    if not any(re.search(r'<path d="([^"]+)"', f.read_text()).group(1) in svg for f in (here / "icons").glob("*.svg")):
        bad.append("icon not taken from site/icons")
if not re.search(r"\.brand span\{font:700 \d+px/1 var\(--brand\)", page): bad.append("wordmark is not set in the brand font")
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
# 4d. vercel.json: valid, old public addresses keep working (the wallet app links to /privacy.html and /terms.html, old links to /chain/)
try:
    vj = json.loads((here / "vercel.json").read_text())
    src = {r["source"] for r in vj.get("redirects", [])}
    for need in ("/chain/", "/privacy", "/terms", "/wallet"):
        if need not in src: bad.append("vercel.json has no redirect for " + need)
    # the AI Companion is a separate, special project: this site must not point to it (owner's decision 2026-12-27)
    for r in vj.get("redirects", []):
        if "companion" in r.get("destination", "").lower() or r["source"].rstrip("/") == "/ai": bad.append("vercel.json must not link the AI Companion: " + r["source"])
    if not any(h["source"] == "/(.*)" and any(x["key"] == "X-Content-Type-Options" for x in h["headers"]) for h in vj.get("headers", [])): bad.append("vercel.json lacks the security headers")
except Exception as ex: bad.append("vercel.json: %s" % ex)
# 5. legal pages. The wording belongs to the owner: site/legal/*.main.html is the text copied word for word from the wallet repo.
#    Changing it on purpose means changing its hash here in the same commit, so nobody edits it by accident.
import hashlib
LEGAL_SHA = {"privacy": "34ee6f6aef9a54d015bbbdb84ac9d30930a0de1f50afe099ffadb0bf4b3877ae",
             "terms": "e436846173de201c3311ea83b9d1dd3c575317dc77f5d5812ab052891437ec9d"}
def plain(h): return re.sub(r"\s+", " ", re.sub(r"<[^>]+>", " ", h)).strip()
for slug, sha in LEGAL_SHA.items():
    srcf = here / "legal" / (slug + ".main.html"); pgf = here / (slug + ".html")
    if hashlib.sha256(srcf.read_bytes()).hexdigest() != sha: bad.append("%s: legal wording changed (update its hash in check.py only if the owner approved)" % slug)
    if not pgf.exists(): bad.append(slug + ".html missing"); continue
    pg = pgf.read_text(); m = re.search(r'<main id="main" class="legal">(.*?)</main>', pg, re.S)
    if not m: bad.append(slug + ".html has no legal main"); continue
    if plain(m.group(1)) != plain(srcf.read_text()): bad.append(slug + ".html text differs from site/legal source")
    if m.group(1).count('lang="en"') != m.group(1).count('lang="hi"') or not m.group(1).count('lang="en"'): bad.append(slug + ": English and Hindi spans are not paired")
    if "data-en" in pg or "data-hi" in pg: bad.append(slug + ": old data-en/data-hi left")
    if "contact@tazvera.com" not in pg or "Last updated" not in pg: bad.append(slug + ": contact or date missing")
    sc = re.findall(r"<script\b([^>]*)>", pg, re.I)
    if len(sc) != 1 or "src" in sc[0].lower(): bad.append(slug + ": expected exactly one inline script")
    if 'href="%s.html"' % slug not in page: bad.append(slug + ".html is not linked from the home page footer")
# 6. wallet page: same frame, paired English/Hindi, one script, only claims the wallet can back up
wp = (here / "wallet.html").read_text()
wm = re.search(r'<main id="main" class="wl">(.*?)</main>', wp, re.S)
if not wm: bad.append("wallet.html has no wallet main")
else:
    wt = wm.group(1)
    if wt.count('lang="en"') != wt.count('lang="hi"') or not wt.count('lang="en"'): bad.append("wallet.html: English and Hindi spans are not paired")
    for h in re.findall(r'<span lang="hi">(.*?)</span>', wt):
        if not re.search(r"[\u0900-\u097F]", h): bad.append("wallet.html: Hindi without Devanagari: " + h)
    if "https://app.tazvera.com/" not in wt: bad.append("wallet.html does not link to the wallet app")
    # the wallet has English and Hindi only, no Android download is live, WalletConnect is not live, no money promises
    for phrase in ("your language", "Marathi", "Gujarati", "Tamil", "Telugu", "Kannada", "Malayalam", "Bengali", "APK", "WalletConnect", "real money", "quantum", "guarantee", "insured", "audited"):
        if phrase.lower() in plain(wt).lower(): bad.append("wallet.html makes a claim the wallet cannot back up: " + phrase)
wsc = re.findall(r"<script\b([^>]*)>", wp, re.I)
if len(wsc) != 1 or "src" in wsc[0].lower(): bad.append("wallet.html: expected exactly one inline script")
sm = (here / "sitemap.xml").read_text()
for u in ("https://tazvera.com/", "https://tazvera.com/wallet.html", "https://tazvera.com/privacy.html", "https://tazvera.com/terms.html"):
    if "<loc>%s</loc>" % u not in sm: bad.append("sitemap.xml lacks " + u)
if "Sitemap: https://tazvera.com/sitemap.xml" not in (here / "robots.txt").read_text(): bad.append("robots.txt does not point to the sitemap")
# 6. the full architecture map (sitemap.json "architecture"): every page has a status, every unfinished one has a TODO(tazvera-site) text,
#    nothing unfinished is hidden, and the list is printed each time so that nothing is forgotten.
A = M.get("architecture", {})
todo_list = []
seen_titles = set()
for g in A.get("groups", []):
    for i in g["items"]:
        if i["title"] in seen_titles: bad.append("architecture: page listed twice: " + i["title"])
        seen_titles.add(i["title"])
        if i.get("status") not in ("ready", "demo", "todo"): bad.append("architecture: no valid status: " + i["title"])
        if i.get("status") == "ready" and i.get("todo"): bad.append("architecture: ready page still has a TODO: " + i["title"])
        if i.get("status") != "ready":
            if not str(i.get("todo", "")).startswith("TODO(tazvera-site):"): bad.append("architecture: unfinished page has no TODO(tazvera-site) text: " + i["title"])
            else: todo_list.append(g["label"] + " / " + i["title"] + ": " + i["todo"])
        u = i["url"]
        # a button must lead to a page of ours; GitHub code pages only for the two source-code buttons
        if "github.com" in u and i["title"] not in ("Source code", "Wallet source"): bad.append("architecture: GitHub code page behind a menu button: " + i["title"])
        if "companion" in u.lower(): bad.append("architecture: the AI Companion must not be linked: " + i["title"])
for f in A.get("footer", []):
    if f not in seen_titles and f not in ("Security", "Privacy", "Terms"): bad.append("architecture: footer entry is not a page of the map: " + f)
for sc in A.get("social", []):
    if sc.get("url") is None:
        if not str(sc.get("todo", "")).startswith("TODO(tazvera-site):"): bad.append("architecture: social entry without address and without TODO: " + sc["name"])
        else: todo_list.append("Social / " + sc["name"] + ": " + sc["todo"])
    elif "companion" in sc["url"].lower() or sc["url"].rstrip("/") == "https://github.com/tazvera": bad.append("architecture: social link must be the repository, not the organisation or the Companion: " + sc["name"])
fd = A.get("founder", {})
if fd.get("show_on_site") is None: todo_list.append("Founder: " + fd.get("todo", ""))
if A:
    total = len(seen_titles)
    print("architecture: %d pages, %d ready, %d still to do (TODO(tazvera-site))" % (total, sum(1 for g in A["groups"] for i in g["items"] if i["status"] == "ready"), len(todo_list)))
    for t in todo_list: print("  - " + t)
print("\n".join(bad) or "site checks passed")
sys.exit(1 if bad else 0)
