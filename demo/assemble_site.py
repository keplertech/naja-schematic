#!/usr/bin/env python3
"""Assemble the live demo's static site.

    python3 demo/assemble_site.py BUILD_DIR SITE_DIR

BUILD_DIR is a WASM build of the viewer with naja linked in
(-DNAJA_SCHEMATIC_WASM_NAJA=ON, see the top README); SITE_DIR is created or
replaced. The site is the landing page (index.html), the viewer page
(viewer.html: the build's page, with demo.js run before the viewer's script
to name the design to load, and tour.js, its guided tour), the README's
demo video (demo.gif, shown on the landing page) and the designs (each a compressed netlist or
a directory of RTL), with their notices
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
    page = page.replace(scripts[0], '<script src="demo.js"></script>\n    '
                        '<script src="tour.js"></script>\n    ' + scripts[0])
    page = re.sub(r"<title>.*?</title>", "<title>naja-schematic</title>", page, count=1)

    if site_dir.exists():
        shutil.rmtree(site_dir)
    (site_dir / "designs").mkdir(parents=True)
    (site_dir / "viewer.html").write_text(page, encoding="utf-8")
    for name in ("naja-schematic.js", "naja-schematic.wasm"):
        shutil.copy2(build_dir / name, site_dir / name)
    for name in ("index.html", "demo.js", "tour.js"):
        shutil.copy2(DEMO / name, site_dir / name)
    shutil.copy2(ROOT / "docs" / "demo.gif", site_dir / "demo.gif")
    # A design is one compressed file, or a directory of RTL.
    designs = sorted((DEMO / "designs").glob("*.gz")) + sorted(
        path for path in (DEMO / "designs").iterdir() if path.is_dir())
    for path in designs:
        if path.is_dir():
            shutil.copytree(path, site_dir / "designs" / path.name)
        else:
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
    text. A directory's files are listed by license, as its annotations
    group them; its own NOTICE or LICENSE file, if any, is served with it."""
    by_path = annotations()
    lines = [
        "The designs served here, their copyright holders and licenses.",
        "The license texts are in LICENSES/.",
        "",
    ]
    licenses = set()
    for design in designs:
        files = sorted(p for p in design.rglob("*") if p.is_file()) if design.is_dir() else [design]
        groups: dict[int, list[Path]] = {}
        for path in files:
            key = path.relative_to(ROOT).as_posix()
            if key not in by_path:
                raise SystemExit(f"REUSE.toml has no annotation for {key}")
            groups.setdefault(id(by_path[key]), []).append(path)
        for paths in groups.values():
            annotation = by_path[paths[0].relative_to(ROOT).as_posix()]
            holders = annotation["SPDX-FileCopyrightText"]
            holders = [holders] if isinstance(holders, str) else holders
            expression = annotation["SPDX-License-Identifier"]
            licenses.update(re.findall(r"[A-Za-z0-9.+-]+", expression.replace("(", " ").replace(")", " ")))
            if design.is_dir():
                lines.append(f"{design.name}/: {len(paths)} file{'s' if len(paths) > 1 else ''}")
                lines += [f"  {path.relative_to(design).as_posix()}" for path in paths]
            else:
                lines.append(design.name)
            lines += [f"  Copyright (c) {holder}" for holder in holders]
            lines += [f"  License: {expression}", ""]
        for own in ("NOTICE", "LICENSE"):
            if design.is_dir() and (design / own).is_file():
                lines += [f"{design.name}/{own}: the project's own {own.lower()}.", ""]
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
