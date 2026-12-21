#!/usr/bin/env python3
"""Build docs-site/*.html (docs.tazvera.com) from docs/*.md. Python 'markdown' package, no script, no network fonts.
Usage: python3 docs-site/build.py"""
import re, json, html, pathlib, sys, markdown
here = pathlib.Path(__file__).parent
sys.path.insert(0, str(here.parent / "brand"))
import lib
src = here.parent / "docs"
REPO = "https://github.com/tazvera/tazvera-chain/blob/main/"
SITES = [("Chain", "https://tazvera.com/"), ("Wallet", "https://app.tazvera.com/"), ("Explorer", "https://explorer.tazvera.com/")]
GROUPS = [
  ("Start", ["RUN-A-NODE", "FIRST-TESTNET-DAY", "TWO-MACHINE-TEST", "VERIFY-A-CHAIN"]),
  ("Reference", ["API", "TOKEN-TRANSFER", "TLS-OPERATIONS"]),
  ("Testnet", ["TESTNET", "TESTNET-CHECKLIST", "TESTNET-OPERATIONS", "TESTNET-RESULTS"]),
  ("Design", ["DESIGN-CONSENSUS", "DESIGN-POST-TX", "DESIGN-PROTOCOL-UPGRADE", "DESIGN-F4-connection-cost", "DESIGN-F7-producer-slots", "DESIGN-F8-tls-runtime", "F4-GLOBAL-SYNC-BUDGET", "EXPLORER-RECOVERY-ASSET-OWNER-AUDIT"]),
  ("Status", ["CHAIN-REQUIREMENTS", "SECURITY", "OPEN-DECISIONS"]),
]
e = html.escape
names = sorted(p.stem for p in src.glob("*.md"))
listed = [n for _, ns in GROUPS for n in ns]
missing = [n for n in listed if n not in names]
assert not missing, "listed but not in docs/: %s" % missing
GROUPS.append(("More", [n for n in names if n not in listed])) if [n for n in names if n not in listed] else None
slug = lambda n: n.lower() + ".html"
def title(n):
    m = re.search(r"^#\s+(.+)$", (src / (n + ".md")).read_text(), re.M)
    return re.sub(r"[`*_]", "", m.group(1)).strip() if m else n
TITLES = {n: title(n) for n in names}
LOGO = lib.mark_svg("logo", "currentColor")
CSS = """
__FACES__:root{__LIGHT__
__FONTS__}
@media(prefers-color-scheme:dark){:root{__DARK__}}
*{box-sizing:border-box}html{-webkit-text-size-adjust:100%}
body{margin:0;background:var(--bg);color:var(--ink);font:500 16px/1.65 var(--sans)}h1,h2,h3,b,th,summary{font-weight:700}
a{color:inherit}p{margin:0 0 1em}
header{border-bottom:1px solid var(--line);background:var(--bg)}
.bar{max-width:1120px;margin:0 auto;padding:0 20px;display:flex;align-items:center;gap:6px;min-height:60px;flex-wrap:wrap}
.brand{display:flex;align-items:center;gap:10px;text-decoration:none;margin-right:14px}.brand span{font:700 18px/1 var(--brand);letter-spacing:.04em}
.logo{width:44px;height:42px;flex:0 0 auto}
.bar a.l{text-decoration:none;padding:8px 12px;border-radius:8px;font-size:15px}.bar a.l:hover{background:var(--bg2)}
.lay{max-width:1120px;margin:0 auto;padding:0 20px;display:grid;grid-template-columns:260px minmax(0,1fr);gap:40px}
aside{padding:32px 0;font-size:14.5px}aside .lab{font:400 12px/1 var(--mono);color:var(--accent);letter-spacing:.04em;margin:22px 0 8px}
aside .lab:first-child{margin-top:0}aside a{display:block;padding:5px 10px;border-radius:8px;text-decoration:none;color:var(--mute)}
aside a:hover,aside a[aria-current]{background:var(--bg2);color:var(--ink)}
article{padding:36px 0 80px;min-width:0}
h1,h2,h3{line-height:1.2;letter-spacing:-.01em}h1{font-size:clamp(30px,5vw,44px);color:var(--accent);margin:0 0 .6em}
h2{font-size:26px;color:var(--accent);margin:2em 0 .6em}h3{font-size:19px;margin:1.6em 0 .5em}
code{font-family:var(--mono);font-size:.9em;background:var(--bg2);padding:1px 5px;border-radius:5px}
pre{background:var(--bg2);border:1px solid var(--line);border-radius:12px;padding:14px 16px;overflow:auto;line-height:1.5}pre code{background:none;padding:0}
table{border-collapse:collapse;display:block;overflow:auto}th,td{border:1px solid var(--line);padding:7px 11px;text-align:left}th{background:var(--bg2)}
blockquote{margin:0 0 1em;padding:2px 16px;border-left:3px solid var(--accent);color:var(--mute)}
a:focus-visible{outline:2px solid var(--accent);outline-offset:2px}
.cards{display:grid;grid-template-columns:repeat(auto-fit,minmax(230px,1fr));gap:14px;margin-top:10px}
.card{display:block;padding:18px;border:1px solid var(--line);border-radius:14px;text-decoration:none}.card:hover{border-color:var(--accent)}
.card b{display:block;margin-bottom:4px}.card span{color:var(--mute);font-size:14px}
@media(max-width:820px){.lay{grid-template-columns:1fr;gap:0}aside{padding:20px 0 0;border-bottom:1px solid var(--line);padding-bottom:16px}}
"""
CSS = CSS.replace("__FACES__", lib.font_faces()).replace("__LIGHT__", lib.vars_css("docs-light")).replace("__DARK__", lib.vars_css("docs-dark")).replace("__FONTS__", lib.font_vars())
def fix_links(body, cur):
    def rep(m):
        u = m.group(1)
        if re.match(r"(https?:|mailto:|#)", u): return m.group(0)
        path, _, frag = u.partition("#")
        base = pathlib.PurePosixPath(path).name
        if base.endswith(".md") and base[:-3] in names and "/" not in path.replace("./", "", 1):
            return 'href="%s%s"' % (slug(base[:-3]), "#" + frag if frag else "")
        norm = str(pathlib.PurePosixPath("docs", path)) if not path.startswith("/") else path.lstrip("/")
        parts = []
        for s in norm.split("/"):
            if s == "..": parts and parts.pop()
            elif s not in ("", "."): parts.append(s)
        return 'href="%s%s%s"' % (REPO, "/".join(parts), "#" + frag if frag else "")
    return re.sub(r'href="([^"]+)"', rep, body)
def shell(ttl, body, cur):
    side = ""
    for g, ns in GROUPS:
        side += '<p class="lab">%s/</p>' % e(g) + "".join('<a href="%s"%s>%s</a>' % (slug(n), ' aria-current="page"' if n == cur else "", e(TITLES[n])) for n in ns)
    top = "".join('<a class="l" href="%s" rel="noopener">%s</a>' % (u, n) for n, u in SITES)
    return ('<!doctype html>\n<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1,viewport-fit=cover">'
      '<title>%s · TAZVERA Docs</title><meta name="color-scheme" content="dark light"><meta name="theme-color" content="#F4F3EE"><link rel="icon" href="favicon.svg" type="image/svg+xml"><link rel="apple-touch-icon" href="apple-touch-icon.png"><style>%s</style></head><body>'
      '<header><div class="bar"><a class="brand" href="index.html">%s<span>TAZVERA Docs</span></a>%s</div></header>'
      '<div class="lay"><aside aria-label="Docs"><a href="index.html"%s>Overview</a>%s</aside><article>%s</article></div></body></html>\n') % (
      e(ttl), CSS, LOGO, top, ' aria-current="page"' if cur is None else "", side, body)
md = markdown.Markdown(extensions=["tables", "fenced_code", "toc"])
for n in names:
    md.reset()
    body = fix_links(md.convert((src / (n + ".md")).read_text()), n)
    (here / slug(n)).write_text(shell(TITLES[n], body, n))
cards = "".join('<a class="card" href="%s"><b>%s</b></a>' % (slug(n), e(TITLES[n])) for n in names if False)
idx = "<h1>TAZVERA Docs</h1><p>Run a node, call the API, read the design notes. Source: <a href=\"https://github.com/tazvera/tazvera-chain/tree/main/docs\" rel=\"noopener\">docs/ in tazvera-chain</a>.</p>"
for g, ns in GROUPS:
    idx += '<h2>%s</h2><div class="cards">' % e(g) + "".join('<a class="card" href="%s"><b>%s</b></a>' % (slug(n), e(TITLES[n])) for n in ns) + "</div>"
(here / "index.html").write_text(shell("Docs", idx, None))
print("wrote", len(names) + 1, "pages")
