#!/usr/bin/env python3
"""Assemble explorer/index.html (standalone) from page.src.html and script.src.js's chains.
Usage: python3 build.py            -> uses demo_chain.json, demo_safety_chain.json, demo_recovery_chain.json
       python3 build.py a.json b.json c.json -> plain, safety and recovery demos"""
import json, sys, pathlib, urllib.parse
here = pathlib.Path(__file__).parent
sys.path.insert(0, str(here.parent / "brand"))
import lib
def load(name):
    data = json.dumps(json.loads((here / name).read_text()), separators=(",", ":"))
    return data.replace("</", "<\\/")
a = sys.argv[1] if len(sys.argv) > 1 else "demo_chain.json"
b = sys.argv[2] if len(sys.argv) > 2 else "demo_safety_chain.json"
c = sys.argv[3] if len(sys.argv) > 3 else "demo_recovery_chain.json"
page = (here / "page.src.html").read_text(encoding="utf-8").replace("__DEMO_JSON__", load(a)).replace("__DEMO_SAFETY_JSON__", load(b)).replace("__DEMO_RECOVERY_JSON__", load(c))
script = (here / "script.src.js").read_text(encoding="utf-8").replace("</", "<\\/")
page = page.replace("__SCRIPT_JS__", script).replace("__LOGO_MARK__", lib.mark_svg("mark", "currentColor")).replace("__LOGO_LIGHT__", lib.COLORS["themes"]["explorer-logo-light"]["logo"]).replace("__LOGO_DARK__", lib.COLORS["themes"]["explorer-logo-dark"]["logo"])
ICON = urllib.parse.quote(lib.tile_svg('explorer', lib.SIZES['sizes']['favicon-32']['safe']).replace('\n', '').replace('  ', ''), safe="/:=,' ")
head = '<!doctype html>\n<html lang="en">\n<head>\n<meta charset="utf-8">\n<meta name="viewport" content="width=device-width, initial-scale=1, viewport-fit=cover">\n<link rel="icon" href="data:image/svg+xml,' + ICON + '">\n</head>\n<body>\n'
(here / "index.html").write_text(head + page + "\n</body>\n</html>\n", encoding="utf-8")
print("wrote", here / "index.html")
