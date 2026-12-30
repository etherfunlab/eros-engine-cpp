#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Runs the rig's scenarios against two servers, one after the other.

    python3 tools/rig/driver.py <results> <cpp-binary> (<image> | --cpp-only)

Each server gets a fake provider and a database of its own, `rig_<8 hex digits>`, which it
migrates and seeds itself and which is dropped at the end. The first run is `<results>/cpp`. The
second is `<results>/upstream`, from upstream's image, or with `--cpp-only` a second run of the
C++ binary in `<results>/cpp-again`. compare.py reads both.

A scenario that does not do what it should, and a server that ends in the middle of one, are
recorded for compare.py to report. The exit status is 1 when a server could not be started, and
0 otherwise. `DATABASE_URL` and `PSQL` are as in run.sh.
"""

import concurrent.futures
import contextlib
import datetime
import http.client
import itertools
import json
import os
import re
import secrets
import shlex
import signal
import socket
import subprocess
import sys
import threading
import time
import urllib.parse
import zoneinfo
from collections.abc import Iterable
from pathlib import Path

import normalise
import steps
from scenarios import (
    affinity,
    broken_streams,
    byoc_keys,
    byok_turns,
    dreaming_backfill,
    dreaming_inline,
    dreaming_sweep,
    fact_groups,
    genome_writes,
    group_management,
    history,
    insight_chains,
    instance_data,
    malformed_bodies,
    malformed_queries,
    profile_rebuild,
    reactions,
    refusals,
    service_feeds,
    sessions,
    snapshot,
    text_reply,
    town_routes,
    user_erasure,
    user_rows,
    world_rounds,
    world_town,
)
from tokens import JWT_SECRET, bearer, byoc_ticket, user_id

# A sweeper takes every row that is due, of whichever scenario, so theirs come before those that
# leave more rows of its kind.
SCENARIOS = (
    dreaming_sweep,
    dreaming_inline,
    dreaming_backfill,
    text_reply,
    broken_streams,
    malformed_bodies,
    refusals,
    fact_groups,
    profile_rebuild,
    insight_chains,
    snapshot,
    world_rounds,
    world_town,
    town_routes,
    service_feeds,
    user_erasure,
    genome_writes,
    byoc_keys,
    history,
    sessions,
    group_management,
    affinity,
    user_rows,
    instance_data,
    malformed_queries,
    reactions,
    byok_turns,
)

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
PERSONAS = REPO / "carried" / "examples" / "personas"
CERTIFICATES = REPO / "tools" / "fake-provider" / "testdata"
TLS_AUTHORITY = CERTIFICATES / "ca.pem"
START_SECONDS = 60  # For the server to answer /healthz.
SETTLE_SECONDS = 45  # For background work to finish after a turn.
IDLE_SECONDS = 1.0  # Without a change, before a server counts as idle.
STUCK_SECONDS = 10.0  # Without a change, before what is still awaited counts as not coming.
ANSWER_SECONDS = 120  # For one response, from the request to its end.
DURING_SECONDS = 0.5  # From a request to the rows a step seeds while it is held.
STOP_SECONDS = 10  # For a server to end once it is told to.
RUN_SECONDS = 600  # More than two runs take.
LOOPBACK = "127.0.0.1"

# The settings both servers share. A scenario that is about a sweeper turns it on with a Restart.
ENVIRONMENT = {
    "DREAMING_DISABLED": "1",
    "SNAPSHOT_DISABLED": "1",
    "WORLD_DISABLED": "1",
    "WORLD_TOWN_DISABLED": "1",
    "CHAT_QUEUE_DISABLED": "1",
    "PROFILE_REBUILD_DISABLED": "1",
    "FACT_GROUPING_DISABLED": "1",
    "OPENROUTER_API_KEY": "rig-openrouter-key",
    "SUPABASE_JWT_SECRET": JWT_SECRET,
    "BYOK_CALLER_SECRET": byok_turns.SECRET,
    "BYOK_ALLOW_PRIVATE_NETWORK": "true",  # The user's provider is on this host too.
    "RUST_LOG": "info",
    "NO_COLOR": "1",
} | steps.SECRETS


class RigError(Exception):
    """The run cannot go on."""


# ─── Database ───────────────────────────────────────────────────────────────────────────────────


def database_url(url: str, name: str) -> str:
    """`url` with its database replaced; refuses a URL that could still point elsewhere."""
    if any(char.isspace() for char in url):
        raise RigError("DATABASE_URL holds white space; refused")
    parts = urllib.parse.urlsplit(url)
    if parts.scheme not in ("postgres", "postgresql"):
        raise RigError("DATABASE_URL is not a postgres:// or postgresql:// URL; refused")
    if "#" in url:
        raise RigError("DATABASE_URL has a fragment; refused")
    for parameter in parts.query.split("&"):
        key = parameter.split("=")[0]
        if key in ("dbname", "service") or "%" in key:
            raise RigError("DATABASE_URL names a database or a service in its query; refused")
    return urllib.parse.urlunsplit(parts._replace(path=f"/{name}"))


def psql(url: str, sql: str) -> str:
    """What `sql` prints, unaligned and tuples only, with times in UTC."""
    command = shlex.split(os.environ.get("PSQL", "psql"))
    command += [url, "-X", "-q", "-A", "-t", "-v", "ON_ERROR_STOP=1", "-f", "-"]
    preamble = "SET client_min_messages = warning; SET timezone = 'UTC';\n"
    done = subprocess.run(
        command, input=(preamble + sql).encode(), capture_output=True, check=False
    )
    if done.returncode != 0:
        raise RigError(f"psql failed: {done.stderr.decode(errors='replace').strip()}")
    return done.stdout.decode()


TABLES = """
SELECT json_build_object(
    'name', n.nspname || '.' || c.relname,
    'columns', json_agg(a.attname ORDER BY a.attnum),
    'from', format('%I.%I', n.nspname, c.relname),
    'cells', string_agg(format('t.%I::text', a.attname), ', ' ORDER BY a.attnum))
FROM pg_class c
JOIN pg_namespace n ON n.oid = c.relnamespace
JOIN pg_attribute a ON a.attrelid = c.oid AND a.attnum > 0 AND NOT a.attisdropped
WHERE c.relkind IN ('r', 'p') AND NOT c.relispartition
  AND n.nspname NOT IN ('pg_catalog', 'information_schema') AND n.nspname NOT LIKE 'pg\\_%'
  AND NOT EXISTS (SELECT 1 FROM pg_depend d WHERE d.objid = c.oid AND d.deptype = 'e')
GROUP BY n.nspname, c.relname
ORDER BY n.nspname, c.relname;
"""


class Database:
    def __init__(self, server_url: str) -> None:
        self.name = "rig_" + secrets.token_hex(4)
        self.url = database_url(server_url, self.name)
        self._server_url = server_url
        self._tables: list[dict] = []

    def __enter__(self) -> "Database":
        psql(self._server_url, f"CREATE DATABASE {self.name};")
        return self

    def __exit__(self, *_) -> None:
        psql(self._server_url, f"DROP DATABASE IF EXISTS {self.name} WITH (FORCE);")

    def value(self, query: str) -> str:
        return psql(self.url, query.rstrip("; \n") + ";").strip("\n")

    def read_schema(self) -> None:
        self._tables = [json.loads(line) for line in psql(self.url, TABLES).splitlines()]

    def state(self) -> tuple[int, str]:
        """How many connections have a query or a transaction open, and a digest of every
        table."""
        parts = [
            f"SELECT count(*), sum(hashtextextended(t::text, 0)) FROM {table['from']} t"
            for table in self._tables
        ]
        running = (
            "SELECT count(*), 0 FROM pg_stat_activity WHERE datname = current_database() "
            "AND backend_type = 'client backend' AND state <> 'idle' "
            "AND pid <> pg_backend_pid()"
        )
        answer = psql(self.url, "\nUNION ALL ".join([running, *parts]) + ";")
        busy, _, digest = answer.partition("|")
        return int(busy), digest

    def dump(self) -> dict:
        """Every row of every table, each cell in Postgres's text form."""
        tables = {t["name"]: {"columns": t["columns"], "rows": []} for t in self._tables}
        script = "".join(
            f"SELECT json_build_object('table', {quoted(t['name'])}, 'row', "
            f"json_build_array({t['cells']})) FROM {t['from']} t;\n"
            for t in self._tables
        )
        for line in psql(self.url, script).splitlines():
            row = json.loads(line)
            tables[row["table"]]["rows"].append(row["row"])
        return tables


def quoted(text: str) -> str:
    return "'" + text.replace("'", "''") + "'"


# ─── Processes ──────────────────────────────────────────────────────────────────────────────────


def free_port() -> int:
    with socket.socket() as sock:
        sock.bind((LOOPBACK, 0))
        return sock.getsockname()[1]


class Provider:
    """The fake provider, whose log is `provider.jsonl`. It answers by `rules` first. With `tls`
    it has a certificate for `localhost`, which TLS_AUTHORITY signed."""

    def __init__(self, results: Path, rules: Iterable[dict] = (), tls: bool = False) -> None:
        script = results / "provider.script.json"
        script.write_text(json.dumps({"rules": list(rules)}, indent=1), "utf-8")
        self.log = results / "provider.jsonl"
        self._errors = (results / "provider.err").open("wb")
        options = []
        if tls:
            options = ["--tls-cert", str(CERTIFICATES / "server.pem")]
            options += ["--tls-key", str(CERTIFICATES / "server-key.pem")]
        self._process = subprocess.Popen(
            [sys.executable, str(REPO / "tools/fake-provider/fake_provider.py")]
            + ["--port", "0", "--turn", "--script", str(script), "--log", str(self.log)]
            + options,
            stdout=subprocess.PIPE,
            stderr=self._errors,
        )
        port = int(self._process.stdout.readline())
        self.origin = f"https://localhost:{port}" if tls else f"http://{LOOPBACK}:{port}"

    def calls(self) -> list[dict]:
        return [json.loads(line) for line in self.log.read_text("utf-8").splitlines()]

    def close(self) -> None:
        self._process.terminate()
        self._process.wait()
        self._process.stdout.close()
        self._errors.close()


class Binary:
    """The C++ server, run from `/` so that it finds no `.env`."""

    def __init__(self, path: str) -> None:
        self._path = str(Path(path).resolve())
        self._process: subprocess.Popen | None = None

    @staticmethod
    def _environment(environment: dict[str, str]) -> dict[str, str]:
        kept = re.compile(r"PATH|HOME|TMPDIR|[A-Z]+SAN_OPTIONS|ASAN_SYMBOLIZER_PATH")
        return {k: v for k, v in os.environ.items() if kept.fullmatch(k)} | environment

    def run(self, arguments: list[str], environment: dict[str, str], log) -> int:
        if arguments == ["seed-personas"]:
            arguments = ["seed-personas", str(PERSONAS)]
        return subprocess.run(
            [self._path, *arguments],
            env=self._environment(environment),
            cwd="/",
            stdout=log,
            stderr=subprocess.STDOUT,
            check=False,
        ).returncode

    def command(
        self, arguments: list[str], environment: dict[str, str], config: Path
    ) -> subprocess.CompletedProcess:
        return subprocess.run(
            [self._path, *arguments],
            env=self._environment(environment) | {"MODEL_CONFIG_PATH": str(config)},
            cwd="/",
            capture_output=True,
            check=False,
            timeout=ANSWER_SECONDS,
        )

    def serve(self, environment: dict[str, str], config: Path, log) -> None:
        self._process = subprocess.Popen(
            [self._path, "serve"],
            env=self._environment(environment) | {"MODEL_CONFIG_PATH": str(config)},
            cwd="/",
            stdout=log,
            stderr=subprocess.STDOUT,
        )

    def alive(self) -> bool:
        return self._process.poll() is None

    def stop(self) -> None:
        self._process.terminate()
        try:
            self._process.wait(timeout=STOP_SECONDS)
        except subprocess.TimeoutExpired:
            self._process.kill()
            self._process.wait()


class Image:
    """Upstream's image; it seeds the personas it ships."""

    CONFIG = "/rig/model_config.toml"

    def __init__(self, image: str) -> None:
        self._image = image
        self._container = ""
        self._process: subprocess.Popen | None = None

    def _command(self, environment: dict[str, str], *options: str) -> list[str]:
        # The values go by name, so the database's URL is on no command line.
        names = [option for name in environment for option in ("-e", name)]
        return ["docker", "run", "--rm", "--network", "host", *names, *options, self._image]

    def run(self, arguments: list[str], environment: dict[str, str], log) -> int:
        return subprocess.run(
            self._command(environment) + arguments,
            env=os.environ | environment,
            stdout=log,
            stderr=subprocess.STDOUT,
            check=False,
        ).returncode

    def _mount(self, config: Path) -> tuple[str, str]:
        return "-v", f"{config.resolve()}:{self.CONFIG}:ro"

    def command(
        self, arguments: list[str], environment: dict[str, str], config: Path
    ) -> subprocess.CompletedProcess:
        environment = environment | {"MODEL_CONFIG_PATH": self.CONFIG}
        return subprocess.run(
            self._command(environment, *self._mount(config)) + arguments,
            env=os.environ | environment,
            capture_output=True,
            check=False,
            timeout=ANSWER_SECONDS,
        )

    def serve(self, environment: dict[str, str], config: Path, log) -> None:
        self._container = "rig-" + secrets.token_hex(4)
        environment = environment | {"MODEL_CONFIG_PATH": self.CONFIG}
        options = ("--name", self._container, *self._mount(config))
        self._process = subprocess.Popen(
            self._command(environment, *options) + ["serve"],
            env=os.environ | environment,
            stdout=log,
            stderr=subprocess.STDOUT,
        )

    def alive(self) -> bool:
        return self._process.poll() is None

    def stop(self) -> None:
        # The engine is the container's first process and handles no signal, so only a kill ends it.
        for command in (["docker", "kill"], ["docker", "rm", "-f"]):
            with contextlib.suppress(subprocess.TimeoutExpired):
                subprocess.run(
                    [*command, self._container],
                    capture_output=True,
                    check=False,
                    timeout=STOP_SECONDS,
                )
                self._process.wait(timeout=STOP_SECONDS)
                return
        self._process.kill()
        self._process.wait()
        raise RigError(f"the container {self._container} could not be stopped")


# ─── One run ────────────────────────────────────────────────────────────────────────────────────


def fixed_ids(module) -> set[str]:
    """The UUIDs a scenario chooses itself: those in its steps, and its users'."""
    text = repr(module.STEPS)
    users = set(re.findall(r"\{user:(\w+)\}", text))
    users |= {step.user for step in module.STEPS if getattr(step, "user", None)}
    return normalise.uuids(text) | {user_id(user) for user in users}


def frame_types(body: str) -> str:
    """The types of the frames of a stream, repeats of one after another left out."""
    types = []
    for frame in normalise.sse_frames(body.encode("utf-8", "surrogateescape")):
        try:
            types.append(str(json.loads(frame.removeprefix("data: "))["type"]))
        except (ValueError, KeyError, TypeError):
            types.append("?")
    return " ".join(kind for kind, _ in itertools.groupby(types))


def exchange(
    port: int, method: str, path: str, body: bytes | None, headers: dict[str, str]
) -> dict:
    """One request on a connection of its own; the response is read to its end, or until
    ANSWER_SECONDS have passed."""
    answer = {"status": None, "headers": [], "body": "", "error": None}
    connection = http.client.HTTPConnection(LOOPBACK, port, timeout=ANSWER_SECONDS)
    late = threading.Event()

    def cut(sock: socket.socket) -> None:
        # The socket's own timeout starts again with every byte that comes.
        late.set()
        with contextlib.suppress(OSError):
            sock.shutdown(socket.SHUT_RDWR)

    timer = None
    try:
        connection.connect()
        timer = threading.Timer(ANSWER_SECONDS, cut, [connection.sock])
        timer.daemon = True
        timer.start()
        # A server may answer a body it refuses before it has read it all.
        with contextlib.suppress(BrokenPipeError, ConnectionResetError):
            connection.request(method, path, body=body, headers=headers)
        response = connection.getresponse()
        answer["status"] = response.status
        answer["headers"] = [[k.lower(), v] for k, v in response.getheaders()]
        try:
            data = response.read()
        except http.client.IncompleteRead as cut:
            data = cut.partial
            answer["error"] = "IncompleteRead"
        answer["body"] = data.decode("utf-8", "surrogateescape")
    except (OSError, http.client.HTTPException) as error:
        answer["error"] = type(error).__name__
    finally:
        if timer is not None:
            timer.cancel()
        connection.close()
    if late.is_set():
        answer["error"] = "Late"
    return answer


class Run:
    """One server taken through every scenario, its results written to a directory."""

    def __init__(self, results: Path, port: int, database: Database, provider: Provider, server):
        self.results = results
        self.port = port
        self.database = database
        self.provider = provider
        self.server = server
        self.segments: list[dict] = []
        self.expectations: list[dict] = []
        self.fixed_ids: set[str] = set()
        self._exchanges = (results / "exchanges.jsonl").open("w", encoding="utf-8")
        self._commands = (results / "commands.jsonl").open("w", encoding="utf-8")
        self._variables: dict[str, str] = {}
        self._began: dict[str, float] = {}
        self._segment_start = time.time()
        self._zone = "UTC"
        self._plain = True

    def start(self, health: str, environment: dict[str, str], sections: str) -> None:
        """Starts the server and waits until it answers, in an exchange named `health`."""
        self.port = free_port()
        config = self.model_config("model_config.toml", sections)
        shared = {"DATABASE_URL": self.database.url, "BIND_ADDR": f"{LOOPBACK}:{self.port}"}
        self._plain = not environment and not sections
        with (self.results / "server.log").open("ab") as log:
            self.server.serve(ENVIRONMENT | shared | environment, config, log)
        wait_for_health(self, health)

    def model_config(self, name: str, sections: str) -> Path:
        """rig.toml with `sections` after it and the provider's origin in place, as `name`."""
        config = self.results / name
        text = (HERE / "rig.toml").read_text("utf-8") + sections
        config.write_text(text.replace("http://provider.invalid", self.provider.origin), "utf-8")
        return config

    def close(self) -> None:
        self._exchanges.close()
        self._commands.close()

    def scenario(self, module) -> None:
        name = module.__name__.rpartition(".")[2]
        if not module.STEPS:
            raise RigError(f"scenario {name} has no steps")
        self._variables = {"provider": self.provider.origin}
        self._began = {}
        self._zone = module.ZONE
        self.fixed_ids |= fixed_ids(module)
        if not self._plain:
            self.restart(f"{name}/healthz", steps.Restart("healthz"))
        for step in module.STEPS:
            if step.name in self._began:
                raise RigError(f"scenario {name} has two steps named {step.name}")
            self._began[step.name] = time.monotonic()
            where = f"{name}/{step.name}"
            try:
                getattr(self, type(step).__name__.lower())(where, step)
            except KeyError as missing:
                # An earlier step did not get the value it was to save.
                self.expect(where, "the step runs", f"no value for {missing}", False)
            if not self.server.alive():
                raise RigError(f"the server ended during {where}")

    def expect(self, where: str, expected: str, actual: str, ok: bool) -> None:
        self.expectations.append(
            {"step": where, "expected": expected, "actual": actual, "ok": ok}
        )

    def fill(self, value):
        """`value` with its variables in place, in every string of a JSON value."""
        if isinstance(value, str):
            value = re.sub(r"\{user:(\w+)\}", lambda m: user_id(m.group(1)), value)
            return re.sub(r"\{([a-z_]+)\}", lambda m: self._variables[m.group(1)], value)
        if isinstance(value, dict):
            return {key: self.fill(item) for key, item in value.items()}
        if isinstance(value, list):
            return [self.fill(item) for item in value]
        return value

    def record(
        self, where: str, method: str, path: str, body: bytes | None, headers, error=None
    ) -> dict:
        """Does an exchange that is to end with `error`, None being a whole response."""
        began = time.time()
        answer = exchange(self.port, method, path, body, headers)
        if answer["error"] != error:
            expected = error or "a response that comes to its end"
            self.expect(where, expected, str(answer["error"]), False)
        sent = (body or b"")[:2000].decode("utf-8", "surrogateescape")
        window = [began, time.time()]
        entry = {"step": where, "request": f"{method} {path}", "sent": sent, "window": window}
        entry |= answer
        self._exchanges.write(json.dumps(entry) + "\n")
        self._exchanges.flush()
        return answer

    def _seed_later(self, script: str) -> None:
        time.sleep(DURING_SECONDS)
        self.database.value(script)

    def http(self, where: str, step: steps.Http) -> None:
        body = step.body
        if isinstance(body, str):
            body = body.encode()
        elif body is not None and not isinstance(body, bytes):
            body = json.dumps(self.fill(body), ensure_ascii=False).encode()
        headers = dict(step.headers)
        if step.user is not None:
            headers["Authorization"] = bearer(step.user)
        elif step.authorization is not None:
            headers["Authorization"] = step.authorization
        if step.content_type is not None and body is not None:
            headers["Content-Type"] = step.content_type
        path = self.fill(step.path)
        during = None if step.during is None else self.fill(step.during)
        with concurrent.futures.ThreadPoolExecutor(max_workers=1) as beside:
            seeded = None if during is None else beside.submit(self._seed_later, during)
            answer = self.record(where, step.method, path, body, headers, step.error)
            if seeded is not None:
                seeded.result()
        if step.status is not None:
            status = answer["status"]
            self.expect(where, f"status {step.status}", str(status), status == step.status)
        if step.frames is not None:
            want, types = " ".join(step.frames), frame_types(answer["body"])
            self.expect(where, f"frames {want}", types or "none", types == want)
        for variable, key in step.save.items():
            try:
                self._variables[variable] = str(json.loads(answer["body"])[key])
            except (ValueError, KeyError, TypeError):
                self.expect(where, f"a response with {key}", answer["body"][:300], False)

    def sql(self, where: str, step: steps.Sql) -> None:
        value = self.database.value(self.fill(step.query))
        if step.save is not None:
            self._variables[step.save] = value
        if step.want is not None:
            self.expect(where, step.want, value, value == step.want)

    def settle(self, where: str, step: steps.Settle) -> None:
        deadline = time.monotonic() + SETTLE_SECONDS
        until = [self.fill(query) for query in step.until]
        last, since = None, time.monotonic()
        while True:
            # All of them every time: one that wants no rows is true before the work begins.
            waiting = [query for query in until if self.database.value(query) != "t"]
            busy, digest = self.database.state()
            state = busy, digest, len(self.provider.calls())
            now = time.monotonic()
            if state != last:
                last, since = state, now
            idle = now - since >= (STUCK_SECONDS if waiting or busy else IDLE_SECONDS)
            if idle or now >= deadline:
                break
            time.sleep(0.1)
        found = "still changing"
        if waiting:
            found = f"still waiting for: {'; '.join(waiting)}"
        elif busy:
            found = f"{busy} connections with a query or a transaction open"
        settled = idle and not waiting and not busy
        self.expect(where, "the server settles", "settled" if settled else found, settled)
        self.end_segment(where)

    def end_segment(self, where: str) -> None:
        now = time.time()
        first = self.segments[-1]["calls"][1] if self.segments else 0
        self.segments.append(
            {
                "name": where,
                "zone": self._zone,
                "window": [self._segment_start, now],
                "calls": [first, len(self.provider.calls())],
            }
        )
        self._segment_start = now

    def calls(self, where: str, step: steps.Calls) -> None:
        calls = self.provider.calls()[slice(*self.segments[-1]["calls"])]
        texts = [f"{call['path']}\n{call['raw']}" for call in calls]
        for part, want in step.want.items():
            count = sum(part in text for text in texts)
            kind = f"provider calls with {part!r}" if part else "provider calls"
            self.expect(where, f"{want} {kind}", str(count), count == want)

    def restart(self, where: str, step: steps.Restart) -> None:
        self.server.stop()
        self.start(where, step.environment, step.sections)

    def command(self, where: str, step: steps.Command) -> None:
        config = self.model_config("model_config.command.toml", step.sections)
        environment = ENVIRONMENT | {"DATABASE_URL": self.database.url, "RUST_LOG": "off"}
        arguments = [self.fill(argument) for argument in step.arguments]
        try:
            done = self.server.command(arguments, environment, config)
        except subprocess.TimeoutExpired:
            self.expect(where, "the command ends", f"running after {ANSWER_SECONDS} s", False)
            return
        # A sanitiser reports there, which is looked for in the log.
        with (self.results / "server.log").open("ab") as log:
            log.write(done.stderr)
        entry = {"step": where, "command": " ".join(arguments), "status": done.returncode}
        for name, output in (("stdout", done.stdout), ("stderr", done.stderr)):
            entry[name] = output.decode("utf-8", "surrogateescape")
        self._commands.write(json.dumps(entry) + "\n")
        self._commands.flush()
        self.expect(
            where, f"exit {step.status}", str(done.returncode), done.returncode == step.status
        )

    def within(self, where: str, step: steps.Within) -> None:
        taken = time.monotonic() - self._began[step.since]
        expected = f"under {step.seconds} s since {step.since}"
        self.expect(where, expected, f"{taken:.1f} s", taken < step.seconds)

    def ticket(self, where: str, step: steps.Ticket) -> None:
        want = byoc_ticket(step.secret, step.user, self._variables[step.key])
        found = self._variables[step.ticket]
        self.expect(where, want, found, found == want)


def run_server(results: Path, server) -> None:
    """Takes `server` through every scenario on a fresh database and writes `results`."""
    results.mkdir(parents=True)
    started = time.time()
    rules = [rule for module in SCENARIOS for rule in getattr(module, "RULES", ())]
    with (
        Database(os.environ["DATABASE_URL"]) as database,
        contextlib.closing(Provider(results, rules)) as provider,
    ):
        environment = ENVIRONMENT | {"DATABASE_URL": database.url}
        for arguments in (["migrate"], ["seed-personas"]):
            with (results / "server.log").open("ab") as log:
                status = server.run(arguments, environment, log)
            if status != 0:
                raise RigError(f"{arguments[0]} exited {status}")
        database.read_schema()

        with contextlib.closing(Run(results, 0, database, provider, server)) as run:
            try:
                run.start("healthz", {}, "")
                try:
                    if not SCENARIOS:
                        raise RigError("there is no scenario")
                    for module in SCENARIOS:
                        run.scenario(module)
                except RigError as error:
                    # What was done until then is still worth comparing.
                    run.expect("run", "every step runs", str(error), False)
            finally:
                server.stop()
            # The server can call the provider until it has stopped.
            run.end_segment("end")
        (results / "tables.json").write_text(json.dumps(database.dump()), "utf-8")
        report = re.search(
            rb"AddressSanitizer|LeakSanitizer|runtime error:", (results / "server.log").read_bytes()
        )
        found = report.group().decode() if report else "none"
        run.expect("server.log", "no sanitiser report", found, report is None)
        meta = {
            "began": started - 1,
            "segments": run.segments,
            "expectations": run.expectations,
            "fixed_ids": sorted(run.fixed_ids),
        }
        (results / "meta.json").write_text(json.dumps(meta, indent=1), "utf-8")


def wait_for_health(run: Run, name: str) -> None:
    deadline = time.monotonic() + START_SECONDS
    while exchange(run.port, "GET", "/healthz", None, {})["status"] is None:
        if not run.server.alive():
            raise RigError("the server ended before it answered")
        if time.monotonic() >= deadline:
            raise RigError(f"the server did not answer within {START_SECONDS} s")
        time.sleep(0.1)
    run.record(name, "GET", "/healthz", None, {})


def wait_for_one_day() -> None:
    """Waits out a midnight that the two runs could straddle: rows and prompts hold dates."""
    zones = {"UTC", *(module.ZONE for module in SCENARIOS)}
    while True:
        waits = []
        for zone in zones:
            now = datetime.datetime.now(zoneinfo.ZoneInfo(zone))
            left = 86400 - (now.hour * 3600 + now.minute * 60 + now.second)
            waits.append(left if left < RUN_SECONDS else 0)
        if not max(waits):
            return
        print(f"waiting {max(waits)} s for midnight to pass", flush=True)
        time.sleep(max(waits) + 1)


def main(argv: list[str]) -> int:
    if len(argv) != 3:
        print("usage: driver.py <results> <cpp-binary> (<image> | --cpp-only)", file=sys.stderr)
        return 2
    # The C++ server runs in another directory.
    results, binary, other = Path(argv[0]).resolve(), argv[1], argv[2]
    second = (
        ("cpp-again", Binary(binary)) if other == "--cpp-only" else ("upstream", Image(other))
    )
    # So that the databases are dropped and the servers stopped.
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(143))
    wait_for_one_day()
    status = 0
    for name, server in (("cpp", Binary(binary)), second):
        print(f"running the scenarios on {name}", flush=True)
        try:
            run_server(results / name, server)
        except RigError as error:
            print(f"{name}: {error}", file=sys.stderr)
            log = results / name / "server.log"
            if log.exists():
                tail = log.read_text("utf-8", "replace").splitlines()[-40:]
                print("\n".join(["--- the end of its log", *tail]), file=sys.stderr)
            status = 1
    return status


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
