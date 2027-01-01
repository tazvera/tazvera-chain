# Site architecture

Read this before changing the site.

## Folders
| Place | What lives there |
|---|---|
| `brand/` | The only source of logo, fonts, colours, spacing. Used by site, docs-site and explorer. |
| `brand/fonts/` | Font files and their licences. `brand/build.py` copies them to the products. Never edit the copies. |
| `site/` | Pages of tazvera.com. |
| `site/icons/` | Icons (SVG) and their licence. `build.py` puts them inside the page. |
| `site/legal/` | Text of the legal pages. |

## Adding a page
1. Add it to `site/sitemap.json` (title in English and Hindi, status).
2. Let `site/build.py` produce it. Do not hand-edit generated HTML.
3. `site/check.py` must pass. Commit the generated files too: CI fails if they differ.

## Rules
- File names: lowercase with hyphens.
- Colours: #0E3B2E, #4CF27E, white; #F06D0D only for highlights. Values live in `brand/tokens/colors.json`.
- Fonts: General Sans (text, buttons), Clash Display (big headings), IBM Plex Mono (addresses, hashes, amounts),
  Mukta (Hindi), Britney (the wordmark only). All served from our own folder.
- Icons: Material Symbols only (see `icons/README.md`).
- Pages request nothing from outside servers.

## Changing fonts
Edit `brand/tokens/type.json`, then run `python3 brand/build.py`, then the site, docs-site and explorer builds.

## Phone icons
`brand/build.py` exports them from the logo into `site/`; `site/site.webmanifest` lists them.
