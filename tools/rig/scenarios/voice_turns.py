# SPDX-License-Identifier: MIT
"""Voice turns: two calls of one pair, the second beginning with the first; recall that is in time
and recall that is not; models that fail, break off or say nothing, and the message sent again;
interruptions; and the sessions, bodies and messages that are refused.

Of a reply that is being streamed the rig sees only the end, so what a client does meanwhile is left
to `voice_test.cpp`.
"""

import hashlib
import json

from answers import embeds
from steps import Calls, Http, Restart, Settle, Sql

ZONE = "UTC"

ONE, TWO = "rig/voice-one", "rig/voice-two"
SECTIONS = f"""
[tasks.chat_voice]
model = "{ONE}"
fallback = ["{TWO}"]
filter_prompt = "Speak in one short breath."
temperature = 0.7
max_tokens = 300
top_p = 0.9
recall = true

[tasks.pde_decision]
model = "rig/voice-judge"
filter_prompt = "Decide."
"""

CALLER, STRANGER = "caller", "voice_stranger"


def uid(number: int) -> str:
    return f"00000000-0000-4000-8a25-{number:012d}"


GENOME, OTHER_GENOME, INSTANCE, BYOC, ARCHIVED = (uid(number) for number in range(1, 6))
TEXT, FIRST, SECOND, BYOC_CALL, NO_INSTANCE, GONE, NOWHERE = (uid(n) for n in range(11, 18))

SEED = f"""
INSERT INTO engine.persona_genomes (id, name, system_prompt, art_metadata) VALUES
  ('{GENOME}', 'rig voice', 'You are Mia, on the telephone.', '{{"smoking": true}}'),
  ('{OTHER_GENOME}', 'rig voice archived', 'p', '{{}}');
INSERT INTO engine.persona_instances (id, genome_id, owner_uid, status, byoc_key) VALUES
  ('{INSTANCE}', '{GENOME}', '{{user:{CALLER}}}', 'active', NULL),
  ('{BYOC}', NULL, '{{user:{CALLER}}}', 'active', decode(repeat('8a', 32), 'hex')),
  ('{ARCHIVED}', '{OTHER_GENOME}', '{{user:{CALLER}}}', 'archived', NULL);
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel, last_active_at) VALUES
  ('{TEXT}', '{{user:{CALLER}}}', '{INSTANCE}', 'text', '2026-12-01T10:00:00Z'),
  ('{FIRST}', '{{user:{CALLER}}}', '{INSTANCE}', 'voice', '2026-12-01T11:00:00Z'),
  ('{SECOND}', '{{user:{CALLER}}}', '{INSTANCE}', 'voice', '2026-12-01T09:00:00Z'),
  ('{BYOC_CALL}', '{{user:{CALLER}}}', '{BYOC}', 'voice', '2026-12-01T10:00:00Z'),
  ('{NO_INSTANCE}', '{{user:{CALLER}}}', NULL, 'voice', '2026-12-01T10:00:00Z'),
  ('{GONE}', '{{user:{CALLER}}}', '{ARCHIVED}', 'voice', '2026-12-01T10:00:00Z');
-- Its clock is ahead, so that no time passes for it between the turns.
INSERT INTO engine.companion_affinity (session_id, user_id, instance_id, warmth, trust, intrigue,
  intimacy, patience, tension, updated_at)
VALUES ('{TEXT}', '{{user:{CALLER}}}', '{INSTANCE}', 0.7, 0.7, 0.7, 0.7, 0.5, 0.7,
  '2100-01-01T00:00:00Z');
INSERT INTO engine.human_insights (user_id, occupation, love_values, interests, updated_at) VALUES
  ('{{user:{CALLER}}}', '设计师', '慢热', ARRAY['爬山'], '2026-12-01T10:00:00Z');
INSERT INTO engine.relationship_arcs (instance_id, opening, arc, folded_through) VALUES
  ('{INSTANCE}', '他们在书店认识。', '后来常常通话。', '2026-12-01T10:00:00Z');
"""
# What she still feels of it, and her needs, come from this row. It is of the run itself.
GIFT = f"""
INSERT INTO engine.chat_messages (session_id, role, content, metadata) VALUES
  ('{TEXT}', 'user', '给你',
   '{{"action": {{"type": "give", "item": "cigarette", "quantity": 1, "response": "accept"}},
     "needs": {{"social": "high", "emotional": "high", "outing": "mid", "indulgence": "mid"}}}}');
INSERT INTO engine.companion_memories (session_id, user_id, instance_id, content, embedding,
  category)
SELECT '{TEXT}', '{{user:{CALLER}}}', i.id, i.content,
  ('[1' || repeat(',0', 511) || ']')::vector, i.category
FROM (VALUES (NULL, '喜欢冬天的海', 'preference'), ('{INSTANCE}'::uuid, '约好一起去看海', NULL))
  AS i(id, content, category);
"""

HELLO, AGAIN = "喂？", "在。"  # Too short to recall for.
SEA, SLOW = "我们什么时候去看海", "你还记得那家店吗"
SCOPED = "讲讲你今天做了什么"
FALLING, CUT, FILTERED = "电梯", "隧道", "嘘"
LOST, REPAIRED = "信号", "换句"
HEARD, UNHEARD, SILENT, NEVER = "说吧", "好的", "没了", "挂了"
HELLO_AGAIN = "又是我"


def streamed(model: str, pieces: list[str], containing: str, finish: str = "stop",
             end: str | None = None) -> dict:
    """The provider's rule for one call to `model` that holds `containing`: a frame for each piece,
    and one with the usage, or the connection's end instead."""
    generation = f"fake-gen-{hashlib.sha256((model + containing).encode()).hexdigest()[:16]}"
    base = {"id": generation, "model": model}
    frames = [base | {"choices": [{"delta": {"content": piece}}]} for piece in pieces]
    usage = {"prompt_tokens": 100, "completion_tokens": 9, "total_tokens": 109, "cost": 0.00002}
    if end is None:
        frames.append(
            base | {"choices": [{"delta": {}, "finish_reason": finish}], "usage": usage}
        )
    texts = [json.dumps(frame, ensure_ascii=False) for frame in frames]
    texts += ["[DONE]"] if end is None else []
    respond = {"chunks": [{"data": f"data: {text}\n\n"} for text in texts]}
    if end is not None:
        respond["end"] = end
    return {"match": {"model": model, "body_contains": containing}, "respond": respond}


def down(model: str, status: int, containing: str) -> dict:
    return {
        "match": {"model": model, "body_contains": containing},
        "respond": {
            "openrouter_error": {"status": status, "code": status, "message": "the model is down"}
        },
    }


def late(rule: dict, delay_ms: int) -> dict:
    return rule | {"respond": rule["respond"] | {"delay_ms": delay_ms}}


# A message stays in the history of the turns after it, so each rule is for one call and they are in
# the order of the turns.
RULES = [
    streamed(ONE, ["喂，", "我在呢。"], HELLO),
    streamed(ONE, ["听得见。"], AGAIN),
    embeds(SEA, [[1.0]]),
    streamed(ONE, ["这个周末", "怎么样？"], SEA),
    late(embeds(SLOW, [[1.0]]), 2000),
    streamed(ONE, ["哪一家？"], SLOW),
    streamed(ONE, ["理了一天书。"], SCOPED),
    down(ONE, 503, FALLING),
    streamed(TWO, ["现在好了。"], FALLING),
    streamed(ONE, [], CUT),
    streamed(TWO, ["我刚", "想说"], CUT, end="close"),
    streamed(ONE, ["有人在"], FILTERED, finish="content_filter"),
    down(ONE, 503, LOST),
    down(TWO, 429, LOST),
    streamed(ONE, ["刚才断了。"], LOST),
    streamed(ONE, ["从前有一座山，", "山里有座庙。"], HEARD),
    streamed(ONE, ["那我接着讲。"], UNHEARD),
    down(ONE, 503, SILENT),
    down(TWO, 503, SILENT),
    down(ONE, 503, NEVER),
    down(TWO, 503, NEVER),
    streamed(ONE, ["又想我了？"], HELLO_AGAIN),
]


def message_id(name: str) -> str:
    return f"rig-voice-{name:->16}"


def send(name: str, content: str, frames: tuple[str, ...] | None = None, status: int = 200,
         session: str = FIRST, user: str | None = CALLER, of: str | None = None,
         **options: object) -> Http:
    """A turn whose message has the id of the turn `of`, its own without one."""
    return Http(
        f"{name}_send",
        "POST",
        f"/comp/voice/{session}/turn/stream",
        {"content": content, "client_msg_id": message_id(of or name), **options},
        user=user,
        status=status,
        frames=frames,
    )


def interrupt(name: str, of: str, spoken: str, status: int = 200, session: str = FIRST,
              user: str | None = CALLER) -> Http:
    return Http(
        f"{name}_interrupt",
        "POST",
        f"/comp/voice/{session}/turn/interrupt",
        {"client_msg_id": message_id(of), "spoken_text": spoken},
        user=user,
        status=status,
    )


def raw(name: str, body: str, status: int, session: str = FIRST, route: str = "stream") -> Http:
    path = f"/comp/voice/{session}/turn/{route}"
    return Http(f"{name}_raw", "POST", path, body, user=CALLER, status=status)


def settled(name: str, one: int, two: int, embeddings: int = 0) -> list:
    return [
        Settle(f"{name}_settled"),
        Calls(
            f"{name}_calls",
            {
                f'"model":"{ONE}"': one,
                f'"model":"{TWO}"': two,
                "/v1/embeddings\n": embeddings,
                "": one + two + embeddings,
            },
        ),
    ]


def reply_to(name: str, want: str, of: str | None = None) -> Sql:
    """The reply to the turn, whether it was cut, and the model that made it."""
    return Sql(
        f"{name}_reply",
        "SELECT COALESCE(string_agg(concat_ws('|', r.content, r.truncated, "
        "COALESCE(g.model, 'none')), ';'), 'nothing') FROM engine.chat_messages u "
        "JOIN engine.chat_messages r ON r.user_message_id = u.id AND r.role = 'assistant' "
        "LEFT JOIN engine.llm_generations g ON g.generation_id = r.generation_id "
        f"WHERE u.client_msg_id = '{message_id(of or name)}'",
        want=want,
    )


STATE, WORDS = "body_state", ("delta", "done")
SPOKEN = (STATE, *WORDS)

REFUSED = [
    send("text_session", HELLO, status=409, session=TEXT),
    send("no_session", HELLO, status=404, session=NOWHERE),
    send("bad_session", HELLO, status=400, session="x"),
    send("no_instance", HELLO, status=500, session=NO_INSTANCE),
    send("byoc_session", HELLO, status=400, session=BYOC_CALL),
    send("archived_instance", HELLO, status=404, session=GONE),
    send("stranger", HELLO, status=403, user=STRANGER),
    send("nobody", HELLO, status=401, user=None),
    send("empty", "", status=422),
    send("long", "长" * 4097, status=422),
    send("long_id", HELLO, status=400, of="x" * 27),
    send("spaced_id", HELLO, status=400, of="a b"),
    send("bad_memory_scope", HELLO, status=422, memory_scope="all"),
    send("bad_affinity_scope", HELLO, status=422, affinity_scope="warm"),
    send("bad_axis", HELLO, status=422, affinity_scope=["warm"]),
    raw("no_content", '{"client_msg_id":"x"}', 422),
    raw("no_id", '{"content":"x"}', 422),
    raw("twice", '{"content":"x","content":"y","client_msg_id":"x"}', 422),
    raw("cut", '{"content":"x"', 400),
    raw("nothing", "", 400),
    raw("array", '["", "x"]', 422),
    interrupt("text_session", "first", "x", 409, session=TEXT),
    interrupt("no_session", "first", "x", 404, session=NOWHERE),
    interrupt("bad_session", "first", "x", 400, session="x"),
    interrupt("stranger", "first", "x", 403, user=STRANGER),
    interrupt("nobody", "first", "x", 401, user=None),
    interrupt("long", "first", "长" * 4097, 422),
    interrupt("short_id", "x" * 27, "x", 400),
    raw("no_spoken_text", '{"client_msg_id":"x"}', 422, route="interrupt"),
    raw("null_spoken_text", '{"client_msg_id":"x","spoken_text":null}', 422, route="interrupt"),
]

STEPS = [
    Sql("seed", SEED),
    send("off", HELLO, status=501),
    interrupt("off", "off", "x", 404),
    Restart("voice", {}, SECTIONS),
    Sql("gift", GIFT),
    # The first call.
    send("first", HELLO, SPOKEN, memory_scope="full"),
    *settled("first", 1, 0),
    reply_to("first", f"喂，我在呢。|f|{ONE}"),
    Sql(
        "began",
        "SELECT concat_ws('|', metadata->'voice_bootstrap'->>'insights', "
        "metadata->'voice_bootstrap'->>'story', metadata->'voice_bootstrap'->'needs'->>'social') "
        f"FROM engine.chat_sessions WHERE id = '{FIRST}'",
        want='["职业：设计师", "感情观：慢热", "兴趣：爬山"]|他们在书店认识。\n后来常常通话。|high',
    ),
    # The call goes on with what it began with.
    Sql("moved_on", f"UPDATE engine.human_insights SET occupation = '厨师' "
                    f"WHERE user_id = '{{user:{CALLER}}}'"),
    send("second", AGAIN, SPOKEN, affinity_scope=["trust"], memory_scope="none"),
    *settled("second", 1, 0),
    send("sea", SEA, SPOKEN, memory_scope="full"),
    *settled("sea", 1, 0, 1),
    send("slow", SLOW, SPOKEN),
    *settled("slow", 1, 0, 1),
    send("scoped", SCOPED, SPOKEN, memory_scope="none", affinity_scope=[]),
    *settled("scoped", 1, 0),
    # Models that fail.
    send("falling", FALLING, SPOKEN),
    *settled("falling", 1, 1),
    reply_to("falling", f"现在好了。|f|{TWO}"),
    send("cut", CUT, SPOKEN),
    *settled("cut", 1, 1),
    reply_to("cut", f"我刚想说|t|{TWO}"),
    send("filtered", FILTERED, SPOKEN),
    *settled("filtered", 1, 0),
    reply_to("filtered", f"有人在|t|{ONE}"),
    # A message that no model answered is answered when it comes again, once.
    send("lost", LOST, (STATE, "error")),
    *settled("lost", 1, 1),
    reply_to("lost", "nothing"),
    send("repaired", REPAIRED, SPOKEN, of="lost"),
    *settled("repaired", 1, 0),
    reply_to("repaired", f"刚才断了。|f|{ONE}", of="lost"),
    send("repeated", LOST, status=409, of="lost"),
    Sql(
        "typed",
        "INSERT INTO engine.chat_messages (session_id, role, content, client_msg_id, sent_at) "
        f"VALUES ('{FIRST}', 'user', '打字', '{message_id('typed')}', '2026-12-01T10:00:00Z')",
    ),
    send("typed", "打字", status=409, of="typed"),
    interrupt("typed", "typed", "x", 404),
    # Interruptions.
    send("heard", HEARD, SPOKEN),
    *settled("heard", 1, 0),
    interrupt("heard", "heard", "从前有"),
    reply_to("heard", f"从前有|t|{ONE}"),
    interrupt("heard_again", "heard", "从前有一座"),
    reply_to("heard_again", f"从前有一座|t|{ONE}", of="heard"),
    send("heard_repeated", HEARD, status=409, of="heard"),
    send("unheard", UNHEARD, SPOKEN),
    *settled("unheard", 1, 0),
    interrupt("unheard", "unheard", ""),
    reply_to("unheard", f"那我接着讲。|f|{ONE}"),
    interrupt("stale", "heard", "x", 409),
    interrupt("unknown", "unknown", "x", 404),
    send("silent", SILENT, (STATE, "error")),
    *settled("silent", 1, 1),
    interrupt("silent", "silent", ""),
    reply_to("silent", "nothing"),
    send("silent_repeated", SILENT, status=409, of="silent"),
    send("never", NEVER, (STATE, "error")),
    *settled("never", 1, 1),
    interrupt("never", "never", "嗯"),
    reply_to("never", "嗯|t|none"),
    *REFUSED,
    # The second call, which begins with the end of the first.
    send("next", HELLO_AGAIN, SPOKEN, session=SECOND),
    *settled("next", 1, 0),
    Sql(
        "next_began",
        "SELECT concat_ws('|', metadata->'voice_bootstrap'->>'prev_session_id', "
        "right(metadata->'voice_bootstrap'->>'prev_call', 11)) "
        f"FROM engine.chat_sessions WHERE id = '{SECOND}'",
        want=f"{FIRST}|用户：挂了\n她：嗯",
    ),
    Sql(
        "counted",
        "SELECT pending_turns FROM engine.relationship_scan_state "
        f"WHERE instance_id = '{INSTANCE}'",
        want="14",
    ),
]
