# TAZVERA Chain — quality gates

This is the checklist the project is measured against. It is built from
`docs/research/TEN-CHAIN-QUALITY-BENCHMARK.md` (ten chains studied from their official documentation).

**Rules for this file**

- A gate is **DONE** only when the repository proves it: a test name, a CI step, or a PR number is written next to it.
  "I think so" is **UNCHECKED**, not done.
- **OPEN** means we know it is not done yet.
- Nothing here is a claim that TAZVERA is better than any other chain. It is a list of what must be true first.
- No public-network or real-value claim is made before every gate in sections 1–4 is DONE.
- When a PR closes a gate, the same PR changes its line here.

Status words: `DONE` · `OPEN` · `UNCHECKED`

## 1. Protocol and consensus

| Gate | Status | Evidence / note |
|---|---|---|
| Chain and genesis identity pinned (`--expect-genesis`); missing or wrong pin fails closed | UNCHECKED | Pin enforcement exists (`PIN_ENFORCEMENT_PLAN.md`); verify each node command refuses to start without it |
| Quorum is strictly more than 2/3 of voting power | UNCHECKED | Add a boundary test name here once confirmed |
| Certificates bind one height, one round, one block hash | UNCHECKED | Certificate wire tests: #237 (draft, CI red) |
| Local vote and lock state written to disk before a vote is sent | DONE | Consensus runtime persists before release; stop on write failure: #247 |
| Runtime stops and sends nothing after a persistence failure | DONE | #247 (stop), #244 (empty outbox) |
| Validator restart at every consensus phase | OPEN | Draft PRs #249–#253 in progress |
| Two validators down: no new certificate is committed | UNCHECKED | Four-process fault tests: #222 (draft, CI red) |
| Consensus blocks carry user transactions | OPEN | Blocks are empty today |
| Deep fork reorganisation | OPEN | Listed in `OPEN-DECISIONS.md` |
| Chain ID configurable per network | OPEN | Compile-time constant today |
| Consensus combined with TLS | OPEN | CLI refuses the combination today |
| Written threat model for every network-facing protocol | OPEN | Not written |

## 2. Node, storage and API

| Gate | Status | Evidence / note |
|---|---|---|
| Chain and safety files replaced atomically and flushed | UNCHECKED | Confirm in `persist.cpp` tests |
| A second writer on the same chain file fails safely | UNCHECKED | Confirm or add a test |
| Corrupt or mismatched safety state fails closed | UNCHECKED | Confirm or add a test |
| Producer settings validated before any listener opens | DONE | #240 (CLI fail-closed tests), #239 (slot boundary matrix) |
| Veto key can be proven with a signed `AcceptVeto` | DONE | Chain rule #220; `taznode --sign-accept-veto` #252 |
| Every size-bearing field has an upper bound before allocation | UNCHECKED | Adversarial wire tests: #237 (draft) |
| Read endpoints separate from transaction submission; node never sees private keys | UNCHECKED | Review `POST /tx` path |
| Logs never print private keys | UNCHECKED | Add a test or a grep check |
| Transport deadlines (connect, handshake, read, write) | UNCHECKED | Slow-peer tests not yet listed |

## 3. Testing and release

| Gate | Status | Evidence / note |
|---|---|---|
| Unit, integration and sanitizer suites run in CI | DONE | CI: build-and-test, sanitizers, windows-mingw |
| Site, docs, explorer and brand files are rebuilt and compared in CI | DONE | `site/check.py`, `docs-site` check, `explorer` check, `brand/check.py` |
| Test results record exact command, compiler and commit | OPEN | Required in every PR description |
| Four-process tests: one down, two down, restart, partition, healing | OPEN | #222 (draft) |
| Cross-machine run with commit hashes and logs | OPEN | Not started |
| Independent rehearsal of the operator instructions | OPEN | Not started |
| Independent security review | OPEN | Not started |

## 4. Product (site, docs, explorer, wallet)

| Gate | Status | Evidence / note |
|---|---|---|
| Brand colours come only from `brand/` tokens; no colour literals repeated in product files | DONE | `brand/check.py` (failed PR #229 once until fixed) |
| Text contrast checked by a script | DONE | `site/check.py` contrast table |
| Main site: every button drawn, each leads to a page of ours | DONE | `site/check.py` architecture checks (#225, #226) |
| Main site: calm card lines, saffron as a rare highlight | DONE | #229 |
| Main site: 16 stub pages have real, fact-only content | OPEN | Owner: Nivedita (`site/content/`) |
| Main site: own illustrations, icons, motion | OPEN | Owner: Deepshikh (`site/design/`) |
| Hindi and English have equal hierarchy; Hindi font covers all text | UNCHECKED | Noto Sans Devanagari #263; check clipping on phone |
| Explorer uses the same brand fonts and icons as the site | OPEN | #264 (brand check red after #263) |
| Explorer shows inclusion and finality as separate states | UNCHECKED | Review explorer pages |
| Demo, local and live data are labelled on every data view | UNCHECKED | Review explorer pages |
| Keyboard-only navigation works on the main flows | UNCHECKED | Not tested |
| Phone, tablet and desktop widths checked for clipping and overflow | UNCHECKED | Manual screenshots only; no automatic check |
| Docs site live at `docs.tazvera.com` | UNCHECKED | Link turned on in #224; DNS record not confirmed by me |
| Light mode | OPEN | Deferred by the owner |

## 5. Claims we must never make (until proven)

- Mainnet-ready, audited, quantum-proof, unhackable.
- Consensus is TLS-protected (it cannot be combined yet).
- Consensus blocks include user transactions (they are empty).
- Deep fork reorganisation is implemented.
- Demo explorer data is live network data.
- A test passed that was not run on the exact commit.

## 6. Who owns what

| Area | Owner |
|---|---|
| Chain repo: priorities, review, merge, `site/build.py`, checks | Chain Claude |
| Site visual design (`site/design/`) | Deepshikh |
| Site page content (`site/content/`) | Nivedita |
| `docs-site/` | Docs Claude |
| `tazvera-wallet` | Wallet Claude (not merged by chain Claude) |
| Local drafts of architecture docs and explorer work | DeepSeek / NVIDIA sessions, via PR |
