# Tazvera Chain — architecture, part 16 of 100: the explorer mirror

This is the sixteenth of 100 short documents that describe the whole system: what each part
does, what it may depend on, and where it lives. It describes what the code does today, not a
plan. Parts 2–5 are the rules being mirrored (transaction, state, block, chain file), part 14
the node API the explorer can read, and part 15 the pool behind it. This part is the room
called "the explorer mirror" — the one place where a rule exists twice on purpose.

## What the mirror is

`explorer/` is a single-page verifier: it opens a chain export (or the built-in demo chains)
and re-checks every rule in the browser, in JavaScript, with no backend and no network. The
mirror exists so a reader does not have to trust a node; part 1 states the policy — the pages
never hold a rule of their own, and the mirror is the sanctioned exception, checked against
chains the core itself wrote.

## Files

| File | Size | What it is |
|---|---|---|
| `explorer/page.src.html` | 222 lines | markup + CSS; English default, a hidden Hindi twin for every string; never generated |
| `explorer/script.src.js` | 847 lines | the verifier (a JavaScript mirror of the C++ state machine) and all rendering |
| `explorer/build.py` | ~50 lines | assembles `index.html` (generated; never hand-edited): embeds the three demo chains, the script, the logo mark and the favicon |
| `explorer/check_demos.js` | 185 lines | the CI check: replays the demo chains through the page's own verifier and pins static page guarantees |
| `explorer/demo_chain.json` | 5 KB | the honest demo (transfers only) |
| `explorer/demo_safety_chain.json` | 12 KB | the safety-rules demo |
| `explorer/demo_recovery_chain.json` | 361 KB | the family-recovery demo (long: the 300-block recovery wait) |
| `explorer/index.html` | 414 KB | the built page (mostly the embedded demo JSON) |
| `explorer/testnet.html` | 39 KB | the standalone testnet page (edited directly, not built) |
| `explorer/README.md` | — | the folder's own documentation (part 1 of the folder, so to speak) |

## What the verifier re-checks

`verifyChain()` in `script.src.js` walks the chain and counts every check in nine categories
(`const cats`), each with a bilingual label, an ok count and a total:

| Category | What it re-checks |
|---|---|
| `link` | block linkage: `previous_hash` chains; block 0 commits to the two genesis accounts |
| `hash` | the block hash recomputed from its content |
| `txid` | the transaction id recomputed from the signing bytes and signature |
| `bind` | the address is derived from the public key |
| `sig` | the Ed25519 signature over the signing bytes (part 2) |
| `producer` | producer authorship signature, when a block carries one (v9) |
| `rules` | every state rule re-run: nonce, balance, fee, limits, holds, guardians, recovery (a mirror of `state.cpp`, part 3) |
| `root` | the state root recomputed after every block |
| `time` | timestamps strictly increase |

Failures are listed with the block number and the parser's own sentence, capped at 40 entries.
A failed rule marks the whole chain broken at that point (`stateBroken`) — the pages say so
rather than showing balances that can no longer be trusted.

## What the mirror deliberately does not do

- **No finality claims.** An export file proves inclusion only; block cards read "Included"
  and never "Final" unless a connected node reports a finalized height (part 7's rule, mirrored).
- **No key handling.** The page verifies; it never signs. Signing lives in the node (part 13)
  and the wallet.
- **No rule invented in JavaScript.** When the JavaScript mirror and the C++ core disagree, the
  demo check below is red — the mirror is wrong, not the chain.

## The data-source labels

Every view says where its data comes from: **Demo** (the built-in chains, including the
tampered ones), **File** (a chain file the reader opened), **Local** (a node on this machine),
**Live** (a connected node). The node views read `GET /status`, `/block/<h>` (part 14) and
treat a block as Final only under a node-reported `finalized_height`; the read-only API gives
no genesis balances, so the verifier's verdict does not apply to the live view — the page says
that in so many words.

## Language and labels

English is the default; the EN | हिं switch in the header swaps every string, and the choice
is remembered in `localStorage` under the same key the testnet page uses. Every English string
has a Hindi twin (`<span class="i18n-en">…</span><span class="i18n-hi" lang="hi" hidden>…</span>`),
and dynamic strings go through `T(en, hi)` with a re-render on switch. Fonts are served from
`explorer/fonts/` with licences; Hindi is Noto Sans Devanagari in every font stack.

## The check that keeps the mirror honest

`node explorer/check_demos.js` runs in Node with a tiny DOM stub — no browser, no network, no
npm install — so it belongs in CI:

1. It loads `script.src.js` and replays the three demo chains through the page's own
   `parseChain` + `verifyChain`: every honest demo must verify with every check green
   (32/32, 80/80 and 3 280/3 280 at this commit), and the tampered demo must be refused.
2. It cross-checks specific behaviours: the live API adapter, duplicate-genesis refusal,
   asset registration and transfer through the block cards (part 2's kinds), the included-vs-
   final labels.
3. It pins the static page guarantees added by the recent parts: bilingual pairs, keyboard
   reachability and focus rules, overflow guards, Hindi font coverage, the EN/HI hierarchy,
   contrast, dead links, page weight and offline-ness, wired buttons, and the absence of
   false-claim text.

## Tests

The mirror's tests are the demo replay itself: `tests/export_demo.cpp` (part 17) writes chains
with the core's own rules, and `check_demos.js` replays them — the two implementations must
agree on every rule. The node-side RWA test (`tests/test_node_rwa.cpp`) writes the recovery
demo the explorer replays; the recovery audit page on docs-site records that the registry view
shows current owners, not the registering transaction's.

## Boundaries and observations

- **The mirror is version-locked to the file format.** It accepts `tazvera-chain-export-v1`
  through `-v5` and requires `protocol_version = 3` with the chain's `chain_id`; a newer
  format without a mirror update breaks the page, and the check (which replays fresh demo
  chains) is what catches it.
- **Ed25519 availability varies.** Browsers without WebCrypto Ed25519 mark the signature
  category "not available" and the verdict says so honestly instead of passing silently.
- **The demo chains dominate the page weight.** `index.html` is 414 KB, of which the recovery
  demo alone is 361 KB; the size budget check keeps this visible.
- **`testnet.html` is not built.** It is a standalone page with its own small i18n dictionary;
  it shares the language key and the label conventions but not the build.

The file sizes, category names, check counts and behaviour above are taken from `explorer/`
at this commit: `page.src.html`, `script.src.js`, `build.py`, `check_demos.js`, the three
demo chains, and `tests/export_demo.cpp`/`tests/test_node_rwa.cpp` that produce them.
Anything not exercised by `check_demos.js` is marked not verified rather than assumed.
