# Tazvera Chain — architecture, part 23 of 100: the test suite

This is the twenty-third of 100 short documents that describe the whole system: what each part
does, what it may depend on, and where it lives. It describes what the code does today, not a
plan. Parts 2–22 named the tests that pin each rule; this part is the room called "the test
suite": the `tests/` folder itself — what is in it, how it is built and run, and what CI does
with it.

## The shape of the suite

`tests/` holds 56 C++ files (55 of them registered tests, plus one generator tool). There is
no test framework dependency: the files are plain executables registered with CTest, built
from the root `CMakeLists.txt`. Every rule in `src/` and `include/taz/` has at least one file
whose name says what it pins.

## The files, grouped the way part 1 groups the core

| Group | Files |
|---|---|
| Chain rules | `test_core.cpp`, `test_chain_genesis_validators.cpp`, `test_chain_finality.cpp`, `test_chain_p4_simulation.cpp`, `test_fork.cpp`, `test_bigblock.cpp` |
| Transactions, state, recovery, assets | `test_recovery.cpp`, `test_recovery_assets.cpp`, `test_asset_registry.cpp`, `test_asset_transfer.cpp`, `test_safety.cpp`, `test_security82.cpp`, `test_hardening91.cpp` |
| Consensus | `test_consensus_runtime.cpp`, `test_consensus_vote.cpp`, `test_consensus_certificate.cpp`, `test_consensus_certificate_wire.cpp`, `test_consensus_safety.cpp`, `test_consensus_validator_set.cpp`, `test_consensus_validator_set_atomicity.cpp`, `test_consensus_gossip.cpp` |
| Network, handshake, limits, TLS | `test_net.cpp`, `test_transport.cpp`, `test_hello.cpp`, `test_auth.cpp`, `test_peer_limits.cpp`, `test_listen_on.cpp`, `test_connect_to.cpp`, `test_tls.cpp`, `test_tls_transport.cpp` |
| Persistence, export | `test_persist.cpp`, `test_startup.cpp`, `test_export.cpp` |
| Mempool, relay, producer | `test_mempool.cpp`, `test_tx_relay.cpp`, `test_producer.cpp`, `test_producer_slots.cpp` |
| The API | `test_api.cpp`, `test_api_chain_info.cpp`, `test_api_pending.cpp`, `test_api_post_tx.cpp`, `test_api_rpc.cpp` |
| The node (real processes) | `test_node_binary.cpp`, `test_node_numeric_args.cpp`, `test_node_key_file.cpp`, `test_node_init_producers.cpp`, `test_node_init_validators.cpp`, `test_node_producer_slots.cpp`, `test_node_produce_every.cpp`, `test_node_consensus.cpp`, `test_node_connect_to.cpp`, `test_node_listen_on.cpp`, `test_node_serve_api_tx.cpp`, `test_node_rwa.cpp`, `test_node_tls.cpp` |
| Generator (not a test) | `gen_veto_demo.cpp` — writes the veto demo chains the veto tests and run books use |

Two kinds of test live side by side. **In-process tests** call the library directly and are
fast. **Node tests** start real `taznode` processes, connect them over sockets and assert on
the wire behaviour — slower, and exactly why CI gives CTest a 120-second timeout per test
(`ctest --test-dir build --output-on-failure --timeout 120`).

## How CI runs it

Three workflows in `.github/workflows/`:

| Workflow | What it does |
|---|---|
| `ci.yml` | builds, runs `ctest` with the 120 s timeout, then an ASan + UBSan build (`build-san`, `TAZVERA_SANITIZED`-style configuration with `g++-16`) and runs CTest again under the sanitizers |
| `fuzz.yml` | builds the libFuzzer targets with clang (`TAZ_BUILD_FUZZERS`, off by default in normal builds) and runs the deterministic fuzz corpus |
| `windows.yml` | the Windows build, so platform-specific persistence and networking behaviour (parts 12 and 11) is tested where it differs |

The fuzz targets are covered by their own part (24); what matters here is the build switch:
`TAZ_BUILD_FUZZERS` defaults to OFF, and `TAZVERA_SANITIZED` reduces the deterministic fuzz
workload when the suite runs under sanitizers, because sanitizer instrumentation makes each
fuzz case substantially slower — the trade-off is written down in the `CMakeLists.txt`.

## What the suite proves, in one paragraph

The four validators of a protocol-4 chain can be started as real processes, run the consensus
loop to a commit certificate, persist the safety record before anything is signed, recover
from a restart without double-signing, refuse a wrong genesis pin, refuse a malformed
transaction at `POST /tx`, relay transactions under the gossip rules, survive a lost fork via
`resubmit()`, and serve the explorer's demo chains — every step asserted by a named file a
developer can run with `ctest -R <name>`.

## Boundaries and observations

- **No external framework.** Assertions are hand-rolled per file; there is no GTest/Catch
  dependency to update, and no test registry beyond CTest.
- **The count moves with the code.** Part 1 says "56 files" and "55 tests"; those numbers are
  re-counted at this commit and are correct today — a new rule lands in the same pull request
  as its test file, per part 1's rule.
- **The node tests are the slow half.** They spawn processes and sleep on real timers
  (consensus timeouts, producer slots); CI's per-test timeout exists because of them.
- **Sanitizer coverage mirrors the normal suite.** The sanitizer run executes the same CTest
  list on a `TAZVERA_SANITIZED` build; there is no separate sanitizer-only test set.
- **`gen_veto_demo.cpp` is a tool, not a test.** It sits in `tests/` because it is built with
  the same flags; it writes demo chains and asserts nothing.

The file list, workflow steps, CMake options and CI commands above are taken from `tests/`,
the root `CMakeLists.txt` and `.github/workflows/` at this commit. Anything not exercised by
the named files is marked not verified rather than assumed.
