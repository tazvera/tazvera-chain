# Tazvera Chain — architecture, part 19 of 100: the brand system

This is the nineteenth of 100 short documents that describe the whole system: what each part
does, what it may depend on, and where it lives. It describes what the code does today, not a
plan. Part 18 covered the sites that consume this folder. This part is the room called "the
brand system": `brand/`, the one place that owns the logo, the fonts, the colours, the card
rules and the icons — and the check that keeps every product honest about it.

## One folder, one rule

The rule is stated in part 1 and enforced in code: **a product may not hold its own copy.**
Logo, colours, fonts, icons and the tile renderings live here; `site/`, `docs-site/` and
`explorer/` import `brand/lib.py` and copy files out at build time. `brand/check.py` (64
lines) is the enforcement: it re-derives what each product should hold and compares bytes.

## Files

| File | Size | What it is |
|---|---|---|
| `brand/lib.py` | 74 lines | the API every product imports: tokens, logo, tiles, fonts, cards, sync |
| `brand/check.py` | 64 lines | the enforcement described below |
| `brand/build.py` | 1 132 bytes | regenerates derived artifacts |
| `brand/README.md` | — | how to use the folder |
| `brand/tokens/colors.json` | 855 bytes | the colour tokens, including the per-product themes (`site`, `explorer-logo-light`, `explorer-logo-dark`, …) |
| `brand/tokens/type.json` | 2 028 bytes | the font families (css stacks, weights, the file lists) |
| `brand/tokens/space.json` | 205 bytes | spacing tokens |
| `brand/logo/mark.svg` | 667 bytes | the Tazvara mark (the only copy of its paths) |
| `brand/logo/sizes.json` | 1 843 bytes | every PNG size a product needs, with margin and safe-circle rules |
| `brand/logo/tiles.json` | 399 bytes | the per-product tile definitions |
| `brand/fonts/` | — | the woff2 files and their licences (see below) |
| `site/icons/` | — | Material Symbols (part 4's rule lives here too) |

## The lib.py API

| Function | What it gives |
|---|---|
| `COLORS`, `TYPE`, `SPACE` | the three token files, loaded once from `brand/tokens/` |
| `vars_css(theme)` | the CSS custom properties for one theme (`--name:value;…`) |
| `stack(name)`, `font_vars()` | the font-family stacks and the `--mono/--sans/--brand/--display` variables |
| `font_faces(prefix)` / `font_files()` | the `@font-face` rules and the exact set of font files that must ship |
| `mark_paths()` / `mark_svg(cls, fill)` | the logo paths read from `brand/logo/mark.svg`, and the mark as an SVG element |
| `SIZES`, `tile_svg(product, safe)` | the size table and the per-product tile SVG (mark on background) |
| `export_size(dest, product, name)` | one PNG at exactly the size its place needs |
| `sync(dest, product, fonts, icons)` | copy the fonts/icons a product needs |
| `card_css()` / `validate_card(kind, **fields)` | the card rules, as code that either passes or asserts |

## Fonts

`brand/fonts/` holds the woff2 files with their licences, and `type.json` names the families
and their files:

| Family | Files | Licence |
|---|---|---|
| General Sans | Regular, Medium, SemiBold, Bold | `GeneralSans-ITF-FFL.txt` |
| Clash Display | SemiBold, Bold | `ClashDisplay-ITF-FFL.txt` |
| IBM Plex Mono | Regular | `IBMPlexMono-OFL.txt` |
| Noto Sans Devanagari | Regular (Devanagari subset) | `NotoSansDevanagari-OFL.txt` |
| Britney | Bold (the wordmark) | `Britney-ITF-FFL.txt` |

The explorer's stack rule (part 16: Hindi in every stack) and the site's font gate (agreed
families only, licences present) both read this table — the families above are the whole
allowlist. Mukta's files remain from the pre-Noto era; the products no longer load them.

## What the check enforces

`brand/check.py` re-derives every product's brand artifacts and compares bytes:

- **Tiles are exact.** Each product's tile PNG folder must contain bytes identical to
  `lib.tile_svg(product, safe)` rendered at the registered size; each product's `logo.svg`
  must equal `lib.tile_svg(prod or "explorer")`.
- **Fonts are exact.** A product's `fonts/` folder must hold exactly `lib.font_files()` —
  no missing file, no extra file — and each file must be byte-identical to `brand/fonts/`.
- **No hand-rolled branding.** A product's builder must `import lib`; a product page may not
  declare its own font faces (a local font URL in a product page is refused), may not repeat
  the brand colour values (`bg`, `orange` of the site theme), and may not embed the logo path
  (the first 40 characters of each mark path are searched in the product sources).
- **Icons are rendered, then measured.** Every size in `SIZES["sizes"]` is exported through
  `rsvg-convert` and measured with PIL: exact pixel size, a visible background margin of at
  least 12 % on all four sides (except the 400 px master), and — where the size spec says
  `crop` — the mark must stay inside Android's safe circle (at most 4 px outside the 0.4 n
  radius). The committed PNGs in `site/` and `docs-site/` must match their registered sizes.
- **Card rules are code.** `validate_card("link", …)` must accept a real link card and refuse
  an oversized note or a stat without a source; the check fails if the rule is not enforced.

## Tests

`brand/check.py` is the test. It runs in CI next to the site and docs-site checks (part 18),
and on a developer machine it needs one external tool: `rsvg-convert` (librsvg) for the PNG
export step. Everything before that step — the token, tile, font, logo-path and card
comparisons — is pure Python and Pillow.

## Boundaries and observations

- **The raster step is the one external dependency.** `lib.export_size()` shells out to
  `rsvg-convert -w N -h N in.svg -o out.png`; a machine without librsvg fails exactly there,
  after all the byte comparisons have passed. CI renders on Linux.
- **Byte equality is strict.** A product that re-exports a tile with a different tool fails
  the byte comparison even if the pixels match; the renderer is part of the contract.
- **The theme values are data, not code.** A product's light/dark palettes come from
  `colors.json` themes; the contrast rules (part 18's check and the explorer's own, part 16)
  judge what the tokens produce.
- **The mark has exactly one home.** `brand/logo/mark.svg` holds the paths;
  `lib.mark_paths()` reads it; a product embedding those paths in its own source fails the
  copy check.

The file sizes, API surface, font table and enforcement list above are taken from `brand/`
at this commit: `brand/lib.py`, `brand/check.py`, the three token files, `brand/logo/*`,
`brand/fonts/*` and `site/icons/`. Anything not exercised by `brand/check.py` is marked not
verified rather than assumed.
