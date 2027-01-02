"use strict";
const U64MAX = (1n << 64n) - 1n;
const CHAIN_ID = "tazvera-local-prototype-v1";
const PROTOCOL_VERSION = 3;
const enc = new TextEncoder();
const $ = (id) => document.getElementById(id);

/* ---------- language: English is the default; the header switch (EN | हिं) shows Hindi ---------- */
let LANG = "en";
const T = (en, hi) => (LANG === "hi" ? hi : en);

/* ---------- safe DOM helpers: data is only ever inserted with textContent ---------- */
function el(tag, cls, text) {
  const n = document.createElement(tag);
  if (cls) n.className = cls;
  if (text !== undefined) n.textContent = text;
  return n;
}
const short = (h, n = 10) => (h.length > n * 2 + 1 ? h.slice(0, n) + "…" + h.slice(-6) : h);
const fmt = (bi) => bi.toLocaleString("en-IN");
const ZERO20 = "0".repeat(40), ZERO32 = "0".repeat(64), ZERO64 = "0".repeat(128);

/* ---------- byte helpers (must match the C++ serialisation exactly) ---------- */
function hexToBytes(h) { const o = new Uint8Array(h.length / 2); for (let i = 0; i < o.length; i++) o[i] = parseInt(h.substr(i * 2, 2), 16); return o; }
function toHex(u) { let s = ""; for (const b of u) s += b.toString(16).padStart(2, "0"); return s; }
function cat(...parts) { const n = parts.reduce((a, p) => a + p.length, 0); const o = new Uint8Array(n); let k = 0; for (const p of parts) { o.set(p, k); k += p.length; } return o; }
function u8(n) { return new Uint8Array([n]); }
function u32(n) { const b = new Uint8Array(4); new DataView(b.buffer).setUint32(0, n); return b; }
function u64(bi) { const b = new Uint8Array(8); new DataView(b.buffer).setBigUint64(0, BigInt.asUintN(64, bi)); return b; }
function lp(s) { const e = enc.encode(s); return cat(u32(e.length), e); }
async function sha(u) { return new Uint8Array(await crypto.subtle.digest("SHA-256", u)); }

/* ---------- strict parsing of the export file ---------- */
class FormatError extends Error {}
function need(cond, msg) { if (!cond) throw new FormatError(msg); }
const isHex = (v, n) => typeof v === "string" && v.length === n && /^[0-9a-f]+$/.test(v);
function dec(v, what) { need(typeof v === "string" && /^[0-9]{1,20}$/.test(v), what + T(" is not a valid number", " सही संख्या नहीं है")); const b = BigInt(v); need(b <= U64MAX, what + T(" is above the limit", " सीमा से बड़ी है")); return b; }
function decOr(v, dflt, what) { return v === undefined ? dflt : dec(v, what); }
function sdec(v, what) { need(typeof v === "string" && /^-?[0-9]{1,19}$/.test(v), what + T(" is not a valid number", " सही संख्या नहीं है")); return BigInt(v); }
function hx(v, n, what) { need(isHex(v, n * 2), what + T(" is not valid hex", " सही hex नहीं है")); return v; }
function hxOr(v, n, dflt, what) { return v === undefined ? dflt : hx(v, n, what); }
function str(v, what) { need(typeof v === "string" && v.length <= 200, what + T(" is not valid text", " सही टेक्स्ट नहीं है")); return v; }

function parseChain(text) {
  let j; try { j = JSON.parse(text); } catch { throw new FormatError(T("the file is not valid JSON", "फ़ाइल सही JSON नहीं है")); }
  need(j && typeof j === "object", T("the file's structure is wrong", "फ़ाइल का ढाँचा गलत है"));
  need(["tazvera-chain-export-v1", "tazvera-chain-export-v2", "tazvera-chain-export-v3", "tazvera-chain-export-v4", "tazvera-chain-export-v5"].includes(j.format), T("this does not look like a Tazvera export file (wrong format)", "यह Tazvera की export फ़ाइल नहीं लगती (format गलत)"));
  need(Array.isArray(j.blocks) && j.blocks.length >= 1 && j.blocks.length <= 100000, T("the list of blocks is wrong", "ब्लॉकों की सूची गलत है"));
  // v8.3: the node rebuilds exactly two genesis accounts, and block 0's previous_hash commits to both.
  need(Array.isArray(j.genesis_balances) && j.genesis_balances.length === 2,
       T("the genesis list must have exactly two accounts (files from v7 or earlier have one)", "genesis सूची में ठीक दो खाते होने चाहिए (पुरानी v7 या उससे पहले की फ़ाइल में एक ही होता है)"));
  need(typeof j.chain_id === "string" && j.chain_id.length > 0, T("chain_id is missing", "chain_id नहीं मिला"));
  need(j.chain_id === CHAIN_ID, T("wrong chain_id — this is not a file of the TAZVERA chain", "गलत chain_id — यह TAZVERA chain की फ़ाइल नहीं है"));
  need(j.protocol_version !== undefined, T("protocol_version is missing", "protocol_version नहीं मिला"));
  const declaredProtocol = Number(dec(j.protocol_version, "protocol_version"));
  need(declaredProtocol === PROTOCOL_VERSION, T("wrong protocol_version — this explorer needs protocol 3", "गलत protocol_version — इस explorer को protocol 3 चाहिए"));
  need(j.params && typeof j.params === "object", T("params are wrong", "params गलत हैं"));
  const c = {
    format: j.format, chainId: str(j.chain_id, "chain_id"), version: Number(dec(j.protocol_version, "protocol_version")),
    fee: dec(j.params.fee_transfer_v1, "fee"), maxTxs: Number(dec(j.params.max_block_txs, "max_block_txs")),
    window: decOr(j.params.limit_window_blocks, 1000n, "limit_window_blocks"), maxHold: decOr(j.params.max_hold_blocks, 100000n, "max_hold_blocks"),
    safetyDelay: decOr(j.params.safety_delay_blocks, 500n, "safety_delay_blocks"),
    recoveryDelay: decOr(j.params.recovery_delay_blocks, 300n, "recovery_delay_blocks"), maxGuardians: Number(decOr(j.params.max_guardians, 5n, "max_guardians")),
    genesis: j.genesis_balances.map((g) => { need(g && typeof g === "object", T("bad genesis entry", "genesis प्रविष्टि गलत है")); return { address: hx(g.address, 20, T("genesis address", "genesis पता")), balance: dec(g.balance, T("genesis balance", "genesis राशि")) }; }),
    blocks: [],
  };
  need(c.window > 0n, T("limit_window_blocks cannot be zero", "limit_window_blocks शून्य नहीं हो सकता"));
  for (const b of j.blocks) {
    need(b && typeof b === "object" && Array.isArray(b.transactions) && b.transactions.length <= 100000, T("a block's structure is wrong", "ब्लॉक का ढाँचा गलत है"));
    c.blocks.push({
      height: dec(b.height, "height"), version: Number(dec(b.protocol_version, "block version")), chainId: str(b.chain_id, "block chain_id"),
      prev: hx(b.previous_hash, 32, "previous_hash"), ts: sdec(b.timestamp, "timestamp"), root: hx(b.state_root, 32, "state_root"), hash: hx(b.hash, 32, "hash"),
      producer: hxOr(b.producer, 20, ZERO20, "producer"),   // v9: absent on chains that do not use producer signatures
      producerKey: hxOr(b.producer_pubkey, 32, ZERO32, "producer_pubkey"),
      producerSig: hxOr(b.producer_signature, 64, ZERO64, "producer_signature"),
      txs: b.transactions.map((t) => { need(t && typeof t === "object", T("a transaction's structure is wrong", "लेन-देन का ढाँचा गलत है")); const kind = decOr(t.kind, 0n, "kind"); need(kind <= 8n, T("unknown transaction kind", "अज्ञात लेन-देन प्रकार")); need(t.guardians === undefined || (Array.isArray(t.guardians) && t.guardians.length <= 100), T("the guardians list is wrong", "guardians सूची गलत है")); return {
        txid: hx(t.txid, 32, "txid"), version: Number(dec(t.protocol_version, "tx version")), chainId: str(t.chain_id, "tx chain_id"), kind: Number(kind),
        from: hx(t.from, 20, "from"), to: hx(t.to, 20, "to"), amount: dec(t.amount, "amount"), fee: dec(t.fee, "fee"),
        nonce: dec(t.nonce, "nonce"), expiry: dec(t.expiry_height, "expiry"),
        limit: decOr(t.daily_limit, 0n, "daily_limit"), thr: decOr(t.hold_threshold, 0n, "hold_threshold"), hold: decOr(t.hold_blocks, 0n, "hold_blocks"), ref: hxOr(t.ref, 32, ZERO32, "ref"),
        newOwner: hxOr(t.new_owner, 20, ZERO20, "new_owner"), gthr: decOr(t.guardian_threshold, 0n, "guardian_threshold"), guardians: (t.guardians || []).map((g) => hx(g, 20, "guardian")), veto: hxOr(t.veto, 20, ZERO20, "veto"),
        owner: kind === 6n || kind === 7n ? hx(t.owner, 20, "owner") : ZERO20, assetKind: kind === 6n || kind === 7n ? Number(dec(t.asset_kind, "asset_kind")) : 0, docHash: kind === 6n || kind === 7n ? hx(t.doc_hash, 32, "doc_hash") : ZERO32,
        pubkey: hx(t.pubkey, 32, "pubkey"), sig: hx(t.signature, 64, "signature") }; }),
    });
  }
  // v8.7: the label must match what the chain actually contains. The node refuses a mismatch too, and a
  // file that claims "v1" while carrying guardian transactions is exactly the kind of thing a mirror should
  // not bless. v3 was the old label for the v4 layout, so it counts as 4.
  let level = 1;
  for (const b of c.blocks) {
    if (b.producer !== ZERO20 && level < 5) level = 5;   // v9: blocks carry producer signatures
    for (const t of b.txs) { const need = t.kind >= 3 ? 4 : (t.kind !== 0 ? 2 : 1); if (need > level) level = need; }
  }
  const declared = c.format === "tazvera-chain-export-v3" ? 4 : Number(c.format.slice(-1));
  need(declared === level, T("the file's format label (", "फ़ाइल का format लेबल (") + c.format + T(") does not match the transactions inside — it must be v", ") अंदर के लेन-देन से मेल नहीं खाता — v") + level + T("", " होना चाहिए"));
  return c;
}

/* ---------- transaction bytes ---------- */
function txSignable(t) {
  if (t.kind === 0) // plain transfer: identical to the original v1 layout
    return cat(enc.encode("TAZVERA-TX-SIGNATURE-V1"), u32(t.version), lp(t.chainId), hexToBytes(t.from), hexToBytes(t.to),
      u64(t.amount), u64(t.fee), u64(t.nonce), u64(t.expiry), hexToBytes(t.pubkey));
  return cat(enc.encode("TAZVERA-TX-SIGNATURE-V2"), u32(t.version), lp(t.chainId), u8(t.kind), hexToBytes(t.from),
    u64(t.fee), u64(t.nonce), u64(t.expiry), hexToBytes(t.pubkey),
    t.kind === 1 ? cat(u64(t.limit), u64(t.thr), u64(t.hold))
    : t.kind === 2 ? hexToBytes(t.ref)
    : t.kind === 3 ? cat(u64(BigInt(t.guardians.length)), ...t.guardians.map(hexToBytes), u64(t.gthr), hexToBytes(t.veto))
    : t.kind === 4 ? cat(hexToBytes(t.to), hexToBytes(t.newOwner)) : (t.kind === 5 || t.kind === 8) ? hexToBytes(t.to)
    : t.kind === 6 ? cat(hexToBytes(t.owner), u8(t.assetKind), hexToBytes(t.docHash))
    : t.kind === 7 ? cat(hexToBytes(t.ref), hexToBytes(t.to), hexToBytes(t.owner)) : new Uint8Array(0));
}

/* ---------- the account state machine (a mirror of the C++ State) ---------- */
const VOTE_EXPIRY = 1000n;  // v9.3: a guardian vote counts through block (cast height + this); then it is dropped
const VETO_POSTPONE = 300n; // v8.2: a live veto key may postpone an active recovery ONCE by this many blocks
const noRec = () => ({ active: false, target: ZERO20, ready: 0n, postponed: false });
const noPg = () => ({ active: false, list: [], thr: 0n, veto: ZERO20, ready: 0n });
const noG0 = () => ({ list: [], thr: 0n, veto: ZERO20 });
const gDefault = (g) => g.list.length === 0 && g.thr === 0n && g.veto === ZERO20;
const newAcc = () => ({ bal: 0n, nonce: 0n, limit: 0n, thr: 0n, hold: 0n, widx: 0n, wspent: 0n, pend: { active: false, limit: 0n, thr: 0n, hold: 0n, ready: 0n },
  g: { list: [], thr: 0n, veto: ZERO20 }, pg: noPg(), votes: new Map(), rec: noRec(), offer: ZERO20 });
// a new veto key has no power until it has signed an AcceptVeto
function installGuard(a, list, thr, veto) {
  const waits = veto !== ZERO20 && veto !== a.g.veto;
  a.offer = waits ? veto : ZERO20;
  a.g = { list: [...list], thr, veto: waits ? ZERO20 : veto };
}
const cloneAcc = (a) => (a ? { ...a, pend: { ...a.pend }, g: { list: [...a.g.list], thr: a.g.thr, veto: a.g.veto }, pg: { ...a.pg, list: [...a.pg.list] }, votes: new Map(a.votes), rec: { ...a.rec } } : newAcc());
const hasSafetyExt = (a) => a.limit !== 0n || a.thr !== 0n || a.hold !== 0n || a.wspent !== 0n || a.pend.active;
const hasGuardExt = (a) => !gDefault(a.g) || a.pg.active || a.votes.size > 0 || a.rec.active;
const hasExt = (a) => hasSafetyExt(a);
const heldTotal = (S) => { let t = 0n; for (const h of S.held.values()) t += h.amount; return t; };

function isLoosening(a, n) {
  const oldDefault = a.limit === 0n && a.thr === 0n && a.hold === 0n;
  if (oldDefault) return false;
  const limitLooser = a.limit !== 0n && (n.limit === 0n || n.limit > a.limit);
  const thrLooser = a.thr !== 0n && (n.thr === 0n || n.thr > a.thr);
  const holdLooser = a.thr !== 0n && n.thr !== 0n && n.hold < a.hold;
  return limitLooser || thrLooser || holdLooser;
}

function beginBlock(S, h) {
  const events = [], recov = [];
  const due = [...S.held.entries()].filter(([, x]) => x.release <= h)
    .sort((p, q) => (p[1].release < q[1].release ? -1 : p[1].release > q[1].release ? 1 : p[0] < q[0] ? -1 : p[0] > q[0] ? 1 : 0));
  for (const [id, x] of due) {
    S.held.delete(id);
    const rc = S.acc.get(x.to); const have = rc ? rc.bal : 0n;
    if (S.retired.has(x.to) || x.amount > U64MAX - have) { const sd = cloneAcc(S.acc.get(x.from)); sd.bal += x.amount; S.acc.set(x.from, sd); events.push({ id, from: x.from, to: x.to, amount: x.amount, refunded: true }); }
    else { const r = cloneAcc(rc); r.bal = have + x.amount; S.acc.set(x.to, r); events.push({ id, from: x.from, to: x.to, amount: x.amount, refunded: false }); }
  }
  for (const a of S.acc.values()) {
    if (a.pend.active && a.pend.ready <= h) {
      a.limit = a.pend.limit; a.thr = a.pend.thr; a.hold = a.pend.hold; a.pend = { active: false, limit: 0n, thr: 0n, hold: 0n, ready: 0n };
      if (a.limit === 0n) { a.widx = 0n; a.wspent = 0n; }
    }
    if (a.pg.active && a.pg.ready <= h) {
      // v8.2: a guardian/veto change that comes due while a recovery has already reached its threshold is DISCARDED
      if (a.rec.active) a.pg = noPg();
      else { installGuard(a, a.pg.list, a.pg.thr, a.pg.veto); a.pg = noPg(); a.votes = new Map(); }
    }
  }
  // v9.3: drop every guardian vote that has expired (mirror of State::begin_block step 2b)
  for (const a of S.acc.values()) for (const [gk, v] of [...a.votes]) if (h - v.height > VOTE_EXPIRY) a.votes.delete(gk);
  const due2 = [...S.acc.entries()].filter(([, a]) => a.rec.active && a.rec.ready <= h).map(([k, a]) => [a.rec.ready, k])
    .sort((p, q) => (p[0] < q[0] ? -1 : p[0] > q[0] ? 1 : p[1] < q[1] ? -1 : p[1] > q[1] ? 1 : 0));
  for (const [, addr] of due2) {
    const old = S.acc.get(addr); const target = old.rec.target;
    let heldOut = 0n; for (const x of S.held.values()) if (x.from === addr) heldOut += x.amount;
    const amount = old.bal + heldOut;
    const tacc = S.acc.get(target); const have = tacc ? tacc.bal : 0n;
    const ev = { from: addr, to: target, amount, moved: false };
    old.rec = noRec(); old.votes = new Map();
    if (!S.retired.has(target) && amount <= U64MAX - have) {
      for (const [id, x] of [...S.held]) if (x.from === addr) { S.held.delete(id); events.push({ id, from: addr, to: x.to, amount: x.amount, refunded: true }); }
      S.retired.add(addr);
      if (amount !== 0n) { old.bal = 0n; const r = cloneAcc(tacc); r.bal = have + amount; S.acc.set(target, r); }
      old.g = noG0(); old.pg = noPg(); old.offer = ZERO20;
      for (const asset of S.assets.values()) if (asset.owner === addr) asset.owner = target;
      ev.moved = true;
    }
    recov.push(ev);
  }
  return { held: events, recov };
}

// Returns an error string, or {held, target} after changing S. Nothing is changed when an error is returned.
function applyTx(S, c, t, h) {
  if (t.version !== c.version || t.chainId !== c.chainId) return T("wrong version or chain ID", "version या chain ID गलत");
  if (t.fee !== c.fee) return T("fee differs from the fixed rate", "फ़ीस तय दर से अलग है");
  const noTo = t.to === ZERO20, noSafety = t.limit === 0n && t.thr === 0n && t.hold === 0n, noRef = t.ref === ZERO32;
  const noNew = t.newOwner === ZERO20, noG = t.guardians.length === 0 && t.gthr === 0n && t.veto === ZERO20;
  if (t.kind === 0) {
    if (t.amount === 0n) return T("amount is zero", "रकम शून्य है");
    if (t.from === t.to) return T("sending to yourself is not allowed", "खुद को भेजना मान्य नहीं");
    if (t.amount > U64MAX - t.fee) return T("amount plus fee overflows the limit", "रकम और फ़ीस का जोड़ सीमा से बड़ा");
    if (!noSafety || !noRef || !noNew || !noG) return T("a transfer carries unnecessary fields", "ट्रांसफ़र में अनावश्यक फ़ील्ड भरे हैं");
  } else if (t.kind === 1) {
    if (t.amount !== 0n || !noTo || !noRef || !noNew || !noG) return T("a safety-setting carries unnecessary fields", "सुरक्षा-सेटिंग में अनावश्यक फ़ील्ड भरे हैं");
    if (t.thr === 0n && t.hold !== 0n) return T("hold threshold is zero but a hold time is set", "रोकने की सीमा शून्य है पर रुकने का समय भरा है");
    if (t.thr !== 0n && (t.hold === 0n || t.hold > c.maxHold)) return T("hold time is out of range", "रुकने का समय सीमा से बाहर");
  } else if (t.kind === 2) {
    if (t.amount !== 0n || !noTo || !noSafety || !noNew || !noG) return T("a cancel carries unnecessary fields", "रद्द करने में अनावश्यक फ़ील्ड भरे हैं");
  } else if (t.kind === 3) {
    if (t.amount !== 0n || !noTo || !noRef || !noSafety || !noNew) return T("a guardian-setting carries unnecessary fields", "guardian-सेटिंग में अनावश्यक फ़ील्ड भरे हैं");
    if (t.guardians.length > c.maxGuardians) return T("too many guardians", "बहुत ज़्यादा guardian");
    if (t.guardians.length === 0) { if (t.gthr !== 0n) return T("threshold must be zero without guardians", "guardian के बिना सीमा शून्य होनी चाहिए"); if (t.veto !== ZERO20) return T("a veto key requires guardians", "veto चाबी के लिए guardian ज़रूरी हैं"); }
    else {
      if (t.gthr === 0n || t.gthr > BigInt(t.guardians.length)) return T("threshold must be between 1 and the number of guardians", "सीमा 1 से guardian की गिनती के बीच होनी चाहिए");
      for (let i = 0; i < t.guardians.length; i++) {
        if (t.guardians[i] === ZERO20) return T("a guardian address is empty", "guardian का पता खाली है");
        if (t.guardians[i] === t.from) return T("an account cannot be its own guardian", "खाता खुद अपना guardian नहीं हो सकता");
        if (i > 0 && !(t.guardians[i - 1] < t.guardians[i])) return T("guardians must be sorted and distinct", "guardian क्रम में और अलग-अलग होने चाहिए");
      }
      if (t.veto === t.from) return T("the veto key cannot be the account itself", "veto चाबी खाता खुद नहीं हो सकता");
      if (t.guardians.includes(t.veto)) return T("the veto key cannot also be a guardian", "veto चाबी guardian भी नहीं हो सकती");
    }
  } else if (t.kind === 4) {
    if (t.amount !== 0n || !noSafety || !noRef || !noG) return T("a recovery vote carries unnecessary fields", "वापसी-वोट में अनावश्यक फ़ील्ड भरे हैं");
    if (noTo) return T("a vote must name the account to recover", "वोट में वापस दिलाया जाने वाला खाता लिखना ज़रूरी है");
    if (t.to === t.from) return T("an account cannot vote on its own recovery", "खाता अपनी ही वापसी पर वोट नहीं दे सकता");
    if (noNew) return T("a vote must name the new address", "वोट में नया पता लिखना ज़रूरी है");
    if (t.newOwner === t.to) return T("the new address must differ from the old one", "नया पता पुराने से अलग होना चाहिए");
  } else if (t.kind === 8) {
    if (t.amount !== 0n || !noRef || !noNew || !noG || !noSafety) return T("an accept-veto carries unnecessary fields", "veto स्वीकार में अनावश्यक फ़ील्ड भरे हैं");
    if (noTo || t.to === t.from) return T("an accept-veto must name the other account's address", "veto स्वीकार में दूसरे खाते का पता ज़रूरी है");
  } else if (t.kind === 6) {
    if (t.amount !== 0n || !noTo || !noRef || !noSafety || !noNew || !noG) return T("an asset registration carries unnecessary fields", "asset registration में अनावश्यक फ़ील्ड भरे हैं");
    if (t.owner !== t.from) return T("the asset owner does not match the sender", "asset का owner भेजने वाले से मेल नहीं खाता");
    if (t.assetKind < 1 || t.assetKind > 4) return T("asset_kind must be between 1 and 4", "asset_kind 1 से 4 के बीच होना चाहिए");
  } else if (t.kind === 7) {
    if (t.amount !== 0n || noTo || noRef || !noSafety || !noNew || !noG) return T("an asset transfer carries unnecessary fields", "asset transfer में अनावश्यक फ़ील्ड भरे हैं");
    if (t.owner !== t.from) return "only the owner may transfer this asset";
    if (t.to === t.owner) return T("the new owner must differ from the current owner", "नया मालिक मौजूदा मालिक से अलग होना चाहिए");
    if (t.assetKind !== 0 || t.docHash !== ZERO32) return T("asset_kind and doc_hash belong only to a registration", "asset_kind और doc_hash केवल registration में होते हैं");
  } else {
    if (!(t.amount === 0n && noRef && noNew && noG) || !noSafety) return T("a recovery-cancel carries unnecessary fields", "वापसी-रद्द में अनावश्यक फ़ील्ड भरे हैं");
    if (t.to === t.from) return T("to cancel your own recovery, leave the account field empty", "अपनी वापसी रद्द करने के लिए खाता खाली छोड़िए");
  }
  if (t.expiry !== 0n && h > t.expiry) return T("the transaction has expired", "लेन-देन की अवधि समाप्त");
  if (S.retired.has(t.from)) return T("this address is retired after a recovery", "यह पता वापसी के बाद बंद हो चुका है");
  if ((t.kind === 0 || t.kind === 7) && S.retired.has(t.to)) return T("the recipient's address is retired after a recovery", "पाने वाले का पता वापसी के बाद बंद हो चुका है");
  if (t.kind === 4 && S.retired.has(t.newOwner)) return T("the new address is retired after a recovery", "नया पता वापसी के बाद बंद हो चुका है");
  const snd = cloneAcc(S.acc.get(t.from));
  if (t.nonce !== snd.nonce) return T("wrong nonce", "nonce गलत");
  if (snd.nonce === U64MAX) return T("nonce is at the limit", "nonce सीमा पर है");
  if (S.burned + t.fee > U64MAX) return T("total burned overflows the limit", "जले हुए का कुल सीमा पार करता");
  if (snd.bal < t.fee) return T("insufficient balance", "बैलेंस कम है");
  let held = false, target = null;
  if (t.kind === 0) {
    const required = t.amount + t.fee;
    if (snd.bal < required) return T("insufficient balance", "बैलेंस कम है");
    const rcv = cloneAcc(S.acc.get(t.to));
    const window = h / c.window, limited = snd.limit !== 0n;
    const spent = limited && snd.widx === window ? snd.wspent : 0n;
    if (limited && (spent > snd.limit || t.amount > snd.limit - spent)) return T("the daily limit would be exceeded", "रोज़ की सीमा पार हो रही है");
    held = snd.thr !== 0n && t.amount >= snd.thr;
    if (held) { if (S.held.has(t.txid)) return T("this held transfer already exists", "यह रुका हुआ ट्रांसफ़र पहले से है"); }
    else if (t.amount > U64MAX - rcv.bal) return T("the recipient's balance would overflow the limit", "पाने वाले का बैलेंस सीमा पार करता");
    snd.bal -= required; snd.nonce += 1n;
    if (limited) { snd.widx = window; snd.wspent = spent + t.amount; }
    if (held) S.held.set(t.txid, { from: t.from, to: t.to, amount: t.amount, release: h + snd.hold });
    else { rcv.bal += t.amount; S.acc.set(t.to, rcv); }
  } else if (t.kind === 1) {
    const want = { limit: t.limit, thr: t.thr, hold: t.hold };
    snd.bal -= t.fee; snd.nonce += 1n;
    if (isLoosening(snd, want)) snd.pend = { active: true, limit: want.limit, thr: want.thr, hold: want.hold, ready: h + c.safetyDelay };
    else { snd.limit = want.limit; snd.thr = want.thr; snd.hold = want.hold; snd.pend = { active: false, limit: 0n, thr: 0n, hold: 0n, ready: 0n }; if (want.limit === 0n) { snd.widx = 0n; snd.wspent = 0n; } }
  } else if (t.kind === 2) {
    const x = S.held.get(t.ref);
    if (!x || x.from !== t.from) return T("this account has no such held transfer", "इस खाते का ऐसा कोई रुका हुआ ट्रांसफ़र नहीं है");
    const after = snd.bal - t.fee;
    if (after > U64MAX - x.amount) return T("the balance would overflow the limit on refund", "वापसी पर बैलेंस सीमा पार करता");
    snd.bal = after + x.amount; snd.nonce += 1n; S.held.delete(t.ref); target = x;
  } else if (t.kind === 3) {
    if (snd.rec.active) return T("cancel the recovery already running first", "पहले चल रही वापसी रद्द कीजिए");
    snd.bal -= t.fee; snd.nonce += 1n;
    const same = snd.g.thr === t.gthr && (snd.offer !== ZERO20 ? snd.offer : snd.g.veto) === t.veto && snd.g.list.length === t.guardians.length && snd.g.list.every((v, i) => v === t.guardians[i]);
    if (gDefault(snd.g)) { installGuard(snd, t.guardians, t.gthr, t.veto); snd.pg = noPg(); }
    else if (same) snd.pg = noPg();
    else snd.pg = { active: true, list: [...t.guardians], thr: t.gthr, veto: t.veto, ready: h + c.safetyDelay };
  } else if (t.kind === 4) {
    const pr0 = S.acc.get(t.to);
    if (!pr0 || gDefault(pr0.g)) return T("this account has no guardians", "इस खाते के कोई guardian नहीं हैं");
    const prot = cloneAcc(pr0);
    if (!prot.g.list.includes(t.from)) return T("the sender is not a guardian of this account", "भेजने वाला इस खाते का guardian नहीं है");
    if (prot.rec.active) return T("a recovery is already pending", "वापसी पहले से इंतज़ार में है");
    snd.bal -= t.fee; snd.nonce += 1n;
    prot.votes.set(t.from, { target: t.newOwner, height: h });
    let agree = 0n; for (const v of prot.votes.values()) if (v.target === t.newOwner) agree += 1n;
    if (agree >= prot.g.thr) { prot.rec = { active: true, target: t.newOwner, ready: h + c.recoveryDelay, postponed: false }; prot.votes = new Map(); }
    S.acc.set(t.from, snd); S.acc.set(t.to, prot); S.burned += t.fee;
    return { held, target };
  } else if (t.kind === 6) {
    if (!t.assetId || S.assets.has(t.assetId)) return T("the asset ID already exists or could not be derived", "asset ID पहले से मौजूद है या निकला नहीं");
    snd.bal -= t.fee; snd.nonce += 1n;
    S.assets.set(t.assetId, { owner: t.owner, assetKind: t.assetKind, docHash: t.docHash, createdAt: h });
  } else if (t.kind === 7) {
    const asset = S.assets.get(t.ref);
    if (!asset) return "asset was not found";
    if (asset.owner !== t.owner) return "only the owner may transfer this asset";
    if (snd.rec.active) return "asset transfer is blocked while a recovery is pending";
    snd.bal -= t.fee; snd.nonce += 1n;
    asset.owner = t.to;
  } else if (t.kind === 8) {
    const pr = S.acc.get(t.to);
    if (!pr || pr.offer !== t.from) return T("this account has not offered you the veto key", "इस खाते ने आपको veto चाबी नहीं दी है");
    if (pr.rec.active) return T("a veto key cannot be accepted while a recovery is pending", "वापसी के इंतज़ार में veto चाबी स्वीकार नहीं हो सकती");
    const prot = cloneAcc(pr);
    snd.bal -= t.fee; snd.nonce += 1n;
    prot.g.veto = t.from; prot.offer = ZERO20;
    S.acc.set(t.from, snd); S.acc.set(t.to, prot); S.burned += t.fee;
    return { held, target };
  } else if (t.to === ZERO20) {
    if (snd.g.veto !== ZERO20) return T("this account has a veto key: only it may cancel", "इस खाते की veto चाबी है: सिर्फ़ वही रद्द कर सकती है");
    if (!snd.rec.active && snd.votes.size === 0) return T("no recovery to cancel", "रद्द करने के लिए कोई वापसी नहीं है");
    snd.bal -= t.fee; snd.nonce += 1n; snd.rec = noRec(); snd.votes = new Map();
  } else {
    const pr1 = S.acc.get(t.to);
    if (!pr1) return T("no such account", "ऐसा कोई खाता नहीं है");
    const prot = cloneAcc(pr1);
    if (prot.g.veto !== t.from) return T("the sender is not this account's veto key", "भेजने वाला इस खाते की veto चाबी नहीं है");
    if (!prot.rec.active && prot.votes.size === 0) return T("no recovery to cancel", "रद्द करने के लिए कोई वापसी नहीं है");
    snd.bal -= t.fee; snd.nonce += 1n;
    if (prot.rec.active) { // v8.2 R2: an active recovery is postponed once; votes alone can still be cleared
      if (prot.rec.postponed) return T("the veto has already been postponed once", "veto पहले ही एक बार टाल चुका है");
      const base = prot.rec.ready > h ? prot.rec.ready : h;
      if (base > U64MAX - VETO_POSTPONE) return T("overflow while postponing the veto", "veto टालने में overflow");
      prot.rec = { active: true, target: prot.rec.target, ready: base + VETO_POSTPONE, postponed: true };
    } else prot.votes = new Map();
    S.acc.set(t.from, snd); S.acc.set(t.to, prot); S.burned += t.fee;
    return { held, target };
  }
  S.acc.set(t.from, snd); S.burned += t.fee;
  return { held, target };
}

async function stateRoot(S) {
  let ext = S.held.size > 0, gext = false;
  const assetExt = S.assets.size > 0;
  for (const a of S.acc.values()) { if (hasSafetyExt(a)) ext = true; if (hasGuardExt(a)) gext = true; }
  if (assetExt) gext = true;
  const keys = [...S.acc.keys()].sort();
  if (!ext && !gext && !assetExt) {
    const parts = [enc.encode("TAZVERA-STATE-V1")];
    for (const k of keys) { const a = S.acc.get(k); parts.push(hexToBytes(k), u64(a.bal), u64(a.nonce)); }
    parts.push(u64(S.burned));
    return toHex(await sha(cat(...parts)));
  }
  const parts = [enc.encode(assetExt ? "TAZVERA-STATE-V4" : gext ? "TAZVERA-STATE-V3" : "TAZVERA-STATE-V2"), u64(BigInt(S.acc.size))];
  const putG = (list, thr, veto) => { parts.push(u64(BigInt(list.length))); for (const x of list) parts.push(hexToBytes(x)); parts.push(u64(thr), hexToBytes(veto)); };
  for (const k of keys) {
    const a = S.acc.get(k);
    parts.push(hexToBytes(k), u64(a.bal), u64(a.nonce), u64(a.limit), u64(a.thr), u64(a.hold), u64(a.widx), u64(a.wspent),
      u8(a.pend.active ? 1 : 0), u64(a.pend.limit), u64(a.pend.thr), u64(a.pend.hold), u64(a.pend.ready));
    if (gext) {
      putG(a.g.list, a.g.thr, a.g.veto); parts.push(u8(a.pg.active ? 1 : 0)); putG(a.pg.list, a.pg.thr, a.pg.veto); parts.push(u64(a.pg.ready));
      parts.push(u64(BigInt(a.votes.size)));
      for (const gk of [...a.votes.keys()].sort()) parts.push(hexToBytes(gk), hexToBytes(a.votes.get(gk).target), u64(a.votes.get(gk).height));
      parts.push(u8(a.rec.active ? 1 : 0), hexToBytes(a.rec.target), u64(a.rec.ready), u8(a.rec.postponed ? 1 : 0));
    }
  }
  parts.push(u64(S.burned), u64(BigInt(S.held.size)));
  for (const id of [...S.held.keys()].sort()) { const x = S.held.get(id); parts.push(hexToBytes(id), hexToBytes(x.from), hexToBytes(x.to), u64(x.amount), u64(x.release)); }
  if (assetExt) {
    parts.push(u64(BigInt(S.assets.size)));
    for (const id of [...S.assets.keys()].sort()) {
      const a = S.assets.get(id);
      parts.push(hexToBytes(id), hexToBytes(a.owner), u8(a.assetKind), hexToBytes(a.docHash), u64(a.createdAt));
    }
  }
  const offers = [...S.acc.keys()].sort().filter((k) => S.acc.get(k).offer !== ZERO20);
  if (offers.length) {
    parts.push(enc.encode("VETOOFFER"), u64(BigInt(offers.length)));
    for (const k of offers) parts.push(hexToBytes(k), hexToBytes(S.acc.get(k).offer));
  }
  return toHex(await sha(cat(...parts)));
}

let sigSupport = null;
async function sigSupported() {
  if (sigSupport === null) { try { await crypto.subtle.generateKey({ name: "Ed25519" }, false, ["sign", "verify"]); sigSupport = true; } catch { sigSupport = false; } }
  return sigSupport;
}
async function checkSig(t) {
  if (!(await sigSupported())) return "unsupported";
  try {
    const key = await crypto.subtle.importKey("raw", hexToBytes(t.pubkey), { name: "Ed25519" }, false, ["verify"]);
    return (await crypto.subtle.verify({ name: "Ed25519" }, key, hexToBytes(t.sig), txSignable(t))) ? "ok" : "bad";
  } catch { return "bad"; }
}

/* ---------- the verification itself ---------- */
async function verifyChain(c) {
  const cats = {
    link: { label: T("Block linkage (previous hash)", "ब्लॉकों की कड़ी (previous hash)"), ok: 0, n: 0 },
    hash: { label: T("Block hash", "ब्लॉक hash"), ok: 0, n: 0 },
    txid: { label: T("Transaction ID", "लेन-देन की ID"), ok: 0, n: 0 },
    bind: { label: T("Address and public key match", "पते और public key का मेल"), ok: 0, n: 0 },
    sig: { label: T("Ed25519 signature", "Ed25519 हस्ताक्षर"), ok: 0, n: 0, unsup: 0 },
    producer: { label: T("producer signature (block authorship)", "producer हस्ताक्षर (block authorship)"), ok: 0, n: 0, unsup: 0 },
    rules: { label: T("rules (nonce, balance, fee, limits, holds)", "नियम (nonce, बैलेंस, फ़ीस, सीमा, रुकावट)"), ok: 0, n: 0 },
    root: { label: T("state root (after every block)", "state root (हर ब्लॉक के बाद)"), ok: 0, n: 0 },
    time: { label: T("time order", "समय का क्रम"), ok: 0, n: 0 },
  };
  const fails = [];
  const fail = (h, msg) => { if (fails.length < 40) fails.push((h === null ? "" : T("Block #", "ब्लॉक #") + h + ": ") + msg); };
  const tick = (k, good, h, msg) => { cats[k].n++; if (good) cats[k].ok++; else fail(h, msg); return good; };

  const S = { acc: new Map(), held: new Map(), assets: new Map(), retired: new Set(), burned: 0n };
  const history = new Map(); let stateBroken = false;
  const genesisAddresses = new Set();
  const addHist = (addr, e) => { if (!history.has(addr)) history.set(addr, []); history.get(addr).push(e); };
  for (const g of c.genesis) {
    if (genesisAddresses.has(g.address)) { fail(0, T("the same address appears twice in genesis", "genesis में एक ही पता दो बार है")); stateBroken = true; continue; }
    genesisAddresses.add(g.address);
    if (g.balance !== 0n) { const a = newAcc(); a.bal = g.balance; S.acc.set(g.address, a); }
  }

  for (let i = 0; i < c.blocks.length; i++) {
    const b = c.blocks[i]; const h = i;
    let linkOk;
    if (i === 0) { // v8.2: block 0's previous_hash IS the commitment over both genesis accounts (zero balances included)
      const ge = c.genesis.slice().sort((x, y) => (x.address < y.address ? -1 : x.address > y.address ? 1 : 0));
      const gc = ge.length === 2 ? toHex(await sha(cat(enc.encode("TAZVERA-GENESIS-V2"), enc.encode(c.chainId), new Uint8Array([0]), u32(b.version), ...ge.flatMap((g) => [hexToBytes(g.address), u64(g.balance)])))) : "";
      linkOk = b.prev === gc;
    } else linkOk = b.prev === c.blocks[i - 1].hash;
    tick("link", linkOk, h, i === 0 ? T("genesis's commitment (previous hash) does not match the genesis accounts", "genesis का commitment (previous hash) genesis खातों से नहीं मिलता") : T("previous hash does not match the earlier block", "previous hash पिछले ब्लॉक से नहीं मिलता"));
    if (b.height !== BigInt(i)) fail(h, T("height is out of order", "height क्रम में नहीं है"));
    if (b.version !== c.version || b.chainId !== c.chainId) fail(h, T("the block's version or chain ID differs", "ब्लॉक का version या chain ID अलग है"));
    tick("time", i === 0 ? b.ts === 0n : b.ts > c.blocks[i - 1].ts, h, T("timestamp is not strictly greater than the previous block's", "timestamp पिछले ब्लॉक से सख़्ती से बड़ा नहीं है"));
    if (b.txs.length > c.maxTxs) fail(h, T("the block has too many transactions", "ब्लॉक में बहुत ज़्यादा लेन-देन हैं"));

    if (i > 0 && !stateBroken) {
      const be = beginBlock(S, b.height);
      for (const ev of be.recov) {
        addHist(ev.from, { height: b.height, kind: ev.moved ? "recMoved" : "recDropped", other: ev.to, amount: ev.amount, fee: 0n, txid: ZERO32 });
        if (ev.moved) addHist(ev.to, { height: b.height, kind: "recArrived", other: ev.from, amount: ev.amount, fee: 0n, txid: ZERO32 });
      }
      for (const ev of be.held) {
        if (ev.refunded) addHist(ev.from, { height: b.height, kind: "refunded", other: ev.to, amount: ev.amount, fee: 0n, txid: ev.id });
        else addHist(ev.to, { height: b.height, kind: "releasedIn", other: ev.from, amount: ev.amount, fee: 0n, txid: ev.id });
      }
    }
    const txids = [];
    for (let k = 0; k < b.txs.length; k++) {
      const t = b.txs[k]; const where = "tx " + k;
      if (t.kind === 6) t.assetId = toHex(await sha(cat(enc.encode("TAZVERA-ASSET-V1"), enc.encode(t.chainId), hexToBytes(t.owner), u64(t.nonce))));
      if (t.kind === 7) t.assetId = t.ref;
      const id = toHex(await sha(cat(txSignable(t), hexToBytes(t.sig))));
      txids.push(hexToBytes(t.txid));
      tick("txid", id === t.txid, h, where + T(": txid does not derive from the transaction's content (data was altered)", ": txid लेन-देन की सामग्री से नहीं मिलता (डेटा बदला गया)"));
      const addr = toHex((await sha(hexToBytes(t.pubkey))).slice(0, 20));
      tick("bind", addr === t.from, h, where + T(": the public key does not derive from the sender's address", ": public key भेजने वाले के पते से नहीं मिलती"));
      const s = await checkSig(t);
      if (s === "unsupported") cats.sig.unsup++; else tick("sig", s === "ok", h, where + T(": the signature is wrong", ": हस्ताक्षर गलत है"));
      if (stateBroken) { cats.rules.n++; continue; }
      const r = applyTx(S, c, t, b.height);
      tick("rules", typeof r !== "string", h, where + ": " + (typeof r === "string" ? r : ""));
      if (typeof r === "string") { stateBroken = true; continue; }
      if (t.kind === 0) {
        addHist(t.from, { height: b.height, kind: r.held ? "heldOut" : "sent", other: t.to, amount: t.amount, fee: t.fee, txid: t.txid });
        if (!r.held) addHist(t.to, { height: b.height, kind: "received", other: t.from, amount: t.amount, fee: 0n, txid: t.txid });
      } else if (t.kind === 1) addHist(t.from, { height: b.height, kind: "safety", other: ZERO20, amount: 0n, fee: t.fee, txid: t.txid, limit: t.limit, thr: t.thr, hold: t.hold });
      else if (t.kind === 2) addHist(t.from, { height: b.height, kind: "cancelled", other: r.target.to, amount: r.target.amount, fee: t.fee, txid: t.txid });
      else if (t.kind === 3) addHist(t.from, { height: b.height, kind: "guardians", other: ZERO20, amount: 0n, fee: t.fee, txid: t.txid, n: t.guardians.length, thr: t.gthr });
      else if (t.kind === 8) addHist(t.from, { height: b.height, kind: "vetoAccepted", other: t.to, amount: 0n, fee: t.fee, txid: t.txid });
      else if (t.kind === 4) addHist(t.from, { height: b.height, kind: "voted", other: t.to, amount: 0n, fee: t.fee, txid: t.txid, newOwner: t.newOwner });
      else if (t.kind === 7) addHist(t.from, { height: b.height, kind: "assetSent", other: t.to, amount: 0n, fee: t.fee, txid: t.txid, assetId: t.ref });
      else { addHist(t.from, { height: b.height, kind: "recCancelled", other: t.to, amount: 0n, fee: t.fee, txid: t.txid });
        if (t.to !== ZERO20) addHist(t.to, { height: b.height, kind: "recCancelled", other: t.from, amount: 0n, fee: 0n, txid: t.txid }); }
    }
    if (!stateBroken) {
      const calc = await stateRoot(S);
      tick("root", calc === b.root, h, T("state root does not match when recomputed", "state root दोबारा चलाने पर नहीं मिलता"));
      if (calc !== b.root) stateBroken = true;
    } else { cats.root.n++; if (fails.length < 40 && !fails.some((m) => m.startsWith(T("state checks", "state की जाँच")))) fails.push(T("state checks were stopped because an error was found in an earlier block", "state की जाँच रोक दी गई, क्योंकि ऊपर के किसी ब्लॉक में गड़बड़ी मिली")); }
    const calcHash = toHex(await sha(cat(enc.encode("TAZVERA-BLOCK-V1"), u32(b.version), lp(b.chainId), u64(b.height), hexToBytes(b.prev),
      u64(b.ts), u64(BigInt(b.txs.length)), ...txids, hexToBytes(b.root))));
    const hasP = b.producer !== ZERO20, hasK = b.producerKey !== ZERO32, hasS = b.producerSig !== ZERO64;
    if (hasP || hasK || hasS) {
      cats.producer.n++;
      if (hasP && hasK && hasS) cats.producer.unsup++;   // present, but this page does not verify it yet
      else fails.push(T("Block #", "ब्लॉक #") + h + T(": producer, public key and signature must all be present together", ": producer, public key और signature — तीनों एक साथ होने चाहिए"));
    }
    tick("hash", calcHash === b.hash, h, T("the block hash does not derive from the content", "ब्लॉक hash सामग्री से नहीं मिलता"));
  }
  return { cats, fails, S, history, stateBroken };
}

/* ---------- rendering ---------- */
let current = null; // { chain, report }

/* ---------- data-source label: every data view says where its data comes from ---------- */
let currentSource = "demo";   // "demo" (built-in demo chain) | "file" | "local" (a node on this machine) | "live" (a connected node)
const SOURCE_TEXT = {
  demo: ["Demo", "डेमो"],
  file: ["File", "फ़ाइल"],
  local: ["Local node", "स्थानीय नोड"],
  live: ["Live node", "लाइव नोड"],
};
function sourceBadge() {
  const p = SOURCE_TEXT[currentSource] || SOURCE_TEXT.demo;
  return el("span", "srcbadge", T("Data: ", "डेटा: ") + T(p[0], p[1]));
}
function isLocalNode(u) {
  try { const h = new URL(u).hostname; return h === "127.0.0.1" || h === "localhost" || h === "[::1]"; }
  catch { return /127\.0\.0\.1|localhost|\[::1\]/.test(u); }
}
function renderVerdict(c, r) {
  const box = $("result"); box.replaceChildren(); box.hidden = false;
  const anyFail = r.fails.length > 0; const sigsSkipped = r.cats.sig.unsup > 0;
  const producerSkipped = r.cats.producer.unsup > 0;   // v9: never claim a check this page does not do
  const v = el("div", "verdict " + (anyFail ? "bad" : (sigsSkipped || producerSkipped) ? "warn" : "ok"));
  v.append(sourceBadge());
  v.append(el("div", "big", anyFail ? T("Problems found in the chain", "चेन में गड़बड़ी मिली") :
    producerSkipped ? T("hash and state verify; producer signatures were not checked", "hash और state सही, producer हस्ताक्षर जाँचे नहीं गए") :
    sigsSkipped ? T("hash and state verify; signatures were not checked", "hash और state सही, हस्ताक्षर जाँचे नहीं गए") : T("The chain verifies", "चेन सही है")));
  v.append(el("p", "", anyFail ? T("Something in the file was changed or it does not follow the rules. See below for where.", "फ़ाइल में कुछ बदला गया है या वह नियमों के अनुसार नहीं है। नीचे देखिए कहाँ।") :
    sigsSkipped ? T("Ed25519 verification is not available in this browser. Check the signatures in a newer browser.", "इस ब्राउज़र में Ed25519 की जाँच उपलब्ध नहीं है। हस्ताक्षर किसी नए ब्राउज़र में जाँचिए।") :
    producerSkipped ? T("Every block hash, every state root and every transaction signature was checked. The producer signature written on each block is not checked by this page yet — the node will check it.", "हर ब्लॉक का hash, हर state root और हर लेन-देन का हस्ताक्षर जाँचा गया। ब्लॉक पर लिखा producer हस्ताक्षर अभी यह पेज जाँचता नहीं — उसे node जाँचेगा।") :
    T("Every block hash, every state root and every transaction signature was re-checked by this page itself.", "हर ब्लॉक का hash, हर state root और हर लेन-देन का हस्ताक्षर इस पेज ने खुद दोबारा जाँचा।")));
  v.append(el("p", "muted", c.blocks.length + T(" blocks · ", " ब्लॉक · ") + c.blocks.reduce((a, b) => a + b.txs.length, 0) + T(" transaction(s) · chain ID: ", " लेन-देन · chain ID: ") + c.chainId));
  box.append(v);

  const p = el("div", "panel"); p.append(el("h2", "", T("What was checked", "क्या-क्या जाँचा")));
  const ul = el("ul", "checks");
  for (const k of Object.keys(r.cats)) {
    const x = r.cats[k]; const li = el("li"); li.append(el("span", "", x.label));
    let txt, cls;
    if (k === "sig" && x.unsup && !x.n) { txt = T("not available", "उपलब्ध नहीं"); cls = "warn"; }
    else { txt = x.ok + " / " + x.n; cls = x.ok === x.n ? "ok" : "bad"; }
    li.append(el("span", "tag " + cls, txt)); ul.append(li);
  }
  p.append(ul);
  if (anyFail) { p.append(el("h2", "", T("Problems", "गड़बड़ियाँ"))); const f = el("ul", "fails"); for (const m of r.fails) f.append(el("li", "", m)); p.append(f); }
  box.append(p);
}

function safetyText(limit, thr, hold) {
  if (limit === 0n && thr === 0n) return T("no safety rules", "कोई सुरक्षा नियम नहीं");
  const parts = [];
  if (limit !== 0n) parts.push(T("daily limit ", "रोज़ की सीमा ") + fmt(limit));
  if (thr !== 0n) parts.push(fmt(thr) + T(" or more is held for ", " या ज़्यादा की रकम ") + hold + T(" blocks", " ब्लॉक रुकती है"));
  return parts.join(" · ");
}

// RWA: the registry as it stands at the end of the verified chain. The owner shown here is the CURRENT owner
// (a transfer or an agreed recovery may have changed it); a transaction card shows the owner of that one transaction.
const ASSET_KIND_TEXT = { 1: ["Land", "ज़मीन"], 2: ["Vehicle", "वाहन"], 3: ["Invoice", "इनवॉइस"], 4: ["Other", "अन्य"] };
const assetKindText = (k) => { const p = ASSET_KIND_TEXT[k]; return p ? T(p[0], p[1]) : T("Invalid", "अमान्य"); };
function assetRows(S) {
  return [...S.assets.entries()].sort((a, b) => (a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0))
    .map(([id, a]) => ({ id, owner: a.owner, kind: a.assetKind, kindText: assetKindText(a.assetKind), docHash: a.docHash, createdAt: a.createdAt }));
}
function renderAssets(box, r) {
  const rows = assetRows(r.S);
  if (!rows.length) return;
  box.append(el("h2", "", "Assets (" + rows.length + T(") — current owner", ") — मौजूदा मालिक")));
  if (r.stateBroken) box.append(el("p", "note", T("the chain has problems, so this list is not trustworthy.", "चेन में गड़बड़ी है, इसलिए यह सूची भरोसे लायक नहीं है।")));
  for (const x of rows) {
    const d = el("div", "entry");
    d.append(el("span", "num", x.kindText + " (" + x.kind + T(") · registered at block #", ") · ब्लॉक #") + x.createdAt + T("", " पर दर्ज")));
    d.append(el("span", "mono muted", "asset_id: " + x.id)); d.append(el("span", "mono muted", T("owner (now): ", "मालिक (अभी): ") + x.owner)); d.append(el("span", "mono muted", "doc_hash: " + x.docHash));
    box.append(d);
  }
  box.append(el("p", "note", T("only the document's hash is on the chain; this is a record on the chain, not proof of legal ownership.", "सिर्फ़ दस्तावेज़ का hash चेन पर है; यह कानूनी स्वामित्व का सबूत नहीं, चेन पर एक रिकॉर्ड है।")));
}
function renderAccounts(c, r) {
  $("accounts-panel").hidden = false; const box = $("accounts"); box.replaceChildren(); box.append(sourceBadge());
  if (r.stateBroken) box.append(el("p", "note", T("the chain has problems, so the balances below are not trustworthy.", "चेन में गड़बड़ी है, इसलिए नीचे के बैलेंस भरोसे लायक नहीं हैं।")));
  const rows = [...r.S.acc.entries()].sort((a, b) => (b[1].bal > a[1].bal ? 1 : b[1].bal < a[1].bal ? -1 : 0));
  for (const [addr, a] of rows) {
    const btn = el("button", "acct"); btn.type = "button";
    btn.append(el("span", "mono", addr)); btn.append(el("span", "num", fmt(a.bal) + " utzv"));
    if (hasSafetyExt(a)) {
      btn.append(el("span", "note", T("safety: ", "सुरक्षा: ") + safetyText(a.limit, a.thr, a.hold)));
      if (a.pend.active) btn.append(el("span", "note warnline", T("pending change (loosening): ", "इंतज़ार में बदलाव (ढीला करना): ") + safetyText(a.pend.limit, a.pend.thr, a.pend.hold) + T(" · block #", " · ब्लॉक #") + a.pend.ready + T(" onwards", " से लागू")));
    }
    if (hasGuardExt(a)) {
      btn.append(el("span", "note", T("guardians: ", "भरोसेमंद लोग: ") + guardText(a.g)));
      if (a.rec.active) btn.append(el("span", "note warnline", T("recovery pending → ", "वापसी इंतज़ार में → ") + a.rec.target + T(" · block #", " · ब्लॉक #") + a.rec.ready + T("", " पर")));
    }
    btn.addEventListener("click", () => { $("stmt-input").value = addr; showStatement(addr); $("stmt-panel").scrollIntoView({ behavior: "smooth", block: "start" }); });
    box.append(btn);
  }
  if (r.S.held.size) {
    box.append(el("h2", "", T("held amounts (", "रुकी हुई रकम (") + fmt(heldTotal(r.S)) + " utzv)"));
    for (const [id, x] of [...r.S.held.entries()].sort()) {
      const d = el("div", "entry"); d.append(el("span", "num", fmt(x.amount) + T(" utzv · arrives at block #", " utzv · ब्लॉक #") + x.release + T("", " पर पहुँचेगी")));
      d.append(el("span", "mono muted", T("from: ", "से: ") + x.from)); d.append(el("span", "mono muted", T("to: ", "को: ") + x.to)); d.append(el("span", "mono muted", "txid: " + id)); box.append(d);
    }
  }
  renderAssets(box, r);
  box.append(el("p", "note", T("total burned: ", "जले हुए (burn) कुल: ") + fmt(r.S.burned) + " utzv"));
}

const KIND_TEXT = { sent: ["Sent", "भेजा"], received: ["Received", "मिला"], heldOut: ["Sent (held)", "भेजा (रुका हुआ)"], releasedIn: ["Received (after hold)", "मिला (रुकावट के बाद)"], cancelled: ["Held transfer cancelled, funds returned", "रुका हुआ ट्रांसफ़़र रद्द, पैसा लौटा"], refunded: ["Held transfer refunded", "रुका हुआ ट्रांसफ़़र वापस लौटा"], safety: ["Safety rules changed", "सुरक्षा नियम बदले"], guardians: ["Guardians set/changed", "भरोसेमंद लोग (guardian) तय/बदले"], voted: ["Voted for this account's recovery", "किसी के खाते की वापसी पर वोट दिया"], recCancelled: ["Recovery cancelled", "वापसी रद्द की"], vetoAccepted: ["Veto key accepted", "veto चाबी स्वीकार की"], recMoved: ["Recovery: account funds moved to the new address", "वापसी: खाते की रकम नए पते पर गई"], recArrived: ["Recovery: funds arrived from the old account", "वापसी: पुराने खाते से रकम आई"], recDropped: ["Recovery happened but funds did not move (the new address cannot hold them)", "वापसी हुई पर रकम नहीं हिली (नया पता रकम नहीं रख सकता)"] };
const kindText = (k) => { const p = KIND_TEXT[k]; return p ? T(p[0], p[1]) : k; };
const NOAMT = new Set(["safety", "guardians", "voted", "recCancelled", "vetoAccepted"]);
function guardText(g) { return (g.list.length ? g.thr + " / " + g.list.length + T(" guardians required", " भरोसेमंद लोग चाहिए") : T("no guardians", "कोई guardian नहीं")) + (g.veto !== ZERO20 ? T(" · veto key: ", " · veto चाबी: ") + g.veto : ""); }
function showStatement(raw) {
  const out = $("stmt-out"); out.replaceChildren();
  if (!current) return;
  const addr = String(raw).trim().toLowerCase().replace(/^0x/, "");
  if (!isHex(addr, 40)) { out.append(el("p", "fails", T("The address must be 40 hex characters (0-9, a-f).", "पता 40 अक्षरों का hex होना चाहिए (0-9, a-f)।"))); return; }
  const r = current.report; const a = r.S.acc.get(addr) || newAcc(); const hist = r.history.get(addr) || [];
  let rec = 0n, sent = 0n, fees = 0n, back = 0n, heldOut = 0n, heldIn = 0n, recIn = 0n, recOut = 0n;
  for (const e of hist) {
    fees += e.fee;
    if (e.kind === "sent" || e.kind === "heldOut") sent += e.amount;
    if (e.kind === "received" || e.kind === "releasedIn") rec += e.amount;
    if (e.kind === "cancelled" || e.kind === "refunded") back += e.amount;
    if (e.kind === "recArrived") recIn += e.amount;
    if (e.kind === "recMoved") recOut += e.amount;
  }
  for (const x of r.S.held.values()) { if (x.from === addr) heldOut += x.amount; if (x.to === addr) heldIn += x.amount; }
  out.append(el("p", "mono", addr));
  const st = el("div", "stats");
  const items = [[T("Balance", "बैलेंस"), fmt(a.bal) + " utzv"], [T("Transfers sent (nonce)", "भेजे गए लेन-देन (nonce)"), a.nonce.toString()], [T("Total received", "कुल मिला"), fmt(rec)], [T("Total sent", "कुल भेजा"), fmt(sent)], [T("Total fees", "कुल फ़ीस"), fmt(fees)]];
  if (back) items.push([T("Cancelled/refunded", "रद्द/वापस हुआ"), fmt(back)]);
  if (heldOut) items.push([T("Held (sent)", "रुका हुआ (भेजा)"), fmt(heldOut)]);
  if (heldIn) items.push([T("Held (incoming)", "रुका हुआ (आने वाला)"), fmt(heldIn)]);
  if (recIn) items.push([T("Came from recovery", "वापसी से आया"), fmt(recIn)]);
  if (recOut) items.push([T("Went into recovery", "वापसी में गया"), fmt(recOut)]);
  for (const [k, v] of items) { const s = el("div", "stat"); s.append(el("span", "", k)); s.append(el("b", "", v)); st.append(s); }
  out.append(st);
  if (hasSafetyExt(a)) out.append(el("p", "note", T("this account's safety: ", "इस खाते की सुरक्षा: ") + safetyText(a.limit, a.thr, a.hold) + (a.pend.active ? T(" · pending: ", " · इंतज़ार में: ") + safetyText(a.pend.limit, a.pend.thr, a.pend.hold) + T(" (effective from block #", " (ब्लॉक #") + a.pend.ready + T(")", " से)") : "")));
  if (hasGuardExt(a)) {
    let m = T("this account's guardians: ", "इस खाते के guardian: ") + guardText(a.g);
    if (a.rec.active) m += T(" · recovery pending: new address ", " · वापसी इंतज़ार में: नया पता ") + a.rec.target + T(" (effective from block #", " (ब्लॉक #") + a.rec.ready + T(")", " पर लागू)");
    else if (a.votes.size) m += T(" · ", " · अब तक ") + a.votes.size + T(" votes so far", " वोट");
    if (a.pg.active) m += T(" · guardian change pending (effective from block #", " · guardian बदलाव इंतज़ार में (ब्लॉक #") + a.pg.ready + T("): ", " से): ") + guardText(a.pg);
    out.append(el("p", "note", m));
  }
  if (!hist.length) { out.append(el("p", "muted", T("No transactions found for this address in this chain.", "इस पते का कोई लेन-देन इस चेन में नहीं मिला।"))); return; }
  for (const e of hist) {
    const d = el("div", "entry"); const incoming = e.kind === "received" || e.kind === "releasedIn" || e.kind === "cancelled" || e.kind === "refunded" || e.kind === "recArrived";
    const head = NOAMT.has(e.kind) ? kindText(e.kind) : (incoming ? "+" : "−") + fmt(e.amount) + " utzv · " + kindText(e.kind);
    d.append(el("span", incoming ? "in" : "out", head + T(" · block #", " · ब्लॉक #") + e.height + (e.fee ? T(" · fee ", " · फ़ीस ") + fmt(e.fee) : "")));
    if (e.kind === "safety") d.append(el("span", "note", safetyText(e.limit, e.thr, e.hold)));
    else if (e.kind === "guardians") d.append(el("span", "note", e.n ? e.thr + " / " + e.n + T(" guardians required", " भरोसेमंद लोग चाहिए") : T("request to remove all guardians", "सभी guardian हटाने का अनुरोध")));
    else if (e.kind === "voted") { d.append(el("span", "mono muted", T("account: ", "खाता: ") + e.other)); d.append(el("span", "mono muted", T("new address: ", "नया पता: ") + e.newOwner)); }
    else if (e.kind === "recCancelled") d.append(el("span", "note", e.other === ZERO20 ? T("the running recovery was stopped", "चल रही वापसी रोक दी गई") : T("the recovery was stopped by the veto key · veto/account: ", "वापसी veto चाबी से रोकी गई · veto/खाता: ") + e.other));
    else if (e.kind === "assetSent") { d.append(el("span", "mono muted", T("new owner: ", "नया मालिक: ") + e.other)); d.append(el("span", "mono muted", "Asset ID: " + e.assetId)); }
    else d.append(el("span", "mono muted", (e.kind === "received" || e.kind === "releasedIn" || e.kind === "recArrived" ? T("from: ", "से: ") : T("to: ", "को: ")) + e.other));
    if (e.txid !== ZERO32) d.append(el("span", "mono muted", "txid: " + e.txid));
    out.append(d);
  }
}

let shown = 0; const PAGE = 100;
function blockCard(b, isFinal = false) {
  const d = el("details"); const s = el("summary");
  s.append(el("span", "", T("Block #", "ब्लॉक #") + b.height + " · " + b.txs.length + T(" transaction(s)", " लेन-देन"))); s.append(el("span", "mono muted", short(b.hash))); s.append(el("span", "tag" + (isFinal ? " ok" : ""), isFinal ? T("Final", "अंतिम") : T("Included", "शामिल")));
  d.append(s);
  const dl = el("dl");
  const add = (k, v, mono) => { dl.append(el("dt", "", k)); dl.append(el("dd", mono ? "mono" : "", v)); };
  add("hash", b.hash, true); add("previous hash", b.prev, true); add("state root", b.root, true);
  add(T("Time", "समय"), b.ts === 0n ? "genesis (0)" : new Date(Number(b.ts) * 1000).toLocaleString(LANG === "hi" ? "hi-IN" : "en-IN") + " (" + b.ts + ")");
  for (const t of b.txs) {
    const label = [T("Transfer", "ट्रांसफ़र"), T("Safety rules", "सुरक्षा नियम"), T("Held transfer cancelled", "रुका ट्रांसफ़र रद्द"), T("Guardians set", "guardian तय"), T("Recovery vote", "वापसी पर वोट"), T("Recovery cancelled", "वापसी रद्द"), "Asset registration", "Asset transfer"][t.kind];
    add(label + " " + short(t.txid, 8), "", false);
    const dd = dl.lastChild; dd.append(el("div", "mono", T("from: ", "से: ") + t.from));
    if (t.kind === 0) { dd.append(el("div", "mono", T("to: ", "को: ") + t.to)); dd.append(el("div", "", fmt(t.amount) + T(" utzv · fee ", " utzv · फ़ीस ") + fmt(t.fee) + " · nonce " + t.nonce)); }
    else if (t.kind === 1) dd.append(el("div", "", safetyText(t.limit, t.thr, t.hold) + T(" · fee ", " · फ़ीस ") + fmt(t.fee) + " · nonce " + t.nonce));
    else if (t.kind === 2) { dd.append(el("div", "mono", T("cancelled: ", "रद्द: ") + t.ref)); dd.append(el("div", "", T("fee ", "फ़ीस ") + fmt(t.fee) + " · nonce " + t.nonce)); }
    else {
      if (t.kind === 3) dd.append(el("div", "", t.guardians.length ? t.gthr + " / " + t.guardians.length + T(" required: ", " चाहिए: ") + t.guardians.map((g) => short(g, 6)).join(", ") : T("remove all guardians", "सभी guardian हटाना")));
      if (t.kind === 4) { dd.append(el("div", "mono", T("account: ", "खाता: ") + t.to)); dd.append(el("div", "mono", T("new address: ", "नया पता: ") + t.newOwner)); }
      if (t.kind === 8) dd.append(el("div", "mono", T("veto accepted, account: ", "veto स्वीकार, खाता: ") + t.to));
      if (t.kind === 6) {
        const kinds = { 1: T("Land", "ज़मीन"), 2: T("Vehicle", "वाहन"), 3: T("Invoice", "इनवॉइस"), 4: T("Other", "अन्य") };
        dd.append(el("div", "mono", T("owner: ", "मालिक (owner): ") + t.owner));
        dd.append(el("div", "", "Asset kind: " + (kinds[t.assetKind] || T("Invalid", "अमान्य")) + " (" + t.assetKind + ")"));
        dd.append(el("div", "mono", "Document hash: " + t.docHash));
        dd.append(el("div", "mono", "Asset ID: " + (t.assetId || T("computing", "जाँच जारी"))));
      }
      if (t.kind === 7) {
        const kinds = { 0: T("Unknown", "अज्ञात"), 1: T("Land", "ज़मीन"), 2: T("Vehicle", "वाहन"), 3: T("Invoice", "इनवॉइस"), 4: T("Other", "अन्य") };
        dd.append(el("div", "mono", T("current owner: ", "मौजूदा मालिक (owner): ") + t.owner));
        dd.append(el("div", "mono", T("new owner (to): ", "नया मालिक (to): ") + t.to));
        dd.append(el("div", "", "Asset kind: " + (kinds[t.assetKind] || T("Invalid", "अमान्य")) + " (" + t.assetKind + ")"));
        dd.append(el("div", "mono", "Document hash: " + t.docHash));
        dd.append(el("div", "mono", "Asset ID: " + t.ref));
      }
      dd.append(el("div", "", T("fee ", "फ़ीस ") + fmt(t.fee) + " · nonce " + t.nonce));
    }
  }
  d.append(dl); return d;
}
function renderBlocks(c, more) {
  const box = $("blocks"); $("blocks-panel").hidden = false;
  if (!more) { box.replaceChildren(); shown = 0; box.append(sourceBadge()); }
  const order = c.blocks.slice().reverse();
  for (const b of order.slice(shown, shown + PAGE)) box.append(blockCard(b));
  shown = Math.min(order.length, shown + PAGE); $("btn-more").hidden = shown >= order.length;
}

function apiBlockCard(raw, finalHeight = null) {
  const d = el("details"), s = el("summary");
  const txs = Array.isArray(raw.transactions) ? raw.transactions : [];
  s.append(el("span", "", T("Block #", "ब्लॉक #") + String(raw.height) + " · " + txs.length + T(" transaction(s)", " लेन-देन")));
  s.append(el("span", "mono muted", short(String(raw.hash || ""))));
  const fin = finalHeight !== null && Number(raw.height) <= finalHeight;
  s.append(el("span", "tag" + (fin ? " ok" : ""), fin ? T("Final", "अंतिम") : T("Included", "शामिल")));
  d.append(s);
  const dl = el("dl");
  const add = (k, v, mono = false) => { dl.append(el("dt", "", k)); dl.append(el("dd", mono ? "mono" : "", String(v ?? ""))); };
  add("hash", raw.hash || "", true); add("previous hash", raw.previous_hash || "", true);
  add("state root", raw.state_root || "", true);
  add(T("Time", "समय"), raw.timestamp === "0" ? "genesis (0)" : String(raw.timestamp || ""));
  for (const tx of txs) {
    add(T("Transaction ", "लेन-देन ") + short(String(tx.txid || ""), 8), "", false);
    const dd = dl.lastChild;
    dd.append(el("div", "mono", T("from: ", "से: ") + String(tx.from || "")));
    if (tx.to) dd.append(el("div", "mono", T("to: ", "को: ") + String(tx.to)));
    if (tx.amount !== undefined) dd.append(el("div", "", String(tx.amount) + T(" utzv · fee ", " utzv · फ़ीस ") + String(tx.fee ?? "0")));
  }
  d.append(dl); return d;
}

async function fetchLiveChain(baseUrl, fetcher = fetch) {
  const base = baseUrl.endsWith("/") ? baseUrl.slice(0, -1) : baseUrl;
  const get = async (path) => {
    const response = await fetcher(base + path, { headers: { Accept: "application/json" }, cache: "no-store" });
    if (!response.ok) throw new Error("API " + path + " returned HTTP " + response.status);
    return response.json();
  };
  const status = await get("/status");
  need(status && status.chain_id === CHAIN_ID, T("the node's chain_id does not match this explorer", "नोड का chain_id इस explorer से मेल नहीं खाता"));
  need(Number(status.protocol_version) === PROTOCOL_VERSION, T("the node's protocol version does not match this explorer", "नोड का protocol version इस explorer से मेल नहीं खाता"));
  const height = dec(String(status.height), "node height");
  need(height <= 100000n, T("the node's height is above this explorer's 100000-block limit", "नोड की height अभी explorer की 100000-block सीमा से बड़ी है"));
  const blocks = [];
  for (let start = 0; start <= Number(height); start += 8) {
    const end = Math.min(Number(height), start + 7);
    const batch = await Promise.all(Array.from({ length: end - start + 1 }, (_, i) => get("/block/" + (start + i))));
    for (let i = 0; i < batch.length; i++) {
      need(String(batch[i].height) === String(start + i), T("the node returned a wrong block height", "नोड ने गलत block height लौटाई"));
      blocks.push(batch[i]);
    }
  }
  return { status, blocks };
}

// The node does not report finality yet; when it grows a finalized_height field, blocks at or below it
// may be shown as Final. Anything inconsistent (above the node's own height) is treated as absent.
function readFinalizedHeight(status) {
  if (!status || status.finalized_height === undefined) return null;
  const n = Number(status.finalized_height); if (!Number.isFinite(n) || n < 0) return null;
  const h = Number(status.height); if (Number.isFinite(h) && n > h) return null;
  return n;
}

function renderLiveView(status, blocks, baseUrl) {
  currentSource = isLocalNode(baseUrl) ? "local" : "live";
  const label = $("node-status");
  $("result").hidden = false;
  const v = el("div", "verdict ok");
  v.append(sourceBadge());
  v.append(el("div", "big", T("Connected to a running node", "चलता हुआ नोड कनेक्ट है")));
  v.append(el("p", "", "API: " + baseUrl + " · Chain: " + status.chain_id));
  v.append(el("p", "", "Node-reported height: " + status.height + " · API blocks loaded: " + blocks.length));
  $("result").replaceChildren(v);
  $("accounts-panel").hidden = true; $("stmt-panel").hidden = true;
  $("blocks-panel").hidden = false;
  const box = $("blocks"); box.replaceChildren(); box.append(sourceBadge());
  const finalizedHeight = readFinalizedHeight(status);
  for (const block of blocks.slice().reverse().slice(0, PAGE)) box.append(apiBlockCard(block, finalizedHeight));
  $("btn-more").hidden = true;
  const txCount = blocks.reduce((n, b) => n + (b.transactions || []).length, 0);
  label.textContent = (currentSource === "local" ? T("LOCAL", "स्थानीय") : T("LIVE", "लाइव")) + T(" API · height ", " नोड API · ऊँचाई ") + status.height + " · " + txCount + T(" transactions loaded. Live data comes from the API; the read-only API does not give genesis balances/params, so the export-file verifier's verdict does not apply to this view.", " transactions loaded. Live data API से आया है; read-only API genesis balances/params नहीं देता, इसलिए इस view पर export-file verifier का verdict लागू नहीं है।");
}

async function showLiveNode(baseUrl) {
  const label = $("node-status");
  label.textContent = T("Fetching data from the node…", "नोड से डेटा लिया जा रहा है…");
  try {
    const live = await fetchLiveChain(baseUrl);
    renderLiveView(live.status, live.blocks, baseUrl);
    window.__tazveraLiveSnapshot = { status: live.status, blocks: live.blocks, baseUrl };
  } catch (e) {
    label.textContent = T("Node unavailable: ", "नोड उपलब्ध नहीं: ") + (e && e.message ? e.message : e) + T(" · showing the safe demo data.", " · सुरक्षित डेमो डेटा दिखाया जा रहा है।");
    window.__tazveraLiveSnapshot = null;
    await openChain($("demo-data").textContent, "demo");
  }
}

async function openChain(text, source = "demo") {
  currentSource = source;
  const result = $("result"); result.hidden = false; result.replaceChildren(el("p", "muted", T("Verifying…", "जाँच चल रही है…")));
  for (const id of ["accounts-panel", "stmt-panel", "blocks-panel"]) $(id).hidden = true;
  current = null;
  try {
    if (!(window.crypto && crypto.subtle)) throw new FormatError(T("This browser does not provide SHA-256 (crypto.subtle). Open the page over https or on localhost.", "यह ब्राउज़र SHA-256 (crypto.subtle) नहीं देता। https या localhost पर खोलिए।"));
    const chain = parseChain(text); const report = await verifyChain(chain);
    current = { chain, report };
    renderVerdict(chain, report); renderAccounts(chain, report); renderBlocks(chain, false);
    $("stmt-panel").hidden = false; $("stmt-out").replaceChildren(); $("stmt-input").value = "";
  } catch (e) {
    const v = el("div", "verdict bad"); v.append(sourceBadge()); v.append(el("div", "big", T("The file could not be verified", "फ़ाइल जाँची नहीं जा सकी")));
    v.append(el("p", "", e instanceof FormatError ? e.message : T("Unexpected error: ", "अनपेक्षित गलती: ") + (e && e.message ? e.message : e)));
    result.replaceChildren(v);
  }
}

$("node-form").addEventListener("submit", (ev) => {
  ev.preventDefault();
  showLiveNode($("node-url").value.trim());
});

$("file-input").addEventListener("change", async (ev) => {
  const f = ev.target.files[0]; if (!f) return;
  if (f.size > 20 * 1024 * 1024) { openChain("{", "file"); return; }
  openChain(await f.text(), "file"); ev.target.value = "";
});
$("btn-demo").addEventListener("click", () => openChain($("demo-data").textContent, "demo"));
$("btn-safety").addEventListener("click", () => openChain($("demo-safety").textContent, "demo"));
function tamper(id) {
  const j = JSON.parse($(id).textContent);
  const t = j.blocks.flatMap((b) => b.transactions).find((x) => x.kind === undefined || x.kind === "0");
  t.amount = (BigInt(t.amount) + 1n).toString();
  openChain(JSON.stringify(j), "demo");
}
$("btn-tamper").addEventListener("click", () => tamper("demo-data"));
$("btn-recovery").addEventListener("click", () => openChain($("demo-recovery").textContent, "demo"));
$("btn-tamper-recovery").addEventListener("click", () => { // flip the new address in the first recovery vote
  const j = JSON.parse($("demo-recovery").textContent);
  const t = j.blocks.flatMap((b) => b.transactions).find((x) => x.kind === "4"); t.new_owner = t.from;
  openChain(JSON.stringify(j), "demo");
});
$("btn-tamper-safety").addEventListener("click", () => tamper("demo-safety"));
$("stmt-form").addEventListener("submit", (ev) => { ev.preventDefault(); showStatement($("stmt-input").value); });
$("btn-more").addEventListener("click", () => current && renderBlocks(current.chain, true));
openChain($("demo-data").textContent, "demo");

/* ---------- language switch: English is the default; the reader's choice is remembered in
   localStorage under tz_lang (the same key testnet.html uses, so both pages stay in sync) ---------- */
function applyLang() {
  const hi = LANG === "hi";
  document.documentElement.lang = hi ? "hi" : "en";
  for (const n of document.querySelectorAll(".i18n-en")) n.hidden = hi;
  for (const n of document.querySelectorAll(".i18n-hi")) n.hidden = !hi;
  for (const n of document.querySelectorAll("[data-ph-en]")) n.setAttribute("placeholder", hi ? n.dataset.phHi : n.dataset.phEn);
  for (const n of document.querySelectorAll("[data-aria-en]")) n.setAttribute("aria-label", hi ? n.dataset.ariaHi : n.dataset.ariaEn);
  const en = $("lang-en"), hin = $("lang-hi");
  if (en) en.setAttribute("aria-pressed", hi ? "false" : "true");
  if (hin) hin.setAttribute("aria-pressed", hi ? "true" : "false");
  const snap = window.__tazveraLiveSnapshot;
  if (snap) renderLiveView(snap.status, snap.blocks, snap.baseUrl);
  else if (current) {
    renderVerdict(current.chain, current.report); renderAccounts(current.chain, current.report); renderBlocks(current.chain, false);
    if ($("stmt-out").lastChild) showStatement($("stmt-input").value);
  }
}
$("lang-en").addEventListener("click", () => { LANG = "en"; try { localStorage.setItem("tz_lang", "en"); } catch (e) {} applyLang(); });
$("lang-hi").addEventListener("click", () => { LANG = "hi"; try { localStorage.setItem("tz_lang", "hi"); } catch (e) {} applyLang(); });
try { if (localStorage.getItem("tz_lang") === "hi") LANG = "hi"; } catch (e) {}
applyLang();
