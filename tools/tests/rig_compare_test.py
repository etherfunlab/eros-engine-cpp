# SPDX-License-Identifier: MIT
"""Tests tools/rig/compare.py on result directories written by hand.

Run: python3 -m unittest tools/tests/rig_compare_test.py
"""

import contextlib
import copy
import datetime
import email.utils
import io
import json
import sys
import tempfile
import unittest
import uuid
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "rig"))

import compare  # noqa: E402

START = datetime.datetime(2026, 12, 25, 14, 5, 10, tzinfo=datetime.timezone.utc).timestamp()


USER = "018f0000-aaaa-5bbb-8ccc-000000000001"  # An id the scenario fixed.


class Side:
    """The results of one server: ids, minute and nudge its own, all else as the other's."""

    def __init__(self, minute: int, nudge: str = ""):
        start = START + 60 * minute
        self.session, self.message = str(uuid.uuid4()), uuid.uuid4()
        stamp = f"2026-12-25 14:{5 + minute:02}:11.25+00"
        later = f"2026-12-25 14:{5 + minute:02}:12.123456+00"
        self.meta = {
            "fixed_ids": [USER],
            "began": start - 60,
            "segments": [
                {
                    "name": "text/settled",
                    "zone": "UTC",
                    "window": [start, start + 20],
                    "calls": [0, 4],
                },
                {
                    "name": "end",
                    "zone": "UTC",
                    "window": [start + 20, start + 30],
                    "calls": [4, 4],
                },
            ],
            "expectations": [
                {"step": "text/rows", "expected": "2", "actual": "2", "ok": True},
            ],
        }
        frame = json.dumps({"type": "meta", "message_id": str(self.message)})
        self.exchanges = [
            {
                "step": "text/start",
                "request": "POST /comp/chat/start",
                "status": 200,
                "headers": [["content-type", "application/json"], ["content-length", "57"]],
                "body": json.dumps({"session_id": self.session}),
                "error": None,
                "window": [start, start + 1],
            },
            {
                "step": "text/send",
                "request": "POST /message/stream",
                "status": 200,
                "headers": [["content-type", "text/event-stream"]],
                "body": f": ping\n\ndata: {frame}\n\ndata: {{}}\n\n",
                "error": None,
                "window": [start + 1, start + 2],
            },
        ]
        self.exchanges[0]["headers"][1][1] = str(len(self.exchanges[0]["body"]))
        self.commands = [
            {
                "step": "text/refused",
                "command": "backfill-dreaming --force",
                "status": 2,
                "stdout": "",
                "stderr": "usage: eros-engine-cpp backfill-dreaming [--dry-run]\n",
            },
            {
                "step": "text/planned",
                "command": "backfill-dreaming --dry-run",
                "status": 0,
                "stdout": f"session {self.session}: 2 rows\n",
                "stderr": "",
            },
        ]
        now = f"现在你当地时间是 2026-12-25（周五）14:{5 + minute:02}，白天。这是你唯一的时间基准"
        self.prompt = json.dumps(f"{now}{nudge}\n\n---\n[iron_rules", ensure_ascii=False)
        self.calls = [
            self.call("/chat", '{"stream":true,"system":%s}' % self.prompt),
            self.call("/scan", '{"input":"[#1 2026-12-25 14:%02d] a"}' % (5 + minute)),
            self.call("/embeddings", '{"input":"a"}'),
            self.call("/embeddings", '{"input":"b"}'),
        ]
        self.tables = {
            "engine.chat_messages": {
                "columns": ["id", "session_id", "content", "sent_at", "read_at"],
                "rows": [
                    [str(uuid.uuid4()), self.session, "hello", stamp, later],
                    [str(self.message), self.session, "well", later, later],
                ],
            },
            "engine.chat_sessions": {
                "columns": ["id", "user_id"],
                "rows": [[self.session, USER]],
            },
        }

    @staticmethod
    def call(path: str, raw: str) -> dict:
        return {"method": "POST", "path": path, "headers": {"x-title": "rig"}, "raw": raw}

    def write(self, root: Path) -> Path:
        root.mkdir()
        (root / "meta.json").write_text(json.dumps(self.meta))
        for name, lines in (
            ("exchanges", self.exchanges),
            ("commands", self.commands),
            ("provider", self.calls),
        ):
            (root / f"{name}.jsonl").write_text("".join(json.dumps(l) + "\n" for l in lines))
        (root / "tables.json").write_text(json.dumps(self.tables))
        return root


NUDGE = "\n\n[this_turn]（这一轮自然融入，别刻意）\n- 主动分享一个自己的生活片段"


class CompareTest(unittest.TestCase):
    def setUp(self) -> None:
        self.cpp, self.upstream = Side(0), Side(3, NUDGE)
        usage = self.upstream.commands[0]
        usage["stderr"] = usage["stderr"].replace("eros-engine-cpp", "eros-engine")

    def compare(self) -> tuple[int, str]:
        with tempfile.TemporaryDirectory() as tmp:
            left = self.cpp.write(Path(tmp) / "cpp")
            right = self.upstream.write(Path(tmp) / "upstream")
            output = io.StringIO()
            with contextlib.redirect_stdout(output):
                status = compare.main([str(left), str(right)])
            return status, output.getvalue()

    def assert_differs(self, *texts: str) -> str:
        status, output = self.compare()
        self.assertEqual(status, 1, output)
        for text in texts:
            self.assertIn(text, output)
        return output

    def test_equal_runs(self) -> None:
        self.upstream.calls.reverse()
        self.upstream.tables["engine.chat_messages"]["rows"].reverse()
        status, output = self.compare()
        self.assertEqual(status, 0, output)

    def test_every_category_is_reported(self) -> None:
        self.cpp.exchanges[0]["status"] = 500
        self.cpp.exchanges[1]["body"] += "data: {}\n\n"
        self.cpp.calls[2]["raw"] = '{"input":"z"}'
        self.cpp.commands[1]["stdout"] = "none"
        self.cpp.tables["engine.chat_messages"]["rows"][0][2] = "hullo"
        self.cpp.meta["expectations"][0].update(actual="1", ok=False)
        output = self.assert_differs(
            "text/start",
            "text/send",
            "text/planned",
            "engine.chat_messages",
            '"input":"z"',
            '"input":"a"',
            "hullo",
            "hello",
            "text/rows",
        )
        summary = output.strip().splitlines()[-1]
        for category in ("expectations", "http", "commands", "frames", "provider", "tables"):
            self.assertIn(category, summary)

    def test_status_header_and_body(self) -> None:
        for change, text in (
            (lambda e: e.update(status=201), "201"),
            (lambda e: e["headers"][0].__setitem__(1, "text/plain"), "text/plain"),
            (lambda e: e["headers"].append(["server", "x"]), "server: x"),
            (lambda e: e.update(body=e["body"].replace(": ", ":")), "body"),
            (lambda e: e["headers"][1].__setitem__(1, "3"), "content-length: 3"),
            (lambda e: e.update(status=None, error="RemoteDisconnected"), "RemoteDisconnected"),
        ):
            with self.subTest(text):
                self.cpp = Side(0)
                change(self.cpp.exchanges[0])
                self.assert_differs(text)

    def test_the_outputs_and_the_status_of_a_command(self) -> None:
        for key, value, text in (
            ("status", 1, "exit 1"),
            ("stdout", "usage", "stdout: usage"),
            ("stderr", "usage: eros-engine-cp backfill-dreaming", "eros-engine-cp "),
        ):
            with self.subTest(key):
                self.cpp = Side(0)
                self.cpp.commands[0][key] = value
                self.assert_differs("commands", "text/refused", text)
        self.cpp = Side(0)
        self.cpp.commands.pop()
        self.assert_differs("commands", "text/planned")

    def test_a_row_of_a_transcript_outside_the_segment(self) -> None:
        self.cpp.calls[1]["raw"] = self.cpp.calls[1]["raw"].replace("14:05", "13:05")
        self.assert_differs("[#1 2026-12-25 13:05]")

    def test_provider_bodies_are_compared_as_bytes(self) -> None:
        self.cpp.calls[2]["raw"] = '{"input": "a"}'
        self.assert_differs("provider")

    def test_a_missing_and_a_repeated_call(self) -> None:
        self.cpp.calls[3] = copy.deepcopy(self.cpp.calls[2])
        self.assert_differs('"input":"b"')
        self.cpp = Side(0)
        self.cpp.calls.pop()
        self.cpp.meta["segments"][0]["calls"][1] = 3
        self.assert_differs("only upstream", '"input":"b"')

    def test_provider_headers(self) -> None:
        self.cpp.calls[0]["headers"]["user-agent"] = "curl"
        self.assert_differs("user-agent: curl")

    def test_a_minute_outside_the_segment(self) -> None:
        self.cpp.calls[0]["raw"] = self.cpp.calls[0]["raw"].replace("14:05", "13:05")
        self.assert_differs("13:05")

    def test_an_id_that_points_elsewhere(self) -> None:
        self.cpp.tables["engine.chat_messages"]["rows"][1][0] = str(uuid.uuid4())
        self.assert_differs("engine.chat_messages")

    def test_tables(self) -> None:
        rows = self.cpp.tables["engine.chat_messages"]["rows"]
        rows[0][3] = "1970-01-01 00:00:00+00"
        self.assert_differs("sent_at", "1970-01-01")
        rows[0][3] = None
        self.assert_differs("sent_at", "NULL")
        rows.pop(0)
        self.assert_differs("only upstream", "hello")
        del self.cpp.tables["engine.chat_messages"]
        self.assert_differs("engine.chat_messages")

    def test_an_id_the_scenario_fixed(self) -> None:
        # In every place, so that no name would tell it from the right one.
        self.cpp.tables["engine.chat_sessions"]["rows"][0][1] = str(uuid.uuid4())
        self.assert_differs("user_id", USER)

    def test_the_order_of_the_times_of_a_row(self) -> None:
        row = self.cpp.tables["engine.chat_messages"]["rows"][0]
        row[3], row[4] = row[4], row[3]
        self.assert_differs("sent_at", "read_at", "<time 2 +00 µs text/settled>")
        row[3] = row[4]
        self.assert_differs("read_at", "<time 1 +00 µs text/settled>")

    def test_a_time_of_another_segment(self) -> None:
        for row in self.cpp.tables["engine.chat_messages"]["rows"]:
            row[4] = row[4].replace(":12.", ":35.")
        self.assert_differs("read_at", "µs text/settled>", "µs end>")

    def test_a_date_header_of_another_exchange(self) -> None:
        for side in (self.cpp, self.upstream):
            instant = side.exchanges[0]["window"][0]
            date = email.utils.formatdate(instant, usegmt=True)
            side.exchanges[0]["headers"].append(["date", date])
        self.assertEqual(self.compare()[0], 0)
        late = email.utils.formatdate(self.cpp.exchanges[0]["window"][0] + 5, usegmt=True)
        self.cpp.exchanges[0]["headers"][-1][1] = late
        self.assert_differs(f"date: {late}")

    def test_the_order_of_the_rows(self) -> None:
        rows = self.cpp.tables["engine.chat_messages"]["rows"]
        early, late = rows[0][3], rows[1][3]
        # Within each row the read time still follows, so only the rows changed places.
        rows[0][3], rows[0][4] = late, late.replace(":12.", ":13.")
        rows[1][3] = rows[1][4] = early.replace(".25", ".250001")
        self.assert_differs("engine.chat_messages: rows by sent_at", "1 < 2", "2 < 1")

    def test_times_cut_to_milliseconds(self) -> None:
        # One time in a thousand ends in zeros, so a column is judged by all of its times.
        for side, fraction in ((self.cpp, ".123"), (self.upstream, ".123456")):
            rows = side.tables["engine.chat_messages"]["rows"]
            rows[0][4] = rows[0][4].replace(":12.123456", f":13{fraction}")
        self.assertEqual(self.compare()[0], 0)
        rows = self.cpp.tables["engine.chat_messages"]["rows"]
        rows[1][3] = rows[1][4] = rows[0][4]
        self.assert_differs("read_at", "<time 2 +00 ms text/settled>")

    def test_times_of_responses_that_end_in_zeros(self) -> None:
        for side, fraction in ((self.cpp, ".123"), (self.upstream, ".123456")):
            minute = side.tables["engine.chat_messages"]["rows"][0][3][:17].replace(" ", "T")
            for n in range(compare.ZEROS + 1):
                body = json.dumps({"at": f"{minute}11{fraction}Z"})
                exchange = copy.deepcopy(side.exchanges[0])
                exchange |= {"step": f"text/read{n}", "body": body, "headers": []}
                side.exchanges.append(exchange)
        self.assert_differs("text/read0", "TZ ms text/settled>")
        for side in (self.cpp, self.upstream):
            side.exchanges.pop()
        code, output = self.compare()
        self.assertEqual(code, 0, output)
        self.assertIn("passed over, as a time that ends in zeros: text/read0", output)

    def test_rows_upstream_writes_in_no_order(self) -> None:
        for side, seconds in ((self.cpp, (1, 2)), (self.upstream, (2, 1))):
            minute = side.tables["engine.chat_messages"]["rows"][0][3][:17]
            side.tables["engine.persona_genomes"] = {
                "columns": ["name", "created_at"],
                "rows": [[n, f"{minute}{10 + s}.123456+00"] for n, s in zip("ab", seconds)],
            }
        self.assertEqual(self.compare()[0], 0)

    def test_a_call_after_the_last_segment(self) -> None:
        self.cpp.calls.append(self.cpp.call("/embeddings", '{"input":"late"}'))
        self.assert_differs("provider", '"input":"late"')

    def test_migration_times(self) -> None:
        for side, time in ((self.cpp, "812"), (self.upstream, "90133")):
            side.tables["public._sqlx_migrations"] = {
                "columns": ["version", "execution_time"],
                "rows": [["1", time]],
            }
        self.assertEqual(self.compare()[0], 0)
        self.cpp.tables["public._sqlx_migrations"]["rows"][0][1] = "-1"
        self.assert_differs("execution_time")

    def test_byoc_keys(self) -> None:
        for side, digit in ((self.cpp, "a"), (self.upstream, "b")):
            side.exchanges.append(
                {
                    "step": "byoc/init",
                    "request": "POST /v2/comp/byoc/init",
                    "window": side.exchanges[-1]["window"],
                    "status": 200,
                    "headers": [["content-type", "application/json"]],
                    "body": '{"key":"%s","ticket":"%s"}' % (digit * 43, digit * 43),
                    "error": None,
                }
            )
            side.tables["engine.persona_instances"] = {
                "columns": ["byoc_key"],
                "rows": [["\\x" + digit * 64], [None]],
            }
        self.assertEqual(self.compare()[0], 0)
        self.cpp.tables["engine.persona_instances"]["rows"][0][0] = "\\xaa"
        self.assert_differs("byoc_key")
        self.cpp.exchanges[-1]["request"] = "POST /v2/comp/byoc/create"
        self.assert_differs("byoc/init")

    def test_equal_runs_that_did_not_do_their_work(self) -> None:
        for side in (self.cpp, self.upstream):
            side.meta["expectations"][0].update(actual="0", ok=False)
        output = self.assert_differs("text/rows")
        self.assertIn("cpp", output)
        self.assertIn("upstream", output)
        for side in (self.cpp, self.upstream):
            side.meta["expectations"] = []
        self.assert_differs("no expectation")


if __name__ == "__main__":
    unittest.main()
