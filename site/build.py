#!/usr/bin/env python3
"""Build site/index.html (tazvera.com first page) from sitemap.json. No script, no network fonts.
Usage: python3 site/build.py"""
import json, html, pathlib
here = pathlib.Path(__file__).parent
M = json.loads((here / "sitemap.json").read_text())
e = html.escape
LOGO = ('<svg class="logo" viewBox="0 0 1080 1080" aria-hidden="true"><rect width="1080" height="1080" rx="220" fill="#0E3B2E"/>'
        '<g transform="translate(200 200) scale(1.18056)" fill="#F4E9D8">'
        '<path d="M 163 114 H 390 C 394 114 396 116 399 119 L 450 171 C 454 175 454 179 451 183 L 443 191 C 437 197 431 200 422 200 H 320 C 302 200 289 209 283 226 L 276 250 L 269 226 C 263 209 250 200 234 200 H 131 C 122 200 116 197 110 191 L 103 184 C 99 180 99 176 103 172 L 157 118 C 159 115 161 114 163 114 Z"/>'
        '<path d="M 100 196 L 159 252 H 237 V 446 C 237 451 234 454 229 454 H 210 C 205 454 202 452 198 449 L 105 356 C 101 352 100 348 100 344 Z"/>'
        '<path d="M 452 196 L 392 252 H 315 V 446 C 315 451 318 454 323 454 H 342 C 347 454 350 452 354 449 L 447 356 C 451 352 452 348 452 344 Z"/></g></svg>')
S = M["sites"]
def live(items): return [i for i in items if i["live"]]
def ext(u): return ' rel="noopener"' if u.startswith("http") else ""

groups = [(g["label"], live(g["items"])) for g in M["groups"]]
groups = [(l, it) for l, it in groups if it]
menu = []
for label, items in groups:
    rows = "".join(f'<a href="{e(i["url"])}"{ext(i["url"])}><b>{e(i["title"])}</b><span>{e(i["note"])}</span></a>' for i in items)
    menu.append(f'<details class="dd"><summary>{e(label)}</summary><div class="panel"><p class="lab">{e(label)}/</p>{rows}</div></details>')
tops = "".join(f'<a class="top" href="{e(i["url"])}"{ext(i["url"])}>{e(i["title"])}</a>' for i in live(M["top_links"]))
cta_p, cta_s = S[M["cta"]["primary"]], S[M["cta"]["secondary"]]

foot = []
for label, items in groups:
    foot.append(f'<div><p class="lab">{e(label)}/</p>' + "".join(f'<a href="{e(i["url"])}"{ext(i["url"])}>{e(i["title"])}</a>' for i in items) + "</div>")

CSS = """
:root{--bg:#0E3B2E;--bg2:#0B3126;--ink:#F4E9D8;--mute:#B9C7B8;--line:#2B5546;--accent:#FF9933;--on-accent:#0E3B2E;
--mono:ui-monospace,SFMono-Regular,Menlo,Consolas,monospace;--sans:system-ui,-apple-system,"Segoe UI",Roboto,"Noto Sans","Noto Sans Devanagari",sans-serif}
@media(prefers-color-scheme:light){:root{--bg:#F4E9D8;--bg2:#EDE0CB;--ink:#0E3B2E;--mute:#46604F;--line:#CBBFA8;--accent:#984500;--on-accent:#F4E9D8}}
*{box-sizing:border-box}html{-webkit-text-size-adjust:100%}
body{margin:0;background:var(--bg);color:var(--ink);font:16px/1.6 var(--sans)}
a{color:inherit;text-decoration:none}p{margin:0}
.wrap{max-width:1120px;margin:0 auto;padding:0 20px}
header{border-bottom:1px solid var(--line);position:sticky;top:0;background:var(--bg);z-index:5}
.bar{display:flex;align-items:center;gap:6px;min-height:64px;flex-wrap:wrap}
.brand{display:flex;align-items:center;gap:10px;font-weight:700;letter-spacing:.02em;margin-right:14px}
.logo{width:32px;height:32px;border-radius:8px;border:1px solid var(--line)}
nav{display:flex;align-items:center;gap:2px;flex-wrap:wrap}
.dd{position:relative}.dd summary,.top{list-style:none;cursor:pointer;padding:8px 12px;border-radius:8px;font-size:15px}
.dd summary::-webkit-details-marker{display:none}.dd summary:hover,.top:hover,.dd[open] summary{background:var(--bg2)}
.dd .panel{position:absolute;left:0;top:100%;min-width:270px;background:var(--bg);border:1px solid var(--line);border-radius:12px;padding:12px;display:flex;flex-direction:column;gap:2px;z-index:6}
.panel a{display:flex;flex-direction:column;padding:9px 10px;border-radius:8px}.panel a:hover{background:var(--bg2)}
.panel a span{font-size:13px;color:var(--mute)}
.lab{font:600 12px/1 var(--mono);color:var(--accent);letter-spacing:.04em;margin:2px 10px 8px}
.grow{flex:1}
.btn{display:inline-flex;align-items:center;min-height:44px;padding:0 22px;border-radius:999px;font-weight:600;font-size:15px;border:1.5px solid var(--ink)}
.btn.fill{background:var(--accent);border-color:var(--accent);color:var(--on-accent)}
.btn:hover{opacity:.9}.btn:focus-visible,a:focus-visible,summary:focus-visible{outline:2px solid var(--accent);outline-offset:2px}
.hero{padding:96px 0 80px;border-bottom:1px solid var(--line)}
h1{font-size:clamp(40px,7vw,72px);line-height:1.05;letter-spacing:-.02em;margin:14px 0 18px;color:var(--accent)}
.lead{max-width:56ch;font-size:19px;color:var(--ink)}.hero .row{display:flex;gap:12px;flex-wrap:wrap;margin-top:32px}
section{padding:72px 0;border-bottom:1px solid var(--line)}
h2{font-size:clamp(26px,4vw,36px);line-height:1.15;margin:12px 0 28px;color:var(--accent);letter-spacing:-.01em}
.grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(240px,1fr));gap:16px}
.card{display:flex;flex-direction:column;gap:8px;padding:22px;border:1px solid var(--line);border-radius:14px;min-height:150px}
a.card:hover{border-color:var(--accent)}.card h3{margin:0;font-size:19px}.card p{color:var(--mute);font-size:15px}
.card .go{margin-top:auto;font:600 13px var(--mono);color:var(--accent)}
footer{padding:48px 0 64px}.fgrid{display:grid;grid-template-columns:repeat(auto-fit,minmax(150px,1fr));gap:28px}
.fgrid a{display:block;padding:4px 10px;color:var(--mute);font-size:15px}.fgrid a:hover{color:var(--ink)}
.fine{margin-top:36px;color:var(--mute);font-size:13px}
@media(max-width:720px){header{position:static}.bar>.btn,.grow{display:none}.dd .panel{position:static;border:0;padding:4px 0}.hero{padding:56px 0}section{padding:48px 0}}
"""

def card(site, text):
    s = S[site]
    return f'<a class="card" href="{e(s["url"])}" rel="noopener"><h3>{e(s["name"])}</h3><p>{e(text)}</p><span class="go">{e(s["url"].split("//")[1].rstrip("/"))} →</span></a>'

page = f"""<!doctype html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1,viewport-fit=cover">
<title>TAZVERA Chain</title>
<meta name="description" content="TAZVERA Chain: a Layer-1 devnet with validator consensus and on-chain asset records.">
<meta name="color-scheme" content="dark light"><meta name="theme-color" content="#0E3B2E">
<style>{CSS}</style></head><body>
<header><div class="wrap bar">
<a class="brand" href="/" aria-label="TAZVERA Chain home">{LOGO}<span>TAZVERA</span></a>
<nav aria-label="Main">{"".join(menu)}{tops}</nav><span class="grow"></span>
<a class="btn fill" href="{e(cta_p["url"])}" rel="noopener">Open {e(cta_p["name"].lower())}</a>
</div></header>
<main>
<div class="hero"><div class="wrap">
<p class="lab" style="margin-left:0">Devnet/</p>
<h1>TAZVERA Chain</h1>
<p class="lead">A Layer-1 chain with validator consensus, commit certificates and on-chain asset records. Every part is open: the node, the wallet, the explorer.</p>
<div class="row"><a class="btn fill" href="{e(cta_p["url"])}" rel="noopener">Open {e(cta_p["name"].lower())}</a><a class="btn" href="{e(cta_s["url"])}" rel="noopener">{e(cta_s["name"])}</a></div>
</div></div>
<section id="chain"><div class="wrap"><p class="lab" style="margin-left:0">Chain/</p><h2>What is on the chain</h2>
<div class="grid">
<div class="card"><h3>Validator consensus</h3><p>Four validators, three must sign. A block is final once it carries a commit certificate.</p></div>
<div class="card"><h3>Asset records</h3><p>Register and transfer an asset. Only the document hash is on chain; the papers stay with the owner.</p></div>
<div class="card"><h3>Verifiable by anyone</h3><p>Load a chain file in the explorer and it checks every block and signature in the browser.</p></div>
</div></div></section>
<section id="ecosystem"><div class="wrap"><p class="lab" style="margin-left:0">Network/</p><h2>Wallet, explorer, docs</h2>
<div class="grid">
{card("wallet", "Hold keys, send, and see the assets you own on the devnet.")}
{card("explorer", "Open a chain file and check blocks, validators and assets.")}
{card("docs", "Run a node, call the API, read the design notes.")}
</div></div></section>
</main>
<footer><div class="wrap"><div class="fgrid">{"".join(foot)}</div>
<p class="fine">TAZVERA Chain is a devnet prototype.</p></div></footer>
</body></html>
"""
(here / "index.html").write_text(page)
print("wrote", here / "index.html")
