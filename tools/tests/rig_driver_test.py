# SPDX-License-Identifier: MIT
"""Tests tools/rig/driver.py and the scenarios without Postgres: a small server stands in for the
engine and a dictionary for its database.

Run: python3 -m unittest tools/tests/rig_driver_test.py
"""

import base64
import contextlib
import hashlib
import hmac
import http.server
import json
import re
import subprocess
import sys
import tempfile
import threading
import time
import tomllib
import types
import unittest
import urllib.request
import uuid
from pathlib import Path
from unittest import mock

TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS / "rig"))
sys.path.insert(0, str(TOOLS / "fake-provider"))

import answers  # noqa: E402
import driver  # noqa: E402
import fake_provider  # noqa: E402
import normalise  # noqa: E402
from scenarios import broken_streams, malformed_bodies, text_reply  # noqa: E402
from steps import Calls, Command, Http, Restart, Settle, Sql, Ticket, Within  # noqa: E402

SESSION = "018f0000-aaaa-7bbb-8ccc-000000000001"


class Engine(http.server.BaseHTTPRequestHandler):
    """What a server can do to a client: answer, stream, stop half way, hang up."""

    protocol_version = "HTTP/1.1"

    def log_message(self, format, *args) -> None:
        pass

    def answer(self, body: bytes, content_type: str) -> None:
        self.send_response(200)
        self.send_header("content-type", content_type)
        self.send_header("content-length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self) -> None:
        if self.path == "/held":
            self.server.woken.wait(5)
            self.answer(b'{"woken":%d}' % self.server.woken.is_set(), "application/json")
            return
        self.answer(b"{}", "application/json")

    def do_POST(self) -> None:
        if self.path == "/refuse":  # Answers without reading the body.
            self.close_connection = True
            self.answer(b"too large", "text/plain")
            return
        body = self.rfile.read(int(self.headers["Content-Length"]))
        if self.path == "/hang-up":
            self.close_connection = True
            return
        if self.path == "/start":
            seen = {
                "session_id": SESSION,
                "sent": json.loads(body),
                "authorization": self.headers["Authorization"],
                "secret": self.headers["X-Secret"],
            }
            urllib.request.urlopen(self.server.provider + "/v1/embeddings", b'{"input":["a"]}')
            self.answer(json.dumps(seen).encode(), "application/json")
            return
        if self.path == "/broken":
            self.send_error(500)
            return
        self.send_response(200)
        self.send_header("content-type", "text/event-stream")
        self.send_header("transfer-encoding", "chunked")
        self.end_headers()
        if self.path == "/typed":
            self.wfile.write(b"14\r\ndata: {\"type\":\"a\"}\n\n\r\n" * 2)
        for piece in (b"data: 1\n", b"\ndata", b": 2\n\n: ping\n\n"):
            self.wfile.write(b"%x\r\n%s\r\n" % (len(piece), piece))
        if self.path == "/endless":
            self.close_connection = True
            with contextlib.suppress(OSError):
                while True:
                    self.wfile.write(b"8\r\n: ping\n\n\r\n")
                    time.sleep(0.02)
            return
        if self.path == "/cut":
            self.close_connection = True
        else:
            self.wfile.write(b"0\r\n\r\n")


class Store:
    """A database that answers what the test put in."""

    def __init__(self, values: dict[str, str]) -> None:
        self.values = values
        self.busy = 0

    def value(self, query: str) -> str:
        value = self.values[query]
        # A list answers one after the other, the last one from then on.
        if isinstance(value, list):
            return value.pop(0) if len(value) > 1 else value[0]
        return value

    def state(self) -> tuple[int, str]:
        return self.busy, "still"


class RunTest(unittest.TestCase):
    def setUp(self) -> None:
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.results = Path(tmp.name)
        self.provider = driver.Provider(self.results)
        self.addCleanup(self.provider.close)
        self.server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Engine)
        self.server.provider = self.provider.origin
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        self.addCleanup(self.server.server_close)
        self.addCleanup(self.server.shutdown)
        self.port = self.server.server_address[1]
        for name in ("IDLE_SECONDS", "STUCK_SECONDS"):
            self.addCleanup(setattr, driver, name, getattr(driver, name))
            setattr(driver, name, 0.05)

    def run_steps(
        self, steps: list, values: dict[str, str], alive: bool = True, busy: int = 0
    ) -> driver.Run:
        store = Store(values)
        store.busy = busy
        engine = types.SimpleNamespace(alive=lambda: alive)
        run = driver.Run(self.results, self.port, store, self.provider, engine)
        module = types.SimpleNamespace(__name__="scenarios.sample", ZONE="UTC", STEPS=steps)
        with contextlib.closing(run):
            run.scenario(module)
        return run

    def exchanges(self) -> dict[str, dict]:
        lines = (self.results / "exchanges.jsonl").read_text("utf-8").splitlines()
        return {entry["step"]: entry for entry in map(json.loads, lines)}

    def test_a_scenario(self) -> None:
        run = self.run_steps(
            [
                Sql("genome", "SELECT genome", save="genome"),
                Http(
                    "start",
                    "POST",
                    "/start",
                    {"genome_id": "{genome}", "text": "{not a variable}"},
                    user="ann",
                    save={"session": "session_id", "echoed": "secret"},
                    headers={"x-secret": "s-1"},
                ),
                Sql("sent", "SELECT {echoed}", want="s-1"),
                Settle("settled", until=("SELECT done {session}",)),
                Within("in_time", since="start", seconds=60),
                Calls("calls", {"/v1/embeddings": 1, "/chat": 0, "": 1}),
                Sql("rows", "SELECT rows {user:ann}", want="2"),
                Http("again", "POST", "/stream", "{", authorization="Basic x"),
                Settle("again_settled"),
                Calls("no_calls", {"": 0}),
            ],
            {
                "SELECT genome": "g-1",
                "SELECT s-1": "s-1",
                f"SELECT done {SESSION}": "t",
                f"SELECT rows {driver.user_id('ann')}": "2",
            },
        )
        failed = [check for check in run.expectations if not check["ok"]]
        self.assertEqual(failed, [])
        self.assertEqual(len(run.expectations), 9)
        self.assertEqual([s["calls"] for s in run.segments], [[0, 1], [1, 1]])
        self.assertEqual(run.segments[0]["name"], "sample/settled")
        start = json.loads(self.exchanges()["sample/start"]["body"])
        self.assertEqual(start["sent"], {"genome_id": "g-1", "text": "{not a variable}"})
        self.assertTrue(start["authorization"].startswith("Bearer "))
        stream = self.exchanges()["sample/again"]
        self.assertEqual(normalise.sse_frames(stream["body"].encode()), ["data: 1", "data: 2"])
        self.assertIsNone(stream["error"])

    def test_what_goes_wrong_is_recorded_and_the_run_goes_on(self) -> None:
        run = self.run_steps(
            [
                Http("start", "POST", "/stream", {}, save={"session": "session_id"}),
                Http("send", "POST", "/chat/{session}", {}),
                Settle("settled", until=("SELECT never",)),
                Calls("calls", {"": 3}),
                Sql("rows", "SELECT rows", want="2"),
            ],
            {"SELECT never": "f", "SELECT rows": "1"},
        )
        failed = [check["step"] for check in run.expectations if not check["ok"]]
        self.assertEqual(
            failed,
            ["sample/start", "sample/send", "sample/settled", "sample/calls", "sample/rows"],
        )

    def failed(self, *steps, busy: int = 0, **values) -> list[tuple[str, str]]:
        run = self.run_steps(list(steps), values, busy=busy)
        return [(c["expected"], c["actual"]) for c in run.expectations if not c["ok"]]

    def test_an_exchange_that_fails(self) -> None:
        self.assertEqual(
            self.failed(Http("gone", "POST", "/hang-up", {}), Http("cut", "POST", "/cut", {})),
            [
                ("a response that comes to its end", "RemoteDisconnected"),
                ("a response that comes to its end", "IncompleteRead"),
            ],
        )
        meant = Http("gone", "POST", "/hang-up", {}, error="RemoteDisconnected")
        self.assertEqual(self.failed(meant), [])
        whole = Http("whole", "POST", "/stream", {}, error="RemoteDisconnected")
        self.assertEqual(self.failed(whole), [("RemoteDisconnected", "None")])

    def test_the_status_and_the_frames_a_step_requires(self) -> None:
        good = Http("good", "POST", "/typed", {}, status=200, frames=("a", "?"))
        self.assertEqual(self.failed(good), [])
        bad = Http("bad", "POST", "/broken", {}, status=200, frames=("a", "?"))
        self.assertEqual(self.failed(bad), [("status 200", "500"), ("frames a ?", "?")])

    def test_rows_seeded_while_an_answer_is_held(self) -> None:
        self.server.woken = threading.Event()

        class Waking(Store):
            def value(store, query: str) -> str:
                self.server.woken.set()
                return super().value(query)

        with mock.patch(f"{__name__}.Store", Waking):
            held = Http("held", "GET", "/held", user="ann", during="wake {user:ann}", status=200)
            self.assertEqual(self.failed(held, **{f"wake {driver.user_id('ann')}": ""}), [])
        self.assertEqual(self.exchanges()["sample/held"]["body"], '{"woken":1}')

    def test_a_scenario_without_steps(self) -> None:
        with self.assertRaisesRegex(driver.RigError, "sample has no steps"):
            self.run_steps([], {})

    def test_settled_until_the_end(self) -> None:
        # True before the work began, and no more once it was done.
        driver.STUCK_SECONDS = 0.5
        self.assertEqual(self.failed(Settle("s", until=("q",)), q=["t", "f", "t"]), [])
        ((_, found),) = self.failed(Settle("s", until=("q",)), q=["t", "f"])
        self.assertIn("still waiting for: q", found)

    def test_an_open_transaction_is_not_settled(self) -> None:
        ((_, found),) = self.failed(Settle("s"), busy=1)
        self.assertIn("1 connections with a query or a transaction open", found)

    def test_the_ids_a_scenario_fixes(self) -> None:
        run = self.run_steps(
            [Http("send", "POST", "/stream", {"id": SESSION}, user="ann"), Sql("q", "{user:bob}")],
            {driver.user_id("bob"): ""},
        )
        users = {driver.user_id(name) for name in ("ann", "bob")}
        self.assertEqual(run.fixed_ids, {SESSION} | users)

    def test_a_response_without_end(self) -> None:
        self.addCleanup(setattr, driver, "ANSWER_SECONDS", driver.ANSWER_SECONDS)
        driver.ANSWER_SECONDS = 0.3
        endless = driver.exchange(self.port, "POST", "/endless", b"{}", {})
        self.assertEqual((endless["status"], endless["error"]), (200, "Late"))

    def test_a_ticket_is_checked_against_its_key(self) -> None:
        key = base64.urlsafe_b64encode(bytes(range(32))).rstrip(b"=").decode()
        signed = b"eros-byoc-init-v1" + uuid.UUID(driver.user_id("ann")).bytes + bytes(range(32))
        digest = hmac.new(b"s" * 32, signed, "sha256").digest()
        right = base64.urlsafe_b64encode(digest).rstrip(b"=").decode()
        for ticket, ok in ((right, True), (key, False)):
            run = self.run_steps(
                [
                    Sql("key", "key", save="key"),
                    Sql("signed", "ticket", save="ticket"),
                    Ticket("ticket", "ann", "s" * 32),
                ],
                {"key": key, "ticket": ticket},
            )
            self.assertEqual([check["ok"] for check in run.expectations], [ok])

    def test_a_server_that_ends_stops_the_run(self) -> None:
        with self.assertRaisesRegex(driver.RigError, "ended during sample/rows"):
            self.run_steps([Sql("rows", "q")], {"q": ""}, alive=False)

    def test_step_names_are_unique(self) -> None:
        with self.assertRaisesRegex(driver.RigError, "two steps named rows"):
            self.run_steps([Sql("rows", "q"), Sql("rows", "q")], {"q": ""})

    def test_exchanges_that_end_early(self) -> None:
        cut = driver.exchange(self.port, "POST", "/cut", b"{}", {})
        self.assertEqual((cut["status"], cut["error"]), (200, "IncompleteRead"))
        self.assertEqual(cut["body"], "data: 1\n\ndata: 2\n\n: ping\n\n")
        gone = driver.exchange(self.port, "POST", "/hang-up", b"{}", {})
        self.assertEqual((gone["status"], gone["error"]), (None, "RemoteDisconnected"))

    def test_an_answer_before_the_body_was_read(self) -> None:
        early = driver.exchange(self.port, "POST", "/refuse", b"{}", {})
        self.assertEqual((early["status"], early["body"]), (200, "too large"))


class FakeDatabase(Store):
    url = "postgres://h/a"

    def __init__(self, server_url: str) -> None:
        super().__init__({"q": "1"})

    def __enter__(self) -> "FakeDatabase":
        return self

    def __exit__(self, *_) -> None:
        pass

    def read_schema(self) -> None:
        pass

    def dump(self) -> dict:
        return {}


class FakeServer:
    """A server that calls the provider while it stops."""

    def __init__(self) -> None:
        self.served: list[tuple[dict[str, str], str]] = []

    def run(self, arguments: list[str], environment: dict[str, str], log) -> int:
        return 0

    def serve(self, environment: dict[str, str], config: Path, log) -> None:
        host, _, port = environment["BIND_ADDR"].partition(":")
        self.served.append((environment, config.read_text("utf-8")))
        self.provider = re.search(r"http://127\.0\.0\.1:\d+", self.served[-1][1]).group()
        self.http = http.server.ThreadingHTTPServer((host, int(port)), Engine)
        threading.Thread(target=self.http.serve_forever, daemon=True).start()

    def command(
        self, arguments: list[str], environment: dict[str, str], config: Path
    ) -> subprocess.CompletedProcess:
        self.commanded = environment, config.read_text("utf-8")
        script = "echo out; echo err >&2; exit 2"
        return subprocess.run(["sh", "-c", script], capture_output=True, check=False)

    def alive(self) -> bool:
        return True

    def stop(self) -> None:
        urllib.request.urlopen(self.provider + "/v1/embeddings", b'{"input":["late"]}')
        self.http.shutdown()
        self.http.server_close()


class RunServerTest(unittest.TestCase):
    def run_server(self, *modules) -> dict:
        self.server = FakeServer()
        with (
            tempfile.TemporaryDirectory() as tmp,
            mock.patch.object(driver, "SCENARIOS", modules),
            mock.patch.object(driver, "Database", FakeDatabase),
            mock.patch.dict("os.environ", DATABASE_URL="postgres://h/a"),
        ):
            driver.run_server(Path(tmp) / "x", self.server)
            commands = (Path(tmp) / "x" / "commands.jsonl").read_text("utf-8")
            self.commands = [json.loads(line) for line in commands.splitlines()]
            return json.loads((Path(tmp) / "x" / "meta.json").read_text("utf-8"))

    def module(self, *steps):
        return types.SimpleNamespace(__name__="scenarios.sample", ZONE="UTC", STEPS=list(steps))

    def test_a_call_while_the_server_stops(self) -> None:
        meta = self.run_server(self.module(Sql("rows", "q", want="1")))
        self.assertEqual([c for c in meta["expectations"] if not c["ok"]], [])
        self.assertEqual([s["calls"] for s in meta["segments"]], [[0, 1]])

    def test_a_restart_lasts_until_the_next_scenario(self) -> None:
        swept = self.module(
            Restart("sweeper", {"SNAPSHOT_DISABLED": "0"}, '[tasks.x]\nmodel = "rig/x"\n'),
            Settle("settled"),
        )
        plain = self.module(Http("get", "POST", "/stream", {}))
        plain.__name__ = "scenarios.plain"
        meta = self.run_server(swept, plain, plain)
        self.assertEqual([c for c in meta["expectations"] if not c["ok"]], [])
        self.assertEqual(
            [(e["SNAPSHOT_DISABLED"], "[tasks.x]" in c) for e, c in self.server.served],
            [("1", False), ("0", True), ("1", False)],
        )

    def test_a_command_beside_the_server(self) -> None:
        section = '[tasks.x]\nmodel = "rig/x"\n'
        arguments = ("backfill", "--instance", "{user:ann}")
        meta = self.run_server(
            self.module(
                Command("two", arguments, section, status=2), Command("zero", ("backfill",))
            )
        )
        failed = [(c["step"], c["actual"]) for c in meta["expectations"] if not c["ok"]]
        self.assertEqual(failed, [("sample/zero", "2")])
        self.assertEqual(
            self.commands[0],
            {
                "step": "sample/two",
                "command": f"backfill --instance {driver.user_id('ann')}",
                "status": 2,
                "stdout": "out\n",
                "stderr": "err\n",
            },
        )
        environment, config = self.server.commanded
        self.assertEqual(environment["DATABASE_URL"], FakeDatabase.url)
        self.assertEqual(environment["RUST_LOG"], "off")
        self.assertNotIn("[tasks.x]", config)
        self.assertIn(self.server.provider, config)

    def test_the_rules_of_the_scenarios(self) -> None:
        module = self.module(Settle("settled"))
        module.RULES = [answers.embeds("late", [[1.0]]), answers.says("m", {"a": "值"}, "x")]
        with mock.patch.object(driver, "Provider", wraps=driver.Provider) as provider:
            self.run_server(module)
        (_, rules), _ = provider.call_args
        self.assertEqual(list(rules), module.RULES)
        spoken = rules[1]["respond"]["body"]["choices"][0]["message"]["content"]
        self.assertEqual(spoken, '{"a": "值"}')
        self.assertEqual(len(rules[0]["respond"]["body"]["data"][0]["embedding"]), 512)

    def test_nothing_to_run(self) -> None:
        for modules, found in (((), "no scenario"), ((self.module(),), "no steps")):
            meta = self.run_server(*modules)
            (failed,) = [c for c in meta["expectations"] if not c["ok"]]
            self.assertIn(found, failed["actual"])


class ImageTest(unittest.TestCase):
    def test_a_container_that_cannot_be_stopped(self) -> None:
        image = driver.Image("image")
        image._process = subprocess.Popen(["sleep", "60"])
        with (
            tempfile.TemporaryDirectory() as tmp,
            mock.patch.object(driver, "STOP_SECONDS", 0.5),
            mock.patch.dict("os.environ", PATH=f"{tmp}:/usr/bin:/bin"),
        ):
            docker = Path(tmp) / "docker"
            docker.write_text('#!/bin/sh\necho "$1" >> "$0.log"\nexit 1\n')
            docker.chmod(0o755)
            with self.assertRaisesRegex(driver.RigError, "could not be stopped"):
                image.stop()
            self.assertEqual(Path(f"{docker}.log").read_text(), "kill\nrm\n")
        self.assertIsNotNone(image._process.returncode)


class DriverTest(unittest.TestCase):
    def test_database_url(self) -> None:
        for url, expected in (
            ("postgres://u:p@h:5/postgres?ssl=off", "postgres://u:p@h:5/rig_x?ssl=off"),
            ("postgresql://h", "postgresql://h/rig_x"),
        ):
            self.assertEqual(driver.database_url(url, "rig_x"), expected)
        for url in (
            "postgres://h/a?dbname=b",
            "postgres://h/a?sslmode=disable&service=b",
            "postgres://h/a?db%6Eame=b",
            "postgres://h/a#b",
            "postgres://h/a#",
            "postgres://h/a?x=1\n&dbname=b",
            "host=h dbname=b",
        ):
            with self.subTest(url), self.assertRaisesRegex(driver.RigError, "refused"):
                driver.database_url(url, "rig_x")

    def test_bearer(self) -> None:
        scheme, _, token = driver.bearer("ann").partition(" ")
        self.assertEqual(scheme, "Bearer")
        head, claims, signature = token.split(".")

        def decoded(part: str) -> bytes:
            return base64.urlsafe_b64decode(part + "=" * (-len(part) % 4))

        self.assertEqual(json.loads(decoded(head)), {"alg": "HS256", "typ": "JWT"})
        self.assertEqual(json.loads(decoded(claims))["sub"], driver.user_id("ann"))
        self.assertGreater(json.loads(decoded(claims))["exp"], time.time())
        expected = hmac.digest(
            driver.JWT_SECRET.encode(), f"{head}.{claims}".encode(), hashlib.sha256
        )
        self.assertEqual(decoded(signature), expected)
        self.assertEqual(str(uuid.UUID(driver.user_id("ann"))), driver.user_id("ann"))

    def test_run_sh_refuses_wrong_arguments(self) -> None:
        script = str(TOOLS / "rig" / "run.sh")
        for arguments in ([], ["x"], [sys.executable, "--other"], ["/nonexistent", "--cpp-only"]):
            done = subprocess.run(
                ["bash", script, *arguments],
                env={"PATH": "/usr/bin:/bin", "DATABASE_URL": "postgres://h/a"},
                capture_output=True,
                check=False,
            )
            self.assertEqual(done.returncode, 2, arguments)


class ScenariosTest(unittest.TestCase):
    def test_step_names_are_unique(self) -> None:
        for module in driver.SCENARIOS:
            names = [step.name for step in module.STEPS]
            self.assertEqual(len(set(names)), len(names), module.__name__)

    def test_the_verdict_on_each_message_is_the_one_the_scenario_counts_on(self) -> None:
        steps = {step.name: step for step in text_reply.STEPS + broken_streams.STEPS}
        for user in ("recalling", "forgetting", "saved", "lost"):
            message = steps[f"{user}_send"].body["content"]
            said = {"role": "user", "content": message}
            reply, _ = fake_provider.turn_answer({"stream": True, "messages": [said]})
            if user == "lost":
                reply = broken_streams.PHRASE
            payload = (
                "角色名：Aria\n当前档位：trust=低 intrigue=低 intimacy=低 tension=低\n\n"
                f"本轮对话：\n对方：{message}\nAria：{reply}"
            )
            asked = [
                {"role": "system", "content": '{"patience": 2, "trust": {"grade": 0}}'},
                {"role": "user", "content": payload},
            ]
            answer, _ = fake_provider.turn_answer({"messages": asked})
            verdict = json.loads(answer[answer.index("{") : answer.rindex("}") + 1])
            moves = verdict["warmth"] != 2 or any(
                verdict[axis]["grade"] for axis in ("trust", "intrigue", "intimacy", "tension")
            )
            calls = steps[f"{user}_calls"].want
            self.assertEqual(calls[text_reply.SUMMARY], int(moves), user)

    def test_the_broken_models_are_those_of_the_chain(self) -> None:
        config = tomllib.loads((TOOLS / "rig" / "rig.toml").read_text("utf-8"))
        chat = config["tasks"]["chat_companion"]
        self.assertEqual(broken_streams.MODELS, (chat["model"], *chat["fallback"]))

    def test_the_bodies_at_the_limit(self) -> None:
        steps = {step.name: step for step in malformed_bodies.STEPS}
        limit = malformed_bodies.LIMIT
        self.assertEqual(len(steps["send_as_large_as_allowed"].body.encode()), limit)
        self.assertEqual(len(steps["send_too_large"].body.encode()), limit + 1)
        self.assertEqual(len(steps["start_too_large"].body.encode()), limit + 1)


if __name__ == "__main__":
    unittest.main()
