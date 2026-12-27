# TAZVERA Chain — Folder Layout Reorganisation Plan

**Status: proposal only.** This document is a plan. No files have been moved, deleted or
changed yet. Implementation happens phase by phase, one commit per phase.

## Target layout

```
tazvera-chain/
├─ CMakeLists.txt              (project setup + subdirectories only)
├─ cmake/TazTest.cmake         (new: taz_add_test() helper)
├─ include/taz/
│  ├─ core/                    types, crypto, tx, state, block, chain, export, mempool, persist, startup
│  ├─ net/                     net, hello, auth, peer_limits, tx_relay, fork, tls, tls_transport
│  ├─ consensus/               consensus_* (6)
│  └─ api/                     api, rpc
├─ src/
│  ├─ CMakeLists.txt           (new: tazcore)
│  ├─ core/  net/  consensus/  api/
├─ apps/                       taz_demo.cpp, taz_export_demo.cpp
├─ tools/
│  ├─ taznode/                 main.cpp + options/keyfile/commands (phase 5)
│  └─ gen_veto_demo/main.cpp
├─ tests/
│  ├─ CMakeLists.txt           (new)
│  ├─ unit/{core,net,consensus,api}/
│  ├─ integration/
│  ├─ fuzz/
│  └─ support/                 (new, later)
├─ fixtures/chains/            demo_*.json
├─ docs/
│  ├─ *.md                     (current 22 + moved from root)
│  └─ archive/                 (historical notes, not published by docs-site)
├─ brand/  site/  docs-site/  explorer/   (stay at root — deployment roots)
└─ .github/workflows/
```

`brand/`, `site/`, `docs-site/` and `explorer/` stay at the top level because
`site/vercel.json`, the CI `git diff` checks on `site/... docs-site explorer/index.html`,
and `PRODUCTS` in `brand/check.py` already use those paths; moving them would break
deployment and checks for no gain.

---

## Phase 1 — Consolidate documentation

### 1.1 Move into docs/ (will be published on docs-site)

| From | To |
|---|---|
| `CORE_V9_DEVNET_DESIGN.md` | `docs/CORE_V9_DEVNET_DESIGN.md` |
| `GUARDIAN_RECOVERY_DESIGN.md` | `docs/GUARDIAN_RECOVERY_DESIGN.md` |
| `GUARDIAN_RECOVERY_IMPLEMENTATION_BOUNDARIES.md` | `docs/GUARDIAN_RECOVERY_IMPLEMENTATION_BOUNDARIES.md` |
| `GUARDIAN_RECOVERY_STATUS.md` | `docs/GUARDIAN_RECOVERY_STATUS.md` |
| `GUARDIAN_RECOVERY_TEST_PLAN.md` | `docs/GUARDIAN_RECOVERY_TEST_PLAN.md` |
| `SECURITY_NOTES.md` | `docs/SECURITY_NOTES.md` (note: distinct from `docs/SECURITY.md`) |

Keep `docs/*.md` flat: `docs-site/build.py` maps each `docs/*.md` stem to a slug.
Subfolders would require changing that builder.

### 1.2 Merge the two `OPEN-DECISIONS.md` files into one

- Take `OPEN-DECISIONS.md` (root, 650 lines — the real decision log) as the base.
- Append the content of `docs/OPEN-DECISIONS.md` (the 20-line correction log) to it.
- Write the result to `docs/OPEN-DECISIONS.md`.
- Then **delete the root `OPEN-DECISIONS.md`**.
- `docs-site/open-decisions.html` will then be generated from the full file.

### 1.3 Move into docs/archive/ (old/superseded, not published)

| From | To |
|---|---|
| `CORE_V8_NOTES.md` | `docs/archive/CORE_V8_NOTES.md` |
| `CORE_V8.2_DESIGN.md` | `docs/archive/CORE_V8.2_DESIGN.md` |
| `PIN_ENFORCEMENT_PLAN.md` | `docs/archive/PIN_ENFORCEMENT_PLAN.md` |
| `V8.9_FINDINGS_AND_PROPOSALS.md` | `docs/archive/V8.9_FINDINGS_AND_PROPOSALS.md` |
| `HOW-TO-APPLY-HINDI.txt` (v8.3) | `docs/archive/HOW-TO-APPLY-HINDI.txt` |
| `README-HI-EN.txt` (v6.2) | `docs/archive/README-HI-EN.txt` |

`docs-site/build.py` uses `src.glob("*.md")`, so `docs/archive/` is excluded automatically.

### 1.4 README split

- `README.md` stays at root. Later (in the code-change phase) move the v2–v9.3 changelog
  from it into a new `docs/CHANGELOG.md` and leave a link in the README.
- Remove the `json_io.hpp` mention from README.
- Add the moved docs (`CORE_V9_DEVNET_DESIGN`, `GUARDIAN_RECOVERY_*`, `SECURITY_NOTES`)
  to the right groups in `docs-site/build.py`'s `GROUPS`; otherwise they fall into "More".
- Update the `CORE_V9_DEVNET_DESIGN.md` reference in `docs/DESIGN-CONSENSUS.md` to
  `docs/CORE_V9_DEVNET_DESIGN.md`.
- Regenerate `docs-site/*.html` with `python3 docs-site/build.py` and commit the new pages
  in the same commit (`docs-site/check.py` verifies they are current).

**Files remaining at root after phase 1:** `README.md`, `LICENSE`, `CMakeLists.txt`,
`.gitignore`, `.gitattributes` (plus folders added later).

---

## Phase 2 — Clean up web and fixtures

### 2.1 Delete (100% dead / unused)

**The whole `explorer/fonts/` folder** — the explorer page uses system fonts and loads
none of these files:

- `explorer/fonts/IBMPlexMono-Regular.ttf`
- `explorer/fonts/Mukta-Bold.ttf`
- `explorer/fonts/Mukta-Regular.ttf`
- `explorer/fonts/SpaceGrotesk-Bold.ttf`
- `explorer/fonts/SpaceGrotesk-Medium.ttf`
- `explorer/fonts/OFL-ibmplexmono.txt`
- `explorer/fonts/OFL-mukta.txt`
- `explorer/fonts/OFL-spacegrotesk.txt`
- `explorer/fonts/OFL-unbounded.txt`
- `explorer/fonts/README.md`

**`include/taz/json_io.hpp`** — dead header containing only a comment; no `.cpp` or test
includes it (only mentioned in README). Delete instead of moving in phase 3.

### 2.2 Resolve the name clash

- `explorer/testnet.html` (old hand-written page) and `docs-site/testnet.html` (generated
  from `docs/TESTNET.md`) are two different pages with the same name.
- **Plan:** delete `explorer/testnet.html` (its role is taken by `docs/TESTNET.md`).
  If the old text must be kept, move it to `docs/archive/legacy-explorer-testnet.html`.

### 2.3 Move demo chains into fixtures

| From | To |
|---|---|
| `explorer/demo_chain.json` | `fixtures/chains/demo_chain.json` |
| `explorer/demo_safety_chain.json` | `fixtures/chains/demo_safety_chain.json` |
| `explorer/demo_recovery_chain.json` | `fixtures/chains/demo_recovery_chain.json` |

Update these references in the same phase:

1. `explorer/build.py` — defaults for the three demo files (`../fixtures/chains/...`
   or `here.parent / "fixtures" / "chains"`).
2. `explorer/check_demos.js` — `path.join(__dirname, "demo_*.json")` in `demos`,
   identity chain and base chain → `path.join(__dirname, "..", "fixtures", "chains", ...)`.
3. `site/build.py` — `here.parent / "explorer" / "demo_chain.json"` →
   `here.parent / "fixtures" / "chains" / "demo_chain.json"`.
4. `tests/test_persist.cpp` — `t11_repository_demo_files()`:
   `fs::path(TAZ_SOURCE_DIR) / "explorer"` → `"fixtures" / "chains"`; keep `n >= 3`.
5. `.github/workflows/fuzz.yml` — `cp explorer/*.json corpus/chain/` →
   `cp fixtures/chains/*.json corpus/chain/`.
6. Regenerate `explorer/index.html` with `python3 explorer/build.py` and commit it
   (CI checks the diff).

`explorer/logo.svg` is generated by `brand/build.py` and stays in `explorer/`.
The generated HTML/fonts in `site/` and `docs-site/` also stay where they are.

---

## Phase 3 — Split `src/` and `include/taz/` by layer

Move all files with `git mv`; then mechanically rewrite
`#include "taz/<name>.hpp"` to the new paths.

### 3.1 core (10 headers, 9 sources)

| Current | New header | New source |
|---|---|---|
| `include/taz/types.hpp` | `include/taz/core/types.hpp` | — |
| `include/taz/crypto.hpp`, `src/crypto.cpp` | `include/taz/core/crypto.hpp` | `src/core/crypto.cpp` |
| `include/taz/tx.hpp`, `src/tx.cpp` | `include/taz/core/tx.hpp` | `src/core/tx.cpp` |
| `include/taz/state.hpp`, `src/state.cpp` | `include/taz/core/state.hpp` | `src/core/state.cpp` |
| `include/taz/block.hpp`, `src/block.cpp` | `include/taz/core/block.hpp` | `src/core/block.cpp` |
| `include/taz/chain.hpp`, `src/chain.cpp` | `include/taz/core/chain.hpp` | `src/core/chain.cpp` |
| `include/taz/export.hpp`, `src/export.cpp` | `include/taz/core/export.hpp` | `src/core/export.cpp` |
| `include/taz/mempool.hpp`, `src/mempool.cpp` | `include/taz/core/mempool.hpp` | `src/core/mempool.cpp` |
| `include/taz/persist.hpp`, `src/persist.cpp` | `include/taz/core/persist.hpp` | `src/core/persist.cpp` |
| `include/taz/startup.hpp`, `src/startup.cpp` | `include/taz/core/startup.hpp` | `src/core/startup.cpp` |

### 3.2 net (8 headers, 8 sources)

| Current | New header | New source |
|---|---|---|
| `net.{hpp,cpp}` | `include/taz/net/net.hpp` | `src/net/net.cpp` |
| `hello.{hpp,cpp}` | `include/taz/net/hello.hpp` | `src/net/hello.cpp` |
| `auth.{hpp,cpp}` | `include/taz/net/auth.hpp` | `src/net/auth.cpp` |
| `peer_limits.{hpp,cpp}` | `include/taz/net/peer_limits.hpp` | `src/net/peer_limits.cpp` |
| `tx_relay.{hpp,cpp}` | `include/taz/net/tx_relay.hpp` | `src/net/tx_relay.cpp` |
| `fork.{hpp,cpp}` | `include/taz/net/fork.hpp` | `src/net/fork.cpp` |
| `tls.{hpp,cpp}` | `include/taz/net/tls.hpp` | `src/net/tls.cpp` |
| `tls_transport.{hpp,cpp}` | `include/taz/net/tls_transport.hpp` | `src/net/tls_transport.cpp` |

### 3.3 consensus (6 headers, 6 sources)

`consensus_validator_set`, `consensus_vote`, `consensus_certificate`, `consensus_safety`,
`consensus_gossip`, `consensus_runtime` → `include/taz/consensus/<name>.hpp` and
`src/consensus/<name>.cpp`.

### 3.4 api (2 headers, 2 sources)

`api`, `rpc` → `include/taz/api/<name>.hpp` and `src/api/<name>.cpp`.

### 3.5 Move entry points out of `src/`

| Current | New |
|---|---|
| `src/main.cpp` (taz_demo) | `apps/taz_demo.cpp` |
| `src/export_demo.cpp` (taz_export_demo) | `apps/taz_export_demo.cpp` |

### 3.6 Split `CMakeLists.txt` (same phase)

- Root `CMakeLists.txt`: only `cmake_minimum_required`, `CORE_VERSION` read, compiler
  checks, options, `find_package(OpenSSL 3.0)`, `find_package(Threads)`,
  `enable_testing()`, `add_subdirectory(...)`. No `add_test`/`add_executable` left here.
- New `src/CMakeLists.txt`: `tazcore` library with sources grouped by layer,
  `target_link_libraries(tazcore PUBLIC OpenSSL::Crypto OpenSSL::SSL Threads::Threads)`
  (Threads linked once, up front).
- New `apps/CMakeLists.txt`: `taz_demo`, `taz_export_demo`.
- New `tools/taznode/CMakeLists.txt` and `tools/gen_veto_demo/CMakeLists.txt`.
- New `tests/CMakeLists.txt` + `cmake/TazTest.cmake`: a `taz_add_test(NAME source ...)`
  helper that handles `target_link_libraries`, `TAZ_NODE_BINARY` /
  `add_dependencies(taznode)`, `PASS_REGULAR_EXPRESSION` and `TIMEOUT` in one place.
- Update `t15_version_consistency()` in `tests/test_persist.cpp`:
  `root / "include" / "taz" / "types.hpp"` → `include/taz/core/types.hpp`.

**Note:** moving headers touches includes in almost every `src/*.cpp`, all `tests/*.cpp`,
`tools/taznode/main.cpp` and both fuzzers. This is mechanical (find/replace) but must land
in one commit so the build is never left half-broken. `#include "taz/types.hpp"` is used
the most — change it first.

---

## Phase 4 — Reorganise `tests/`

### 4.1 `tests/unit/core/` (17)

`test_core.cpp`, `test_export.cpp`, `test_safety.cpp`, `test_recovery.cpp`,
`test_recovery_assets.cpp`, `test_mempool.cpp`, `test_persist.cpp`, `test_startup.cpp`,
`test_producer.cpp`, `test_producer_slots.cpp`, `test_asset_registry.cpp`,
`test_asset_transfer.cpp`, `test_security82.cpp`, `test_bigblock.cpp`,
`test_chain_finality.cpp`, `test_chain_genesis_validators.cpp`,
`test_chain_p4_simulation.cpp`

### 4.2 `tests/unit/net/` (11)

`test_net.cpp`, `test_hello.cpp`, `test_auth.cpp`, `test_peer_limits.cpp`,
`test_tx_relay.cpp`, `test_fork.cpp`, `test_tls.cpp`, `test_tls_transport.cpp`,
`test_transport.cpp`, `test_listen_on.cpp`, `test_connect_to.cpp`

### 4.3 `tests/unit/consensus/` (6)

`test_consensus_vote.cpp`, `test_consensus_validator_set.cpp`,
`test_consensus_certificate.cpp`, `test_consensus_safety.cpp`,
`test_consensus_gossip.cpp`, `test_consensus_runtime.cpp`

### 4.4 `tests/unit/api/` (5)

`test_api.cpp`, `test_api_chain_info.cpp`, `test_api_pending.cpp`,
`test_api_post_tx.cpp`, `test_api_rpc.cpp`

### 4.5 `tests/integration/` (13 — spawn `taznode` / use `TAZ_NODE_BINARY`)

`test_node_binary.cpp`, `test_node_connect_to.cpp`, `test_node_consensus.cpp`,
`test_node_init_producers.cpp`, `test_node_init_validators.cpp`,
`test_node_key_file.cpp`, `test_node_listen_on.cpp`, `test_node_produce_every.cpp`,
`test_node_producer_slots.cpp`, `test_node_rwa.cpp`, `test_node_serve_api_tx.cpp`,
`test_node_tls.cpp`, `test_hardening91.cpp`

Keep the test filenames unchanged (CMake target names and CI regexes keep working);
only the folder changes.

### 4.6 Other

- `tests/gen_veto_demo.cpp` → `tools/gen_veto_demo/main.cpp` (it is a fixture generator,
  not a test). Target name `taz_gen_veto_demo` stays.
- `tests/fuzz/fuzz_load_chain.cpp`, `tests/fuzz/fuzz_tx.cpp` stay in `tests/fuzz/`.
- New `tests/support/` (later): shared test harness/helpers; nothing to move there yet.
- `tests/CMakeLists.txt` keeps the 52 test targets plus the two node CLI tests
  (`taznode_help`, `taznode_refuses_without_pin`) unchanged: 54 CTest cases in total.

---

## Phase 5 — Split `tools/taznode/` (code changes, last phase)

Split `tools/taznode/main.cpp` (currently about 1,790 lines):

| New file | Contents |
|---|---|
| `tools/taznode/main.cpp` | argument parsing entry, mode dispatch, exit codes only |
| `tools/taznode/options.hpp/.cpp` | `kUsage`, `Options` struct, all `--*` parsing/validation |
| `tools/taznode/keyfile.hpp/.cpp` | `write_new_key_file`, `read_key_file`, `is_hex`, `from_hex`, `parse_address`, `parse_amount`, `sign_transaction` |
| `tools/taznode/commands/sign.cpp` | `--sign-transfer`, `--sign-asset-transfer` |
| `tools/taznode/commands/init.cpp` | `--init-genesis`, `--producers`, `--slot-seconds`, `--validators` |
| `tools/taznode/commands/produce.cpp` | `--transfer`, `--register-asset`, `--transfer-asset`, `--produce-every` loop |
| `tools/taznode/commands/peer.cpp` | `--peer`, `--listen`, `--listen-on`, sync loop, TLS client |
| `tools/taznode/commands/serve.cpp` | `--serve`, `--max-peers`, `--serve-timeout`, allowlist, rate limits, TX relay |
| `tools/taznode/commands/consensus.cpp` | `--consensus-peer`, `ConsensusRuntime` wiring |
| `tools/taznode/commands/api.cpp` | `--api`, `--api-allow-origin`, `ApiServer` lifecycle |

This split changes code inside the file, so it should be its own commit, separate from the
pure file moves.

---

## Verification checklist after each phase

1. `cmake -S . -B build && cmake --build build --parallel` — Release build and sanitizer build.
2. `ctest --test-dir build --output-on-failure` — all 54 tests pass.
3. `node explorer/check_demos.js` — the three demo chains and generated chains pass.
4. `python3 brand/check.py`, `python3 site/check.py`, `python3 docs-site/check.py` — pass.
5. `python3 explorer/build.py` then `git diff --exit-code -- explorer/index.html` — clean.
6. Configure with `-DTAZ_BUILD_FUZZERS=ON` (clang) and check both fuzzer targets compile.
7. `python3 docs-site/build.py` then `git diff --exit-code -- docs-site` — clean.

## Final delete / merge list

**Delete completely:**

- `include/taz/json_io.hpp`
- all 10 files in `explorer/fonts/`
- `explorer/testnet.html` (superseded by docs/TESTNET.md; archive it if the old text is wanted)
- root `OPEN-DECISIONS.md` (only after merging it into `docs/OPEN-DECISIONS.md`)

**Emptied by moves:** all root design/guardian/status `.md` files and both old `.txt`
files, `explorer/demo_*.json`, `src/main.cpp`, `src/export_demo.cpp`,
`tests/gen_veto_demo.cpp`, and all `include/taz/*`, `src/*`, `tests/*` files listed in
phases 3 and 4.
