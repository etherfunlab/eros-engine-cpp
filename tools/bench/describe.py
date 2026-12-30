#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Describes an executable for measure.py, with its sizes.

    python3 tools/bench/describe.py image <name> <image> <directory> <texts>
    python3 tools/bench/describe.py file <name> <executable> <directory> <texts>

where <texts> is `--source <text> --build <text>`: where the executable came from and how it was
built, for the report. Writes `<directory>/<name>.json`.

From an image it copies the root filesystem to `<directory>/<name>` and starts the executable with
the dynamic loader and the libraries found there: it runs as in its container, with its own C
library, but as a plain process, so that no container is timed or counted. Needs Docker.
"""

import argparse
import gzip
import json
import shutil
import subprocess
import sys
from pathlib import Path


def output(*command: str) -> str:
    return subprocess.run(command, capture_output=True, text=True, check=True).stdout.strip()


class Counter:
    """A file that only counts what is written to it."""

    def __init__(self) -> None:
        self.bytes = 0

    def write(self, data: bytes) -> int:
        self.bytes += len(data)
        return len(data)

    def flush(self) -> None:
        pass


def packed(tar: Path) -> int:
    """The bytes of `tar` after gzip, at the level registries are sent layers with by default."""
    counter = Counter()
    with (
        tar.open("rb") as source,
        gzip.GzipFile(fileobj=counter, mode="wb", compresslevel=6) as out,
    ):
        shutil.copyfileobj(source, out, 1 << 20)
    return counter.bytes


def stripped(executable: Path, scratch: Path) -> int:
    subprocess.run(["strip", "-o", str(scratch), str(executable)], check=True)
    size = scratch.stat().st_size
    scratch.unlink()
    return size


def from_image(name: str, image: str, directory: Path) -> dict:
    root, tar = directory / name, directory / f"{name}.tar"
    root.mkdir()
    container = output("docker", "create", image)
    try:
        subprocess.run(["docker", "export", "-o", str(tar), container], check=True)
    finally:
        output("docker", "rm", container)
    # What the executable may load; device files and such could not be made without privileges.
    subprocess.run(["tar", "-xf", str(tar), "-C", str(root), "usr"], check=True)
    sizes = {"image_bytes": tar.stat().st_size, "image_gzip_bytes": packed(tar)}
    tar.unlink()
    [entry] = json.loads(
        output("docker", "image", "inspect", "-f", "{{json .Config.Entrypoint}}", image)
    )
    executable = root / entry.lstrip("/")
    [loader] = root.glob("usr/lib/*-linux-gnu/ld-linux-*.so.*")
    command = [str(loader), "--library-path", str(loader.parent), str(executable)]
    return {"command": command, "executable": executable} | sizes


def main() -> int:
    parser = argparse.ArgumentParser(description="Describes an executable for measure.py.")
    parser.add_argument("kind", choices=("image", "file"))
    parser.add_argument("name")
    parser.add_argument("what")
    parser.add_argument("directory", type=Path)
    parser.add_argument("--source", required=True)
    parser.add_argument("--build", required=True)
    args = parser.parse_args()
    directory = args.directory.resolve()
    directory.mkdir(parents=True, exist_ok=True)
    if args.kind == "image":
        described = from_image(args.name, args.what, directory)
    else:
        executable = Path(args.what).resolve()
        described = {"command": [str(executable)], "executable": executable}
    executable = described.pop("executable")
    described |= {
        "name": args.name,
        "source": args.source,
        "build": args.build,
        "executable_bytes": executable.stat().st_size,
        "stripped_bytes": stripped(executable, directory / f"{args.name}.stripped"),
    }
    (directory / f"{args.name}.json").write_text(json.dumps(described, indent=1), "utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main())
