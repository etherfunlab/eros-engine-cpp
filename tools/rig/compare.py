#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Compares the results of two runs of the rig's driver.

    python3 tools/rig/compare.py <results> <results>

Exits 0 when the runs are alike and each met its scenarios' expectations, 1 otherwise. For every
category that differs it prints where, with both sides around the first differing character. Each
results directory gains `normalised/`, one text file per category, so that `diff -r` shows
everything at once.
"""

import collections
import dataclasses
import itertools
import json
import re
import sys
from collections.abc import Iterable
from pathlib import Path

import normalise

SHOWN = 20  # Differences printed per category; the rest are counted.
ZEROS = 8  # Differences passed over as a time that happens to end in zeros.
BEFORE, AFTER = 80, 240  # Characters of a text shown around its first difference.

# Tables whose rows upstream itself writes in no fixed order, so that their times are not compared
# across rows.
UNORDERED = {
    "engine.persona_genomes",  # `seed-personas` takes the files as the file system lists them.
    "engine.llm_generations",  # The background work of a turn asks its models at the same time.
}


@dataclasses.dataclass
class Table:
    columns: list[str]
    rows: list[list[str | None]]
    times: list[list[int | None]]  # The instant of each cell that is a time of the run.
    # For each column of times, the numbers of the rows in the order of those times.
    order: dict[str, str] = dataclasses.field(default_factory=dict)


@dataclasses.dataclass
class Run:
    """One server's results, normalised."""

    name: str
    expectations: list[dict]
    http: dict[str, str]
    commands: dict[str, str]
    frames: dict[str, list[str]]
    provider: dict[str, list[str]]
    tables: dict[str, Table]


def header_line(name: str, value: str, body_length: int, window: normalise.Window) -> str:
    if name == "date":
        value = normalise.http_date(value, window)
    elif name == "content-length" and value == str(body_length):
        value = "<body length>"  # The body itself is compared.
    return f"{name}: {value}"


def load(root: Path) -> Run:
    meta = json.loads((root / "meta.json").read_text("utf-8"))
    # Before the first segment the server migrated and seeded its database.
    windows = [("setup", (meta["began"], meta["segments"][0]["window"][0]))]
    windows += [(segment["name"], tuple(segment["window"])) for segment in meta["segments"]]
    names = normalise.Names(meta["fixed_ids"])

    http: dict[str, str] = {}
    frames: dict[str, list[str]] = {}
    for exchange in lines(root / "exchanges.jsonl"):
        step = exchange["step"]
        body = exchange["body"].encode("utf-8", "surrogateescape")

        def clean(text: str) -> str:
            return names.apply(normalise.timestamps(text, windows), step)

        text = exchange["body"]
        if exchange["request"].endswith(" /healthz"):
            text = normalise.identity(text)
        if exchange["request"].endswith(" /v2/comp/byoc/init"):
            text = normalise.byoc_issued(text)
        if ["content-type", "text/event-stream"] in exchange["headers"]:
            frames[step] = [
                clean(normalise.date_end(frame)) for frame in normalise.sse_frames(body)
            ]
            text = "<frames>"
        during = tuple(exchange["window"])
        headers = sorted(header_line(*h, len(body), during) for h in exchange["headers"])
        answer = [f"status {exchange['status']}", *headers, "", f"body: {clean(text)}"]
        if exchange["error"]:
            answer.insert(0, f"the exchange failed: {exchange['error']}")
        http[step] = "\n".join([names.apply(exchange["request"], step), *answer])

    commands: dict[str, str] = {}
    for command in lines(root / "commands.jsonl"):
        printed = [
            f"{command['command']}",
            f"exit {command['status']}",
            f"stdout: {command['stdout']}",
            f"stderr: {normalise.program(command['stderr'])}",
        ]
        text = normalise.timestamps("\n".join(printed), windows)
        commands[command["step"]] = names.apply(text, command["step"])

    provider: dict[str, list[str]] = {}
    calls = list(lines(root / "provider.jsonl"))
    for segment in meta["segments"]:
        first, last = segment["calls"]
        if segment is meta["segments"][-1]:
            last = len(calls)  # The provider may have logged one after they were counted.
        texts = []
        for call in calls[first:last]:
            where = segment["zone"], tuple(segment["window"])
            raw = normalise.row_stamps(normalise.now_line(call["raw"], *where), *where)
            raw = normalise.timestamps(normalise.nudges(raw), windows)
            headers = sorted(f"{name}: {value}" for name, value in call["headers"].items())
            texts.append("\n".join([f"{call['method']} {call['path']}", *headers, "", raw]))
        # Concurrent calls arrive in no fixed order, so the order is that of their text.
        place = f"provider {segment['name']}"
        provider[segment["name"]] = [
            names.apply(text, place) for text in sorted(texts, key=names.mask)
        ]

    tables = {
        name: clean_table(table["columns"], table["rows"], windows)
        for name, table in json.loads((root / "tables.json").read_text("utf-8")).items()
    }
    # The audit rows of the scene and wardrobe calls hold the local time their models were told.
    timed = ("engine.chat_scene_events", "engine.chat_images_events")
    for segment, name in itertools.product(meta["segments"], timed):
        for row in tables[name].rows if name in tables else []:
            where = segment["zone"], tuple(segment["window"])
            row[:] = [cell and normalise.now_line(cell, *where) for cell in row]
    name_rows(tables, names)
    return Run(root.name, meta["expectations"], http, commands, frames, provider, tables)


def lines(path: Path):
    with path.open(encoding="utf-8") as file:
        for line in file:
            yield json.loads(line)


def clean_table(
    columns: list[str], rows: list[list[str | None]], windows: normalise.Windows
) -> Table:
    """The times of a row keep their order among each other. The unit of a time is that of its
    column: Postgres writes no trailing zeros, so one time in a thousand looks like whole
    milliseconds."""
    found = [
        [normalise.instants(cell or "", windows, trimmed=True) for cell in row] for row in rows
    ]
    digits = [
        max((digits for cell in cells for _, digits in cell), default=0) for cells in zip(*found)
    ]
    table = Table(columns, [], [])
    for row, stamps in zip(rows, found):
        places = normalise.ranks(instant for cell in stamps for instant, _ in cell)
        cleaned: list[str | None] = []
        for column, cell, most in zip(columns, row, digits):
            if cell is not None and column == "execution_time" and cell.isdigit():
                cell = "<nanoseconds>"  # What a migration took; -1 while it has not finished.
            if cell is not None and column == "byoc_key":
                cell = normalise.byoc_key(cell)
            cleaned.append(cell and normalise.timestamps(cell, windows, places, most, True))
        table.rows.append(cleaned)
        table.times.append(
            [
                cell[0][0] if cell and re.fullmatch("<time [^>]*>", text) else None
                for cell, text in zip(stamps, cleaned)
            ]
        )
    return table


def row_order(times: Iterable[int | None], numbers: list[int]) -> str:
    """The numbers of the rows that have a time, earliest first, such as `1 < 3 = 4 < 2`."""
    rows: dict[int, list[int]] = {}
    for instant, number in zip(times, numbers):
        if instant is not None:
            rows.setdefault(instant, []).append(number)
    return " < ".join(" = ".join(map(str, sorted(rows[instant]))) for instant in sorted(rows))


def name_rows(tables: dict[str, Table], names: normalise.Names) -> None:
    """Names the ids of every table, its rows sorted by what is known of them. A table with two
    rows that only unnamed ids tell apart waits until the others have named what they can."""

    def key(row: list[str | None]) -> str:
        return names.mask(json.dumps(row, ensure_ascii=False))

    def tied(name: str) -> bool:
        keys = [key(row) for row in tables[name].rows]
        return len(set(keys)) < len(keys)

    waiting = sorted(tables)
    while waiting:
        name = next((name for name in waiting if not tied(name)), waiting[0])
        waiting.remove(name)
        table = tables[name]
        # Rows that read alike get one number: nothing says which of them is which.
        keys = [key(row) for row in table.rows]
        numbers = [sorted(keys).index(text) + 1 for text in keys]
        if name not in UNORDERED:
            orders = (row_order(times, numbers) for times in zip(*table.times))
            table.order = {c: order for c, order in zip(table.columns, orders) if " " in order}
        table.rows = [
            [
                cell if cell is None else names.apply(cell, f"{name}.{column}")
                for column, cell in zip(table.columns, row)
            ]
            for row in sorted(table.rows, key=key)
        ]


def write_normalised(run: Run, root: Path) -> None:
    root.mkdir(exist_ok=True)
    parts = {
        "http": [f"### {step}\n{text}\n" for step, text in run.http.items()],
        "commands": [f"### {step}\n{text}\n" for step, text in run.commands.items()],
        "frames": [f"### {step}\n" + "\n".join(f) + "\n" for step, f in run.frames.items()],
        "provider": [
            f"### {segment}\n{text}\n" for segment, texts in run.provider.items() for text in texts
        ],
        "tables": [
            f"### {name}\n"
            + "".join(f"{row_text(table, row)}\n" for row in table.rows)
            + "".join(f"  rows by {column}: {order}\n" for column, order in table.order.items())
            for name, table in sorted(run.tables.items())
        ],
    }
    for name, texts in parts.items():
        (root / f"{name}.txt").write_text("\n".join(texts), "utf-8", "backslashreplace")


def row_text(table: Table, row: Iterable[str | None]) -> str:
    return "\n".join(
        f"  {column} = {'NULL' if cell is None else cell}"
        for column, cell in zip(table.columns, row)
    ) + "\n"


def excerpt(text: str, at: int) -> str:
    """`text` around the character `at`, on one line."""
    start = max(0, at - BEFORE)
    cut = text[start : at + AFTER].replace("\n", "\\n")
    return ("…" if start else "") + cut + ("…" if at + AFTER < len(text) else "")


def both(names: tuple[str, str], left: str, right: str) -> str:
    """The two texts around their first difference."""
    at = common_prefix(left, right)
    width = max(map(len, names))
    return "\n".join(
        [f"    first difference at character {at}"]
        + [f"    {n:<{width}} | {excerpt(t, at)}" for n, t in zip(names, (left, right))]
    )


def common_prefix(left: str, right: str) -> int:
    for index, (a, b) in enumerate(zip(left, right)):
        if a != b:
            return index
    return min(len(left), len(right))


def likeness(left: str, right: str) -> int:
    return common_prefix(left, right) + common_prefix(left[::-1], right[::-1])


def unmatched(left: list, right: list, alike) -> list[tuple]:
    """What is in one list and not in the other, as many times as it is: pairs of the most alike,
    then those without a partner beside a None."""
    counts = collections.Counter(right)
    only_left = []
    for item in left:
        if counts[item]:
            counts[item] -= 1
        else:
            only_left.append(item)
    only_right = list(counts.elements())
    pairs = []
    while only_left and only_right:
        a = only_left.pop(0)
        b = max(only_right, key=lambda item: alike(a, item))
        only_right.remove(b)
        pairs.append((a, b))
    return pairs + [(a, None) for a in only_left] + [(None, b) for b in only_right]


def finest(text: str | None) -> str | None:
    """`text` with every named time in microseconds."""
    return text and re.sub(r"(<time \d+ \S+) m?s ", r"\1 µs ", text)


class Report:
    def __init__(self, left: Run, right: Run) -> None:
        self.runs = left, right
        self.names = left.name, right.name
        self.found: dict[str, list[str]] = {}
        # The differences that a time ending in zeros explains.
        self.zeros: list[tuple[str, str, str]] = []

    def add(self, category: str, where: str, detail: str) -> None:
        self.found.setdefault(category, []).append(f"--- {where}\n{detail}")

    def texts(self, category: str, where: str, left: str | None, right: str | None) -> None:
        if left is None or right is None:
            side = self.names[0] if right is None else self.names[1]
            self.add(category, where, f"    only {side} | {excerpt(left or right or '', 0)}")
        elif left != right:
            detail = both(self.names, left, right)
            if finest(left) == finest(right):
                self.zeros.append((category, where, detail))
            else:
                self.add(category, where, detail)

    def expectations(self) -> None:
        for run in self.runs:
            if not run.expectations:
                self.add("expectations", run.name, "    no expectation was checked")
            for check in run.expectations:
                if not check["ok"]:
                    detail = f"    expected {check['expected']}\n    found    {check['actual']}"
                    self.add("expectations", f"{run.name}: {check['step']}", detail)

    def http(self) -> None:
        left, right = (run.http for run in self.runs)
        for step in {**left, **right}:
            self.texts("http", step, left.get(step), right.get(step))

    def commands(self) -> None:
        left, right = (run.commands for run in self.runs)
        for step in {**left, **right}:
            self.texts("commands", step, left.get(step), right.get(step))

    def frames(self) -> None:
        left, right = (run.frames for run in self.runs)
        for step in {**left, **right}:
            pair = left.get(step, []), right.get(step, [])
            if pair[0] == pair[1]:
                continue
            at = next(
                (i for i, (a, b) in enumerate(zip(*pair)) if a != b), min(map(len, pair))
            )
            counts = " and ".join(str(len(frames)) for frames in pair)
            where = f"{step}: frame {at}, of {counts}"
            self.texts("frames", where, *(f[at] if at < len(f) else None for f in pair))

    def provider(self) -> None:
        left, right = (run.provider for run in self.runs)
        for segment in {**left, **right}:
            calls = left.get(segment, []), right.get(segment, [])
            for pair in unmatched(*calls, likeness):
                self.texts("provider", segment, *pair)

    def tables(self) -> None:
        left, right = (run.tables for run in self.runs)
        for name in sorted({**left, **right}):
            if name not in left or name not in right:
                side = self.names[0] if name in left else self.names[1]
                self.add("tables", name, f"    only {side} has this table")
                continue
            self.table(name, left[name], right[name])

    def table(self, name: str, left: Table, right: Table) -> None:
        if left.columns != right.columns:
            self.texts("tables", f"{name}: columns", str(left.columns), str(right.columns))
            return

        def alike(a: tuple, b: tuple) -> int:
            return sum(x == y for x, y in zip(a, b))

        # The numbers name the same rows only when the rows are alike.
        if left.rows == right.rows:
            for column in left.columns:
                orders = left.order.get(column, ""), right.order.get(column, "")
                self.texts("tables", f"{name}: rows by {column}", *orders)

        rows = [tuple(row) for row in left.rows], [tuple(row) for row in right.rows]
        for a, b in unmatched(*rows, alike):
            if a is None or b is None:
                side = self.names[0] if b is None else self.names[1]
                cells = (c if c is None else excerpt(c, 0) for c in a or b)
                row = row_text(left, cells).replace("\n  ", "\n      ").rstrip()
                self.add("tables", f"{name}: a row only {side} has", f"    {row}")
                continue
            details = [
                f"  {column}\n" + both(self.names, *("NULL" if c is None else c for c in cells))
                for column, *cells in zip(left.columns, a, b)
                if cells[0] != cells[1]
            ]
            single = len(left.rows) == 1  # More times than one do not all end in zeros.
            if single and all(finest(x) == finest(y) for x, y in zip(a, b)):
                self.zeros.append(("tables", name, "\n".join(details)))
            else:
                self.add("tables", name, "\n".join(details))

    def show(self) -> int:
        if len(self.zeros) > ZEROS:
            for difference in self.zeros:
                self.add(*difference)
        elif self.zeros:
            places = ", ".join(where for _, where, _ in self.zeros)
            print(f"passed over, as a time that ends in zeros: {places}")
        for category, found in self.found.items():
            print(f"=== {category}")
            for text in found[:SHOWN]:
                print(text)
            if len(found) > SHOWN:
                print(f"--- and {len(found) - SHOWN} more")
        if not self.found:
            left = self.runs[0]
            print(
                f"{self.names[0]} and {self.names[1]} are alike: {len(left.http)} exchanges, "
                f"{sum(map(len, left.frames.values()))} frames, "
                f"{sum(map(len, left.provider.values()))} provider calls, "
                f"{len(left.tables)} tables; {len(left.expectations)} expectations met"
            )
            return 0
        counts = ", ".join(f"{category} ({len(f)})" for category, f in self.found.items())
        print(f"DIFFERENT: {counts}")
        return 1


def main(argv: list[str]) -> int:
    if len(argv) != 2:
        print("usage: compare.py <results> <results>", file=sys.stderr)
        return 2
    roots = [Path(arg) for arg in argv]
    runs = [load(root) for root in roots]
    for run, root in zip(runs, roots):
        write_normalised(run, root / "normalised")
    report = Report(*runs)
    report.expectations()
    report.http()
    report.commands()
    report.frames()
    report.provider()
    report.tables()
    return report.show()


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8", errors="backslashreplace")
    sys.exit(main(sys.argv[1:]))
