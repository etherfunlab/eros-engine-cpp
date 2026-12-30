#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Many clients at once against one server, which is meant to be built with the `tsan` preset.

    python3 tools/rig/stress.py <results> <binary> [--seconds <n>] [--clients <n>]

Two clients share each user, so turns of one session meet. Every client does one thing after
another, chosen at random: turns that stream, bursts, turns it leaves midway, one message id sent
several times over, turns on the user's own provider (over TLS), reads, deletions, the erasure of a
user while turns run. All sweepers run every second or two beside them, and what they wait for is
made due again and again.

Nothing is compared. The run fails when ThreadSanitizer or another sanitiser reported anything,
when the server ended or a task of it panicked, when a request got no answer that comes to its
end, or one with a status it should not have, and when a turn does not end once the clients have
gone. `DATABASE_URL`, `PSQL` and the results directory are as in run.sh.
"""

import argparse
import collections
import concurrent.futures
import contextlib
import http.client
import json
import os
import random
import re
import signal
import socket
import struct
import sys
import threading
import time
import traceback
import uuid
from pathlib import Path

import driver
from answers import says
from scenarios import byok_turns
from steps import SECRETS
from tokens import bearer, user_id
from world_sections import COMMENT, DIRECTOR, REPLY, STORIES
from world_sections import SECTIONS as WORLD

THREADS = 4  # The server runs one for each CPU. With fewer, too little happens at once.
STREAMS = 3  # What a user may have at once: CONCURRENT_STREAMS_PER_USER.
SETTLE_SECONDS = 120  # For the turns whose clients have left.
ALWAYS = 10**9

CHAT = "deepseek/deepseek-v4-flash-0731"  # The first model of rig.toml's chain.
JUDGE, SCAN, ARC, FILTER, INPUT, SCENE, SECRETARY, REACTION, PROFILE, FACTS, FIELDS, DETAILS = (
    f"stress/{name}"
    for name in (
        "judge", "scan", "arc", "filter", "input", "scene", "secretary", "reaction", "profile",
        "facts", "fields", "details",
    )
)  # fmt: skip

# A message that holds one of these gets such a stream, and so does every later one of its session.
SLOW = "take your time"
BREAKS = "lose the thread"

# Where upstream answers with a 500 too: of two sends of one id that both find it free, the later;
# a write whose rows are erased under it; and an erasure or a write that Postgres ends because the
# two wait for each other.
LOST = re.compile(
    "chat_messages_client_msg_id_uidx|violates foreign key constraint|deadlock detected"
    "|no rows returned by a query that expected to return at least one row"
)

GOLD = "\n[tasks.chat_companion.tiers.gold]\noutput_filter = true\n"


def section(task: str, model: str, *lines: str) -> str:
    rows = (f'model = "{model}"', "temperature = 0.3", "max_tokens = 1200", *lines)
    return "\n".join((f"\n[tasks.{task}]", *rows, ""))


PROMPT = 'filter_prompt = "Read what is below."'
SECTIONS = "".join(
    (
        GOLD,
        section("chat_output_filter", FILTER, PROMPT),
        section("pde_decision", JUDGE, PROMPT),
        section("pde_scene", SCENE, PROMPT),
        section("scene_extraction", SECRETARY, PROMPT),
        section("chat_reaction", REACTION, PROMPT, "probability = 0.5"),
        section("insight_extraction", FACTS, PROMPT),
        section("character_insight_extraction", DETAILS, PROMPT),
        section("character_insight_structuring", FIELDS),
        section("user_insight_extraction", DETAILS, PROMPT),
        section("user_insight_structuring", FIELDS),
        section("profile_rebuild", PROFILE),
        section("dreaming_scan", SCAN, PROMPT),
        section("arc_rewrite", ARC),
        WORLD,
    )
)

SWEEPERS = {
    "DREAMING_DISABLED": "0",
    "DREAMING_TICK_SECS": "1",
    "DREAMING_IDLE_SECS": "0",
    "SNAPSHOT_DISABLED": "0",
    "SNAPSHOT_CRON": "*/2 * * * * *",
    "WORLD_DISABLED": "0",
    "WORLD_TICK_SECS": "1",
    "WORLD_TOWN_DISABLED": "0",
    "CHAT_QUEUE_DISABLED": "0",
    "CHAT_QUEUE_TICK_SECS": "1",
    "PROFILE_REBUILD_DISABLED": "0",
    "PROFILE_REBUILD_TICK_SECS": "1",
    "PROFILE_REBUILD_IDLE_SECS": "0",
    "FACT_GROUPING_DISABLED": "0",
    "FACT_GROUPING_TICK_SECS": "1",
}

# What the sweepers look for, due once more. A row that is being worked on is left alone.
DUE = """
UPDATE engine.world_states
SET last_run_at = now() - interval '9 days', last_comment_round_at = now() - interval '9 days'
WHERE owner_uid IN (SELECT owner_uid FROM engine.world_states WHERE claimed_at IS NULL
                    FOR UPDATE SKIP LOCKED);
UPDATE engine.persona_story_insights SET last_run_at = now() - interval '9 days'
WHERE instance_id IN (SELECT instance_id FROM engine.persona_story_insights
                      WHERE claimed_at IS NULL FOR UPDATE SKIP LOCKED);
"""

CLAIMED = """
SELECT coalesce(string_agg(m.client_msg_id, ' '), '')
FROM engine.chat_turn_queue q JOIN engine.chat_messages m ON m.id = q.user_message_id
WHERE q.status = 'claimed'
"""


def fixed(kind: str, *names: object) -> str:
    """An id that is the same in every run."""
    return str(uuid.uuid5(uuid.NAMESPACE_URL, "/".join(map(str, ("stress", kind, *names)))))


def user_name(number: int) -> str:
    return f"stress_{number}"


def seed(users: int) -> str:
    """Two personas for each user, the user enrolled in the world, and a post to comment on."""
    script = []
    for user in map(user_name, range(users)):
        owner, first = user_id(user), fixed("instance", user, 0)
        for n in range(2):
            script.append(
                "INSERT INTO engine.persona_instances (id, genome_id, owner_uid) "
                f"SELECT '{fixed('instance', user, n)}', id, '{owner}' "
                f"FROM engine.persona_genomes ORDER BY name LIMIT 1 OFFSET {n};"
            )
        script.append(
            "INSERT INTO engine.world_enrollments (owner_uid, town_enabled, stories_enabled) "
            f"VALUES ('{owner}', true, true);"
            "INSERT INTO engine.world_worldviews (owner_uid, content) "
            f"VALUES ('{owner}', '蒸汽都市');"
            "INSERT INTO engine.world_posts "
            "(id, owner_uid, instance_id, content, scheduled_at, published_at) "
            f"VALUES ('{fixed('post', user)}', '{owner}', '{first}', '有人在吗', now(), now());"
        )
    return "\n".join(script)


def always(rule: dict) -> dict:
    return rule | {"times": ALWAYS}


def stream(model: str, delay_ms: int, count: int, end: str | None = None) -> dict:
    """A streamed answer of `count` pieces `delay_ms` apart, whole or cut off by `end`."""

    def piece(**choice) -> dict:
        frame = {"id": "stress-gen", "model": model, "choices": [choice]}
        return {"data": f"data: {json.dumps(frame)}\n\n", "delay_ms": delay_ms}

    chunks = [piece(delta={"content": f"word {n} "}) for n in range(count)]
    if end is None:
        chunks += [piece(delta={}, finish_reason="stop"), {"data": "data: [DONE]\n\n"}]
        return {"chunks": chunks}
    return {"chunks": chunks, "end": end}


def rules(users: int) -> list[dict]:
    out = []
    for user in map(user_name, range(users)):
        first, second = (fixed("instance", user, n) for n in range(2))
        script = {
            "seed": {"arc": "序幕"},
            "personas": [
                {"instance_id": i, "digest": "在忙", "script_fragments": ["一", "二"]}
                for i in (first, second)
            ],
            "posts": [
                {"instance_id": second, "content": "晚安", "publish_at": "2026-01-01T00:00:00Z"}
            ],
        }
        comment = {
            "post_id": fixed("post", user), "author_instance_id": second, "content": "在",
        }  # fmt: skip
        out.append(says(DIRECTOR, script, first))
        out.append(says(COMMENT, {"comments": [comment]}, comment["post_id"]))
    life = {"insight": {"city": "雾港"}, "digest": "开张", "events": [
        {"category": "work", "content": "铺子开张"}]}  # fmt: skip
    episode = {
        "memories": [{"content": "喜欢雨天", "category": "fact", "persistence": "stable"}],
        "episode": "又聊了一次。",
        "journal": [{"kind": "promise", "occurred_at": "2026-12-01", "summary": "一起去看海",
                     "source": "#1"}],
    }  # fmt: skip
    needs = {"social": "mid", "emotional": "high", "outing": "low", "indulgence": "mid"}
    out += [
        says(STORIES, life),
        says(REPLY, "有的，给你留了一个"),
        says(JUDGE, {"action": "reply_text", "inner_state": "平静", "needs": needs}),
        says(SCENE, {"now": "在旧书店里", "after": ""}),
        says(SECRETARY, "在旧书店里值班"),
        says(REACTION, {"emoji": "👍"}),
        says(FACTS, {"facts": [{"content": "周末常去爬山"}, {"content": "在东京做编辑"}]}),
        says(DETAILS, {"facts": ["在旧书店值班"]}),
        says(FIELDS, {"location": "旧书店", "likes": ["雨天"]}),
        says(PROFILE, {"occupation": "编辑", "interests": ["爬山"]}),
        says(SCAN, episode),
        says(ARC, {"opening": "聊电影时认识。", "arc": "从电影聊到海边，后来在一起了。" * 9}),
        {"match": {"model": FILTER}, "respond": stream(FILTER, 5, 12)},
        {"match": {"model": CHAT, "body_contains": BREAKS}, "respond": stream(CHAT, 5, 6, "reset")},
        {"match": {"model": CHAT, "body_contains": SLOW}, "respond": stream(CHAT, 40, 25)},
        # Those of the user's own provider.
        {"match": {"model": "own-slow"}, "respond": stream("own-slow", 40, 25)},
        {"match": {"model": "own-breaks"}, "respond": stream("own-breaks", 5, 6, "reset")},
        {"match": {"model": "own-refuses"}, "respond": {"status": 401, "body_text": "no"}},
    ]
    return [always(rule) for rule in out]


class Stress:
    """What the clients share."""

    def __init__(self, port: int, own_provider: str, database: driver.Database, users: int):
        self.port = port
        self.own_provider = own_provider
        self.database = database
        self.users = users
        self.over = threading.Event()
        self.left: set[str] = set()  # The ids of the messages whose client went.
        self._lock = threading.Lock()
        self.counts: collections.Counter = collections.Counter()
        self.problems: collections.Counter = collections.Counter()

    def note(self, what: str) -> None:
        with self._lock:
            self.counts[what] += 1

    def problem(self, what: str) -> None:
        with self._lock:
            self.problems[what] += 1

    def make_due(self) -> None:
        while not self.over.wait(2):
            with contextlib.suppress(driver.RigError):  # A deadlock with the server's own writes.
                self.database.value(DUE)


class Client:
    def __init__(self, stress: Stress, number: int) -> None:
        self.stress = stress
        self.random = random.Random(number)
        self.user = user_name(number // 2)
        self.number = number
        self.sent = 0
        self.sessions: dict[int, str] = {}

    ACTIONS = {
        "turn": 8,
        "burst": 3,
        "leave": 6,
        "repeat": 3,
        "own_provider": 5,
        "reads": 5,
        "one_connection": 3,
        "reaction": 2,
        "items": 1,
        "town": 1,
        "groups": 1,
        "keys": 1,
        "feeds": 1,
        "deletions": 1,
        "archive": 0.5,
        "erase": 0.7,
    }

    def run(self, until: float) -> None:
        names, weights = list(self.ACTIONS), list(self.ACTIONS.values())
        while time.monotonic() < until and not self.stress.over.is_set():
            name = self.random.choices(names, weights)[0]
            try:
                getattr(self, name)()
            except Exception:  # noqa: BLE001 - a client that fails is a finding, not the end.
                self.stress.problem(f"{name}: {traceback.format_exc(limit=-2)}")

    # ─── Requests ───────────────────────────────────────────────────────────────────────────────

    def ask(
        self, what: str, method: str, path: str, body=None, *, statuses=(200,), headers=None
    ) -> dict:
        """One request, whose answer must come to its end with one of `statuses`."""
        headers = {"Authorization": bearer(self.user)} | (headers or {})
        raw = None
        if body is not None:
            raw = json.dumps(body, ensure_ascii=False).encode()
            headers["Content-Type"] = "application/json"
        answer = driver.exchange(self.stress.port, method, path, raw, headers)
        status, error = answer["status"], answer["error"]
        if error is not None:
            self.stress.problem(f"{what}: {status} {error}")
        elif status not in statuses and not (status == 500 and LOST.search(answer["body"])):
            self.stress.problem(f"{what}: {status} {answer['body'][:200]}")
        ending = ""
        if status == 200 and path.endswith("/stream"):
            ending = " " + driver.frame_types(answer["body"]).rpartition(" ")[2]
            if error is None and ending not in (" final", " error"):
                self.stress.problem(f"{what}: the last frame is{ending or ' none'}")
        self.stress.note(f"{what}: {error or status}{ending}")
        return answer

    def instance(self, which: int) -> str:
        return fixed("instance", self.user, which)

    def session(self, which: int) -> str:
        if which not in self.sessions:
            body = {"instance_id": self.instance(which)}
            answer = self.ask("start", "POST", "/comp/chat/start", body)
            self.sessions[which] = json.loads(answer["body"])["session_id"]
        return self.sessions[which]

    def message(self, **options) -> dict:
        self.sent += 1
        text = f"Client {self.number} says its line {self.sent}"
        if self.random.random() < 0.15:
            text += ", " + self.random.choice((SLOW, BREAKS))
        if self.random.random() < 0.3:
            options["tier"] = "gold"
        return {"content": text, "client_msg_id": f"stress-{self.number:09}-{self.sent:09}"} | (
            options
        )

    # An archived session is not found, the other client of the user may have it busy, and a user
    # has only so many streams.
    TURN = (200, 404, 409, 429)

    def send(self, what: str, which: int, message: dict, **options) -> dict:
        path = f"/comp/chat/{self.session(which)}/message/stream"
        answer = self.ask(what, "POST", path, message, statuses=self.TURN, **options)
        if answer["status"] == 404:
            self.sessions.pop(which, None)
        return answer

    def all_streams(self) -> bool:
        """Whether the user can have as many streams at once as a user may."""
        self.session(0)
        answers: list[dict] = []
        send = lambda: answers.append(self.send("last", 0, self.message()))  # noqa: E731
        self.together(*[send] * STREAMS)
        return [answer["status"] for answer in answers] == [200] * STREAMS

    def which(self) -> int:
        return self.random.randrange(2)

    # ─── Actions ────────────────────────────────────────────────────────────────────────────────

    def turn(self) -> None:
        self.send("turn", self.which(), self.message())

    def together(self, *calls) -> None:
        with concurrent.futures.ThreadPoolExecutor(len(calls)) as pool:
            for done in [pool.submit(call) for call in calls]:
                done.result()

    def burst(self) -> None:
        which = self.which()
        self.session(which)
        messages = [self.message() for _ in range(3)]
        self.together(*(lambda m=m: self.send("burst", which, m) for m in messages))

    def repeat(self) -> None:
        """One message id three times at once, and once more when it has been answered."""
        which, message = self.which(), self.message()
        self.session(which)
        self.together(*[lambda: self.send("repeat", which, message)] * 3)
        self.send("repeat", which, message)

    def own_provider(self) -> None:
        models = ["own-fine@mine", "own-slow@mine", "own-breaks@mine", "own-refuses@mine"]
        self.random.shuffle(models)
        block = {
            "providers": {
                "mine": {"chat": f"{self.stress.own_provider}/v1/chat/completions", "api_key": "k"}
            },
            "model": models[: self.random.choice((1, 4))],
            "fallback": models[1:],
            "fallback_to_platform": self.random.random() < 0.5,
            "output_regex": [{"pattern": "[.。]", "replacement": ""}],
        }
        headers = {"X-Byok-Caller-Secret": byok_turns.SECRET}
        self.send("own_provider", self.which(), self.message(byok=block), headers=headers)

    def leave(self) -> None:
        """Sends a turn, or half of one, and goes before the answer has ended."""
        path = f"/comp/chat/{self.session(self.which())}/message/stream"
        message = self.message()
        self.stress.left.add(message["client_msg_id"])
        body = json.dumps(message).encode()
        head = (
            f"POST {path} HTTP/1.1\r\nHost: stress\r\nAuthorization: {bearer(self.user)}\r\n"
            f"Content-Type: application/json\r\nContent-Length: {len(body)}\r\n\r\n"
        )
        with socket.create_connection((driver.LOOPBACK, self.stress.port), timeout=30) as sock:
            half = self.random.random() < 0.15
            sock.sendall(head.encode() + (body[: len(body) // 2] if half else body))
            until = time.monotonic() + self.random.choice((0, 0.005, 0.02, 0.1, 0.4))
            while (left := until - time.monotonic()) > 0:
                sock.settimeout(left)
                try:
                    if not sock.recv(256):
                        break
                except TimeoutError:
                    break
            if self.random.random() < 0.5:  # A reset, where a plain close sends its end.
                sock.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
        self.stress.note("leave: gone")

    def reads(self) -> None:
        which = self.which()
        session, instance, user = self.session(which), self.instance(which), user_id(self.user)
        paths = [
            f"/comp/chat/{session}/history?limit=20",
            f"/bff/v1/comp/chat/{session}/history?limit=20",
            f"/comp/chat/{user}/sessions",
            f"/comp/user/{user}/profile",
            f"/comp/instance/{instance}/profile",
            f"/bff/v1/comp/affinity/{session}",
            f"/bff/v1/comp/affinities/{user}",
            f"/v2/comp/instance/{instance}/insight/character",
            f"/v2/comp/instance/{instance}/insight/user",
            f"/v2/comp/user/{user}/facts",
            f"/v2/comp/user/{user}/memories",
        ]
        chosen = self.random.sample(paths, 4)
        # Nothing is known of a pair before its first turn, and an archived session is not found.
        self.together(
            *(lambda p=p: self.ask("reads", "GET", p, statuses=(200, 404)) for p in chosen)
        )

    def one_connection(self) -> None:
        """Requests on a connection that is kept, the last two sent without waiting."""
        path = f"/comp/chat/{user_id(self.user)}/sessions"
        headers = {"Authorization": bearer(self.user)}
        port = self.stress.port
        connection = http.client.HTTPConnection(
            driver.LOOPBACK, port, timeout=driver.ANSWER_SECONDS
        )
        with contextlib.closing(connection):
            for _ in range(4):
                connection.request("GET", path, headers=headers)
                response = connection.getresponse()
                response.read()
                self.stress.note(f"one_connection: {response.status}")
            head = f"GET {path} HTTP/1.1\r\nHost: s\r\nAuthorization: {bearer(self.user)}\r\n"
            connection.sock.sendall(f"{head}\r\n{head}Connection: close\r\n\r\n".encode())
            data = b""
            while piece := connection.sock.recv(65536):
                data += piece
            if data.count(b"HTTP/1.1 200 OK\r\n") != 2:
                self.stress.problem("one_connection: two requests at once got no two answers")

    def reaction(self) -> None:
        session = self.session(self.which())
        history = self.ask(
            "history", "GET", f"/comp/chat/{session}/history?limit=20", statuses=(200, 404)
        )
        found = re.findall(r'"id":"([0-9a-f-]{36})"', history["body"])
        if not found:
            return
        path = f"/v2/comp/session/{session}/message/{self.random.choice(found)}/reaction"
        # Only a message of hers takes one.
        statuses = (200, 204, 400, 404, 409, 422)
        self.ask("reaction", "PUT", path, {"emoji": "👍"}, statuses=statuses)
        self.ask("reaction", "DELETE", path, statuses=statuses)
        self.ask("read", "POST", f"/comp/chat/{session}/read", statuses=(200, 204, 404))

    def items(self) -> None:
        path = f"/v2/comp/instance/{self.instance(self.which())}/items"
        body = {"name": f"scarf {self.random.randrange(9)}"}
        self.ask("items", "POST", path, body, statuses=(200, 201, 400, 409, 422))
        self.ask("items", "GET", path)

    def town(self) -> None:
        base = f"/world/town/{user_id(self.user)}"
        self.ask("town", "GET", f"{base}/feed")
        path = f"{base}/posts/{fixed('post', self.user)}/comments"
        self.ask("town", "POST", path, {"content": "在的"}, statuses=(200, 404))

    def groups(self) -> None:
        """A group of the user's two personas, whose sessions the other client may archive."""
        gone = (404, 409)
        members = {"member_session_ids": [self.session(0), self.session(1)]}
        made = self.ask("groups", "POST", "/v2/comp/group", members, statuses=(200, *gone))
        if made["status"] != 200:
            return
        path = f"/v2/comp/group/{json.loads(made['body'])['group_id']}"
        self.together(
            lambda: self.ask("groups", "GET", "/v2/comp/groups"),
            lambda: self.ask("groups", "PATCH", path, {"title": "us"}, statuses=(200, *gone)),
            lambda: self.ask(
                "groups", "DELETE", f"{path}/members/{self.sessions[0]}", statuses=(204, *gone)
            ),
        )
        self.ask("groups", "DELETE", path, statuses=(204, *gone))

    def keys(self) -> None:
        headers = {"x-byoc-caller-secret": SECRETS["BYOC_CALLER_SECRET"]}
        issued = self.ask("keys", "POST", "/v2/comp/byoc/init", headers=headers)
        body = json.loads(issued["body"])
        body = {"key": body["key"], "ticket": body["ticket"]}
        self.ask("keys", "POST", "/v2/comp/byoc/create", body, headers=headers)

    def feeds(self) -> None:
        since = "since=2020-01-01T00:00:00Z&limit=50"
        for feed, name in (
            ("insights/changes", "INSIGHTS_EXPORT"),
            ("insights/deletions", "INSIGHTS_EXPORT"),
            ("facts/changes", "FACTS_EXPORT"),
            ("facts/deletions", "FACTS_EXPORT"),
        ):
            header = {f"x-{name.lower().replace('_', '-')}-secret": SECRETS[f"{name}_SECRET"]}
            self.ask("feeds", "GET", f"/svc/v1/{feed}?{since}", headers=header)

    def deletions(self) -> None:
        user = user_id(self.user)
        kind = self.random.choice(("facts", "memories"))
        listed = self.ask("deletions", "GET", f"/v2/comp/user/{user}/{kind}")
        found = re.findall(r'"id":"([0-9a-f-]{36})"', listed["body"])
        if found:
            path = f"/v2/comp/user/{user}/{kind}/{self.random.choice(found)}"
            self.ask("deletions", "DELETE", path, statuses=(204, 404))

    def archive(self) -> None:
        which = self.which()
        path = f"/comp/instance/{self.instance(which)}/sessions"
        self.ask("archive", "DELETE", path, statuses=(200, 204, 404))
        self.sessions.pop(which, None)

    def erase(self) -> None:
        """Any user, whose turns go on."""
        user = user_id(user_name(self.random.randrange(self.stress.users)))
        headers = {"x-user-erase-secret": SECRETS["USER_ERASE_SECRET"]}
        self.ask("erase", "POST", f"/svc/v1/users/{user}/erase", headers=headers)


# ─── The run ────────────────────────────────────────────────────────────────────────────────────


def wait_for_turns(stress: Stress) -> None:
    """The turns whose clients left are driven to their end all the same: a turn holds a stream of
    its user until then, and at the end every user has all of them again."""
    deadline = time.monotonic() + SETTLE_SECONDS
    for number in range(stress.users):
        client = Client(stress, 2 * number)
        client.sent = 10**6  # No id of its first run.
        while not client.all_streams():
            if time.monotonic() >= deadline:
                held = f"a turn of {client.user} has not ended"
                stress.problem(f"{held} {SETTLE_SECONDS} s after the last client")
                break
            time.sleep(1)
    # A client that goes while its message is being stored leaves a turn nobody drives, as with
    # upstream: the queue's worker releases it when the claim is stale.
    while (claimed := set(stress.database.value(CLAIMED).split())) - stress.left:
        if time.monotonic() >= deadline:
            stress.problem(f"turns are not settled: {sorted(claimed - stress.left)[:9]}")
            break
        time.sleep(1)
    print(f"{len(claimed & stress.left)} turns whose clients left as they were being stored")


def reports(log: str) -> dict[str, tuple[int, str]]:
    """The sanitisers' reports in the server's log and the lines of a task that panicked, each
    with how often it came and the first of its kind."""
    found: dict[str, tuple[int, str]] = {}
    for block in re.split(r"(?m)^={18,}$", log):
        summary = re.search(r"SUMMARY: \w+Sanitizer: (.*)", block)
        if summary:
            count, first = found.get(summary.group(1), (0, block.strip()))
            found[summary.group(1)] = (count + 1, first)
    broken = r"task panicked:\n.*|ladder update failed.*|runtime error: .*|Sanitizer:DEADLYSIGNAL"
    for line in re.findall(f".*(?:{broken})", log):
        count, first = found.get(line, (0, line))
        found[line] = (count + 1, first)
    return found


def run(results: Path, binary: str, seconds: float, clients: int) -> bool:
    users = (clients + 1) // 2
    own = results / "own"
    own.mkdir(parents=True)
    options = f"suppressions={driver.REPO / 'tools/tsan/suppressions.txt'} history_size=4"
    os.environ["TSAN_OPTIONS"] = f"{options} {os.environ.get('TSAN_OPTIONS', '')}"
    server = driver.Binary(binary)
    environment = SWEEPERS | {"SSL_CERT_FILE": str(driver.TLS_AUTHORITY)}
    answers = rules(users)
    with (
        driver.Database(os.environ["DATABASE_URL"]) as database,
        contextlib.closing(driver.Provider(results, answers)) as provider,
        contextlib.closing(driver.Provider(own, answers, tls=True)) as own_provider,
    ):
        shared = driver.ENVIRONMENT | {"DATABASE_URL": database.url}
        for arguments in (["migrate"], ["seed-personas"]):
            with (results / "server.log").open("ab") as log:
                if server.run(arguments, shared, log) != 0:
                    raise driver.RigError(f"{arguments[0]} failed")
        database.value(seed(users))
        with contextlib.closing(driver.Run(results, 0, database, provider, server)) as started:
            try:
                started.start("healthz", environment, SECTIONS)
                stress = Stress(started.port, own_provider.origin, database, users)
                beside = threading.Thread(target=stress.make_due)
                beside.start()
                until = time.monotonic() + seconds
                try:
                    with concurrent.futures.ThreadPoolExecutor(clients) as pool:
                        for number in range(clients):
                            pool.submit(Client(stress, number).run, until)
                finally:
                    stress.over.set()
                    beside.join()
                if server.alive():
                    wait_for_turns(stress)
                if not server.alive():
                    stress.problem("the server ended")
            finally:
                server.stop()
    log = (results / "server.log").read_text("utf-8", "replace")
    return report(stress, reports(log), len(provider.calls()) + len(own_provider.calls()))


def report(stress: Stress, found: dict[str, tuple[int, str]], calls: int) -> bool:
    print(f"{sum(stress.counts.values())} requests, {calls} calls of the providers")
    for what, count in sorted(stress.counts.items()):
        print(f"{count:7} {what}")
    idle = set(Client.ACTIONS) - {what.partition(":")[0] for what in stress.counts}
    for action in sorted(idle):
        stress.problem(f"{action}: never done")
    for what, count in stress.problems.most_common():
        print(f"PROBLEM {count} x {what}")
    for what, (count, first) in found.items():
        print(f"REPORT {count} x {what}\n{first}\n")
    good = not stress.problems and not found
    print("nothing found" if good else "FAILED")
    return good


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("results", type=Path)
    parser.add_argument("binary")
    parser.add_argument("--seconds", type=float, default=90)
    parser.add_argument("--clients", type=int, default=24)
    args = parser.parse_args(argv)
    if (os.cpu_count() or 1) < THREADS:
        print(f"the server needs {THREADS} CPUs to run that many threads", file=sys.stderr)
        return 2
    # So that the database is dropped and the server stopped.
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(143))
    try:
        good = run(args.results.resolve(), args.binary, args.seconds, args.clients)
    except driver.RigError as error:
        print(error, file=sys.stderr)
        return 1
    return 0 if good else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
