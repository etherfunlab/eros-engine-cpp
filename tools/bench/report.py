#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Makes the Markdown report of a run of measure.py.

    python3 tools/bench/report.py <results> <platform> > docs/benchmark/<platform>.md

`<results>` holds rust.json, cpp.json and context.json. The report has a table for each metric:
the median of the rounds, and the least and the greatest round.
"""

import json
import statistics
import sys
from collections.abc import Callable
from pathlib import Path

from measure import percentile

NAMES = (("rust", "Rust"), ("cpp", "C++"))
MIB = 2**20


DIFFERENT_WORK = (
    'The rounds did not all do the same work: see the counts under "Work done". The figures '
    "compare turns that are unequal by that much."
)


def spread(values: list[float], digits: int) -> str:
    """The median, and the least and the greatest."""
    middle, least, most = (
        f"{value:.{digits}f}" for value in (statistics.median(values), min(values), max(values))
    )
    return f"{middle} ({least}–{most})"


def table(header: list[str], rows: list[list[str]], align: str = "---:") -> list[str]:
    align = ["---"] + [align] * (len(header) - 1)
    return ["| " + " | ".join(row) + " |" for row in (header, align, *rows)] + [""]


# What a round gives, by the row of a table: its label, the digits shown and the value.
Row = tuple[str, int, Callable[[dict], float]]

THROUGHPUT: list[Row] = [
    (
        "Turns per second, to the final frame",
        1,
        lambda r: r["throughput"]["turns"] / r["throughput"]["seconds"],
    ),
    (
        "Turns per second, background work included",
        1,
        lambda r: r["throughput"]["turns"] / r["throughput"]["settled_seconds"],
    ),
    (
        "Server processor time per turn, ms",
        2,
        lambda r: r["throughput"]["server_cpu"] / r["throughput"]["turns"] * 1000,
    ),
    (
        "Postgres processor time per turn, ms",
        2,
        lambda r: r["throughput"]["database_cpu"] / r["throughput"]["turns"] * 1000,
    ),
]
LATENCY: list[Row] = [
    (
        f"{label}, {name}, ms",
        2,
        lambda r, key=key, share=share: percentile(r["latency"][key], share) * 1000,
    )
    for key, label in (("first_seconds", "First frame"), ("last_seconds", "Final frame"))
    for name, share in (("p50", 50), ("p99", 99))
]
QUICK_ACK: list[Row] = [
    (
        f"First frame, immediate acknowledgements, {name}, ms",
        2,
        lambda r, share=share: percentile(r["latency"]["quick_ack"]["first_seconds"], share) * 1000,
    )
    for name, share in (("p50", 50), ("p99", 99))
]
MEMORY: list[Row] = [
    ("Peak with the streams open, MiB", 1, lambda r: r["memory"]["peak_bytes"] / MIB),
    ("After the start, MiB", 1, lambda r: r["memory"]["idle_bytes"] / MIB),
    ("Before the throughput part, MiB", 1, lambda r: r["throughput"]["before_bytes"] / MIB),
    ("After the throughput part, MiB", 1, lambda r: r["throughput"]["after_bytes"] / MIB),
]
COLD_START: list[Row] = [
    (
        "Median start of a round, ms",
        1,
        lambda r: statistics.median(r["cold_start"]["seconds"]) * 1000,
    ),
    ("Slowest start of a round, ms", 1, lambda r: max(r["cold_start"]["seconds"]) * 1000),
]


def metric(title: str, about: str, rows: list[Row], sides: dict[str, dict]) -> list[str]:
    header = [title, *(label for _, label in NAMES)]
    cells = [
        [label, *(spread([value(r) for r in sides[name]["rounds"]], digits) for name, _ in NAMES)]
        for label, digits, value in rows
    ]
    return [f"## {title}", "", about, "", *table(header, cells)]


def sizes(sides: dict[str, dict]) -> list[str]:
    rows = []
    for key, label in (
        ("stripped_bytes", "Executable, stripped"),
        ("executable_bytes", "Executable, as published"),
        ("image_bytes", "Container image, unpacked"),
        ("image_gzip_bytes", "Container image, gzip"),
    ):
        if all(key in sides[name]["executable"] for name, _ in NAMES):
            values = [f"{sides[name]['executable'][key] / MIB:.1f}" for name, _ in NAMES]
            rows.append([f"{label}, MiB", *values])
    text = "The image is measured as one archive of its files, before and after gzip."
    if len(rows) < 4:
        text = "No container image is published for this platform."
    return ["## Size", "", text, "", *table(["Size", *(label for _, label in NAMES)], rows)]


def by_round(sides: dict[str, dict]) -> list[str]:
    """The headline figure of each metric, one line for each round in the order they ran."""
    columns = (
        ("Turns/s", *THROUGHPUT[0][1:]),
        ("First p50", *LATENCY[0][1:]),
        ("First p99", *LATENCY[1][1:]),
        ("Final p50", *LATENCY[2][1:]),
        ("Final p99", *LATENCY[3][1:]),
        ("Peak MiB", *MEMORY[0][1:]),
        ("Start ms", *COLD_START[0][1:]),
    )
    rows = [
        [
            f"{number + 1}, {label}",
            *(f"{value(rounds[number]):.{digits}f}" for _, digits, value in columns),
        ]
        for number in range(len(sides["rust"]["rounds"]))
        for name, label in NAMES
        for rounds in [sides[name]["rounds"]]
    ]
    header = ["Round", *(label for label, *_ in columns)]
    return ["## Each round", "", "In the order they ran.", "", *table(header, rows)]


def work(sides: dict[str, dict]) -> list[str]:
    """What the servers did in a round, which has to be the same."""
    rows = []
    for key in ("provider_calls", "rows"):
        names = sorted(
            {k for name, _ in NAMES for r in sides[name]["rounds"] for k in r["work"][key]}
        )
        for item in names:
            label = f"Model calls: {item}" if key == "provider_calls" else f"Rows: {item}"
            counts = [
                [r["work"][key].get(item, 0) for r in sides[name]["rounds"]] for name, _ in NAMES
            ]
            rows.append([label, *(spread(values, 0) for values in counts)])
    log = [[r["log_bytes"] / MIB for r in sides[name]["rounds"]] for name, _ in NAMES]
    rows.append(["Log written, MiB", *(spread(values, 1) for values in log)])
    about = "What the servers did in a whole round, every part counted."
    return [
        "## Work done",
        "",
        about,
        "",
        *table(["Work done", *(label for _, label in NAMES)], rows),
    ]


def work_differs(sides: dict[str, dict]) -> bool:
    first = sides["rust"]["rounds"][0]["work"]
    return any(r["work"] != first for name, _ in NAMES for r in sides[name]["rounds"])


def harness(context: dict, sides: dict[str, dict]) -> list[str]:
    """How far the generator and the provider were from holding the servers back."""
    alone = context["harness"]
    rounds = [r for name, _ in NAMES for r in sides[name]["rounds"]]
    calls = max(r["throughput"]["calls"] / r["throughput"]["settled_seconds"] for r in rounds)
    paced = alone["paced"]

    def busiest(part: str, key: str) -> float:
        return max(r[part][key] / r[part]["seconds"] for r in rounds) * 100

    first, last = (
        [percentile(paced[k], p) * 1000 for p in (50, 99)]
        for k in ("first_seconds", "last_seconds")
    )
    speed, clients = alone["calls_per_second"], context["throughput"]["clients"]
    return [
        "## The harness",
        "",
        "The load generator and the model provider are one process each, with one thread, on the "
        "machine that runs the servers and Postgres.",
        "",
        f"- Together, with no server between them, they went through {speed:,.0f} recorded model "
        f"calls a second at {clients} clients. The most calls a second in a throughput part was "
        f"{calls:,.0f}.",
        "- The most of one processor the generator used was "
        f"{busiest('throughput', 'load_cpu'):.0f}% in a throughput part and "
        f"{busiest('latency', 'load_cpu'):.0f}% in a latency part; the provider, "
        f"{busiest('throughput', 'provider_cpu'):.0f}% and "
        f"{busiest('latency', 'provider_cpu'):.0f}%.",
        f"- The paced stream straight from the provider: first chunk p50 {first[0]:.2f} ms and p99 "
        f"{first[1]:.2f} ms, last chunk p50 {last[0]:.2f} ms and p99 {last[1]:.2f} ms.",
        "",
    ]


def report(context: dict, sides: dict[str, dict], platform: str) -> str:
    latency, memory, load = context["latency"], context["memory"], context["throughput"]
    machine = context["machine"]
    chunks, count = context["chunks"], len(sides["rust"]["rounds"])
    scale = context["scale"]
    stream = chunks * latency["pace_ms"]
    held = chunks * memory["pace_ms"] / 1000
    opened = [r["memory"]["open_at_once"] for name, _ in NAMES for r in sides[name]["rounds"]]
    run = f"[{context['run'].rpartition('/')[2]}]({context['run']})" if context["run"] else "none"
    durations = [r["throughput"]["seconds"] for name, _ in NAMES for r in sides[name]["rounds"]]
    paced = [r["latency"]["seconds"] for name, _ in NAMES for r in sides[name]["rounds"]]
    turns = sides["rust"]["rounds"][0]["throughput"]["turns"]
    quick_ack = "quick_ack" in sides["rust"]["rounds"][0]["latency"]
    samples = len(sides["rust"]["rounds"][0]["latency"]["first_seconds"])
    starts = len(sides["rust"]["rounds"][0]["cold_start"]["seconds"])
    facts = [
        ["Runner", machine["runner"]],
        [
            "Machine",
            f"{machine['processor']}, {machine['processors']} processors, "
            f"{machine['memory_bytes'] / 2**30:.0f} GiB, {machine['system']}",
        ],
        ["Postgres", f"{context['postgres']}, on the same machine, `synchronous_commit = off`"],
        ["eros-engine", context["upstream"]],
        ["eros-engine-cpp", f"commit `{context['commit'][:10]}`"],
        ["Rust executable", sides["rust"]["executable"]["source"]],
        ["Rust build", sides["rust"]["executable"]["build"]],
        ["C++ executable", sides["cpp"]["executable"]["source"]],
        ["C++ build", sides["cpp"]["executable"]["build"]],
        ["Date and run", f"{context['date']}, {run}, {context['minutes']:.0f} minutes"],
    ]
    if scale != 1:
        facts.append(["Scale", f"{scale}: a trial, not a full run"])
    lines = [
        "<!-- Generated by tools/bench/report.py; do not edit. -->",
        f"# Benchmark on {platform}",
        "",
        f"The two executables ran in turn on one machine, {count} rounds each. A cell is the "
        "median of the rounds, with the least and the greatest round in brackets. [How it is "
        "measured](README.md) says what each figure means.",
        "",
        *table(["Context", ""], facts, "---"),
        *([DIFFERENT_WORK, ""] if work_differs(sides) else []),
        *metric(
            "Throughput",
            f"{turns:,} turns in sessions of {load['turns']} from {load['clients']} clients at "
            f"once, the provider answering without a wait; a round took {min(durations):.0f} to "
            f"{max(durations):.0f} s.",
            THROUGHPUT,
            sides,
        ),
        *metric(
            "Latency",
            f"{samples:,} turns from {latency['clients']} clients at once, the provider streaming "
            f"{chunks} chunks {latency['pace_ms']} ms apart; a round took {min(paced):.0f} to "
            f"{max(paced):.0f} s. The stream alone takes {stream} ms, which the final frame "
            "includes.",
            LATENCY + (QUICK_ACK if quick_ack else []),
            sides,
        ),
        *metric(
            "Memory",
            f"Resident set size. {memory['clients']} streams, each {held:.0f} s long; at "
            f"least {min(opened)} were open at once.",
            MEMORY,
            sides,
        ),
        *sizes(sides),
        *metric(
            "Cold start",
            f"From the start of the process to the first successful `/healthz`, {starts} starts a "
            "round on a migrated database.",
            COLD_START,
            sides,
        ),
        *by_round(sides),
        *work(sides),
        *harness(context, sides),
    ]
    return "\n".join(lines).rstrip("\n") + "\n"


def main() -> int:
    if len(sys.argv) != 3:
        print("usage: report.py <results> <platform>", file=sys.stderr)
        return 2
    results = Path(sys.argv[1])
    context, *sides = (
        json.loads((results / f"{name}.json").read_text("utf-8"))
        for name in ("context", *(name for name, _ in NAMES))
    )
    names = (name for name, _ in NAMES)
    sys.stdout.write(report(context, dict(zip(names, sides, strict=True)), sys.argv[2]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
