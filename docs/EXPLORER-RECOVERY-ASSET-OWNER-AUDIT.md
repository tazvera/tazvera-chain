# Explorer check — asset owner after recovery

## Finding (main snapshot)

The Explorer's verification model does apply recovery to its in-memory asset registry: in `explorer/script.src.js`, `beginBlock` moves each asset owned by the recovered address to the recovery target when the recovery becomes due.

However, the visible transaction card is not a current asset-registry view. For kind 6/7, `blockCard` displays transaction fields (the owner encoded in that historical transaction, recipient, and asset ID). The current Explorer UI does not render a post-recovery asset registry row that lets a user confirm the asset's current owner after recovery.

**Result: not visibly verified in the Explorer UI.** The internal simulation changes the owner, but the displayed transaction owner is historical and should not be mistaken for current ownership. Per instruction, this is a report only; no Explorer code was changed.


## Update 2026-12-19 — closed

The Explorer now has an asset registry panel (`assetRows` / `renderAssets` in `explorer/script.src.js`) that shows the CURRENT owner of every asset after transfers and recoveries. It is checked in `explorer/check_demos.js` on `asset_recovery.json`, a chain written by the C++ core (`tests/gen_veto_demo.cpp`: two assets registered, one transferred, one carried by a recovery). Two mutations were run and both fail the check: showing a stale owner, and a recovery that does not move assets.
