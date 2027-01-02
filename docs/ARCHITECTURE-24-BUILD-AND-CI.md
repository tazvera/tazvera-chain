# Tazvera Chain — architecture, part 24 of 100: the build and CI

This is the twenty-fourth of 100 short documents that describe the whole system: what each
part does, what it may depend on, and where it lives. It describes what the code does today,
not a plan. Part 23 is the test suite these workflows run; part 1 is the map this part
finishes. This part is the room called "the build and CI": the root `CMakeLists.txt` and the
three GitHub workflows that decide, on every push, whether the repository is still true.

## The build: one version, one place

The root `CMakeLists.txt` opens with a rule the whole series depends on: **the version lives
in `include/taz/types.hpp` (`CORE_VERSION`) and nowhere else.** CMake reads the header, regex-
extracts `CORE_VERSION = "…"` and fails the configure step if it is missing; the project is
then declared with that version (`project(tazvera_chain_core VERSION …)`). A test
(`taz_persist_tests`) compares it with the README title, so a drifted document fails CI
instead of surviving review.

| Build fact | Value |
|---|---|
| CMake minimum | 3.20 |
| C++ standard | C++26, required, no extensions |
| Compilers accepted | GCC ≥ 16, Clang ≥ 22, MSVC ≥ 19.50 (VS 2022 17.14) — anything older is a fatal configure error, stated per compiler |
| Required dependency | OpenSSL ≥ 3.0 (Crypto + SSL) |
| Core target | `tazcore` from `src/*.cpp` (27 files), headers in `include/taz/` |

Two options exist, both off by default: `TAZVERA_SANITIZED` (reduced deterministic fuzz
workload for sanitizer builds — instrumentation makes each fuzz case substantially slower)
and `TAZ_BUILD_FUZZERS` (the libFuzzer targets, clang and `-fsanitize=fuzzer`; the fuzz
workflow turns them on).

## The three workflows

| Workflow | Runner | What it does |
|---|---|---|
| `.github/workflows/ci.yml` ("C++ Core CI") | `ubuntu-26.04` | the main gate: build, CTest, the explorer replay, the brand check, the two site checks |
| `.github/workflows/fuzz.yml` ("Fuzz (libFuzzer)") | Linux, Clang 22 + OpenSSL headers | separate on purpose — "a fuzz run is slow and noisy"; configures `build-fuzz` with `-DTAZ_BUILD_FUZZERS=ON` and runs the fuzzers in `tests/fuzz/` (`fuzz_load_chain.cpp`, `fuzz_tx.cpp`) |
| `.github/workflows/windows.yml` | Windows (mingw-w64-ucrt-x86_64-cmake) | `cmake -S . -B build-win -G Ninja -DCMAKE_BUILD_TYPE=Release`, build, `ctest --test-dir build-win --output-on-failure --timeout 120` |

## The main gate, step by step

`ci.yml` ("C++ Core CI") runs, in order:

1. **Install dependencies / verify the C++26 compiler** — GCC 16 on `ubuntu-26.04`.
2. **Configure and build** the core and the tests.
3. **Test** — `ctest --test-dir build --output-on-failure --timeout 120` (the 55 registered
   tests of part 23).
4. **Chains the core wrote for the veto rules** — the veto demo chains are generated so the
   explorer can replay chains the C++ core wrote (parts 15 and 17).
5. **Explorer agrees with the core** — `node explorer/check_demos.js gen` (part 16): every
   honest demo verifies, every tampered demo is refused, and the static page guarantees hold.
6. **Brand folder is the single source** — `python3 brand/check.py` after ensuring Pillow and
   `rsvg-convert` are present (`which rsvg-convert >/dev/null || sudo apt-get install …`):
   tiles, fonts, logo paths and card rules are compared byte for byte (part 19).
7. **Website page is up to date** — `python3 site/check.py` (part 18).
8. **Docs site is up to date and its links resolve** — `python3 docs-site/check.py` after
   ensuring the `markdown` module (part 18).

Steps 4 and 5 are the pair that keeps the one deliberately duplicated rule (the explorer's
JavaScript mirror) honest; steps 6–8 are the three page checks of parts 18 and 19.

## What "green" means

A green CI run says, at one commit: the core builds under C++26 on GCC and Clang (and MSVC on
the Windows workflow); all 55 registered tests pass on Linux, again under ASan + UBSan, and on
Windows (MinGW); the fuzzers build and run their corpus; chains the core wrote verify in the
browser; the brand folder is byte-identical in every product; and both sites are current with
their gates green. Anything a developer claims about the system must survive that sentence.

## Boundaries and observations

- **The compiler floor is a hard floor.** GCC 16 / Clang 22 / MSVC 19.50 are configure-time
  fatals, not warnings; C++26 is the project's standard today.
- **The fuzz workflow is deliberately separate.** Its own header comment gives the reason:
  a fuzz run is slow and noisy; a red fuzz result is investigated without blocking the core
  gate.
- **`rsvg-convert` is a CI dependency.** The brand check's PNG export needs librsvg on Linux;
  the workflow installs it if absent (part 19's one external tool). On a developer Windows
  machine the same step needs a local renderer — that is a developer-environment fact, not a
  repository gap.
- **No artifacts are published by CI.** The workflows test; they do not build releases. There
  is no downloadable node binary yet, which the claims register (part 18's sources) states.
- **The Windows workflow uses MinGW, not MSVC.** The CMake floor admits MSVC 19.50, but the
  Windows CI runner configures with the mingw-w64 toolchain and Ninja.

The CMake rules, options, workflow steps, runner images and check commands above are taken
from the root `CMakeLists.txt`, `.github/workflows/ci.yml`, `.github/workflows/fuzz.yml` and
`.github/workflows/windows.yml` at this commit. Anything not exercised by these files is
marked not verified rather than assumed.
