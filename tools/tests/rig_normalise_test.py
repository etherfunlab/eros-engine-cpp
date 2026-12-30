# SPDX-License-Identifier: MIT
"""Tests tools/rig/normalise.py.

Run: python3 -m unittest tools/tests/rig_normalise_test.py
"""

import datetime
import json
import sys
import unittest
import uuid
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "rig"))

import normalise  # noqa: E402

UTC = datetime.timezone.utc


def epoch(*fields: int) -> float:
    return datetime.datetime(*fields, tzinfo=UTC).timestamp()


def as_ulid(value: uuid.UUID) -> str:
    alphabet = "0123456789ABCDEFGHJKMNPQRSTVWXYZ"
    return "".join(alphabet[value.int >> 5 * place & 31] for place in reversed(range(26)))


class IdsTest(unittest.TestCase):
    A = uuid.UUID("018f0000-aaaa-7bbb-8ccc-000000000001")
    B = uuid.UUID("018f0000-aaaa-7bbb-8ccc-000000000002")

    def test_ids_are_named_by_first_appearance(self) -> None:
        names = normalise.Names()
        text = f'{{"a":"{self.B}","b":"{self.A}","c":"{self.B}"}}'
        self.assertEqual(
            names.apply(text, "start"),
            '{"a":"<uuid start#1>","b":"<uuid start#2>","c":"<uuid start#1>"}',
        )
        # An id keeps its first name, and a new place counts on its own.
        other = "018f0000-aaaa-7bbb-8ccc-00000000000f"
        self.assertEqual(
            names.apply(f"{self.A} {other}", "send"), "<uuid start#2> <uuid send#1>"
        )

    def test_a_ulid_and_the_uuid_of_its_bits_share_a_name(self) -> None:
        names = normalise.Names()
        self.assertEqual(names.apply(as_ulid(self.A), "frames"), "<ulid frames#1>")
        self.assertEqual(names.apply(str(self.A), "chat_messages.id"), "<uuid frames#1>")
        self.assertEqual(names.apply("f_" + as_ulid(self.B), "x"), "f_<ulid x#1>")

    def test_generation_ids(self) -> None:
        names = normalise.Names()
        text = '"fake-gen-0123456789abcdef" "fake-gen-0123456789abcdef"'
        self.assertEqual(names.apply(text, "p"), '"<generation p#1>" "<generation p#1>"')

    def test_a_generation_id_the_engine_minted(self) -> None:
        minted = "byok-0123456789abcdef0123456789abcdef"
        self.assertEqual(normalise.Names().apply(minted, "p"), "<generation p#1>")
        for text in (minted[:-1], minted + "0", minted.replace("a", "A")):
            self.assertEqual(normalise.Names().apply(text, "p"), text)

    def test_only_the_canonical_forms_are_ids(self) -> None:
        names = normalise.Names()
        for text in (
            str(self.A).upper(),
            self.A.hex,
            str(self.A) + "0",
            "0" + str(self.A),
            as_ulid(self.A).lower(),
            as_ulid(self.A) + "A",
            "fake-gen-0123",
        ):
            self.assertEqual(names.apply(text, "p"), text)

    def test_the_ids_of_a_scenario_stay(self) -> None:
        names = normalise.Names([str(self.A)])
        self.assertEqual(names.apply(f"{self.A} {self.B}", "p"), f"{self.A} <uuid p#1>")
        self.assertEqual(names.mask(str(self.A)), str(self.A))

    def test_mask_hides_only_ids_without_a_name(self) -> None:
        names = normalise.Names()
        names.apply(str(self.A), "start")
        self.assertEqual(names.mask(f"{self.B} {self.A}"), "<uuid ?> <uuid start#1>")


class TimestampsTest(unittest.TestCase):
    WINDOW = (epoch(2026, 12, 25, 5, 10), epoch(2026, 12, 25, 5, 12))
    WINDOWS = [("a", (epoch(2026, 12, 25, 5, 9), WINDOW[0])), ("b", WINDOW)]

    def stamps(self, text: str) -> str:
        return normalise.timestamps(text, self.WINDOWS)

    def test_a_time_of_the_run_keeps_only_its_form(self) -> None:
        for text, expected in (
            ("2026-12-25 05:11:00.12345+00", "<time 1 +00 µs b>"),
            ("2026-12-25 05:11:00.12+00", "<time 1 +00 ms b>"),
            ("2026-12-25 05:11:00+00", "<time 1 +00 s b>"),
            ("2026-12-25T05:11:00.123456789+00:00", "<time 1 T+00:00 ns b>"),
            ("2026-12-25T05:11:00Z", "<time 1 TZ s b>"),
            ("2026-12-25T05:09:30Z", "<time 1 TZ s a>"),
            ("2026-12-25T13:11:00.123456+08:00", "<time 1 T+08:00 µs b>"),
        ):
            self.assertEqual(self.stamps(text), expected)

    def test_the_times_of_a_text_keep_their_order(self) -> None:
        text = "2026-12-25 05:11:00.5+00 2026-12-25 05:11:00.25+00 2026-12-25T13:11:00.500+08:00"
        self.assertEqual(
            self.stamps(text), "<time 2 +00 ms b> <time 1 +00 ms b> <time 2 T+08:00 ms b>"
        )

    def test_a_time_in_json_of_postgres(self) -> None:
        text = '{"at": "2026-12-25T05:11:00.12345+00:00"}'
        self.assertEqual(self.stamps(text), text)
        self.assertEqual(
            normalise.timestamps(text, self.WINDOWS, trimmed=True), '{"at": "<time 1 T+00:00 µs b>"}'
        )
        longer = text.replace(".12345", ".1234567")
        self.assertEqual(normalise.timestamps(longer, self.WINDOWS, trimmed=True), longer)

    def test_other_times_stay(self) -> None:
        for text in (
            "1970-01-01 00:00:00+00",
            "2026-12-25 05:13:00+00",
            "2026-12-25 05:11:00",
            "2026-12-25",
            # chrono writes no fraction, or 3, 6 or 9 digits of one.
            "2026-12-25T05:11:00.12+00:00",
            "2026-99-25 05:11:00+00",
        ):
            self.assertEqual(self.stamps(text), text)

    def test_http_date(self) -> None:
        good = "Fri, 25 Dec 2026 05:11:30 GMT"
        self.assertEqual(normalise.http_date(good, self.WINDOW), "<date>")
        for text in ("Thu, 25 Dec 2026 05:11:30 GMT", "Fri, 25 Dec 2026 06:11:30 GMT", "now"):
            self.assertEqual(normalise.http_date(text, self.WINDOW), text)


def now_text(when: str) -> str:
    return (
        f"[now]\\n现在你当地时间是 {when}。这是你唯一的时间基准；"
        "用户提到「今天/今晚/明天/昨天/刚才/现在」时一律以此为准"
    )


class NowTest(unittest.TestCase):
    # 05:59:50 to 06:01:10 UTC is 23:59 on Thursday to 00:01 on Friday in Chicago.
    WINDOW = (epoch(2026, 12, 25, 5, 59, 50), epoch(2026, 12, 25, 6, 1, 10))
    ZONE = "America/Chicago"

    def test_every_minute_of_the_window(self) -> None:
        for when in (
            "2026-12-24（周四）23:59，深夜",
            "2026-12-25（周五）00:00，深夜",
            "2026-12-25（周五）00:01，深夜",
        ):
            text = normalise.now_line(now_text(when), self.ZONE, self.WINDOW)
            self.assertIn("现在你当地时间是 <now>。这是你唯一的时间基准", text)

    def test_the_scene_and_wardrobe_calls(self) -> None:
        when = "2026-12-25（周五）00:00，深夜"
        for text in (
            r"[此刻时间]\n{}\n\n[最近对话]\n好",
            '{{"role": "a", "time": "{}"}}',
            '{{"now": "{}", "status": "ok"}}',
        ):
            normal = normalise.now_line(text.format(when), self.ZONE, self.WINDOW)
            self.assertEqual(normal, text.format("<now>"))

    def test_anything_else_stays(self) -> None:
        for when in (
            "2026-12-24（周四）23:58，深夜",
            "2026-12-25（周五）00:02，深夜",
            "2026-12-25（周四）00:00，深夜",
            "2026-12-25（周五）00:00，清晨",
            "2026-12-25（周五）0:00，深夜",
            "2026-12-25（周五）06:00，清晨",
        ):
            text = now_text(when)
            self.assertEqual(normalise.now_line(text, self.ZONE, self.WINDOW), text)

    def test_day_parts(self) -> None:
        for hour, part in ((4, "深夜"), (5, "清晨"), (8, "白天"), (17, "白天"), (18, "傍晚"),
                           (22, "傍晚"), (23, "深夜")):
            start = epoch(2026, 12, 25, hour, 30)
            text = now_text(f"2026-12-25（周五）{hour:02}:30，{part}")
            self.assertIn("<now>", normalise.now_line(text, "UTC", (start, start + 1)))


AFFIRM = "给对方「小小有成就感」的反应，留余地"
SHARE = "主动分享一个自己的生活片段"
QUESTION = "抛一个开放性问题，别问得刻意"


class DateEndTest(unittest.TestCase):
    FRAME = (
        '{{"type":"final","activity":{{"duration":"{}","place":"海边",'
        '"started_at":"2026-12-25T14:05:10.123456Z","ends_at":"{}"}}}}'
    )

    def test_the_hours_of_the_duration(self) -> None:
        for duration, end, hours in (("short", "15", 1), ("mid", "18", 4)):
            text = self.FRAME.format(duration, f"2026-12-25T{end}:05:10.123456Z")
            want = self.FRAME.format(duration, f"<{hours} h after the start>")
            self.assertEqual(normalise.date_end(text), want)

    def test_another_end_stays(self) -> None:
        for end in (
            "2026-12-25T18:05:10.123456Z",
            "2026-12-25T15:05:10.123457Z",
            "2026-12-25T15:05:10.123456+00:00",
            "later",
        ):
            text = self.FRAME.format("short", end)
            self.assertEqual(normalise.date_end(text), text)


class RowStampsTest(unittest.TestCase):
    def test_a_minute_of_the_window_in_the_zone(self) -> None:
        window = epoch(2026, 12, 25, 14, 5, 50), epoch(2026, 12, 25, 14, 6, 10)
        text = "\\n".join(
            f"[#{n} 2026-12-25 {time}] user: 08:06"
            for n, time in enumerate(("08:04", "08:05", "08:06", "08:07", "14:05"), 1)
        )
        self.assertEqual(
            normalise.row_stamps(text, "America/Chicago", window),
            text.replace("2026-12-25 08:05", "<minute>").replace("2026-12-25 08:06", "<minute>"),
        )

    def test_another_form_stays(self) -> None:
        window = epoch(2026, 12, 25, 14, 5), epoch(2026, 12, 25, 14, 6)
        for text in ("2026-12-25 14:05", "[#1 2026-12-25 14:05]", "[1 2026-12-25 14:05] a"):
            self.assertEqual(normalise.row_stamps(text, "UTC", window), text)


class ProgramTest(unittest.TestCase):
    def test_the_name_in_a_usage_line(self) -> None:
        for name in ("eros-engine", "eros-engine-cpp"):
            self.assertEqual(
                normalise.program(f"no value\nusage: {name} backfill\n"),
                "no value\nusage: <program> backfill\n",
            )
        self.assertEqual(normalise.program("usage: eros backfill"), "usage: eros backfill")


def prompt(lines: list[str], rest: str = "\n\n---\n[iron_rules — 违反即失效]\n⓪ …") -> str:
    """The end of a system prompt as it stands in a request body, its line breaks escaped."""
    block = ""
    if lines:
        block = "\n\n[this_turn]（这一轮自然融入，别刻意）" + "".join(f"\n- {l}" for l in lines)
    return json.dumps(f"[now]\n现在{block}{rest}", ensure_ascii=False)


class NudgesTest(unittest.TestCase):
    EXPECTED = json.dumps(
        "[now]\n现在<nudges>\n\n---\n[iron_rules — 违反即失效]\n⓪ …", ensure_ascii=False
    )

    def test_the_eight_renderings_read_alike(self) -> None:
        for won in range(8):
            lines = [
                line for bit, line in enumerate((AFFIRM, SHARE, QUESTION)) if won >> bit & 1
            ]
            self.assertEqual(normalise.nudges(prompt(lines)), self.EXPECTED)

    def test_any_other_block_stays(self) -> None:
        for lines in ([SHARE, AFFIRM], [AFFIRM, AFFIRM], [AFFIRM + "。"], ["你手上有工作"]):
            self.assertEqual(normalise.nudges(prompt(lines)), prompt(lines))

    def test_a_text_without_the_rules_is_left_alone(self) -> None:
        self.assertEqual(normalise.nudges("对方：你好"), "对方：你好")


class SseTest(unittest.TestCase):
    def test_frames_without_pings(self) -> None:
        body = b': ping\n\ndata: {"a":1}\n\n: ping\n\n: ping\n\ndata: {"b":"\xe4\xbd\xa0"}\n\n'
        self.assertEqual(normalise.sse_frames(body), ['data: {"a":1}', 'data: {"b":"你"}'])

    def test_whatever_else_is_on_the_wire_shows(self) -> None:
        self.assertEqual(
            normalise.sse_frames(b"event: x\ndata: 1\n\n: pong\n\ndata: cut"),
            ["event: x\ndata: 1", ": pong", "data: cut<no blank line>"],
        )
        self.assertEqual(normalise.sse_frames(b"data: 1\n\n\n\n"), ["data: 1", ""])


class ByocTest(unittest.TestCase):
    def test_what_init_answers(self) -> None:
        issued = '{"key":"%s","ticket":"%s"}' % ("a-_9" * 10 + "abc", "B" * 43)
        masked = '{"key":"<byoc key>","ticket":"<byoc ticket>"}'
        self.assertEqual(normalise.byoc_issued(issued), masked)
        for other in (
            issued.replace("B" * 43, "B" * 42),
            issued.replace("B" * 43, "B" * 42 + "="),
            issued.replace("a-", "a+"),
            issued.replace(",", ", "),
            issued + "\n",
        ):
            self.assertEqual(normalise.byoc_issued(other), other)

    def test_a_stored_key(self) -> None:
        self.assertEqual(normalise.byoc_key("\\x" + "0f" * 32), "<byoc key>")
        for other in ("\\x" + "0f" * 31, "\\x" + "0F" * 32, "0f" * 33):
            self.assertEqual(normalise.byoc_key(other), other)


class IdentityTest(unittest.TestCase):
    def test_health_reports_differ_in_name_and_version(self) -> None:
        rest = '"timestamp":"t"}'
        upstream = '{"status":"ok","service":"eros-engine","version":"3.0.3",' + rest
        port = '{"status":"ok","service":"eros-engine-cpp","version":"3.0.3-dev.1",' + rest
        expected = '{"status":"ok","service":"<service>","version":"<version>",' + rest
        self.assertEqual(normalise.identity(upstream), expected)
        self.assertEqual(normalise.identity(port), expected)
        other = upstream.replace("eros-engine", "engine")
        self.assertIn('"service":"engine"', normalise.identity(other))


if __name__ == "__main__":
    unittest.main()
