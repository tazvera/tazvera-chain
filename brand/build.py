#!/usr/bin/env python3
"""Write the shared brand files into every product folder: fonts, licences, logo tiles, favicons.
Usage: python3 brand/build.py     (then rebuild a product with its own build.py)"""
import pathlib, sys
sys.path.insert(0, str(pathlib.Path(__file__).parent))
import lib
root = pathlib.Path(__file__).parent.parent
lib.sync(root / "site", "chain")
lib.sync(root / "docs-site", "docs")
(root / "explorer" / "logo.svg").write_text(lib.tile_svg("explorer"))
print("brand files written to site/, docs-site/, explorer/")
