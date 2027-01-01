#!/usr/bin/env python3
"""Write the shared brand files into every product folder: fonts, licences, logo tiles, favicons.
Usage: python3 brand/build.py     (then rebuild a product with its own build.py)"""
import pathlib, sys
sys.path.insert(0, str(pathlib.Path(__file__).parent))
import lib
root = pathlib.Path(__file__).parent.parent
if len(sys.argv) >= 3 and sys.argv[1] == "--export":
    # python3 brand/build.py --export DIR [product=chain]: write the wallet's icon set (exact sizes) into another repo
    out = pathlib.Path(sys.argv[2]); prod = sys.argv[3] if len(sys.argv) > 3 else "chain"
    (out / "logo.svg").write_text(lib.tile_svg(prod))
    for n in lib.SIZES["wallet_set"]: lib.export_size(out, prod, n)
    print("exported", lib.SIZES["wallet_set"], "to", out); sys.exit(0)
lib.sync(root / "site", "chain")
for n in ("android-192", "android-512", "maskable-512"): lib.export_size(root / "site", "chain", n)   # phone home screen (site.webmanifest)
lib.sync(root / "docs-site", "docs")
(root / "explorer" / "logo.svg").write_text(lib.tile_svg("explorer"))
print("brand files written to site/, docs-site/, explorer/")
