# brand/ — the one place for logo, fonts, colours, cards

Change something here, rebuild, and every product follows (chain site, docs, explorer; later the wallet).

| What | File | Used by |
|---|---|---|
| Logo mark (3 paths) | `logo/mark.svg` | all headers |
| Icon tiles (size, colours per product) | `logo/tiles.json` | `logo.svg`, `favicon.svg`, `apple-touch-icon.png` |
| Fonts + licences | `fonts/`, `tokens/type.json` | all products (copied into each product's own `fonts/`) |
| Colours | `tokens/colors.json` | `site` (dark), `docs` (light/dark), explorer logo |
| Spacing, radii | `tokens/space.json` | cards, menu |
| Card types (link, feature, stat, code, promo) | `components/cards.json` | menu panels and sections |
| Menu rules (open, close, widths, mobile) | `components/menu.json` | `site/` |

To change: edit a file here, then

    python3 brand/build.py        # copies fonts and writes logo/favicon/touch icon into each product
    python3 site/build.py
    python3 docs-site/build.py
    python3 explorer/build.py
    python3 brand/check.py        # fails if a product holds its own copy

CI runs `brand/check.py` and checks that generated files are up to date. Menu content (what each item says) lives in `site/sitemap.json`, not here.
