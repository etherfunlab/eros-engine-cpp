# SPDX-License-Identifier: MIT
"""Turns sent to the async route and driven by the chat-queue worker: one that waited for the worker
to start, with a repeat and a send past the cap while it did, one served as it came, and one that
fails until it is given up. And what the worker makes of rows an ended process left: a stale claim
without an attempt left, one whose message was answered, a BYOK turn, a group's and one on a sealed
character.

One turn is driven at a time, so the rows of all of them have an order to compare.
"""

import dataclasses

from scenarios.judged_turns import replied, streamed
from scenarios.text_reply import EVALUATION, REPLY
from steps import Calls, Http, Restart, Settle, Sql, Within

ZONE = "America/Chicago"  # Aria's clock, which the prompt's `[now]` line reads.

JUDGE, PRODUCT = "rig/queue-judge", "rig/queue-product"
SECTIONS = f"""
[tasks.pde_decision]
model = "{JUDGE}"
temperature = 0.3
max_tokens = 400
filter_prompt = "Decide how she meets the turn."

[tasks.chat_product_qa]
model = "{PRODUCT}"
temperature = 0.3
max_tokens = 800
filter_prompt = "Answer from the product sheet."
"""
WORKER = {
    "CHAT_QUEUE_DISABLED": "0",
    "CHAT_QUEUE_TICK_SECS": "1",
    "CHAT_QUEUE_CONCURRENCY": "1",
    "CHAT_QUEUE_MAX_ATTEMPTS": "2",
}

WAITED, PROMPT, UNANSWERED = "等你有空再回我", "今天店里人多吗", "这个软件怎么退款"

RULES = [
    *[streamed(JUDGE, [{"content": '{"action":"product_qa","reply_mode":"follow"}'}], UNANSWERED)]
    * 2,
    *[
        {
            "match": {"model": PRODUCT, "body_contains": UNANSWERED},
            "respond": {
                "openrouter_error": {"status": 503, "code": 503, "message": "no provider available"}
            },
        }
    ]
    * 2,
]

# Five messages of the user, each in a session of its own.
LEFT = """
INSERT INTO engine.persona_instances (id, owner_uid, byoc_key)
VALUES ('0c0e0000-0000-4000-8000-000000000030', '{user:left}', decode(repeat('5e', 32), 'hex'));
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel)
SELECT ('0c0e0000-0000-4000-8000-00000000000' || n)::uuid, '{user:left}',
       CASE n WHEN 4 THEN NULL WHEN 5 THEN '0c0e0000-0000-4000-8000-000000000030'
              ELSE '{instance}' END::uuid,
       CASE n WHEN 4 THEN 'group' ELSE 'text' END
FROM generate_series(1, 5) n;
INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at)
SELECT ('0c0e0000-0000-4000-8000-00000000001' || n)::uuid,
       ('0c0e0000-0000-4000-8000-00000000000' || n)::uuid, 'user', '第' || n || '句',
       timestamptz '2026-11-01T10:00:00Z' + make_interval(mins => n)
FROM generate_series(1, 5) n;
INSERT INTO engine.chat_messages (session_id, role, content, user_message_id, sent_at)
VALUES ('0c0e0000-0000-4000-8000-000000000002', 'assistant', '在的',
        '0c0e0000-0000-4000-8000-000000000012', '2026-11-01T10:02:30Z');
INSERT INTO engine.chat_turn_queue
  (id, session_id, user_message_id, user_id, status, attempts, claimed_at, params, created_at)
SELECT ('0c0e0000-0000-4000-8000-00000000002' || n)::uuid,
       ('0c0e0000-0000-4000-8000-00000000000' || n)::uuid,
       ('0c0e0000-0000-4000-8000-00000000001' || n)::uuid, '{user:left}', status, attempts,
       CASE status WHEN 'claimed' THEN timestamptz '2026-11-01T11:00:00Z' END, params::jsonb,
       timestamptz '2026-11-01T10:00:00Z' + make_interval(mins => n)
FROM (VALUES
  (1, 'claimed', 2, NULL),
  (2, 'claimed', 1, NULL),
  (3, 'pending', 0, '{"byok":{"fallback_to_platform":false}}'),
  (4, 'pending', 1, NULL),
  (5, 'claimed', 1, NULL)
) rows (n, status, attempts, params);
"""

PHRASES = "WHERE kind = 'chat_stream_failure_fallback_phrases'"


def start(user: str) -> Http:
    return Http(
        f"{user}_start",
        "POST",
        "/comp/chat/start",
        {"genome_id": "{genome}"},
        user=user,
        save={"session": "session_id", "instance": "instance_id"},
        status=200,
    )


def send(user: str, name: str, content: str, status: int, number: int = 1, **options) -> Http:
    """The user's message `number`, sent to the async route."""
    return Http(
        f"{user}_{name}",
        "POST",
        "/v2/comp/session/{session}/message/async",
        {"content": content, "client_msg_id": f"rig-queued-{user:->14}-{number}", **options},
        user=user,
        status=status,
    )


def queue(user: str, want: str, name: str = "queue") -> Sql:
    """The user's queue rows, in the order they were queued."""
    return Sql(
        f"{user}_{name}",
        "SELECT string_agg(concat_ws(':', status, attempts, last_error), ' ' ORDER BY created_at) "
        f"FROM engine.chat_turn_queue WHERE user_id = '{{user:{user}}}'",
        want=want,
    )


def rows(user: str, want: str) -> Sql:
    return Sql(
        f"{user}_rows",
        "SELECT string_agg(role, ' ' ORDER BY role) FROM engine.chat_messages "
        "WHERE session_id = '{session}'",
        want=want,
    )


def served(user: str) -> list:
    """The user's one turn, driven to its end."""
    return [
        Settle(
            f"{user}_settled",
            until=(
                "SELECT count(*) = 1 FROM engine.chat_turn_queue "
                "WHERE session_id = '{session}' AND status = 'done'",
                *replied(1, 0),
            ),
        ),
        Calls(f"{user}_calls", {REPLY: 1, EVALUATION: 1}),
        queue(user, "done:1"),
        rows(user, "assistant user"),
        Http(f"{user}_poll", "GET", "/comp/chat/{session}/history", user=user, status=200),
    ]


NOW = send("prompt", "send", PROMPT, 202, user_timezone=ZONE, outfit="米色风衣", tier="gold")
FAILING = send("refunded", "send", UNANSWERED, 202)

STEPS = [
    Sql("genome", "SELECT id FROM engine.persona_genomes WHERE name = 'Aria'", save="genome"),
    start("left"),
    Sql("left_rows", LEFT),
    # No worker runs: the turn waits, and so does its session.
    Restart("without_a_worker", {"CHAT_QUEUE_PENDING_CAP": "1"}),
    start("patient"),
    send("patient", "send", WAITED, 202),
    send("patient", "repeated", WAITED, 202),
    send("patient", "past_the_cap", "还在吗", 429, 2),
    queue("patient", "pending:0", "waiting"),
    Settle("nothing_driven"),
    Calls("no_calls", {"": 0}),
    # The older rows come first, and none of them asks a provider.
    Restart("with_a_worker", WORKER),
    *served("patient"),
    queue(
        "left",
        "failed:2:stale claim: worker died mid-turn done:2:stale claim: worker died mid-turn "
        "failed:1:byok_unavailable "
        "failed:2:group_turn_not_redriven failed:2:byoc_unavailable",
    ),
    Sql(
        "left_notices",
        "SELECT string_agg(right(user_message_id::text, 1) || content, ' ' ORDER BY "
        "user_message_id) FROM engine.chat_messages WHERE role = 'system_error' AND "
        "session_id::text LIKE '0c0e0000-%'",
        want=" ".join(f"{n}AI 回复失败，请稍后再试" for n in (1, 3, 4, 5)),
    ),
    start("prompt"),
    NOW,
    *served("prompt"),
    dataclasses.replace(NOW, name="prompt_repeated", status=200),
    send("prompt", "byok", "用我的", 400, 2, byok={
        "providers": {"mine": {"chat": "{provider}/v1/chat/completions", "api_key": "k"}},
        "model": "rig/mine@mine",
    }),
    send("prompt", "card", "看这张", 400, 3, character="sealed"),
    Settle("prompt_repeats"),
    Calls("prompt_repeat_calls", {"": 0}),
    Within("prompt_in_time", since="prompt_start", seconds=60),
    # A product answer whose models are down fails where no phrase can stand in for it.
    Sql(
        "phrases", f"SELECT payload FROM engine.error_handling_config {PHRASES}", save="phrases"
    ),
    Sql("no_phrases", f"UPDATE engine.error_handling_config SET payload = '[]' {PHRASES}"),
    Restart("judged", WORKER, SECTIONS),
    start("refunded"),
    FAILING,
    Settle(
        "refunded_settled",
        until=(
            "SELECT bool_and(status = 'failed') FROM engine.chat_turn_queue "
            "WHERE session_id = '{session}'",
        ),
    ),
    Calls("refunded_calls", {f'"model":"{JUDGE}"': 2, f'"model":"{PRODUCT}"': 2, "": 4}),
    queue("refunded", "failed:2:product_qa generation failed on all candidates"),
    rows("refunded", "system_error user"),
    dataclasses.replace(FAILING, name="refunded_repeated", status=200),
    Http("refunded_poll", "GET", "/comp/chat/{session}/history", user="refunded", status=200),
    Sql(
        "phrases_back",
        f"UPDATE engine.error_handling_config SET payload = $was${{phrases}}$was$ {PHRASES}",
    ),
]
