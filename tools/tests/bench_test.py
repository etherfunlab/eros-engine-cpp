# SPDX-License-Identifier: MIT
"""Tests tools/bench without Postgres: its figures, its report, and the load generator against the
model provider.

Run: python3 -m unittest tools/tests/bench_test.py
"""

import contextlib
import copy
import json
import os
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS / "bench"))

import describe  # noqa: E402
import measure  # noqa: E402
import process  # noqa: E402
import provider  # noqa: E402
import report  # noqa: E402

CHAT = "/api/v1/chat/completions"


def one_round(turns_per_second: float) -> dict:
    """A round whose latencies are 1 to 100 ms, and 800 ms more to the last event."""
    first = [n / 1000 for n in range(1, 101)]
    return {
        "cold_start": {"seconds": [0.010, 0.030, 0.020]},
        "latency": {
            "first_seconds": first,
            "last_seconds": [0.8 + value for value in first],
            "seconds": 20.0,
            "load_cpu": 1.0,
            "provider_cpu": 2.0,
        },
        "memory": {"idle_bytes": 2**20, "peak_bytes": 3 * 2**20, "open_at_once": 250},
        "throughput": {
            "turns": 1000,
            "seconds": 1000 / turns_per_second,
            "settled_seconds": 2000 / turns_per_second,
            "calls": 5000,
            "server_cpu": 4.0,
            "database_cpu": 6.0,
            "provider_cpu": 1.0,
            "load_cpu": 0.5,
            "before_bytes": 2**20,
            "after_bytes": 2**21,
        },
        "work": {"provider_calls": {"reply": 1000}, "rows": {"messages": 2000}},
        "log_bytes": 2**20,
    }


def side(name: str, *speeds: float, **sizes: int) -> dict:
    executable = {"name": name, "source": f"{name} source", "build": f"{name} build"}
    executable |= {"executable_bytes": 2**21, "stripped_bytes": 2**20} | sizes
    return {"executable": executable, "rounds": [one_round(speed) for speed in speeds]}


CONTEXT = {
    "date": "2026-12-30",
    "minutes": 14.2,
    "machine": {
        "system": "Linux",
        "architecture": "x86_64",
        "processor": "A processor",
        "processors": 4,
        "memory_bytes": 16 * 2**30,
        "runner": "a runner",
    },
    "postgres": "17.2",
    "upstream": "v3.0.3",
    "commit": "0123456789abcdef",
    "run": "https://example.invalid/runs/7",
    "scale": 1.0,
    "chunks": 40,
    "latency": measure.LATENCY,
    "memory": measure.MEMORY,
    "throughput": measure.THROUGHPUT,
    "harness": {
        "calls": 10000,
        "calls_per_second": 12345.6,
        "paced": {"first_seconds": [0.0002], "last_seconds": [0.8011]},
    },
}


def row(text: str, label: str) -> list[str]:
    """The cells after `label` in the one table row that has it."""
    [found] = [line for line in text.splitlines() if line.startswith(f"| {label} |")]
    return [cell.strip() for cell in found.split("|")[2:-1]]


class FiguresTest(unittest.TestCase):
    def test_percentile_is_the_nearest_rank(self) -> None:
        values = [5.0, 1.0, 4.0, 2.0, 3.0]
        self.assertEqual(measure.percentile(values, 50), 3.0)
        self.assertEqual(measure.percentile(values, 99), 5.0)
        self.assertEqual(measure.percentile(values, 20), 1.0)
        self.assertEqual(measure.percentile(values, 21), 2.0)
        self.assertEqual(measure.percentile([7.0], 1), 7.0)
        hundred = [float(n) for n in range(100, 0, -1)]
        self.assertEqual(measure.percentile(hundred, 99), 99.0)

    def test_most_open(self) -> None:
        streams = [(0, 4), (1, 2), (2, 5), (3, 6), (9, 10)]
        answers = [{"first": first, "last": last} for first, last in streams]
        # One that ends as another begins was not open beside it.
        self.assertEqual(measure.most_open(answers), 3)

    def test_spread(self) -> None:
        self.assertEqual(report.spread([3.0, 1.0, 2.04], 1), "2.0 (1.0–3.0)")


class ReportTest(unittest.TestCase):
    def setUp(self) -> None:
        self.sides = {"rust": side("rust", 100, 120, 110), "cpp": side("cpp", 90, 80, 85)}

    def text(self) -> str:
        return report.report(CONTEXT, self.sides, "linux-amd64")

    def test_metrics(self) -> None:
        text = self.text()
        rust, cpp = row(text, "Turns per second, to the final frame")
        self.assertEqual(rust, "110.0 (100.0–120.0)")
        self.assertEqual(cpp, "85.0 (80.0–90.0)")
        self.assertEqual(
            row(text, "Turns per second, background work included")[1], "42.5 (40.0–45.0)"
        )
        self.assertEqual(row(text, "Server processor time per turn, ms")[0], "4.00 (4.00–4.00)")
        self.assertEqual(row(text, "First frame, p99, ms")[0], "99.00 (99.00–99.00)")
        self.assertEqual(row(text, "Final frame, p50, ms")[0], "850.00 (850.00–850.00)")
        self.assertEqual(row(text, "Peak with the streams open, MiB")[0], "3.0 (3.0–3.0)")
        self.assertEqual(row(text, "Median start of a round, ms")[0], "20.0 (20.0–20.0)")
        self.assertEqual(row(text, "Slowest start of a round, ms")[0], "30.0 (30.0–30.0)")

    def test_the_rounds_are_in_the_order_they_ran(self) -> None:
        lines = [
            line for line in self.text().splitlines() if line[:2] == "| " and line[2:3].isdigit()
        ]
        names = [line.split("|")[1].strip() for line in lines]
        self.assertEqual(names, ["1, Rust", "1, C++", "2, Rust", "2, C++", "3, Rust", "3, C++"])

    def test_context(self) -> None:
        text = self.text()
        self.assertIn("a runner", row(text, "Runner")[0])
        self.assertEqual(row(text, "eros-engine"), ["v3.0.3"])
        self.assertIn("0123456789", row(text, "eros-engine-cpp")[0])
        self.assertEqual(row(text, "Rust build"), ["rust build"])
        self.assertIn("[7](https://example.invalid/runs/7)", row(text, "Date and run")[0])
        self.assertNotIn("| Scale |", text)
        # 5,000 calls in a settled round of 1000 / 60 s at the most.
        self.assertIn("12,346", text)
        self.assertIn("was 300.", text)

    def test_immediate_acknowledgements_only_where_measured(self) -> None:
        label = "First frame, immediate acknowledgements, p50, ms"
        self.assertNotIn(label, self.text())
        for measured in self.sides.values():
            for one in measured["rounds"]:
                one["latency"]["quick_ack"] = {"first_seconds": [0.004, 0.005, 0.006]}
        self.assertEqual(row(self.text(), label)[1], "5.00 (5.00–5.00)")

    def test_a_trial_says_so(self) -> None:
        text = report.report(CONTEXT | {"scale": 0.1}, self.sides, "linux-amd64")
        self.assertIn("a trial", row(text, "Scale")[0])

    def test_images_only_where_both_have_one(self) -> None:
        self.assertIn("No container image", self.text())
        image = {"image_bytes": 5 * 2**20, "image_gzip_bytes": 2**21}
        self.sides = {"rust": side("rust", 1, **image), "cpp": side("cpp", 1, **image)}
        text = self.text()
        self.assertNotIn("No container image", text)
        self.assertEqual(row(text, "Container image, unpacked, MiB"), ["5.0", "5.0"])

    def test_work_that_differs_shows(self) -> None:
        self.assertNotIn(report.DIFFERENT_WORK, self.text())
        self.sides = copy.deepcopy(self.sides)
        self.sides["cpp"]["rounds"][1]["work"]["provider_calls"]["other"] = 4
        self.assertEqual(row(self.text(), "Model calls: other"), ["0 (0–0)", "0 (0–4)"])
        self.assertIn(report.DIFFERENT_WORK, self.text())


class ProcessTest(unittest.TestCase):
    def test_this_process(self) -> None:
        used = process.cpu_seconds(os.getpid())
        until = time.process_time() + 0.2
        while time.process_time() < until:
            pass
        self.assertAlmostEqual(process.cpu_seconds(os.getpid()) - used, 0.2, delta=0.1)
        self.assertGreater(process.resident_bytes(os.getpid()), 2**20)
        self.assertGreaterEqual(process.peak_resident_bytes(os.getpid()), 2**20)

    def test_a_process_that_has_gone(self) -> None:
        with subprocess.Popen([sys.executable, "-c", ""]) as gone:
            gone.wait()
        with self.assertRaises(OSError):
            process.cpu_seconds(gone.pid)


class DescribeTest(unittest.TestCase):
    def test_counter(self) -> None:
        with tempfile.TemporaryDirectory() as scratch:
            tar = Path(scratch, "a.tar")
            tar.write_bytes(b"\0" * 2**20)
            self.assertLess(describe.packed(tar), 5000)
            self.assertGreater(describe.packed(tar), 500)


class LoadTest(unittest.TestCase):
    """The load generator against the provider, each in a process of its own."""

    def setUp(self) -> None:
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.kept = Path(scratch.name, "calls.jsonl")
        self.provider = measure.Provider(self.kept)
        self.addCleanup(self.provider.close)

    def load(self, bodies: list[dict], path: str = CHAT, **plan) -> dict:
        requests = [
            {
                "method": "POST",
                "path": path,
                "body": json.dumps(body, ensure_ascii=False),
                "last": "data: [DONE]",
            }
            for body in bodies
        ]
        scripts = [[request] for request in requests]
        return measure.load({"port": self.provider.port, "scripts": scripts, "clients": 2} | plan)

    @staticmethod
    def said(text: str, system: str = "", **more) -> dict:
        messages = [{"role": "system", "content": system}, {"role": "user", "content": text}]
        return {"model": "m", "messages": messages} | more

    def test_streams(self) -> None:
        self.provider.pace(5)
        done = self.load([self.said(text, stream=True) for text in "abc"], keep=True)
        for [answer] in done["scripts"]:
            self.assertEqual(answer["status"], 200)
            self.assertEqual(answer["events"], provider.CHUNKS + 1)
            self.assertLessEqual(answer["sent"], answer["first"])
            taken = answer["last"] - answer["first"]
            self.assertGreaterEqual(taken, 0.9 * provider.CHUNKS * 0.005)
            events = [json.loads(e[6:]) for e in answer["body"].split("\n\n")[:-2]]
            text = "".join(e["choices"][0]["delta"].get("content", "") for e in events)
            self.assertEqual(len(text), provider.CHUNKS * provider.CHUNK_CODE_POINTS)
            self.assertEqual(events[-1]["usage"]["completion_tokens"], len(text))
        self.assertEqual(self.provider.stats(), {"calls": {"reply": 3}, "active": 0})
        self.assertEqual(len(self.kept.read_text("utf-8").splitlines()), 3)

    def test_a_reply_without_pace_and_repeats(self) -> None:
        done = self.load([self.said("好", stream=True)], clients=1, repeat=3, keep=True)
        [answers] = done["scripts"]
        self.assertEqual([a["events"] for a in answers], [provider.CHUNKS + 1] * 3)
        # The same text, each time under an id of its own.
        self.assertEqual(len({a["body"] for a in answers}), 3)
        self.assertEqual(
            len({a["body"].replace(f"{i:016x}", "") for i, a in enumerate(answers)}), 1
        )

    def test_other_calls(self) -> None:
        asked = [self.said("hi", '"patience" "grade"'), self.said("hi", '"clause"')]
        done = self.load(asked, keep=True)
        contents = [
            json.loads(answer["body"])["choices"][0]["message"]["content"]
            for [answer] in done["scripts"]
        ]
        self.assertIn("patience", contents[0])
        self.assertIn("clause", contents[1])
        self.assertEqual(self.provider.stats()["calls"], {"evaluation": 1, "summary": 1})

    def test_a_verdict_hangs_on_the_mark_alone(self) -> None:
        def verdicts(affinity: str) -> list[str]:
            said = [f"trust {affinity}\nhe said: hm (1.{turn})" for turn in range(1, 9)]
            asked = [self.said(text, '"patience" "grade"') for text in said]
            done = self.load(asked, keep=True)
            return [
                json.loads(answer["body"])["choices"][0]["message"]["content"]
                for [answer] in done["scripts"]
            ]

        self.assertEqual(verdicts("0.1"), verdicts("0.2"))
        self.assertGreater(len(set(verdicts("0.1"))), 1)

    def test_embeddings(self) -> None:
        done = self.load([{"input": ["a", "b", "a"], "model": "e"}], "/v1/embeddings", keep=True)
        [[answer]] = done["scripts"]
        vectors = [row["embedding"] for row in json.loads(answer["body"])["data"]]
        self.assertEqual([len(vector) for vector in vectors], [512] * 3)
        self.assertEqual(vectors[0], vectors[2])
        self.assertNotEqual(vectors[0], vectors[1])

    def test_a_server_that_hangs_up_fails_the_run(self) -> None:
        with contextlib.redirect_stderr(None), self.assertRaises(subprocess.CalledProcessError):
            self.load([{"messages": "none"}])


if __name__ == "__main__":
    unittest.main()
