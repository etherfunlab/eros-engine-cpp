# SPDX-License-Identifier: MIT
"""Her lines prepared for a speech model: eight in one answer, streams, and what the route refuses.

The lines of one request are prepared at the same time. Where two of them stream, the second
line's model answers later than the first is done, so that the order of the frames is fixed.
"""

import json

from answers import fails, streams
from steps import SECRETS, Calls, Http, Restart, Settle, Sql

ZONE = "UTC"
USER = "speaker"
ONE, TWO = "rig/speech-one", "rig/speech-two"
SECTIONS = f"""
[tasks.chat_speech]
model = "{ONE}"
fallback = ["{TWO}"]
filter_prompt = "PREPARE THE LINE"
temperature = 0.4
top_p = 0.7
max_tokens = 400
"""


def uid(number: int) -> str:
    return f"0a0e0000-0000-4000-8000-{number:012d}"


GENOME, INSTANCE, SEALED = (uid(number) for number in range(1, 4))
TEXT, VOICE, DATE, SEALED_CHAT = (uid(number) for number in range(11, 15))
SCOPE = {
    axis: True for axis in ("warmth", "trust", "intrigue", "intimacy", "patience", "tension")
}

# The lines of the chat by number: whose, the text and the metadata.
LINES = {
    1: ("user", "在吗？", None),
    2: ("assistant", "刚睡醒 [yawns]", {"tone": "drowsy"}),
    3: ("assistant", "第二句", {"tone": "erotic", "affinity_scope": SCOPE}),
    4: ("assistant", "third \"line\"", {"tone": "unheard_of", "affinity_scope": "all"}),
    5: ("assistant", "fourth", {"tone": 7}),
    6: ("system_error", "not said", None),
    7: ("assistant", "fifth", {"tone": "mean", "affinity_scope": SCOPE | {"tension": False}}),
    8: ("assistant", " \n", None),
    9: ("user", "晚安", None),
    10: ("assistant", "streamed first", {"tone": "focused"}),
    11: ("assistant", "streamed second", None),
    12: ("assistant", "accepted", {"tone": "emotional"}),
    13: ("assistant", "nobody says this", None),
}
ON_A_DATE = 31


def message(number: int, role: str, content: str, metadata, session: str = TEXT) -> str:
    stored = "NULL" if metadata is None else f"'{json.dumps(metadata)}'"
    return (
        "INSERT INTO engine.chat_messages (id, session_id, role, content, metadata, sent_at) "
        f"VALUES ('{uid(100 + number)}', '{session}', '{role}', '{content}', {stored}, "
        f"'2026-12-01T10:{number:02d}:00Z');\n"
    )


SEED = f"""
INSERT INTO engine.persona_genomes (id, name, system_prompt, art_metadata)
VALUES ('{GENOME}', 'Vera', 'You are Vera.', '{{"age": 27}}');
INSERT INTO engine.persona_instances (id, genome_id, owner_uid) VALUES
  ('{INSTANCE}', '{GENOME}', '{{user:{USER}}}');
INSERT INTO engine.persona_instances (id, owner_uid, byoc_key) VALUES
  ('{SEALED}', '{{user:{USER}}}', decode(repeat('0e', 32), 'hex'));
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel) VALUES
  ('{TEXT}', '{{user:{USER}}}', '{INSTANCE}', 'text'),
  ('{VOICE}', '{{user:{USER}}}', '{INSTANCE}', 'voice'),
  ('{DATE}', '{{user:{USER}}}', '{INSTANCE}', 'activity'),
  ('{SEALED_CHAT}', '{{user:{USER}}}', '{SEALED}', 'text');
INSERT INTO engine.companion_affinity
  (session_id, user_id, instance_id, warmth, trust, intrigue, intimacy, patience, tension,
   updated_at)
VALUES ('{TEXT}', '{{user:{USER}}}', '{INSTANCE}', 0.6, 0.7, 0.5, 0.6, 0.5, 0.7,
        '2100-01-01T00:00:00Z');
INSERT INTO engine.activities
  (id, session_id, sub_session_id, duration, place, content, settled_at)
VALUES ('{uid(21)}', '{TEXT}', '{DATE}', 'short', 'pier', 'walk', '2026-12-02T00:00:00Z');
"""
MESSAGES = "".join(message(number, *line) for number, line in LINES.items()) + message(
    ON_A_DATE, "assistant", "on the pier", {"tone": "default"}, DATE
)


def about(number: int) -> str:
    """What only the call that prepares this line holds."""
    line = "on the pier" if number == ON_A_DATE else LINES[number][1]
    return json.dumps(f"The line to prepare:\n{line}", ensure_ascii=False)[1:]


RULES = [
    streams(ONE, [" \n", "[yawns] ", "刚睡醒", " \n"], about(2)),
    # White space is no answer, though it is paid for.
    streams(ONE, [" ", "\n"], about(3)),
    streams(TWO, ["第二", "句"], about(3), finish="length"),
    # What came before the break stands.
    streams(ONE, ["third \"li"], about(4), end="close"),
    fails(ONE, 503, about(5)),
    fails(TWO, 429, about(5), retry_after="7"),
    fails(ONE, 500, about(7)),
    streams(TWO, ["fifth"], about(7)),
    streams(ONE, [" ", "[laughs]", "", " streamed first "], about(10)),
    streams(ONE, ["streamed ", "second"], about(11), delay_ms=2500),
    fails(ONE, 529, about(12)),
    streams(TWO, ["accepted"], about(12)),
    fails(ONE, 503, about(13)),
    streams(TWO, [""], about(13), end="close"),
    streams(ONE, ["on ", "the pier"], about(ON_A_DATE)),
]


def ids(*numbers: int) -> dict:
    return {"message_ids": [uid(100 + number) for number in numbers]}


def speak(name: str, body, status: int, session: str = TEXT, user=USER, **more) -> Http:
    path = f"/comp/chat/{session}/messages/speech"
    return Http(name, "POST", path, body, user=user, status=status, **more)


GENERATIONS = f"SELECT count(*) FROM engine.llm_generations WHERE model IN ('{ONE}', '{TWO}')"

STEPS = [
    Sql("seed", SEED),
    Sql("seed_lines", MESSAGES),
    speak("not_configured", ids(2), 501),
    speak("not_configured_for_a_card", ids(2), 501, SEALED_CHAT),
    speak("not_configured_in_voice", ids(2), 409, VOICE),
    Restart("configured", {"BYOC_CALLER_SECRET": SECRETS["BYOC_CALLER_SECRET"]}, SECTIONS),
    # A line for each way to end, in the order asked; 99 is nobody's.
    speak("whole", ids(9, 4, 2, 99, 3, 8, 7, 5), 200),
    Settle("whole_settled"),
    Sql("whole_generations", GENERATIONS, want="5"),
    Calls("whole_calls", {"": 8, "PREPARE THE LINE": 8}),
    speak(
        "streamed",
        ids(10, 6, 11) | {"stream": True},
        200,
        frames=("item_error", "delta", "done", "delta", "done", "final"),
    ),
    Settle("streamed_settled"),
    Calls("streamed_calls", {"": 2}),
    # The header asks for a stream too, and the last hop is the one that is told.
    speak(
        "accepted",
        ids(12) | {"rewrite": True, "stream": False},
        200,
        headers={"accept": "text/event-stream"},
        frames=("delta", "done", "final"),
    ),
    speak("nobody_answers", ids(13) | {"stream": True}, 200, frames=("item_error", "final")),
    speak("on_a_date", ids(ON_A_DATE), 200, DATE),
    Settle("said"),
    Calls("said_calls", {"": 5}),
    Sql("generations", GENERATIONS, want="10"),
    Sql(
        "nothing_else_is_written",
        f"SELECT count(*) FROM engine.chat_messages WHERE session_id = '{TEXT}'",
        want=str(len(LINES)),
    ),
    speak("none", ids(), 422),
    speak("eight_unknown", ids(*range(80, 88)), 200),
    speak("nine", ids(*range(80, 89)), 422),
    speak("twice", ids(2, 3, 2), 422),
    speak("not_an_id", {"message_ids": ["x"]}, 422),
    speak("no_ids", {}, 422),
    speak("null_stream", ids(2) | {"stream": None}, 422),
    speak("not_json", "{", 400),
    speak("not_typed", ids(2), 415, content_type="text/plain"),
    speak("nobody", ids(2), 401, user=None),
    speak("not_mine", ids(2), 403, user="speech_stranger"),
    speak("no_session", ids(2), 404, uid(77)),
    speak("no_session_and_no_ids", ids(), 422, uid(77)),
    speak("bad_session", ids(2), 400, "7"),
    speak("in_voice", ids(2), 409, VOICE),
    speak("of_a_card", ids(2), 400, SEALED_CHAT),
    Settle("refused"),
    Calls("no_calls", {"": 0}),
]
