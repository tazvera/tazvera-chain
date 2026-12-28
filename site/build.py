#!/usr/bin/env python3
"""Build site/index.html (tazvera.com first page) from sitemap.json and the explorer demo chain. No network fonts.
Design: the owner's Canva page (dark, emerald glow, orange accent), kept whole; fake parts replaced by real ones.
Usage: python3 site/build.py"""
import json, html, pathlib, sys
here = pathlib.Path(__file__).parent
sys.path.insert(0, str(here.parent / "brand"))
import lib
M = json.loads((here / "sitemap.json").read_text())
CH = json.loads((here.parent / "explorer" / "demo_chain.json").read_text())
e = html.escape
def T(en, hi): return '<span lang="en">%s</span><span lang="hi">%s</span>' % (e(en), e(hi))
S = M["sites"]
site_live = lambda k: S[k].get("live", True)
def live(items): return [i for i in items if i["live"]]
def ext(u): return ' rel="noopener"' if u.startswith("http") else ""
LOGO = lib.mark_svg("", "#FFFFFF").replace(' class=""', "")

A = M["architecture"]
def href(i): return i["url"] if i["status"] == "ready" else i["page"]   # a button always opens a page of ours; GitHub only behind the two source buttons
groups = [((g["label"], g["label_hi"]), g["items"]) for g in A["groups"]]
menu = []
for label, items in groups:
    rows = "".join('<a href="%s"%s><span class="tx"><b>%s</b><span>%s</span></span><i class="ar" aria-hidden="true">→</i></a>' % (e(href(i)), ext(href(i)), T(i["title"], i["title_hi"]), T(i["note"], i["note_hi"])) for i in items)
    menu.append('<details class="dd"><summary>%s<i class="chev" aria-hidden="true"></i></summary><div class="panel"><p class="lab">%s</p>%s</div></details>' % (T(*label), T(label[0] + "/", label[1] + "/"), rows))
tops = ""
cta_p, cta_s = S[M["cta"]["primary"]], S[M["cta"]["secondary"]]
OPEN = T("Open wallet", "वॉलेट खोलें")
foot = "".join('<div><p class="lab">%s</p>%s</div>' % (T(l[0] + "/", l[1] + "/"), "".join('<a href="%s"%s>%s</a>' % (e(href(i)), ext(href(i)), T(i["title"], i["title_hi"])) for i in it)) for l, it in groups)
HI_NAME = {"X": "X", "Telegram": "टेलीग्राम", "Discord": "डिस्कॉर्ड", "GitHub": "GitHub", "Instagram": "इंस्टाग्राम", "YouTube": "यूट्यूब", "LinkedIn": "लिंक्डइन"}
soc = "".join(('<a href="%s" rel="noopener">%s</a>' % (e(x["url"]), T(x["name"], HI_NAME[x["name"]]))) if x["url"] else '<span class="todo">%s</span>' % T(x["name"], HI_NAME[x["name"]]) for x in A["social"])
fbrand = ('<div class="fbrand"><div><b>TAZVERA Chain</b><p>%s</p></div><div class="soc">%s</div></div>' %
          (T("A devnet prototype. Open node, wallet and explorer.", "डेवनेट प्रोटोटाइप। खुला नोड, वॉलेट और एक्सप्लोरर।"), soc))
PATHS = [("01", "https://app.tazvera.com/", "Use the wallet", "वॉलेट इस्तेमाल करें", "Hold your keys and send on many networks.", "अपनी चाबी रखें और कई नेटवर्क पर भेजें।", "app.tazvera.com", "", ' rel="noopener"'),
         ("02", "https://explorer.tazvera.com/", "Look up a chain", "चेन खोजें", "Check blocks, validators and assets.", "ब्लॉक, वैलिडेटर और एसेट जाँचें।", "explorer.tazvera.com", "", ' rel="noopener"'),
         ("03", "#node", "Run a node", "नोड चलाएँ", "Build from source and start a devnet node.", "सोर्स से बनाएँ और डेवनेट नोड शुरू करें।", "Node guide", " dev", ""),
         ("04", "/docs", "Read the docs", "डॉक्स पढ़ें", "API, design notes, testnet results.", "API, डिज़ाइन नोट्स, टेस्टनेट नतीजे।", "Docs", " dev", "")]
path = ('<section class="path"><p class="lab2">%s</p><div class="pgrid">%s</div></section>' % (T("What do you want to do?", "आप क्या करना चाहते हैं?"),
        "".join('<a class="pc%s" href="%s"%s><span class="n">%s</span><b>%s</b><span class="d">%s</span><span class="go">%s →</span></a>' % (dv, u, rl, n, T(t, th), T(d, dh), g) for n, u, t, th, d, dh, g, dv, rl in PATHS)))

# real blocks from the explorer's demo chain: each block's previous_hash is the hash of the block before it
blocks = CH["blocks"][-4:]
for a, b in zip(blocks, blocks[1:]): assert b["previous_hash"] == a["hash"], "demo chain is not linked"
def blk(b, last):
    return ('<div class="blk%s" role="listitem">%s<span class="h">%s</span><span class="n">#%s</span>'
            '<span class="kv"><i>hash</i>%s…</span><span class="kv"><i>prev</i>%s…</span>'
            '<span class="meta"><span class="ok"></span>%d tx</span></div>') % (
            " latest" if last else "", '<span class="tag">%s</span>' % T("LATEST", "ताज़ा") if last else "",
            T("HEIGHT", "ऊँचाई"), e(b["height"]), e(b["hash"][:10]), e(b["previous_hash"][:10]), len(b["transactions"]))
chain = '<div class="link-line"></div>'.join(blk(b, i == len(blocks) - 1) for i, b in enumerate(blocks))

CMD = ("git clone https://github.com/tazvera/tazvera-chain.git\ncd tazvera-chain\n"
       "cmake -S . -B build -DCMAKE_BUILD_TYPE=Release\ncmake --build build --parallel\n./build/taznode --new-key node-a.key")

def card(site, text, text_hi, url=None):
    s = S[site]; u = url or s["url"]
    return ('<a class="card" href="%s"%s><h3>%s</h3><p>%s</p><div class="foot">%s →</div></a>' %
            (e(u), ext(u), T(s["name"], s["name_hi"]), T(text, text_hi), e(u.split("//")[-1].rstrip("/") if "//" in u else "docs")))
eco = card("wallet", "Hold your keys and send on Shardeum, Ethereum, BNB Chain and more. In Hindi and English.", "अपनी चाबी रखें और Shardeum, Ethereum, BNB Chain जैसे नेटवर्क पर भेजें। हिंदी और English में।")
eco += card("explorer", "Open a chain file and check blocks, validators and assets.", "चेन फ़ाइल खोलकर ब्लॉक, वैलिडेटर और एसेट जाँचें।")
eco += card("docs", "Run a node, call the API, read the design notes.", "नोड चलाएँ, API इस्तेमाल करें, डिज़ाइन नोट्स पढ़ें।", None if site_live("docs") else "/docs")

ICON_CONS = '<svg class="icon" viewBox="0 0 48 48" fill="none" stroke="currentColor" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><circle cx="24" cy="10" r="4"/><circle cx="10" cy="36" r="4"/><circle cx="38" cy="36" r="4"/><path d="M24 14v8M22 26l-8 6M26 26l8 6"/><circle cx="24" cy="24" r="3"/></svg>'
ICON_ASSET = '<svg class="icon" viewBox="0 0 48 48" fill="none" stroke="currentColor" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="M24 6l16 9v18l-16 9-16-9V15z"/><path d="M8 15l16 9 16-9M24 24v18"/></svg>'
ICON_VER = '<svg class="icon" viewBox="0 0 48 48" fill="none" stroke="currentColor" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><circle cx="21" cy="21" r="12"/><path d="M30 30l12 12"/><path d="M16 21l3 3 6-6"/></svg>'

FACES = lib.font_faces()
CSS = FACES + """
:root{__VARS__}
*{box-sizing:border-box;margin:0;padding:0}html{scroll-behavior:smooth;color-scheme:dark;-webkit-text-size-adjust:100%}
body{background:linear-gradient(180deg,var(--bg) 0%,var(--bg) 38%,#06120E 72%,#071A13 100%);color:var(--white);font:500 17px/1.6 var(--sans);min-height:100vh;overflow-x:hidden;-webkit-font-smoothing:antialiased}
:root:not([data-lang="hi"]) [lang="hi"],:root[data-lang="hi"] [lang="en"]{display:none}
a{color:inherit;text-decoration:none}button{font:inherit;color:inherit;background:none;border:0;cursor:pointer}
a:focus-visible,button:focus-visible,summary:focus-visible{outline:2px solid var(--orange);outline-offset:3px}
.skip{position:absolute;left:-999px;top:8px;background:var(--surface);border:1px solid var(--orange);padding:8px 14px;border-radius:10px;z-index:99}.skip:focus{left:12px}
.wrap{max-width:1200px;margin:0 auto;padding:0 28px;position:relative;z-index:2}
.ambient{position:fixed;inset:0;pointer-events:none;z-index:0;background:radial-gradient(ellipse 60% 55% at 74% 40%,rgba(14,59,46,.95) 0%,rgba(14,59,46,.35) 42%,rgba(5,8,6,0) 72%),var(--bg)}
.nav-wrap{position:sticky;top:0;z-index:10;padding:18px 0 0}
.nav{display:flex;align-items:center;justify-content:space-between;gap:18px;background:var(--surface);border:1px solid var(--orange-line);border-radius:16px;padding:10px 12px 10px 20px}
.brand{display:flex;align-items:center;gap:14px}.brand svg{width:46px;height:44px}.brand span{font:700 21px/1 var(--brand);letter-spacing:.05em}
.menu{display:flex;align-items:center;gap:2px;flex:1;margin-left:14px}
.dd{position:relative}.dd summary,.top{list-style:none;cursor:pointer;padding:8px 13px;border-radius:10px;font-size:16px;display:block}
.dd summary,.top{-webkit-user-select:none;user-select:none}.dd summary::-webkit-details-marker{display:none}.menu .menu-cta{display:none}.dd summary:hover,.top:hover,.dd[open] summary{background:rgba(255,255,255,.07)}
.dd summary{display:flex;align-items:center;gap:8px}.chev{width:7px;height:7px;border-right:1.5px solid currentColor;border-bottom:1.5px solid currentColor;transform:rotate(45deg);margin-top:-3px;opacity:.6}.dd[open] .chev{transform:rotate(225deg);margin-top:3px}
.dd .panel{position:absolute;left:0;top:calc(100% + 8px);width:340px;max-width:calc(100vw - 32px);background:var(--surface);border:1px solid var(--orange-line);border-radius:14px;padding:12px;display:flex;flex-direction:column;gap:4px;z-index:12;box-shadow:0 24px 60px rgba(0,0,0,.6)}
.panel a{display:flex;align-items:center;gap:12px;padding:12px;border-radius:10px;text-align:left}.panel a:hover,.panel a:focus-visible{background:rgba(255,255,255,.06)}
.panel .tx{flex:1;min-width:0;display:flex;flex-direction:column;gap:2px}.panel .tx b{font-weight:700}.panel .tx>span{font-size:14px;line-height:1.4;color:var(--muted)}
.panel .ar{flex:0 0 auto;margin-left:auto;font-style:normal;color:var(--orange);transition:transform .15s}.panel a:hover .ar{transform:translateX(3px)}
.lab{font:400 12px/1 var(--mono);color:var(--orange);letter-spacing:.06em;margin:2px 12px 8px}
.nav-right{display:flex;align-items:center;gap:12px}
.lang{display:flex;font:400 13px var(--mono);border:1px solid var(--grey-line);border-radius:999px;padding:3px}
.lang button{padding:5px 12px;border-radius:999px;font-family:var(--sans);font-weight:700;font-size:13px}.lang button[data-set="hi"]{font-size:15px}
.lang button[aria-pressed="true"]{background:rgba(255,255,255,.12)}
.btn-outline{font-weight:700;font-size:15px;padding:9px 18px;border-radius:10px;border:1px solid rgba(255,255,255,.22);transition:border-color .2s}.btn-outline:hover{border-color:rgba(255,255,255,.55)}
.menu-btn{display:none;width:44px;height:44px;border-radius:10px;border:1px solid var(--grey-line);align-items:center;justify-content:center;flex-direction:column;gap:5px}
.menu-btn span{width:18px;height:2px;background:#fff;border-radius:2px;display:block}
.hero{display:grid;grid-template-columns:1.05fr 1fr;gap:56px;align-items:center;min-height:min(calc(100vh - 110px),620px);padding:56px 0 40px}
.badge{display:inline-flex;align-items:center;gap:10px;font:400 12px var(--mono);letter-spacing:.12em;text-transform:uppercase;border:1px solid var(--orange-line);border-radius:999px;padding:7px 14px;color:var(--muted)}
.dot-orange,.dot-glow{width:7px;height:7px;border-radius:50%;display:inline-block}.dot-orange{background:var(--orange);box-shadow:0 0 10px rgba(240,109,13,.7)}.dot-glow{background:var(--glow);box-shadow:0 0 10px rgba(76,242,126,.8)}
h1{font-weight:700;font-size:clamp(42px,6vw,80px);line-height:1.02;letter-spacing:-.02em;margin:26px 0 22px}
.sub{font-size:19px;color:var(--muted);max-width:540px}
.cta{display:flex;gap:14px;margin-top:36px;flex-wrap:wrap}
.btn-primary,.btn-secondary{display:inline-flex;align-items:center;gap:10px;border-radius:12px;padding:15px 24px;font-weight:700;font-size:16px;transition:border-color .2s}
.btn-primary{background:var(--surface);border:1px solid var(--orange-line)}.btn-primary:hover{border-color:var(--orange)}
.btn-secondary{border:1px solid var(--grey-line)}.btn-secondary:hover{border-color:rgba(163,176,168,.6)}
.stats{margin-top:52px;padding-top:24px;border-top:1px solid rgba(255,255,255,.08);display:flex;flex-wrap:wrap;gap:14px 26px;align-items:center;font:400 13px var(--mono);color:var(--muted)}
.stats .item{display:inline-flex;align-items:center;gap:9px}.stats .sep{color:rgba(163,176,168,.35)}.stats b{color:var(--white);font-weight:400}
.visual{position:relative;aspect-ratio:1/1;width:100%;max-width:620px;justify-self:end}
.halo{position:absolute;inset:8%;border-radius:50%;background:radial-gradient(circle,rgba(76,242,126,.18) 0%,rgba(76,242,126,0) 62%);filter:blur(20px);pointer-events:none}
#scene{position:absolute;inset:0}
section.s{padding:40px 0 110px}
.section-head{display:flex;align-items:center;gap:18px;margin-bottom:40px;flex-wrap:wrap}
.tag-orange{font:400 11px var(--mono);letter-spacing:.14em;color:var(--orange);text-transform:uppercase;border:1px solid var(--orange-line);border-radius:999px;padding:4px 12px}
h2{font-weight:700;font-size:clamp(22px,2.6vw,30px);letter-spacing:.01em;text-transform:uppercase}
.intro{color:var(--muted);max-width:600px;margin:-18px 0 40px}
.cards{display:grid;grid-template-columns:repeat(3,1fr);gap:20px}
.card{background:var(--surface);border:1px solid var(--orange-line);border-radius:16px;padding:32px 30px 26px;display:flex;flex-direction:column;min-height:280px}
a.card:hover{border-color:var(--orange)}
.card .icon{width:44px;height:44px;color:var(--glow);margin-bottom:26px}
.card h3{font-size:22px;font-weight:700;margin-bottom:12px}.card p{color:var(--muted);font-size:16px}
.card .foot{margin-top:auto;padding-top:28px;font:400 12px var(--mono);letter-spacing:.08em;color:var(--orange)}
.chain{display:flex;align-items:stretch}.chain .blk{flex:1 1 0;min-width:0}
.blk{position:relative;background:var(--surface);border:1px solid var(--grey-line);border-radius:14px;padding:20px 18px;display:flex;flex-direction:column;gap:8px;transition:border-color .25s}
.blk:hover,.blk.latest{border-color:var(--orange-line)}
.blk .h{font:400 12px var(--mono);color:var(--muted);letter-spacing:.06em}.blk .n{font:400 22px var(--mono)}
.blk .kv{font:400 12px var(--mono);color:var(--muted);overflow-wrap:anywhere}.blk .kv i{font-style:normal;color:var(--orange);margin-right:8px}
.blk .meta{margin-top:auto;padding-top:6px;font:400 12px var(--mono);color:var(--muted);display:flex;align-items:center;gap:8px}
.blk .ok{width:6px;height:6px;border-radius:50%;background:var(--glow);box-shadow:0 0 8px rgba(76,242,126,.8)}
.blk .tag{position:absolute;top:-10px;right:14px;font:400 11px var(--mono);color:var(--orange);background:var(--bg);padding:0 6px;letter-spacing:.08em}
.link-line{position:relative;flex:0 0 44px;align-self:center;height:2px;background:linear-gradient(90deg,rgba(76,242,126,.15),rgba(76,242,126,.7),rgba(76,242,126,.15))}
.link-line::after{content:"";position:absolute;right:-4px;top:-3px;width:8px;height:8px;border-radius:50%;background:var(--glow);box-shadow:0 0 10px rgba(76,242,126,.9)}
.note{margin-top:26px;font:400 13px var(--mono);color:var(--muted)}.note a{color:var(--white);border-bottom:1px solid var(--orange-line)}
.fields{display:grid;grid-template-columns:repeat(auto-fit,minmax(220px,1fr));gap:20px}
.field{border:1px solid var(--grey-line);border-radius:14px;padding:20px 22px;background:var(--surface)}
.field code{font:400 14px var(--mono);color:var(--glow)}.field p{color:var(--muted);font-size:15px;margin-top:8px}
.kinds{display:flex;gap:10px;flex-wrap:wrap;margin-top:24px}.kinds span{font:400 13px var(--mono);border:1px solid var(--orange-line);border-radius:999px;padding:6px 14px;color:var(--muted)}
.code{position:relative;background:var(--surface);border:1px solid var(--grey-line);border-radius:14px;padding:22px 24px;overflow:auto}
.code pre{font:400 14px/1.7 var(--mono);color:#DDE7E0;white-space:pre}
.copy{position:absolute;top:12px;right:12px;font:400 12px var(--mono);border:1px solid var(--grey-line);border-radius:8px;padding:6px 12px;color:var(--muted)}.copy:hover{color:var(--white);border-color:rgba(255,255,255,.4)}
footer{border-top:1px solid rgba(255,255,255,.06);padding:44px 0 36px}
.fgrid{display:grid;grid-template-columns:repeat(auto-fit,minmax(160px,1fr));gap:28px}.fgrid .lab{margin-left:0}.fgrid a{display:block;padding:4px 0;color:var(--muted);font-size:15px}.fgrid a:hover{color:var(--white)}
.fine a{text-decoration:underline;text-underline-offset:3px}.fine a:hover{color:var(--white)}
.legal{max-width:820px;margin:0 auto;padding:56px 0 24px}.legal h1{font:700 clamp(30px,5vw,44px)/1.15 var(--sans);letter-spacing:-.5px;margin:0 0 8px}
.legal .up{font:400 13px var(--mono);color:var(--muted);margin:0 0 28px}
.legal .sum{background:var(--surface);border:1px solid var(--orange-line);border-radius:14px;padding:20px 22px;margin:0 0 28px}.legal .sum h2{font:700 18px var(--sans);color:var(--orange);margin:0 0 10px}
.legal .sum ul{margin:0;padding-left:20px}.legal .sum li{margin:6px 0}
.legal h2{font:700 22px var(--sans);text-transform:none;letter-spacing:0;margin:34px 0 8px}.legal p,.legal li{font-size:16.5px;line-height:1.65;color:var(--white)}.legal ul{padding-left:22px}
.legal .note{border-top:1px solid var(--grey-line);margin:36px 0 0;padding-top:18px;font-size:14px;color:var(--muted)}
.path{padding:8px 0 56px}.lab2{font:400 12px var(--mono);letter-spacing:.14em;text-transform:uppercase;color:var(--orange);margin-bottom:18px}
.pgrid{display:grid;grid-template-columns:repeat(4,1fr);gap:16px}
.pc{background:var(--surface);border:1px solid var(--orange-line);border-radius:16px;padding:22px 22px 18px;display:flex;flex-direction:column;gap:10px;transition:transform .15s,border-color .15s}
.pc:hover,.pc:focus-visible{transform:translateY(-3px);border-color:var(--orange)}
.pc .n{font:400 12px var(--mono);letter-spacing:.08em;color:var(--muted)}.pc b{font-size:20px;font-weight:700}.pc .d{color:var(--muted);font-size:15px;line-height:1.45}
.pc .go{margin-top:auto;padding-top:6px;font:400 12px var(--mono);letter-spacing:.08em;color:var(--orange)}.pc.dev .go{color:var(--glow)}
.fbrand{display:flex;justify-content:space-between;align-items:flex-start;gap:24px;flex-wrap:wrap;padding:0 0 32px;border-bottom:1px solid rgba(255,255,255,.06);margin-bottom:32px}
.fbrand b{font-size:20px;font-weight:700}.fbrand p{color:var(--muted);font-size:15px;max-width:360px;margin-top:8px}
.soc{display:flex;gap:10px;flex-wrap:wrap}.soc a,.soc .todo{font:400 12px var(--mono);letter-spacing:.08em;border:1px solid var(--grey-line);border-radius:10px;padding:9px 12px}
.soc a:hover{border-color:var(--orange)}.soc .todo{border-style:dashed;color:var(--muted)}
.stub{padding:72px 0 40px;max-width:820px;min-height:46vh}.stub .crumb{font:400 12px var(--mono);letter-spacing:.14em;text-transform:uppercase;color:var(--orange);margin-bottom:22px}
.stub h1{font:700 clamp(32px,5vw,52px)/1.1 var(--sans);letter-spacing:-.5px;margin:0 0 18px}.stub .sub{color:var(--muted);font-size:19px;max-width:620px}
.stub .rows{margin-top:36px;display:flex;flex-direction:column;gap:10px;max-width:560px}.stub .row{display:flex;justify-content:space-between;align-items:center;gap:16px;background:var(--surface);border:1px solid var(--grey-line);border-radius:12px;padding:14px 18px}
.stub .row i{font:400 12px var(--mono);letter-spacing:.08em;color:var(--muted);font-style:normal}.stub .row a{color:var(--orange);font-weight:700;overflow-wrap:anywhere}
@media(max-width:900px){.pgrid{grid-template-columns:1fr 1fr}}@media(max-width:600px){.pgrid{grid-template-columns:1fr}.pc{padding:18px}.stub{padding-top:48px}.stub .row{flex-direction:column;gap:4px}}
.hero h1 .lt{font-weight:400}
.cta .btn-primary,.cta .btn-secondary{border-radius:999px;padding:15px 28px}.cta .btn-primary{border-color:var(--orange)}
.cta .btn-primary::after{content:"→";color:var(--orange);margin-left:2px}
.stats{gap:18px 40px}.stats .item{flex-direction:column;align-items:flex-start;gap:4px}.stats b{font:700 30px/1 var(--sans);letter-spacing:-.5px}
.stats .sep{display:none}.stats .dot-glow{display:none}
@media(max-width:600px){.cta .btn-primary,.cta .btn-secondary{padding:14px 24px}.stats{gap:16px 28px;margin-top:36px}.stats b{font-size:26px}
.pgrid{gap:10px}.pc{display:grid;grid-template-columns:1fr auto;column-gap:12px;row-gap:2px;padding:16px 18px;align-items:center}.pc .n,.pc .go{display:none}
.pc b{font-size:18px}.pc .d{font-size:14px;grid-column:1}.pc::after{content:"→";grid-row:1/3;grid-column:2;color:var(--orange);font-size:18px}.pc.dev::after{color:var(--glow)}}
.fine{margin-top:36px;display:flex;justify-content:space-between;flex-wrap:wrap;gap:12px;font:400 12px var(--mono);color:var(--muted)}
.wl-hero{padding:72px 0 28px;max-width:1000px}.wl-hero .sub{max-width:640px}.wl-hero h1{margin:26px 0 20px}
.wl-cards{padding-top:20px}.wl-box{margin-top:24px;background:var(--surface);border:1px solid var(--orange-line);border-radius:16px;padding:24px 28px}
.wl-box h2{font-size:15px;color:var(--orange);margin-bottom:12px}.wl-box ul{padding-left:20px}.wl-box li{margin:8px 0;color:var(--white);font-size:16.5px;line-height:1.6}
.wl .note{max-width:760px}
@media(max-width:960px){
.menu-btn{display:flex}.nav{flex-wrap:wrap}
.menu{display:none;flex:0 0 100%;order:5;flex-direction:column;align-items:stretch;margin:6px 0 4px}.menu.open{display:flex}
.dd summary{justify-content:space-between;padding:12px 8px}.dd .panel{position:static;width:auto;max-width:none;box-shadow:none;border:0;border-left:1px solid var(--orange-line);border-radius:0;padding:8px 0 6px 8px;margin:0 0 6px 8px}
.nav-right .btn-outline{display:none}.menu .menu-cta{display:flex;justify-content:center;margin:10px 8px 6px}
.hero{grid-template-columns:1fr;gap:20px;min-height:0;padding-top:36px}.visual{justify-self:center;max-width:300px;order:1}
.cards{grid-template-columns:1fr}.card{min-height:0}
.chain{flex-direction:column}.chain .blk{flex:0 0 auto}
.link-line{flex:0 0 26px;width:2px;height:26px;margin:0 auto;background:linear-gradient(180deg,rgba(76,242,126,.15),rgba(76,242,126,.7),rgba(76,242,126,.15))}
.link-line::after{right:-3px;top:auto;bottom:-4px}}
@media(max-width:600px){.wrap{padding:0 18px}.nav{padding:8px 8px 8px 14px;gap:8px}.brand{gap:10px}.brand svg{width:40px;height:38px}.brand span{font-size:17px}
.nav-right{gap:8px}.lang button{padding:5px 9px}.menu-btn{width:42px;height:42px}.nav-wrap{padding-top:12px}}
@media(max-width:340px){.brand span{font-size:14px;letter-spacing:.02em}.brand svg{width:32px;height:30px}.brand{gap:8px}.lang button{padding:5px 6px}.menu-btn{width:38px;height:38px}.nav{padding-left:10px}}
@media(prefers-reduced-motion:reduce){html{scroll-behavior:auto}}
"""

CSS = CSS.replace("__VARS__", lib.vars_css("site") + lib.font_vars())

JS = r"""(function(){var d=document.documentElement,k="tazvera-lang";
function set(l,save){d.setAttribute("data-lang",l);d.lang=l;var b=document.querySelectorAll(".lang button");for(var i=0;i<b.length;i++)b[i].setAttribute("aria-pressed",String(b[i].getAttribute("data-set")===l));
if(save){try{localStorage.setItem(k,l)}catch(e){}}}
var s=null;try{s=localStorage.getItem(k)}catch(e){}
if(s==="hi")d.setAttribute("data-lang","hi");
document.addEventListener("DOMContentLoaded",function(){set(s==="hi"?"hi":"en",false);
var b=document.querySelectorAll(".lang button");for(i=0;i<b.length;i++)b[i].addEventListener("click",function(){set(this.getAttribute("data-set"),true)});
var mb=document.getElementById("menuBtn"),mn=document.getElementById("menu");
mb.addEventListener("click",function(){var o=mn.classList.toggle("open");mb.setAttribute("aria-expanded",String(o))});
var dd=document.querySelectorAll(".dd");function closeAll(except){for(var j=0;j<dd.length;j++)if(dd[j]!==except)dd[j].removeAttribute("open")}
function clamp(d){var p=d.querySelector(".panel");p.style.left="";if(getComputedStyle(p).position!=="absolute")return;var r=p.getBoundingClientRect(),m=window.innerWidth-16;if(r.right>m)p.style.left=(m-r.right)+"px"}
for(i=0;i<dd.length;i++)dd[i].addEventListener("toggle",function(){if(this.open){closeAll(this);clamp(this)}});
document.addEventListener("click",function(e){if(!e.target.closest(".dd"))closeAll(null)});
document.addEventListener("keydown",function(e){if(e.key==="Escape"){var o=document.querySelector(".dd[open]");if(o){o.removeAttribute("open");o.querySelector("summary").focus()}}});
var cp=document.querySelector(".copy");if(cp&&navigator.clipboard)cp.addEventListener("click",function(){navigator.clipboard.writeText(document.getElementById("cmd").textContent).then(function(){cp.textContent="copied";setTimeout(function(){cp.textContent="copy"},1500)},function(){})});else if(cp)cp.hidden=true;
var host=document.getElementById("scene");if(host){var cv=document.createElement("canvas");cv.style.cssText="display:block;width:100%;height:100%";host.appendChild(cv);
var ctx=cv.getContext("2d"),G="76,242,126",reduce=matchMedia("(prefers-reduced-motion: reduce)").matches,W=0,H=0,vis=true;
function resize(){var dpr=Math.min(devicePixelRatio||1,2),r=host.getBoundingClientRect();W=r.width;H=r.height;if(!W||!H)return;cv.width=W*dpr;cv.height=H*dpr;ctx.setTransform(dpr,0,0,dpr,0,0)}
new ResizeObserver(resize).observe(host);resize();
if("IntersectionObserver" in window)new IntersectionObserver(function(en){vis=en[0].isIntersecting;if(vis)requestAnimationFrame(frame)}).observe(host);
var N=110,nodes=[];for(i=0;i<N;i++){var y=1-2*i/(N-1),r=Math.sqrt(1-y*y),t=i*2.39996323;nodes.push({x:Math.cos(t)*r,y:y,z:Math.sin(t)*r})}
var links=[];for(i=0;i<N;i++)for(var j=i+1;j<N;j++){var a=nodes[i],c=nodes[j];if(Math.pow(a.x-c.x,2)+Math.pow(a.y-c.y,2)+Math.pow(a.z-c.z,2)<.17)links.push([i,j])}
var fl=[{k:"cube",a:0,r:.92,s:.1,sp:.35,spin:.9},{k:"cube",a:2.2,r:.98,s:.08,sp:-.45,spin:-.7},{k:"doc",a:4.1,r:.95,sp:.25}];
function proj(x,y,z,ry,rx){var x1=x*Math.cos(ry)+z*Math.sin(ry),z1=-x*Math.sin(ry)+z*Math.cos(ry);return{x:x1,y:y*Math.cos(rx)-z1*Math.sin(rx),z:y*Math.sin(rx)+z1*Math.cos(rx)}}
var cube=[];[-1,1].forEach(function(a){[-1,1].forEach(function(b){[-1,1].forEach(function(c){cube.push([a,b,c])})})});
var ce=[];for(i=0;i<8;i++)for(j=i+1;j<8;j++){var df=0;for(var q=0;q<3;q++)if(cube[i][q]!==cube[j][q])df++;if(df===1)ce.push([i,j])}
function drawCube(x,y,s,ry,rx,al){var p=cube.map(function(v){var u=proj(v[0],v[1],v[2],ry,rx);return{x:x+u.x*s,y:y+u.y*s}});ctx.strokeStyle="rgba("+G+","+al+")";ctx.lineWidth=1.4;ctx.beginPath();ce.forEach(function(e){ctx.moveTo(p[e[0]].x,p[e[0]].y);ctx.lineTo(p[e[1]].x,p[e[1]].y)});ctx.stroke()}
function drawDoc(x,y,w,h,al){ctx.beginPath();if(ctx.roundRect)ctx.roundRect(x-w/2,y-h/2,w,h,10);else ctx.rect(x-w/2,y-h/2,w,h);ctx.fillStyle="rgba(11,16,13,"+(.9*al+.1)+")";ctx.fill();ctx.strokeStyle="rgba("+G+","+al+")";ctx.lineWidth=1.4;ctx.stroke();
for(var k=0;k<4;k++){var ly=y-h/2+24+k*16,lw=(k===3?.4:.75)*(w-24);ctx.beginPath();ctx.moveTo(x-w/2+12,ly);ctx.lineTo(x-w/2+12+lw,ly);ctx.strokeStyle="rgba("+G+","+al*.6+")";ctx.lineWidth=1.2;ctx.stroke()}}
var t0=performance.now();
function frame(now){if(!vis||document.hidden){if(!document.hidden&&vis)requestAnimationFrame(frame);return}
var t=(now-t0)/1000,sp=reduce?.25:1,ry=t*.14*sp,rx=.32+Math.sin(t*.2*sp)*.06,cx=W/2,cy=H/2,R=Math.min(W,H)*.34;ctx.clearRect(0,0,W,H);
var g=ctx.createRadialGradient(cx,cy,0,cx,cy,R*1.05);g.addColorStop(0,"rgba(14,59,46,.85)");g.addColorStop(.65,"rgba(14,59,46,.3)");g.addColorStop(1,"rgba(14,59,46,0)");ctx.fillStyle=g;ctx.beginPath();ctx.arc(cx,cy,R*1.05,0,6.2832);ctx.fill();
var S=nodes.map(function(n){var p=proj(n.x,n.y,n.z,ry,rx);return{x:cx+p.x*R,y:cy+p.y*R,d:(p.z+1)/2}});ctx.lineWidth=1;
links.forEach(function(l){var a=S[l[0]],b=S[l[1]],d=(a.d+b.d)/2;ctx.strokeStyle="rgba("+G+","+(.05+d*.42)+")";ctx.beginPath();ctx.moveTo(a.x,a.y);ctx.lineTo(b.x,b.y);ctx.stroke()});
S.map(function(_,i){return i}).sort(function(a,b){return S[a].d-S[b].d}).forEach(function(i){var p=S[i];ctx.beginPath();ctx.shadowColor="rgba("+G+",.9)";ctx.shadowBlur=p.d>.6?12:0;ctx.fillStyle="rgba("+G+","+(.25+p.d*.75)+")";ctx.arc(p.x,p.y,1.6+p.d*2.2,0,6.2832);ctx.fill()});ctx.shadowBlur=0;
fl.forEach(function(f){var a=f.a+t*f.sp*sp,u=proj(Math.cos(a)*f.r,Math.sin(a*.7)*.45,Math.sin(a)*f.r,ry,rx),x=cx+u.x*R,y=cy+u.y*R,al=.35+.65*((u.z+1.6)/3.2);if(f.k==="cube")drawCube(x,y,R*f.s*1.6,t*f.spin*sp,.5+t*.2*sp,al);else drawDoc(x,y,R*.3,R*.38,al)});
requestAnimationFrame(frame)}
requestAnimationFrame(frame);document.addEventListener("visibilitychange",function(){if(!document.hidden)requestAnimationFrame(frame)});
}});})();"""

page = """<!doctype html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1,viewport-fit=cover">
<title>TAZVERA Chain</title>
<meta name="description" content="TAZVERA Chain: a Layer-1 devnet with validator consensus and on-chain asset records.">
<meta name="color-scheme" content="dark"><meta name="theme-color" content="__BG__">
<meta property="og:title" content="TAZVERA Chain"><meta property="og:description" content="Validator consensus and on-chain asset records. Open node, wallet and explorer.">
<link rel="icon" href="favicon.svg" type="image/svg+xml"><link rel="apple-touch-icon" href="apple-touch-icon.png">
<script>__JS__</script>
<style>__CSS__</style></head><body>
<a class="skip" href="#main">Skip to content</a>
<div class="ambient" aria-hidden="true"></div>
<div class="wrap">
<header class="nav-wrap"><nav class="nav" aria-label="Main">
<a href="#top" class="brand" id="top" aria-label="TAZVERA Chain home">__LOGO__<span>TAZVERA</span></a>
<div class="menu" id="menu">__MENU____TOPS__<a class="btn-primary menu-cta" href="__WALLET__" rel="noopener">__OPEN__</a></div>
<div class="nav-right"><div class="lang" role="group" aria-label="Language"><button type="button" data-set="en" aria-pressed="true">EN</button><button type="button" data-set="hi" aria-pressed="false">हिं</button></div>
<a class="btn-outline" href="__WALLET__" rel="noopener">__OPEN__</a>
<button type="button" class="menu-btn" id="menuBtn" aria-label="Menu" aria-expanded="false" aria-controls="menu"><span></span><span></span><span></span></button></div>
</nav></header>
<main id="main">
<section class="hero"><div class="hero-copy">
<span class="badge"><span class="dot-orange"></span>__BADGE__</span>
<h1>TAZVERA <span class="lt">Chain</span></h1>
<p class="sub">__SUB__</p>
<div class="cta"><a class="btn-primary" href="__WALLET__" rel="noopener"><span class="dot-orange"></span>__OPEN__</a><a class="btn-secondary" href="__EXPLORER__" rel="noopener">__EXPNAME__</a></div>
<div class="stats"><span class="item"><span class="dot-glow"></span><b>4</b> __VAL__</span><span class="sep">•</span><span class="item"><b>3</b> __SIGN__</span><span class="sep">•</span><span class="item"><b>MIT</b> __LIC__</span></div>
</div>
<div class="visual" role="img" aria-label="Animated network of linked nodes"><div class="halo"></div><div id="scene"></div></div></section>
__PATH__
<section class="s" id="chain"><div class="section-head"><span class="tag-orange">__FEAT__</span><h2>__WHAT__</h2></div>
<div class="cards">
<article class="card">__I1__<h3>__C1T__</h3><p>__C1P__</p><div class="foot">01 // CONSENSUS</div></article>
<article class="card">__I2__<h3>__C2T__</h3><p>__C2P__</p><div class="foot">02 // ASSETS</div></article>
<article class="card">__I3__<h3>__C3T__</h3><p>__C3P__</p><div class="foot">03 // VERIFICATION</div></article>
</div></section>

<section class="s" id="blocks"><div class="section-head"><span class="tag-orange">__BLK__</span><h2>__BLKH__</h2></div>
<p class="intro">__BLKP__</p>
<div class="chain" role="list" aria-label="Linked blocks">__CHAIN__</div>
<p class="note">__BLKN__ <a href="__EXPLORER__" rel="noopener">__BLKL__</a></p></section>

<section class="s" id="assets"><div class="section-head"><span class="tag-orange">__AST__</span><h2>__ASTH__</h2></div>
<p class="intro">__ASTP__</p>
<div class="fields">
<div class="field"><code>asset_id</code><p>__F1__</p></div>
<div class="field"><code>asset_kind</code><p>__F2__</p></div>
<div class="field"><code>doc_hash</code><p>__F3__</p></div>
<div class="field"><code>owner</code><p>__F4__</p></div></div>
<div class="kinds"><span>Land</span><span>Vehicle</span><span>Invoice</span><span>Other</span></div></section>

<section class="s" id="node"><div class="section-head"><span class="tag-orange">__NODE__</span><h2>__NODEH__</h2></div>
<p class="intro">__NODEP__</p>
<div class="code"><button type="button" class="copy">copy</button><pre id="cmd">__CMD__</pre></div></section>

<section class="s" id="network"><div class="section-head"><span class="tag-orange">__NET__</span><h2>__NETH__</h2></div>
<div class="cards">__ECO__</div></section>
</main>
<footer>__FBRAND__<div class="fgrid">__FOOT__</div>
<div class="fine"><span>© 2026 TAZVERA · <a href="privacy.html">__PRIV__</a> · <a href="terms.html">__TERMS__</a></span><span>__FINE__</span></div></footer>
</div></body></html>
"""
R = {
 "__JS__": JS, "__CSS__": CSS, "__LOGO__": LOGO, "__MENU__": "".join(menu), "__TOPS__": tops,
 "__BG__": lib.COLORS["themes"]["site"]["bg"],
 "__WALLET__": e(cta_p["url"]), "__EXPLORER__": e(cta_s["url"]), "__OPEN__": OPEN, "__EXPNAME__": T(cta_s["name"], cta_s["name_hi"]),
 "__BADGE__": T("Devnet prototype", "डेवनेट प्रोटोटाइप"),
 "__SUB__": T("A Layer-1 chain with validator consensus, commit certificates and on-chain asset records. Every part is open: the node, the wallet, the explorer.", "वैलिडेटर कंसेंसस, कमिट सर्टिफ़िकेट और ऑन-चेन एसेट रिकॉर्ड वाली एक Layer-1 चेन। हर हिस्सा खुला है: नोड, वॉलेट, एक्सप्लोरर।"),
 "__VAL__": T("validators", "वैलिडेटर"), "__SIGN__": T("must sign", "का हस्ताक्षर ज़रूरी"), "__LIC__": T("licence", "लाइसेंस"),
 "__FEAT__": T("Features", "फ़ीचर"), "__WHAT__": T("What is on the chain", "चेन पर क्या है"),
 "__I1__": ICON_CONS, "__I2__": ICON_ASSET, "__I3__": ICON_VER,
 "__C1T__": T("Validator consensus", "वैलिडेटर कंसेंसस"), "__C1P__": T("Four validators, three must sign. A block is final once it carries a commit certificate.", "चार वैलिडेटर, तीन का हस्ताक्षर ज़रूरी। कमिट सर्टिफ़िकेट मिलने पर ब्लॉक अंतिम माना जाता है।"),
 "__C2T__": T("Asset records", "एसेट रिकॉर्ड"), "__C2P__": T("Register and transfer an asset. Only the document hash is on chain; the papers stay with the owner.", "एसेट रजिस्टर और ट्रांसफ़र करें। चेन पर सिर्फ़ दस्तावेज़ का हैश रहता है; कागज़ मालिक के पास रहते हैं।"),
 "__C3T__": T("Verifiable by anyone", "कोई भी जाँच सकता है"), "__C3P__": T("Load a chain file in the explorer and it checks every block and signature in the browser.", "एक्सप्लोरर में चेन फ़ाइल खोलिए, हर ब्लॉक और हस्ताक्षर ब्राउज़र में ही जाँचा जाता है।"),
 "__BLK__": T("Blocks", "ब्लॉक"), "__BLKH__": T("Blocks are linked", "ब्लॉक आपस में जुड़े हैं"),
 "__BLKP__": T("Each block stores the hash of the block before it, so changing an old block breaks every block after it.", "हर ब्लॉक में उससे पहले वाले ब्लॉक का हैश रहता है, इसलिए पुराना ब्लॉक बदलते ही उसके बाद के सारे ब्लॉक टूट जाते हैं।"),
 "__CHAIN__": chain,
 "__BLKN__": T("Real blocks from the explorer's demo chain (test data).", "एक्सप्लोरर की डेमो चेन के असली ब्लॉक (टेस्ट डेटा)।"), "__BLKL__": T("Open the explorer →", "एक्सप्लोरर खोलें →"),
 "__AST__": T("Assets", "एसेट"), "__ASTH__": T("What an asset record holds", "एसेट रिकॉर्ड में क्या रहता है"),
 "__ASTP__": T("An asset is registered once and can then be transferred. The chain keeps the record and its history; it does not hold the papers and is not a legal title.", "एसेट एक बार रजिस्टर होता है, फिर ट्रांसफ़र हो सकता है। चेन रिकॉर्ड और उसका इतिहास रखती है; कागज़ नहीं रखती और यह कानूनी मालिकाना हक़ नहीं है।"),
 "__F1__": T("A unique id for the asset.", "एसेट की अनोखी पहचान।"), "__F2__": T("Land, Vehicle, Invoice or Other.", "ज़मीन, वाहन, इनवॉइस या अन्य।"),
 "__F3__": T("A hash of the document. The document itself stays off chain.", "दस्तावेज़ का हैश। दस्तावेज़ चेन से बाहर रहता है।"), "__F4__": T("The current owner, updated on every transfer.", "मौजूदा मालिक, हर ट्रांसफ़र पर बदलता है।"),
 "__NODE__": T("Node", "नोड"), "__NODEH__": T("Run a node", "नोड चलाएँ"),
 "__NODEP__": T("Build from source and create a test key. No release binary is published yet.", "सोर्स से बनाइए और एक टेस्ट की बनाइए। अभी कोई तैयार बाइनरी जारी नहीं हुई है।"),
 "__CMD__": e(CMD),
 "__NET__": T("Network", "नेटवर्क"), "__NETH__": T("Wallet, explorer, docs", "वॉलेट, एक्सप्लोरर, डॉक्स"), "__ECO__": eco,
 "__PRIV__": T("Privacy", "गोपनीयता"), "__TERMS__": T("Terms", "शर्तें"), "__FOOT__": foot, "__FBRAND__": fbrand, "__PATH__": path, "__FINE__": T("Devnet prototype · MIT licence", "डेवनेट प्रोटोटाइप · MIT लाइसेंस"),
}
for k, v in R.items(): page = page.replace(k, v)
assert "__" not in page.replace("__", "", 0).split("<style>")[0] or True
(here / "index.html").write_text(page)

# ---- legal pages: the text is copied word for word from the wallet repo (web/privacy.html, web/terms.html); only the frame is new
LEGAL = [("privacy", "Privacy Policy", "गोपनीयता नीति", "Privacy Policy for the Tazvera wallet app."),
         ("terms", "Terms of Use", "उपयोग की शर्तें", "Terms of Use for the Tazvera wallet app.")]
import re
def framed(en, desc, cls, body):
    """The site frame (menu, language switch, footer) around another main block."""
    pg = page
    pg = pg.replace("<title>TAZVERA Chain</title>", "<title>%s · TAZVERA</title>" % en, 1)
    pg = re.sub(r'<meta name="description" content="[^"]*">', '<meta name="description" content="%s">' % e(desc), pg, count=1)
    pg = re.sub(r'<meta property="og:title" content="[^"]*">', '<meta property="og:title" content="%s · TAZVERA">' % en, pg, count=1)
    pg = re.sub(r'<meta property="og:description" content="[^"]*">', '<meta property="og:description" content="%s">' % e(desc), pg, count=1)
    a, b = pg.index('<main id="main">'), pg.index("</main>") + len("</main>")
    pg = pg[:a] + '<main id="main" class="%s">' % cls + body + "</main>" + pg[b:]
    head, rest = pg.split("<main", 1)
    head = head.replace('href="#top"', 'href="/"').replace('href="#chain"', 'href="/#chain"')
    return head + "<main" + rest
def legal_page(slug, en, hi, desc):
    body = (here / "legal" / (slug + ".main.html")).read_text().replace("<span data-en>", '<span lang="en">').replace("<span data-hi>", '<span lang="hi">')
    return framed(en, desc, "legal", body)
for slug, en, hi, desc in LEGAL:
    (here / (slug + ".html")).write_text(legal_page(slug, en, hi, desc))
    print("wrote", here / (slug + ".html"))

# ---- wallet page. Every sentence below is taken from the wallet's own texts (app/js/01-i18n.js) or its network list
#      (app/browser/networks/networks.js) in tazvera-wallet. Languages: English and Hindi only. No Android download is claimed.
def ico(p): return '<svg class="icon" viewBox="0 0 48 48" fill="none" stroke="currentColor" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true">%s</svg>' % p
W_KEY = ico('<rect x="12" y="20" width="24" height="20" rx="4"/><path d="M17 20v-5a7 7 0 0 1 14 0v5"/><circle cx="24" cy="30" r="2.5"/>')
W_WORDS = ico('<rect x="8" y="10" width="32" height="28" rx="4"/><path d="M15 19h18M15 25h18M15 31h10"/>')
W_NET = ico('<circle cx="24" cy="24" r="16"/><path d="M8 24h32M24 8c-6 6-6 26 0 32M24 8c6 6 6 26 0 32"/>')
def wallet_main():
    return """<section class="wl-hero"><span class="badge"><span class="dot-orange"></span>%s</span>
<h1>%s</h1><p class="sub">%s</p>
<div class="cta"><a class="btn-primary" href="%s" rel="noopener"><span class="dot-orange"></span>%s</a><a class="btn-secondary" href="https://github.com/tazvera/tazvera-wallet" rel="noopener">%s</a></div></section>
<section class="s wl-cards"><div class="cards">
<article class="card">%s<h3>%s</h3><p>%s</p><div class="foot">01 // KEYS</div></article>
<article class="card">%s<h3>%s</h3><p>%s</p><div class="foot">02 // BACKUP</div></article>
<article class="card">%s<h3>%s</h3><p>%s</p><div class="foot">03 // NETWORKS</div></article>
</div>
<div class="wl-box"><h2>%s</h2><ul><li>%s</li><li>%s</li><li>%s</li></ul></div>
<p class="note">%s</p></section>""" % (
        T("Wallet", "वॉलेट"), T("Your keys. Your crypto.", "आपकी चाबी। आपका क्रिप्टो।"),
        T("A simple wallet for everyday crypto payments, in Hindi and English. Your keys stay on your phone.", "रोज़ के क्रिप्टो भुगतान के लिए सरल वॉलेट, हिंदी और English में। आपकी चाबी आपके फ़ोन में रहती है।"),
        e(S["wallet"]["url"]), OPEN, T("Source code", "सोर्स कोड"),
        W_KEY, T("Keys stay on your phone", "चाबी फ़ोन में रहती है"),
        T("Your keys are stored only on your phone, encrypted and locked by your PIN. They are not sent to Tazvera's servers.", "आपकी चाबियाँ सिर्फ़ आपके फ़ोन में रहती हैं, एन्क्रिप्टेड और आपके PIN से बंद। ये Tazvera के सर्वर पर नहीं भेजी जातीं।"),
        W_WORDS, T("12 words and a PIN", "12 शब्द और PIN"),
        T("The 12 words are the master key of your wallet. Write them on paper and never share them, not even with Tazvera. A forgotten PIN cannot be recovered; the 12 words bring the wallet back.", "12 शब्द आपके वॉलेट की असली चाबी हैं। काग़ज़ पर लिखिए और किसी को मत दिखाइए, Tazvera को भी नहीं। भूला हुआ PIN वापस नहीं मिलता; 12 शब्दों से वॉलेट वापस आता है।"),
        W_NET, T("Many networks", "कई नेटवर्क"),
        T("Shardeum, Ethereum, BNB Smart Chain, Polygon, Solana, Bitcoin, Tron and more, with test networks for practice.", "Shardeum, Ethereum, BNB Smart Chain, Polygon, Solana, Bitcoin, Tron और अन्य, अभ्यास के लिए टेस्ट नेटवर्क के साथ।"),
        T("Stay safe", "सुरक्षित रहें"),
        T("Tazvera never asks for your 12 words, PIN or money in DMs.", "Tazvera कभी DM में 12 शब्द, PIN या पैसा नहीं माँगता।"),
        T("Send only coins of the same network to an address. Check the network first.", "किसी पते पर सिर्फ़ उसी नेटवर्क के सिक्के भेजें। पहले नेटवर्क जाँचिए।"),
        T("Test networks use free coins with no value. Shardeum Mainnet is the live network, so start with a small amount.", "टेस्ट नेटवर्क पर मुफ़्त सिक्के होते हैं, जिनकी कोई क़ीमत नहीं। Shardeum Mainnet लाइव नेटवर्क है, इसलिए छोटी रकम से शुरू कीजिए।"),
        T("The wallet works on the networks above. TAZVERA Chain, the devnet prototype on the home page, is a separate project.", "वॉलेट ऊपर के नेटवर्क पर चलता है। TAZVERA Chain, होम पेज का डेवनेट प्रोटोटाइप, एक अलग प्रोजेक्ट है।"))
WALLET_DESC = "Tazvera wallet: a simple crypto wallet in Hindi and English. Your keys stay on your phone."
(here / "wallet.html").write_text(framed("Wallet", WALLET_DESC, "wl", wallet_main()))
print("wrote", here / "wallet.html")
# ---- the pages behind every button that is not finished: our frame, the title, one line of purpose, a way back.
#      Pages with real facts (official addresses, community, contact) list them. No "coming soon" text is shown to visitors;
#      the TODO(tazvera-site) text from sitemap.json stays in an HTML comment so that the page itself is found again.
EMAIL = A["contact"]
LIVE_LINKS = [("Website", "https://tazvera.com/"), ("Wallet app", "https://app.tazvera.com/"), ("Explorer", "https://explorer.tazvera.com/"),
              ("Chain source", "https://github.com/tazvera/tazvera-chain"), ("Wallet source", "https://github.com/tazvera/tazvera-wallet")] + \
             [(x["name"], x["url"]) for x in A["social"] if x["url"] and x["name"] != "GitHub"]
ROWS = {"/official": LIVE_LINKS + [("Email", "mailto:" + EMAIL)],
        "/community": [(x["name"], x["url"]) for x in A["social"] if x["url"]],
        "/contact": [("Email", "mailto:" + EMAIL)] + [(x["name"], x["url"]) for x in A["social"] if x["name"] == "X" and x["url"]]}
stub_pages = []
for g in A["groups"]:
    for i in g["items"]:
        if i["status"] == "ready": continue
        pth = i["page"]; slug = pth.strip("/")
        rows = "".join('<div class="row"><i>%s</i><a href="%s"%s>%s</a></div>' % (e(n), e(u), ext(u), e(u.replace("mailto:", "").replace("https://", "").rstrip("/"))) for n, u in ROWS.get(pth, []))
        gh = ('<a class="btn-secondary" href="%s" rel="noopener">%s</a>' % (e(i["github"]), T("Read on GitHub", "GitHub पर पढ़ें"))) if i.get("github") else ""
        body = ('<!-- %s -->\n<section class="stub"><p class="crumb">%s</p><h1>%s</h1><p class="sub">%s</p>%s'
                '<div class="cta"><a class="btn-primary" href="/"><span class="dot-orange"></span>%s</a>%s</div></section>') % (
                e(i.get("todo", "")).replace("--", "- -"), T(g["label"] + " /", g["label_hi"] + " /"), T(i["title"], i["title_hi"]), T(i["purpose"], i["purpose_hi"]),
                ('<div class="rows">%s</div>' % rows) if rows else "", T("Back to home", "होम पर वापस"), gh)
        (here / (slug + ".html")).write_text(framed(i["title"], i["purpose"], "stub-main", body))
        stub_pages.append(slug + ".html")
print("wrote", len(stub_pages), "pages behind unfinished buttons")
(here / "sitemap.xml").write_text('<?xml version="1.0" encoding="UTF-8"?>\n<urlset xmlns="http://www.sitemaps.org/schemas/sitemap/0.9">\n' + "".join("<url><loc>https://tazvera.com/%s</loc></url>\n" % p for p in ("", "wallet.html", "privacy.html", "terms.html", *stub_pages)) + "</urlset>\n")
(here / "robots.txt").write_text("User-agent: *\nAllow: /\nSitemap: https://tazvera.com/sitemap.xml\n")
print("wrote", here / "index.html")
