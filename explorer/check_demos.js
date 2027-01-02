// Cross-check the explorer's own verification code against the chains the C++ core wrote.
// Runs in Node with a tiny DOM stub: no browser, no network, no npm install — so it belongs in CI.
//   node explorer/check_demos.js
// Exit code 0 = every honest demo verifies and every tampered one is refused.
"use strict";
const fs = require("fs");
const path = require("path");

function makeEl() {
  const t = {
    hidden: false, textContent: "", value: "", className: "", id: "", href: "", title: "", disabled: false,
    children: [], lastChild: null, style: {}, dataset: {},
    classList: { add() {}, remove() {}, toggle() {}, contains() { return false; } },
    append(...c) { t.children.push(...c); t.lastChild = c[c.length - 1] ?? null; },
    appendChild(c) { t.children.push(c); t.lastChild = c; return c; },
    replaceChildren(...c) { t.children = c; t.lastChild = c[c.length - 1] ?? null; },
    insertBefore(c) { t.children.push(c); return c; },
    removeChild() {}, remove() {}, addEventListener() {}, removeEventListener() {},
    setAttribute() {}, getAttribute() { return null; }, focus() {}, click() {},
    querySelector() { return makeEl(); }, querySelectorAll() { return []; },
    getBoundingClientRect() { return { top: 0, left: 0, width: 0, height: 0 }; },
  };
  return t;
}
const els = new Map();
const byId = (id) => { if (!els.has(id)) els.set(id, makeEl()); return els.get(id); };

global.document = {
  getElementById: byId,
  querySelector: (s) => byId(String(s).replace(/^#/, "")),
  querySelectorAll: () => [],
  createElement: () => makeEl(),
  createTextNode: (x) => ({ textContent: String(x) }),
  addEventListener() {},
  documentElement: makeEl(),
  body: makeEl(),
};
global.window = { addEventListener() {}, matchMedia: () => ({ matches: false, addEventListener() {} }), location: { href: "file:///" } };
global.localStorage = { getItem: () => null, setItem() {}, removeItem() {} };

const src = fs.readFileSync(path.join(__dirname, "script.src.js"), "utf8");
const api = new Function("document", "window", "localStorage", "navigator", src + "\n;return { parseChain, verifyChain, blockCard, apiBlockCard, fetchLiveChain, assetRows };")(
  global.document, global.window, global.localStorage, global.navigator);

// v8.10: any directories given on the command line are checked too — CI passes the chains that
// taz_gen_veto_demo wrote, so the veto rules are tested on chains the C++ core produced.
const extra = [];
for (const dir of process.argv.slice(2)) {
  let entries = [];
  try { entries = fs.readdirSync(dir); } catch { console.log("  skip  " + dir + " (not present)"); continue; }
  for (const e of entries.filter((x) => x.endsWith(".json")).sort()) extra.push(path.join(dir, e));
}
const demos = ["demo_chain.json", "demo_safety_chain.json", "demo_recovery_chain.json"].map((f) => path.join(__dirname, f)).concat(extra);
let failures = 0;
const report = (ok, label, detail) => {
  console.log((ok ? "  ok   " : "  FAIL ") + label + (detail ? " — " + detail : ""));
  if (!ok) failures++;
};

(async () => {
  const assert = (ok, label, detail) => report(!!ok, label, detail || "");
  const liveStatus = { chain_id: "tazvera-local-prototype-v1", protocol_version: 3, height: "1", genesis: "0".repeat(64) };
  const fakeBlocks = [
    { height: "0", transactions: [] },
    { height: "1", transactions: [{ txid: "a".repeat(64), amount: "7" }] },
  ];
  const live = await api.fetchLiveChain("http://node.test", async (url) => ({
    ok: true, json: async () => url.endsWith("/status") ? liveStatus : fakeBlocks[Number(url.split("/").pop())],
  }));
  assert(live.blocks.length === 2 && live.blocks[1].transactions.length === 1,
    "live API adapter height और block transactions लोड करे");
  let unavailable = false;
  try { await api.fetchLiveChain("http://offline.test", async () => { throw new Error("offline"); }); }
  catch { unavailable = true; }
  assert(unavailable, "नोड बंद होने पर API adapter साफ़ failure दे ताकि demo fallback चले");

  const identityBase = JSON.parse(fs.readFileSync(path.join(__dirname, "demo_chain.json"), "utf8"));
  const rejects = (j, label) => {
    let message = "";
    try { api.parseChain(JSON.stringify(j)); } catch (e) { message = e.message; }
    assert(!!message, label, message || "फ़ाइल स्वीकार कर ली गई");
    return message;
  };
  const wrongChain = structuredClone(identityBase); wrongChain.chain_id = "some-other-chain";
  rejects(wrongChain, "गलत chain_id मना");
  const missingChain = structuredClone(identityBase); delete missingChain.chain_id;
  rejects(missingChain, "chain_id गायब हो तो मना");
  const wrongProtocol = structuredClone(identityBase); wrongProtocol.protocol_version = "99";
  rejects(wrongProtocol, "गलत protocol_version मना");
  const missingProtocol = structuredClone(identityBase); delete missingProtocol.protocol_version;
  rejects(missingProtocol, "protocol_version गायब हो तो मना");
  const valid = api.parseChain(JSON.stringify(identityBase));
  assert(valid.chainId === "tazvera-local-prototype-v1" && valid.version === 3, "सही chain_id और protocol_version पास");

  const duplicate = structuredClone(identityBase);
  duplicate.genesis_balances[0].address = duplicate.genesis_balances[1].address;
  duplicate.genesis_balances[0].balance = "0";
  const duplicateReport = await api.verifyChain(api.parseChain(JSON.stringify(duplicate)));
  assert(duplicateReport.stateBroken && duplicateReport.fails.some((x) => x.includes("same address")),
    "शून्य balance वाले duplicate genesis पते मना");

  const asset = structuredClone(identityBase);
  asset.format = "tazvera-chain-export-v4";
  const raw = asset.blocks[1].transactions[0];
  raw.kind = "6"; raw.amount = "0"; raw.to = "0".repeat(40);
  raw.owner = raw.from; raw.asset_kind = "1"; raw.doc_hash = "ab".repeat(32);
  const parsedAsset = api.parseChain(JSON.stringify(asset));
  const assetTx = parsedAsset.blocks[1].txs[0];
  assert(assetTx.kind === 6 && assetTx.owner === raw.owner && assetTx.assetKind === 1 &&
    assetTx.docHash === raw.doc_hash, "RegisterAsset के owner/kind/doc_hash parse");
  await api.verifyChain(parsedAsset); // computes the protocol-defined asset_id from chain_id, owner and nonce
  assert(/^[0-9a-f]{64}$/.test(assetTx.assetId || ""), "RegisterAsset का asset_id निकले");
  const card = api.blockCard(parsedAsset.blocks[1]);
  const cardText = JSON.stringify(card.children);
  assert(cardText.includes("Asset") && cardText.includes(raw.owner) &&
    cardText.includes(raw.doc_hash) && cardText.includes("Land") && cardText.includes(assetTx.assetId),
    "RegisterAsset explorer card में owner/kind/doc_hash दिखें");

  const assetTransfer = structuredClone(identityBase);
  assetTransfer.format = "tazvera-chain-export-v4";
  const transferRaw = assetTransfer.blocks[1].transactions[0];
  transferRaw.kind = "7"; transferRaw.amount = "0"; transferRaw.ref = "cd".repeat(32);
  transferRaw.owner = transferRaw.from; transferRaw.asset_kind = "0"; transferRaw.doc_hash = "00".repeat(32);
  const parsedTransfer = api.parseChain(JSON.stringify(assetTransfer));
  const transferTx = parsedTransfer.blocks[1].txs[0];
  assert(transferTx.kind === 7 && transferTx.owner === transferRaw.owner &&
    transferTx.to === transferRaw.to && transferTx.ref === transferRaw.ref,
    "TransferAsset (kind 7) के owner/to/asset_id parse");
  const transferCard = api.blockCard(parsedTransfer.blocks[1]);
  const transferCardText = JSON.stringify(transferCard.children);
  assert(transferCardText.includes("Asset transfer") && transferCardText.includes(transferRaw.owner) &&
    transferCardText.includes(transferRaw.to) && transferCardText.includes(transferRaw.ref) &&
    transferCardText.includes("Asset kind:") && transferCardText.includes(String(transferRaw.asset_kind)) &&
    transferCardText.includes(transferRaw.doc_hash),
    "TransferAsset explorer card में owner, asset_kind, doc_hash और asset_id दिखें");


  for (const name of demos) {
    const text = fs.readFileSync(name, "utf8");
    let r;
    try { r = await api.verifyChain(api.parseChain(text)); }
    catch (e) { report(false, path.basename(name), "threw: " + (e && e.message ? e.message : e)); continue; }
    const checks = Object.values(r.cats).reduce((n, c) => n + c.n, 0);
    const passed = Object.values(r.cats).reduce((n, c) => n + c.ok, 0);
    report(r.fails.length === 0 && !r.stateBroken, path.basename(name),
      r.fails.length === 0 ? passed + "/" + checks + " checks" : r.fails[0]);
    // RWA registry view: the chain the C++ core wrote (register, transfer, recovery) must show the CURRENT owners.
    if (path.basename(name) === "asset_recovery.json" && r.S) {
      const rows = api.assetRows(r.S);
      const chain = JSON.parse(text);
      const txs = chain.blocks.flatMap((b) => b.transactions);
      const owners = new Set(rows.map((x) => x.owner));
      const transfer = txs.find((t) => t.kind === "7" || t.kind === 7);
      assert(rows.length === 2, "asset_recovery.json: registry shows both assets", rows.length + " rows");
      assert(transfer && rows.some((x) => x.id === transfer.ref && x.owner === transfer.to),
        "asset_recovery.json: the transferred asset shows its NEW owner, not the owner in the registering transaction");
      assert(owners.size === 2 && rows.every((x) => x.owner !== txs.find((t) => t.kind === "6" || t.kind === 6).owner),
        "asset_recovery.json: nobody is shown as owner of the old (recovered) address");
      assert(rows.map((x) => x.kind).sort().join() === "1,3" && rows.every((x) => /^[0-9a-f]{64}$/.test(x.docHash) && /^[0-9a-f]{64}$/.test(x.id)),
        "asset_recovery.json: kinds 1 and 3, 64-hex id and doc_hash");
    }
  }

  // Inclusion vs finality (QUALITY-GATES #72): an export file proves inclusion only, so its block cards
  // say "Included" and never "Final"; a live block becomes "Final" only under a reported finalized height.
  const plainCardText = JSON.stringify(api.blockCard(parsedAsset.blocks[1]).children);
  assert(plainCardText.includes("Included") && !plainCardText.includes("Final"),
    "export block card says Included, never Final");
  const rawBlock = { height: "5", hash: "a".repeat(64), previous_hash: "", state_root: "", timestamp: "0", transactions: [] };
  const includedText = JSON.stringify(api.apiBlockCard(rawBlock, 3).children);
  const finalText = JSON.stringify(api.apiBlockCard(rawBlock, 5).children);
  const noFinText = JSON.stringify(api.apiBlockCard(rawBlock, null).children);
  assert(includedText.includes("Included") && !includedText.includes("Final"),
    "live block above the finalized height says Included");
  assert(finalText.includes("Final"), "live block at the finalized height says Final");
  assert(noFinText.includes("Included") && !noFinText.includes("Final"),
    "a node that reports no finality keeps every block Included");

  // A tampered copy must be refused — otherwise the page would bless anything.
  const base = JSON.parse(fs.readFileSync(path.join(__dirname, "demo_chain.json"), "utf8"));
  const tx = base.blocks.flatMap((b) => b.transactions)[0];
  tx.amount = (BigInt(tx.amount) + 1n).toString();
  let r;
  try { r = await api.verifyChain(api.parseChain(JSON.stringify(base))); }
  catch (e) { report(true, "tampered demo is refused (at parse time)", e && e.message); r = null; }
  if (r) report(r.fails.length > 0 || r.stateBroken, "tampered demo is refused", r.fails[0] || "no failure recorded");

  // Static keyboard-accessibility checks on the page source (QUALITY-GATES #74):
  // Tab order and Enter/Space are native for buttons/inputs/links/summary here; these pin the invariants.
  const pageSrc = fs.readFileSync(path.join(__dirname, "page.src.html"), "utf8");
  assert(/button:focus-visible[^}]*input:focus-visible[^}]*summary:focus-visible[^}]*a:focus-visible/.test(pageSrc.replace(/\s+/g, " ")),
    "focus ring rule covers button, input, summary and links");
  assert((pageSrc.match(/<button(?![^>]*type=)[^>]*>/g) || []).length === 0, "every <button> declares its type");
  assert(pageSrc.includes('class="skip"') && pageSrc.includes('<main id="main">'), "skip link targets the main landmark");
  assert(/id="lang-en"[^>]*aria-pressed/.test(pageSrc) && /id="lang-hi"[^>]*aria-pressed/.test(pageSrc), "language switch exposes its pressed state");
  assert(src.includes('btn.type = "button"'), "dynamic account buttons are real buttons (Enter/Space works)");
  // Static clipping/overflow checks at phone/tablet/desktop widths (QUALITY-GATES #75).
  // CI has no browser, so instead of measuring pixels this pins the CSS invariants that prevent
  // horizontal overflow: nothing fixed wider than a phone, long content always wraps, and the
  // responsive breakpoints stay in place.
  const css = (pageSrc.match(/<style>([\s\S]*?)<\/style>/) || [])[1] || "";
  for (const m of css.matchAll(/(?:^|[;{\s])(?:min-)?width\s*:\s*(\d+)px/g))
    assert(Number(m[1]) <= 360, "no fixed width wider than a phone (" + m[1] + "px)");
  for (const m of css.matchAll(/([^{}]+)\{[^{}]*white-space\s*:\s*nowrap[^{}]*\}/g))
    assert(/\.(tag|num)\b/.test(m[1]), "white-space:nowrap only on short fixed content, got: " + m[1].trim().slice(0, 40));
  assert(/\.mono\s*\{[^}]*word-break/.test(css), "mono values wrap (word-break)");
  assert(/\.stat b\s*\{[^}]*word-break/.test(css), "stat values wrap (word-break)");
  assert(/input\[type="text"\]\s*\{[^}]*min-width\s*:\s*0/.test(css), "text inputs can shrink (min-width: 0)");
  const breaks = [...css.matchAll(/@media \(max-width:\s*(\d+)px\)/g)].map((m) => Number(m[1]));
  assert(breaks.some((w) => w <= 480) && breaks.some((w) => w <= 900), "phone and tablet breakpoints are present");
  assert(/name="viewport"\s+content="[^"]*width=device-width/.test(fs.readFileSync(path.join(__dirname, "index.html"), "utf8")),
    "viewport meta uses width=device-width");
  // Equal hierarchy (QUALITY-GATES #70): every English string on the page carries its Hindi twin,
  // in the source and in the built page alike (dynamic T() pairs are balanced by construction).
  const enCount = (pageSrc.match(/class="i18n-en"/g) || []).length;
  const hiCount = (pageSrc.match(/class="i18n-hi"/g) || []).length;
  assert(enCount === hiCount && enCount > 0, "every English text has a Hindi twin (" + enCount + " pairs)");
  const built = fs.readFileSync(path.join(__dirname, "index.html"), "utf8");
  assert((built.match(/class="i18n-en"/g) || []).length === enCount, "the built page keeps every EN/HI pair");
  // Hindi hierarchy and font coverage (QUALITY-GATES #70): the Devanagari face must sit in every
  // font stack that can render text, the font file must ship, and nothing may clip Hindi
  // (no ellipsis, no overflow:hidden on text, nowrap only on short chips).
  const cssRules = css.replace(/@font-face\{[^}]*\}/g, "");
  for (const m of cssRules.matchAll(/(?:font-family|--font-body|--font-mono)\s*:\s*[^;}{]+/g))
    if (/"General Sans"|"Clash Display"|"IBM Plex Mono"/.test(m[0]))
      assert(m[0].includes("Noto Sans Devanagari"), "font stack covers Devanagari: " + m[0].trim().slice(0, 60));
  assert(css.includes("NotoSansDevanagari-Regular-devanagari.woff2"), "Devanagari @font-face is declared");
  assert(fs.existsSync(path.join(__dirname, "fonts", "NotoSansDevanagari-Regular-devanagari.woff2")), "Devanagari font file ships");
  assert(!/text-overflow/.test(css), "no ellipsis truncation of text");
  for (const m of css.matchAll(/([^{}]+)\{[^{}]*overflow\s*:\s*hidden[^{}]*\}/g))
    assert(false, "overflow:hidden would clip text, got: " + m[1].trim().slice(0, 40));
  // Accessibility: labelled inputs, live regions for status changes, and WCAG AA contrast for the
  // theme variable pairs in both light and dark (QUALITY-GATES #74 follow-on).
  for (const m of pageSrc.matchAll(/<input\b[^>]*>/g)) assert(/aria-label=/.test(m[0]), "every input has an aria-label");
  for (const id of ["accounts-panel", "stmt-panel", "blocks-panel"])
    assert(new RegExp('id="' + id + '"[^>]*aria-live="polite"').test(pageSrc), id + " announces changes (aria-live)");
  const lum = (hex) => { const c = [1, 3, 5].map((i) => { const v = parseInt(hex.slice(i, i + 2), 16) / 255; return v <= 0.03928 ? v / 12.92 : Math.pow((v + 0.055) / 1.055, 2.4); }); return 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2]; };
  const ratio = (a, b) => { const x = lum(a), y = lum(b); return (Math.max(x, y) + 0.05) / (Math.min(x, y) + 0.05); };
  const themeVars = (block) => { const out = {}; for (const m of block.matchAll(/--([a-z0-9-]+)\s*:\s*(#[0-9a-fA-F]{6})/g)) out[m[1]] = m[2]; return out; };
  const themes = [["light", (css.match(/:root\s*\{([^}]*)\}/) || [])[1] || ""], ["dark", (css.match(/:root\[data-theme="dark"\]\s*\{([^}]*)\}/) || [])[1] || ""]];
  for (const [name, block] of themes) {
    const v = themeVars(block);
    for (const [fg, bg] of [["ink", "bg"], ["ink", "surface"], ["ink", "surface-2"], ["muted", "bg"], ["muted", "surface-2"], ["accent", "bg"], ["accent-ink", "accent"], ["ok", "ok-bg"], ["bad", "bad-bg"], ["warn", "warn-bg"]])
      assert(v[fg] && v[bg] && ratio(v[fg], v[bg]) >= 4.5,
        name + " contrast " + fg + " on " + bg + " = " + (v[fg] && v[bg] ? ratio(v[fg], v[bg]).toFixed(2) : "missing"));
  }
  // Language switch consistency: English default on both explorer pages, one shared localStorage key.
  assert(/let LANG = "en"/.test(src), "the main page defaults to English");
  assert(src.includes('localStorage.getItem("tz_lang")') && src.includes('localStorage.setItem("tz_lang"'),
    "the main page remembers the language under tz_lang");
  const testnetSrc = fs.readFileSync(path.join(__dirname, "testnet.html"), "utf8");
  assert(testnetSrc.includes("localStorage.getItem('tz_lang')") && testnetSrc.includes("localStorage.setItem('tz_lang'"),
    "the testnet page remembers the language under tz_lang");
  assert(testnetSrc.includes('<html lang="en">'), "the testnet page defaults to English");
  // Icons (site/icons rule): every SVG path in the explorer pages must come from the brand mark
  // (explorer/logo.svg, or the mark as rendered in the page) or from site/icons Material Symbols.
  const allowed = new Set();
  const iconDir = path.join(__dirname, "..", "site", "icons");
  const iconFiles = ["logo.svg", ...fs.readdirSync(iconDir).filter((f) => f.endsWith(".svg"))]
    .map((f) => path.join(__dirname, f.startsWith("logo") ? f : path.join("..", "site", "icons", f)));
  for (const f of iconFiles)
    for (const m of fs.readFileSync(f, "utf8").matchAll(/\bd="([^"]+)"/g)) allowed.add(m[1]);
  const builtHtml = fs.readFileSync(path.join(__dirname, "index.html"), "utf8");
  const mark = builtHtml.match(/<svg class="mark"[\s\S]*?<\/svg>/);
  if (mark) for (const m of mark[0].matchAll(/\bd="([^"]+)"/g)) allowed.add(m[1]);
  const brandMark = testnetSrc.match(/<svg[^>]*aria-label="Tazvera"[\s\S]*?<\/svg>/);   // the brand logo, not an icon
  if (brandMark) for (const m of brandMark[0].matchAll(/\bd="([^"]+)"/g)) allowed.add(m[1]);
  for (const [name, htmlText] of [["index.html", builtHtml], ["testnet.html", testnetSrc]])
    for (const m of htmlText.matchAll(/<path\b[^>]*\bd="([^"]+)"/g))
      assert(allowed.has(m[1]), name + ": SVG path is not from site/icons or the brand mark");
  // Dead internal links (explorer pages): fragments must exist in the same page, relative files
  // must exist on disk, and site-absolute hrefs must be real routes from site/sitemap.json.
  const testnetHtml = fs.readFileSync(path.join(__dirname, "testnet.html"), "utf8");
  const routes = new Set(["/"]);
  const sm = JSON.parse(fs.readFileSync(path.join(__dirname, "..", "site", "sitemap.json"), "utf8"));
  for (const g of sm.architecture.groups) for (const i of g.items) { if (i.url) routes.add(i.url); if (i.page) routes.add(i.page); }
  for (const s of Object.values(sm.sites || {})) if (s.url) routes.add(s.url);
  for (const [name, htmlText] of [["index.html", builtHtml], ["testnet.html", testnetHtml]]) {
    const ids = new Set([...htmlText.matchAll(/\bid="([^"]+)"/g)].map((m) => m[1]));
    for (const m of htmlText.matchAll(/href="([^"]*)"/g)) {
      const u = m[1];
      if (u === "" || u === "#") { assert(false, name + ": empty link href"); continue; }
      if (u.startsWith("#")) { assert(ids.has(u.slice(1)), name + ": dead fragment link " + u); continue; }
      if (u.startsWith("/") && !u.startsWith("//")) {
        const p = u.split("#")[0] || "/";
        assert(routes.has(p) || routes.has(p.replace(/\.html$/, "")) || routes.has(p.replace(/\/$/, "")),
          name + ": internal link is not a known site route: " + u);
        continue;
      }
      if (!/^[a-z][a-z0-9+.-]*:/i.test(u) && !u.startsWith("//")) {
        const file = u.split("#")[0].split("?")[0];
        if (file) assert(fs.existsSync(path.join(__dirname, file)), name + ": broken relative link: " + u);
      }
    }
  }
  // Page weight and offline: the built page must make no external request and stay under a size
  // budget; every referenced local font must ship. (The embedded demo chains are most of the size.)
  for (const m of builtHtml.matchAll(/<(?:script|img|source|iframe|video|audio)\b[^>]*\bsrc\s*=\s*["'](https?:|\/\/)[^"']*/gi))
    assert(false, "external request in index.html: " + m[0].slice(0, 60));
  for (const m of builtHtml.matchAll(/<link\b[^>]*\bhref\s*=\s*["'](https?:|\/\/)[^"']*/gi))
    assert(false, "external resource link in index.html: " + m[0].slice(0, 60));
  const inlineCss = (builtHtml.match(/<style>([\s\S]*?)<\/style>/) || [])[1] || "";
  assert(!/@import/i.test(inlineCss), "no @import in the page CSS");
  for (const m of inlineCss.matchAll(/url\(\s*['"]?\s*(?:https?:|\/\/)/gi)) assert(false, "external url() in the page CSS");
  for (const m of inlineCss.matchAll(/url\(\s*['"]?fonts\/([^'")]+)/gi))
    assert(fs.existsSync(path.join(__dirname, "fonts", m[1].trim())), "referenced font file ships: " + m[1]);
  const BUDGET = 512 * 1024;
  const size = fs.statSync(path.join(__dirname, "index.html")).size;
  assert(size <= BUDGET, "index.html is " + Math.round(size / 1024) + " KB, over the " + BUDGET / 1024 + " KB budget");
  const tSize = fs.statSync(path.join(__dirname, "testnet.html")).size;
  assert(tSize <= 200 * 1024, "testnet.html is " + Math.round(tSize / 1024) + " KB, over the 200 KB budget");
  // Dead buttons (explorer pages): every button must do something — wired by id in the script,
  // or acting as its form's submit button with the form wired. Empty handlers fail too.
  for (const m of pageSrc.matchAll(/<button\b[^>]*>/g)) {
    const id = (m[0].match(/id="([^"]+)"/) || [])[1];
    if (id) assert(src.includes('$("' + id + '")'), "button #" + id + " has no handler");
    else if (/type="submit"/.test(m[0])) {
      const form = [...pageSrc.slice(0, m.index).matchAll(/<form[^>]*id="([^"]+)"/g)].pop();
      assert(form && src.includes('$("' + form[1] + '")'), "submit button has no wired form");
    } else assert(false, "button without id or submit type");
  }
  for (const m of testnetHtml.matchAll(/<button\b[^>]*>/g)) {
    const id = (m[0].match(/id="([^"]+)"/) || [])[1];
    if (id) assert((testnetHtml.match(new RegExp(id, "g")) || []).length >= 2, "testnet button #" + id + " has no handler");
  }
  for (const [name, text] of [["script.src.js", src], ["testnet.html", testnetHtml]])
    assert(!/\(\s*\)\s*=>\s*\{\s*\}\s*\)/.test(text) && !/function\s*\(\s*\)\s*\{\s*\}\s*\)/.test(text),
      name + " contains an empty handler");
  // False claims (explorer pages): no "coming soon", audit claims, quantum claims, or price/prediction
  // text — the chain is a devnet prototype and the pages must never say otherwise.
  const banned = ["coming soon", "audited", "quantum-proof", "quantum-safe", "prediction", "guaranteed", "price"];
  for (const [name, text] of [["index.html", fs.readFileSync(path.join(__dirname, "index.html"), "utf8")],
                              ["testnet.html", fs.readFileSync(path.join(__dirname, "testnet.html"), "utf8")]]) {
    const lower = text.toLowerCase();
    for (const term of banned)
      assert(!lower.includes(term), name + " contains banned claim text: " + term);
  }
  // Help block: the short reading guide (sources, finality, units) must be present.
  const builtNow = fs.readFileSync(path.join(__dirname, "index.html"), "utf8");
  assert(builtNow.includes('id="help-h"') && builtNow.includes("1,000,000 utzv"), "the how-to-read help block is present");

  console.log(failures === 0 ? "explorer cross-check: all demos agree with the core" : "explorer cross-check: " + failures + " problem(s)");
  process.exit(failures === 0 ? 0 : 1);
})();
