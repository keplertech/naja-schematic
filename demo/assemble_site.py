#!/usr/bin/env python3
"""Assemble the live demo's static site.

    python3 demo/assemble_site.py BUILD_DIR SITE_DIR

BUILD_DIR is a WASM build of the viewer with naja linked in
(-DNAJA_SCHEMATIC_WASM_NAJA=ON, see the top README); SITE_DIR is created or
replaced. The site is the landing page (index.html), the viewer page
(viewer.html: the build's page, with demo.js run before the viewer's script
to name the design to load) and the designs, with their notices
(designs/NOTICE.txt, written from REUSE.toml, and the license texts it
names, in designs/LICENSES/). Serve it over HTTP, e.g.
`python3 -m http.server -d SITE_DIR`: the viewer fetches the design files.
"""

import re
import shutil
import sys
import tomllib
from pathlib import Path

DEMO = Path(__file__).resolve().parent
ROOT = DEMO.parent
# The build's page may be minified: attribute values unquoted.
VIEWER_SCRIPT = re.compile(r"""<script[^>]*\bsrc=["']?naja-schematic\.js["']?[^>]*></script>""")


def assemble_site(build_dir: Path, site_dir: Path) -> None:
    page = (build_dir / "naja-schematic.html").read_text(encoding="utf-8")
    scripts = VIEWER_SCRIPT.findall(page)
    if len(scripts) != 1:
        raise SystemExit(
            f"{build_dir / 'naja-schematic.html'}: expected one naja-schematic.js "
            f"script tag, found {len(scripts)}")
    page = page.replace(scripts[0], '<script src="demo.js"></script>\n    ' + scripts[0])
    page = re.sub(r"<title>.*?</title>", "<title>naja-schematic</title>", page, count=1)

    if site_dir.exists():
        shutil.rmtree(site_dir)
    (site_dir / "designs").mkdir(parents=True)
    (site_dir / "viewer.html").write_text(page, encoding="utf-8")
    for name in ("naja-schematic.js", "naja-schematic.wasm"):
        shutil.copy2(build_dir / name, site_dir / name)
    for name in ("index.html", "demo.js"):
        shutil.copy2(DEMO / name, site_dir / name)
    designs = sorted((DEMO / "designs").glob("*.gz"))
    for path in designs:
        shutil.copy2(path, site_dir / "designs" / path.name)
    write_notices(designs, site_dir / "designs")


def annotations() -> dict[str, dict]:
    """REUSE.toml's annotation of each file it lists, by repository path."""
    with open(ROOT / "REUSE.toml", "rb") as file:
        reuse = tomllib.load(file)
    by_path = {}
    for annotation in reuse.get("annotations", []):
        paths = annotation["path"]
        for path in [paths] if isinstance(paths, str) else paths:
            by_path[path] = annotation
    return by_path


def write_notices(designs: list[Path], out_dir: Path) -> None:
    """The designs' copyright notices and license texts, as REUSE.toml says.

    The site redistributes the designs, so it carries what their licenses
    ask a redistribution to keep: each copyright notice and the license
    text."""
    by_path = annotations()
    lines = [
        "The designs served here, their copyright holders and licenses.",
        "The license texts are in LICENSES/.",
        "",
    ]
    licenses = set()
    for path in designs:
        key = path.relative_to(ROOT).as_posix()
        if key not in by_path:
            raise SystemExit(f"REUSE.toml has no annotation for {key}")
        annotation = by_path[key]
        holders = annotation["SPDX-FileCopyrightText"]
        holders = [holders] if isinstance(holders, str) else holders
        expression = annotation["SPDX-License-Identifier"]
        licenses.update(re.findall(r"[A-Za-z0-9.+-]+", expression.replace("(", " ").replace(")", " ")))
        lines.append(path.name)
        lines += [f"  Copyright (c) {holder}" for holder in holders]
        lines += [f"  License: {expression}", ""]
    licenses -= {"AND", "OR", "WITH"}
    (out_dir / "LICENSES").mkdir()
    for name in sorted(licenses):
        shutil.copy2(ROOT / "LICENSES" / f"{name}.txt", out_dir / "LICENSES" / f"{name}.txt")
    (out_dir / "NOTICE.txt").write_text("\n".join(lines), encoding="utf-8")


def main(argv: list[str]) -> int:
    if len(argv) != 3:
        print(__doc__.strip(), file=sys.stderr)
        return 2
    assemble_site(Path(argv[1]), Path(argv[2]))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
