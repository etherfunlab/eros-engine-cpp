# SPDX-License-Identifier: MIT
"""Pictures of hers revised on request: on the message the first one answered, on a message of the
request's own, as a whole chat turn with words and without, scored by the evaluator alone, and on a
date. Then a chain that gives nothing, and what the route refuses.

Each kind has a user of its own, with one relationship. No relationship takes two scored edits, so
none decays between them.
"""

import json

from answers import fails, says
from steps import Calls, Http, Restart, Settle, Sql

ZONE = "Asia/Singapore"  # The clock of a persona without one, which the `[now]` line reads.
ONE, TWO = "rig/revise-one", "rig/revise-two"
SECTIONS = f"""
[tasks.chat_image_edit_compose]
model = "{ONE}"
fallback = ["{TWO}"]
filter_prompt = {{ soft = "REVISE SOFTLY", hard = "REVISE HARD" }}
temperature = 0.5
top_p = 0.8
max_tokens = 300
"""
EVALUATION = "你就是对话里的这个角色。刚跟对方聊完一轮"
EMBEDDING = "/v1/embeddings"
AHEAD = "2126-12-01T10:00:00.250Z"
AGO = "2026-01-01T10:00"


def uid(kind: int, number: int = 0) -> str:
    return f"0ed10000-0000-4000-{0x8000 + kind:04x}-{number:012d}"


GENOME = uid(0)
KINDS = ("plain", "stored", "talker", "silent", "judged", "dated", "late")
NUMBERS = {user: number for number, user in enumerate(KINDS, 1)}


def session(user: str) -> str:
    return uid(1, NUMBERS[user])


def picture(user: str) -> str:
    return uid(3, NUMBERS[user])


GROUP, SEALED, WORDS, EVENT_PICTURE, SEALED_PICTURE = (uid(4, number) for number in range(1, 6))
MARKER = {
    "image": {
        "prompt": " on a rooftop ",
        "caption": " 在天台看夕阳 ",
        "aspect_ratio": "3:4",
        "image_ref": "face",
    }
}


def message(id_: str, session_id: str, minute: int, role: str, content: str, answers: str = "NULL",
            metadata: object = None) -> str:
    kept = "NULL" if metadata is None else f"'{json.dumps(metadata, ensure_ascii=False)}'"
    return (
        "INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at, "
        f"user_message_id, metadata) VALUES ('{id_}', '{session_id}', '{role}', '{content}', "
        f"'{AGO}:{minute:02d}Z', {answers}, {kept});\n"
    )


def pair(user: str) -> str:
    """A user with an instance of her, a session, and a picture that answered a message in it. They
    have a streak of silences, which a whole turn ends."""
    number = NUMBERS[user]
    asked = uid(2, number)
    return (
        "INSERT INTO engine.persona_instances (id, genome_id, owner_uid) VALUES "
        f"('{uid(5, number)}', '{GENOME}', '{{user:reviser_{user}}}');\n"
        "INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel) VALUES "
        f"('{session(user)}', '{{user:reviser_{user}}}', '{uid(5, number)}', 'text');\n"
        "INSERT INTO engine.companion_affinity (session_id, user_id, instance_id, ghost_streak, "
        f"updated_at) VALUES ('{session(user)}', '{{user:reviser_{user}}}', '{uid(5, number)}', 2, "
        f"'{AHEAD}');\n"
        + message(asked, session(user), 1, "user", "拍张照")
        + message(picture(user), session(user), 2, "assistant", "", f"'{asked}'", MARKER)
    )


def date(user: str, ends_at: str) -> str:
    """Makes the pair's session the inviting one of a date, which the picture is moved to."""
    number = NUMBERS[user]
    return f"""
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel) VALUES
  ('{uid(6, number)}', '{{user:reviser_{user}}}', '{uid(5, number)}', 'activity');
INSERT INTO engine.persona_events (id, instance_id, event_key, kind, started_at, ends_at) VALUES
  ('{uid(7, number)}', '{uid(5, number)}', 'date', 'date', '{AGO}:00Z', '{ends_at}');
INSERT INTO engine.activities (session_id, sub_session_id, event_id, duration, place, content)
VALUES ('{session(user)}', '{uid(6, number)}', '{uid(7, number)}', 'short', 'park', 'a walk');
UPDATE engine.chat_messages SET session_id = '{uid(6, number)}'
WHERE session_id = '{session(user)}';
"""


SEED = (
    "INSERT INTO engine.persona_genomes (id, name, system_prompt, art_metadata) VALUES "
    f"""('{GENOME}', 'Nora', 'You are Nora.', '{{"appearance": " 银色短发 "}}');\n"""
    + "".join(pair(user) for user in KINDS)
    + date("dated", AHEAD)
    + date("late", f"{AGO}:30Z")
    + message(WORDS, session("plain"), 3, "assistant", "words")
    + message(EVENT_PICTURE, session("plain"), 4, "assistant", "", metadata=MARKER)
    + f"""
INSERT INTO engine.persona_instances (id, owner_uid, byoc_key)
VALUES ('{uid(5, 99)}', '{{user:reviser_plain}}', decode(repeat('ed', 32), 'hex'));
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel) VALUES
  ('{GROUP}', '{{user:reviser_plain}}', NULL, 'group'),
  ('{SEALED}', '{{user:reviser_plain}}', '{uid(5, 99)}', 'text');
"""
    + message(SEALED_PICTURE, SEALED, 5, "assistant", "", f"'{uid(2, 1)}'", MARKER)
)


def about(instruction: str) -> str:
    """What only the composer's call for this instruction holds."""
    return json.dumps(f"[修改要求]\n{instruction}\n", ensure_ascii=False)[1:-1]


DRESS = {"prompt": " in a red dress ", "caption": " 换了条裙子 "}
RULES = [
    fails(ONE, 503, about("换套衣服")),
    says(TWO, DRESS, about("换套衣服")),
    says(ONE, "in a long coat", about("换件大衣")),
    says(ONE, DRESS, about("换条红裙子")),
    says(ONE, DRESS, about("换条短裙")),
    says(ONE, DRESS, about("换条长裙")),
    says(ONE, DRESS, about("换双鞋")),
    fails(ONE, 500, about("换个发型")),
    fails(TWO, 529, about("换个发型"), retry_after="7"),
    says(ONE, " ", about("换个背景")),
    says(TWO, {"prompt": "", "caption": "c"}, about("换个背景")),
]


def edit(name: str, instruction: str, status: int, user: str = "plain", session_id: str = "",
         message_id: str = "", caller: str | None = "", **fields) -> Http:
    """An edit of the user's picture, unless the ids name another."""
    path = (
        f"/v2/comp/session/{session_id or session(user)}/message/{message_id or picture(user)}"
        "/image/edit"
    )
    caller = f"reviser_{user}" if caller == "" else caller
    return Http(name, "POST", path, {"instruction": instruction} | fields, user=caller,
                status=status)


def painted(name: str, instruction: str, row: str) -> Sql:
    return Sql(
        f"{name}_painted",
        "SELECT concat_ws(' ', source, status, attempts, last_failure, "
        "'generation ' || (generation_id IS NOT NULL)) FROM engine.chat_images_events "
        f"WHERE inputs->>'instruction' = '{instruction}' AND source = 'image_edit'",
        want=row,
    )


def stored(name: str, session_id: str, rows: str) -> Sql:
    """The rows the edits of the session have stored, oldest first: the role, whether there are
    words, and whether it is an edited picture."""
    return Sql(
        f"{name}_stored",
        "SELECT coalesce(string_agg(concat_ws(':', role, CASE WHEN content <> '' THEN 'words' END, "
        "CASE WHEN metadata->'image' ? 'edit_of' THEN 'edit' END), ' ' ORDER BY sent_at), '') "
        f"FROM engine.chat_messages WHERE session_id = '{session_id}' "
        "AND sent_at > '2026-06-01T00:00:00Z'",
        want=rows,
    )


def scored(name: str, user: str, streak: int, judged: bool = True) -> list:
    """The work that follows an edit has left one affinity event, and this streak."""
    row = f"FROM engine.companion_affinity WHERE session_id = '{session(user)}'"
    events = (
        "FROM engine.companion_affinity_events e JOIN engine.companion_affinity a "
        f"ON a.id = e.affinity_id WHERE a.session_id = '{session(user)}'"
    )
    return [
        Settle(f"{name}_settled", until=(f"SELECT count(*) = 1 {events}",)),
        Sql(f"{name}_streak", f"SELECT ghost_streak {row}", want=str(streak)),
        Sql(
            f"{name}_scored",
            f"SELECT coalesce(e.context->>'eval_skip_reason', 'judged') {events}",
            want="judged" if judged else "activity",
        ),
    ]


def calls(name: str, one: int, two: int = 0, evaluated: int = 0, embedded: int = 0) -> Calls:
    return Calls(
        f"{name}_calls",
        {
            f'"model":"{ONE}"': one,
            f'"model":"{TWO}"': two,
            EVALUATION: evaluated,
            EMBEDDING: embedded,
        },
    )


STEPS = [
    Sql("seed", SEED),
    edit("not_configured", "换套衣服", 501),
    Restart("configured", {}, SECTIONS),
    edit("plain", " 换套衣服 ", 200, style="anime", prompt_variant=" soft "),
    Settle("plain_settled"),
    calls("plain", 1, 1),
    painted("plain", "换套衣服", "image_edit ok 2 generation true"),
    stored("plain", session("plain"), "assistant:edit"),
    edit("kept", "换件大衣", 200, "stored", persist_instruction=True, aspect_ratio="1:1"),
    Settle("kept_settled"),
    calls("kept", 1),
    painted("kept", "换件大衣", "image_edit ok 1 generation true"),
    stored("kept", session("stored"), "user:words assistant:edit"),
    edit(
        "with_words",
        "换条红裙子",
        200,
        "talker",
        persist_instruction=True,
        reply_with_text=1,
        prompt_traits=[{"tag": "rig", "text": "说话短一点"}],
        user_timezone=ZONE,
        user_country="SG",
    ),
    *scored("with_words", "talker", 0),
    # What her words recall, and the two memories.
    calls("with_words", 1, evaluated=1, embedded=3),
    stored("with_words", session("talker"), "user:words assistant:words:edit"),
    edit("without_words", "换条短裙", 200, "silent", persist_instruction=True, reply_with_text=0),
    *scored("without_words", "silent", 0),
    calls("without_words", 1, evaluated=1),
    stored("without_words", session("silent"), "user:words assistant:edit"),
    edit("judged", "换条长裙", 200, "judged", evaluate_affinity=True),
    *scored("judged", "judged", 2),
    calls("judged", 1, evaluated=1),
    stored("judged", session("judged"), "assistant:edit"),
    edit(
        "on_a_date",
        "换双鞋",
        200,
        "dated",
        uid(6, NUMBERS["dated"]),
        persist_instruction=True,
        reply_with_text=0,
    ),
    *scored("on_a_date", "dated", 0, judged=False),
    calls("on_a_date", 1),
    stored("on_a_date", uid(6, NUMBERS["dated"]), "user:words assistant:edit"),
    edit("after_the_date", "换双鞋", 409, "late", uid(6, NUMBERS["late"])),
    edit("all_down", "换个发型", 529, persist_instruction=True),
    Settle("all_down_settled"),
    calls("all_down", 1, 1),
    painted("all_down", "换个发型", "image_edit exhausted 2 upstream_error generation false"),
    edit("all_blank", "换个背景", 502),
    Settle("all_blank_settled"),
    calls("all_blank", 1, 1),
    painted("all_blank", "换个背景", "image_edit exhausted 2 empty_prompt generation true"),
    # Neither has stored anything beside its audit row.
    stored("exhausted", session("plain"), "assistant:edit"),
    edit("not_mine", "a", 403, caller="reviser_stored"),
    edit("nobody", "a", 401, caller=None),
    edit("no_session", "a", 404, session_id=uid(1, 77)),
    edit("in_a_group", "a", 409, session_id=GROUP),
    edit("no_message", "a", 404, message_id=uid(3, 77)),
    edit("of_another_session", "a", 404, message_id=picture("stored")),
    edit("not_a_picture", "a", 409, message_id=WORDS),
    edit("answered_nothing", "a", 409, message_id=EVENT_PICTURE),
    edit("bad_id", "a", 400, message_id="7"),
    edit("card_missing", "a", 400, session_id=SEALED, message_id=SEALED_PICTURE),
    edit("card_unadmitted", "a", 403, character="x"),
    edit("not_mine_and_blank", " ", 403, caller="reviser_stored"),
    edit("blank", " \n\u3000", 422),
    edit("too_long", "字" * 4097, 422),
    edit("bad_ratio", "a", 422, aspect_ratio="2:1"),
    edit("bad_style", "a", 422, style="oil"),
    edit("bad_odds", "a", 422, reply_with_text=1.5),
    edit("null_flag", "a", 422, persist_instruction=None),
    edit("bad_trait", "a", 400, prompt_traits=[{"tag": "", "text": "x"}]),
    Settle("refused"),
    Calls("no_calls", {"": 0}),
    stored("refused", session("plain"), "assistant:edit"),
]
