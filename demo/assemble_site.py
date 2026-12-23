#!/usr/bin/env python3
"""Assemble the live demo's static site.

    python3 demo/assemble_site.py [--cache DIR] BUILD_DIR SITE_DIR

BUILD_DIR is a WASM build of the viewer with naja linked in
(-DNAJA_SCHEMATIC_WASM_NAJA=ON, see the top README); SITE_DIR is created or
replaced. The site is the landing page (index.html), the viewer page
(viewer.html: the build's page, with demo.js run before the viewer's script
to name the design to load, and tour.js, its guided tour), the README's
demo video (demo.gif, shown on the landing page) and the designs, with
their notices (designs/NOTICE.txt and the license texts it names, in
designs/LICENSES/). Serve it over HTTP, e.g.
`python3 -m http.server -d SITE_DIR`: the viewer fetches the design files.

A design is a compressed netlist kept in demo/designs/ (its notice from
REUSE.toml), or RTL fetched from its upstream repository at the commit
demo/designs.toml pins, each file checked against its SHA-256 there (its
notice from that file), plus any file of ours in demo/designs/<name>/
(e.g. a file list). Fetched files are kept in the cache directory, by
hash, if one is given: a build then needs the network only when
designs.toml changes. The waveform viewer (waves/surfer/) is fetched the
same way: it's in the site, never in this repository.
"""

import argparse
import concurrent.futures
import hashlib
import re
import shutil
import sys
import tomllib
import urllib.request
from pathlib import Path

DEMO = Path(__file__).resolve().parent
ROOT = DEMO.parent
# The build's page may be minified: attribute values unquoted.
VIEWER_SCRIPT = re.compile(r"""<script[^>]*\bsrc=["']?naja-schematic\.js["']?[^>]*></script>""")


def assemble_site(build_dir: Path, site_dir: Path, cache: Path | None) -> None:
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
    designs_dir = site_dir / "designs"
    designs_dir.mkdir(parents=True)
    (site_dir / "viewer.html").write_text(page, encoding="utf-8")
    for name in ("naja-schematic.js", "naja-schematic.wasm"):
        shutil.copy2(build_dir / name, site_dir / name)
    for name in ("index.html", "demo.js", "tour.js"):
        shutil.copy2(DEMO / name, site_dir / name)
    shutil.copy2(ROOT / "docs" / "demo.gif", site_dir / "demo.gif")
    shutil.copytree(DEMO / "waves", site_dir / "waves")
    (site_dir / "waves" / "surfer").mkdir()
    surfer = manifest()["surfer"]
    for path, digest in surfer["files"].items():
        (site_dir / "waves" / "surfer" / Path(path).name).write_bytes(
            fetch(raw_url(surfer, path), digest, cache))

    # Each design's notice: (name, is a directory, [(files, holders, license)]).
    notices = []
    by_path = annotations()
    for path in sorted((DEMO / "designs").glob("*.gz")):
        shutil.copy2(path, designs_dir / path.name)
        notices.append((path.name, False, [([path.name], *reuse_notice(by_path, path))]))
    fetched = {design["name"]: design for design in fetched_designs()}
    # The landing page links each fetched design's source at its commit.
    demo_js = (DEMO / "demo.js").read_text(encoding="utf-8")
    for design in fetched.values():
        tree = f"{design['repository']}/tree/{design['commit']}"
        if tree not in demo_js:
            raise SystemExit(f"demo.js: {design['name']}'s source should link to {tree}, "
                             "the commit designs.toml pins")
    own_dirs = {path.name for path in (DEMO / "designs").iterdir() if path.is_dir()}
    for name in sorted(own_dirs | set(fetched)):
        groups = []
        if name in fetched:
            groups += fetch_design(fetched[name], designs_dir / name, cache)
        if name in own_dirs:
            # Our own files for this design (a file list), as REUSE.toml says.
            own: dict[int, list] = {}
            for path in sorted(p for p in (DEMO / "designs" / name).rglob("*") if p.is_file()):
                target = designs_dir / name / path.relative_to(DEMO / "designs" / name)
                target.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(path, target)
                holders, expression = reuse_notice(by_path, path)
                key = id(by_path[repo_path(path)])
                own.setdefault(key, [[], holders, expression])[0].append(
                    path.relative_to(DEMO / "designs" / name).as_posix())
            groups += [tuple(group) for group in own.values()]
        notices.append((name, True, groups))
    write_notices(notices, designs_dir, cache)
    (site_dir / "waves" / "surfer" / "NOTICE.txt").write_text(
        f"Surfer {surfer['version']}, a waveform viewer (surfer.js, surfer_bg.wasm), unmodified.\n"
        "Copyright (c) the Surfer project's contributors. License: EUPL-1.2\n"
        f"(LICENSE.txt). Source: {surfer['source']}\n", encoding="utf-8")
    eupl = "text/EUPL-1.2.txt"
    texts = manifest()["licenses"]
    (site_dir / "waves" / "surfer" / "LICENSE.txt").write_bytes(
        fetch(raw_url(texts, eupl), texts["files"][eupl], cache))


def manifest() -> dict:
    with open(DEMO / "designs.toml", "rb") as file:
        return tomllib.load(file)


def fetched_designs() -> list[dict]:
    return manifest().get("designs", [])


def raw_url(design: dict, path: str) -> str:
    repository = design["repository"].removeprefix("https://github.com/").removesuffix(".git")
    return f"https://raw.githubusercontent.com/{repository}/{design['commit']}/{path}"


def fetch_design(design: dict, out_dir: Path, cache: Path | None) -> list[tuple]:
    """Write every file designs.toml lists for this design under out_dir,
    each checked against its SHA-256; return its notice groups."""
    files = {path: digest for group in design["groups"] for path, digest in group["files"].items()}
    with concurrent.futures.ThreadPoolExecutor(max_workers=16) as pool:
        contents = pool.map(lambda item: fetch(raw_url(design, item[0]), item[1], cache),
                            files.items())
        for path, data in zip(files, contents):
            target = out_dir / path
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(data)
    return [(sorted(group["files"]), group["copyright"], group["license"])
            for group in design["groups"]]


def fetch(url: str, digest: str, cache: Path | None) -> bytes:
    cached = cache / digest if cache else None
    if cached and cached.is_file():
        data = cached.read_bytes()
        if hashlib.sha256(data).hexdigest() == digest:
            return data
    for attempt in range(3):
        try:
            with urllib.request.urlopen(url, timeout=60) as response:
                data = response.read()
            break
        except OSError as error:
            if attempt == 2:
                raise SystemExit(f"Could not fetch {url}: {error}")
    actual = hashlib.sha256(data).hexdigest()
    if actual != digest:
        raise SystemExit(f"{url}: SHA-256 {actual}, designs.toml says {digest}")
    if cached:
        cache.mkdir(parents=True, exist_ok=True)
        cached.write_bytes(data)
    return data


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


def repo_path(path: Path) -> str:
    return path.relative_to(ROOT).as_posix()


def reuse_notice(by_path: dict[str, dict], path: Path) -> tuple[list[str], str]:
    """A file's copyright holders and license expression, from REUSE.toml."""
    key = repo_path(path)
    if key not in by_path:
        raise SystemExit(f"REUSE.toml has no annotation for {key}")
    holders = by_path[key]["SPDX-FileCopyrightText"]
    return ([holders] if isinstance(holders, str) else holders,
            by_path[key]["SPDX-License-Identifier"])


def write_notices(notices: list[tuple], out_dir: Path, cache: Path | None) -> None:
    """The designs' copyright notices and license texts.

    The site redistributes the designs, so it carries what their licenses
    ask a redistribution to keep: each copyright notice and the license
    text. A directory's files are listed by license; its project's own
    NOTICE or LICENSE file, if any, is served with it. A license text is
    LICENSES/'s, else fetched as designs.toml's [licenses] pins it."""
    lines = [
        "The designs served here, their copyright holders and licenses.",
        "The license texts are in LICENSES/.",
        "",
    ]
    licenses = set()
    for name, is_dir, groups in notices:
        for files, holders, expression in groups:
            licenses.update(re.findall(r"[A-Za-z0-9.+-]+", expression.replace("(", " ").replace(")", " ")))
            if is_dir:
                lines.append(f"{name}/: {len(files)} file{'s' if len(files) > 1 else ''}")
                lines += [f"  {path}" for path in files]
            else:
                lines.append(name)
            lines += [f"  Copyright (c) {holder}" for holder in holders]
            lines += [f"  License: {expression}", ""]
        for own in ("NOTICE", "LICENSE"):
            if is_dir and (out_dir / name / own).is_file():
                lines += [f"{name}/{own}: the project's own {own.lower()}.", ""]
    licenses -= {"AND", "OR", "WITH"}
    (out_dir / "LICENSES").mkdir()
    texts = manifest().get("licenses", {})
    for name in sorted(licenses):
        target = out_dir / "LICENSES" / f"{name}.txt"
        if (ROOT / "LICENSES" / f"{name}.txt").is_file():
            shutil.copy2(ROOT / "LICENSES" / f"{name}.txt", target)
        elif f"text/{name}.txt" in texts.get("files", {}):
            path = f"text/{name}.txt"
            target.write_bytes(fetch(raw_url(texts, path), texts["files"][path], cache))
        else:
            raise SystemExit(f"No text for license {name}: add it to LICENSES/ or designs.toml")
    (out_dir / "NOTICE.txt").write_text("\n".join(lines), encoding="utf-8")


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__.strip().splitlines()[0])
    parser.add_argument("--cache", type=Path,
                        help="keep fetched design files here, by SHA-256")
    parser.add_argument("build_dir", type=Path)
    parser.add_argument("site_dir", type=Path)
    args = parser.parse_args(argv[1:])
    assemble_site(args.build_dir, args.site_dir, args.cache)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
