# SPDX-License-Identifier: MIT
"""Emoji on messages: the user's on one of hers, through the routes, and hers on the user's, after
a turn. The turns run with a chance of one and a range of three emoji: her first is unqualified,
her second is the fallback model's and fenced, and her third is outside the range.
"""

from answers import says
from steps import Calls, Http, Restart, Settle, Sql, Within

ZONE = "America/Chicago"  # Aria's clock, which the prompt's `[now]` line reads.

ALLOWED = "/v2/comp/reactions"


def uid(kind: str, number: int) -> str:
    """A fixed id: `kind` is four hex digits."""
    return f"00000000-0000-4000-{kind}-{number:012d}"


NOBODY = uid("8f10", 0)
OTHER_SESSION, GROUP, ARCHIVED = (uid("8f10", number) for number in range(1, 4))
ASKED, HERS, SYSTEM, ELSEWHERE, GROUPED, GONE = (uid("8f20", number) for number in range(1, 7))


def reaction(session: str, message: str) -> str:
    return f"/v2/comp/session/{session}/message/{message}/reaction"


def put(name: str, body: object, path: str = reaction("{session}", HERS), **options) -> Http:
    return Http(f"put_{name}", "PUT", path, body, **{"user": "reactor", **options})


def delete(name: str, path: str = reaction("{session}", HERS), user: str | None = "reactor"):
    return Http(f"delete_{name}", "DELETE", path, user=user)


SEED = f"""
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel, archived) VALUES
  ('{OTHER_SESSION}', '{{user:reactor}}', '{{instance}}', 'voice', false),
  ('{GROUP}', '{{user:reactor}}', NULL, 'group', false),
  ('{ARCHIVED}', '{{user:reactor}}', '{{instance}}', 'text', true);
INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at) VALUES
  ('{ASKED}', '{{session}}', 'user', 'a', '2026-12-01T10:00:00Z'),
  ('{HERS}', '{{session}}', 'assistant', 'b', '2026-12-01T10:00:01Z'),
  ('{SYSTEM}', '{{session}}', 'system_error', 'c', '2026-12-01T10:00:02Z'),
  ('{ELSEWHERE}', '{OTHER_SESSION}', 'assistant', 'd', '2026-12-01T10:00:03Z'),
  ('{GROUPED}', '{GROUP}', 'assistant', 'e', '2026-12-01T10:00:04Z'),
  ('{GONE}', '{ARCHIVED}', 'assistant', 'f', '2026-12-01T10:00:05Z')
"""

# What a reaction may be sent as; most of it is refused.
EMOJI = {
    "tone": "👍🏽",
    "family": "👨‍👩‍👧",
    "flag": "🇮🇪",
    "keycap": "#⃣",
    "handshake": "🫱🏻‍🫲🏿",
    "digit": "1",
    "text": "ok",
    "empty": "",
    "two": "👍👍",
    "beside_text": "👍 ok",
    "space": " 👍",
    "shortcode": ":heart:",
    "joiner": "👍\u200d",
}
BODIES = {
    "array": '["👍"]',
    "array_long": '["👍", 1]',
    "missing": "{}",
    "null": '{"emoji":null}',
    "number": '{"emoji":1}',
    "unknown": '{"why":[1],"emoji":"👍"}',
    "duplicate": '{"emoji":"👍","emoji":"👍"}',
    "escaped": '{"emoji":"\\ud83d\\udc4d"}',
    "lone_surrogate": '{"emoji":"\\ud83d"}',
    "cut": '{"emoji":"👍"',
    "nothing": "",
}
# Another session, message or author, in the order the routes look at them.
PLACES = {
    "no_session": reaction(NOBODY, HERS),
    "archived": reaction(ARCHIVED, GONE),
    "group": reaction(GROUP, GROUPED),
    "group_no_message": reaction(GROUP, NOBODY),
    "no_message": reaction("{session}", NOBODY),
    "elsewhere": reaction("{session}", ELSEWHERE),
    "the_users": reaction("{session}", ASKED),
    "a_systems": reaction("{session}", SYSTEM),
    "bad_session": reaction("x", HERS),
    "bad_message": reaction("{session}", "y"),
    "both_bad": reaction("x", "%ff"),
}

ROUTES = [
    Http("allowed", "GET", ALLOWED, user="reactor"),
    Http("allowed_nobody", "GET", ALLOWED),
    Http(
        "start",
        "POST",
        "/comp/chat/start",
        {"genome_id": "{genome}"},
        user="reactor",
        save={"session": "session_id", "instance": "instance_id"},
        status=200,
    ),
    Sql("seed", SEED),
    delete("none"),
    put("heart", {"emoji": "❤"}, status=200),
    put("heart_again", {"emoji": "❤️"}),
    Http("history", "GET", "/comp/chat/{session}/history", user="reactor"),
    *(put(name, {"emoji": emoji}) for name, emoji in EMOJI.items()),
    *(put(f"body_{name}", body) for name, body in BODIES.items()),
    put("no_type", '{"emoji":"👍"}', content_type=None),
    # Neither the place nor the owner is asked about before the body is read, nor the emoji before
    # both are known.
    *(put(f"at_{name}", {"emoji": "ok"}, path) for name, path in PLACES.items()),
    put("at_no_session_cut", "{", PLACES["no_session"]),
    put("stranger", {"emoji": "ok"}, user="stranger"),
    put("nobody", {"emoji": "👍"}, user=None),
    *(delete(f"at_{name}", path) for name, path in PLACES.items()),
    delete("stranger", user="stranger"),
    delete("nobody", user=None),
    Http("wrong_method", "POST", reaction("{session}", HERS), {}, user="reactor"),
    Sql(
        "kept",
        f"SELECT reaction IS NOT NULL FROM engine.chat_messages WHERE id = '{HERS}'",
        want="t",
    ),
    delete("last"),
    delete("again"),
    Sql(
        "cleared",
        "SELECT count(*) FROM engine.chat_messages m "
        "JOIN engine.chat_sessions s ON s.id = m.session_id "
        "WHERE s.user_id = '{user:reactor}' "
        "AND (m.reaction IS NOT NULL OR m.reacted_at IS NOT NULL)",
        want="0",
    ),
    Settle("routes_done"),
    Calls("routes_calls", {"": 0}),
]

MODEL, FALLBACK = "rig/reaction", "rig/reaction-fallback"
SECTION = f"""
[tasks.chat_reaction]
model = "{MODEL}"
fallback = ["{FALLBACK}"]
temperature = 0.7
max_tokens = 60
probability = 1.0
filter_prompt = '''
你就是对话里的这个角色。给对方这条消息点一个表情，只输出 {{"emoji": "…"}}；不想点就留空。
'''
"""
RULES = [
    says(MODEL, {"emoji": "❤"}),
    {
        "match": {"model": MODEL},
        "respond": {
            "openrouter_error": {"status": 503, "code": 503, "message": "no provider available"}
        },
    },
    says(FALLBACK, '好的：\n```json\n{"emoji": " 🎉 ", "why": "开心"}\n```'),
    says(MODEL, {"emoji": "🔥"}),
]


def turn(number: int, message: str, answered: int, reactions: str, calls: dict[str, int]) -> list:
    """The turn `number` of the session. `answered` is how many reaction calls have been answered
    by its end, `reactions` what is then on the user's messages, `-` for none."""
    mine = "FROM engine.chat_messages WHERE session_id = '{session}' AND role = 'user'"
    return [
        Http(
            f"turn_{number}",
            "POST",
            "/comp/chat/{session}/message/stream",
            {
                "content": message,
                "client_msg_id": f"rig-reactions-turn-{number:013d}",
                "audit": {"user": "rig-client", "session_id": "rig-group"},
            },
            user="reacted",
            status=200,
            frames=("meta", "delta", "done", "final"),
        ),
        Settle(
            f"turn_{number}_settled",
            until=(
                f"SELECT count(*) = {number} FROM engine.chat_turn_queue "
                "WHERE session_id = '{session}' AND status = 'done'",
                f"SELECT count(*) = {2 * number} FROM engine.companion_memories "
                "WHERE session_id = '{session}'",
                f"SELECT count(*) = {number} FROM engine.companion_affinity_events e "
                "JOIN engine.companion_affinity a ON a.id = e.affinity_id "
                "WHERE a.session_id = '{session}'",
                f"SELECT count(*) = {answered} FROM engine.llm_generations "
                "WHERE session_id = '{session}' AND task = 'chat_reaction'",
                f"SELECT string_agg(coalesce(reaction, '-'), ' ' ORDER BY sent_at) = '{reactions}' "
                f"{mine}",
            ),
        ),
        Calls(f"turn_{number}_calls", {'"stream":true': 1, **calls}),
        Sql(
            f"turn_{number}_reply",
            "SELECT id FROM engine.chat_messages WHERE session_id = '{session}' "
            "AND role = 'assistant' ORDER BY sent_at DESC LIMIT 1",
            save="reply",
        ),
    ]


def on_reply(name: str, method: str, body: object, status: int) -> Http:
    path = reaction("{session}", "{reply}")
    return Http(name, method, path, body, user="reacted", status=status)


CHOSEN, FELL_BACK = f'"model":"{MODEL}"', f'"model":"{FALLBACK}"'
TURNS = [
    Restart("reacting", {"CHAT_REACTION_EMOJI": "👍🏽, ❤ ,,🎉,👍"}, SECTION),
    Http("narrowed", "GET", ALLOWED, user="reacted"),
    Http(
        "turns_start",
        "POST",
        "/comp/chat/start",
        {"genome_id": "{genome}"},
        user="reacted",
        save={"session": "session_id", "instance": "instance_id"},
        status=200,
    ),
    *turn(
        1,
        "我今天升职了，想第一个告诉你",
        1,
        "❤️",
        {CHOSEN: 1, FELL_BACK: 0, "[reactions]": 0},
    ),
    on_reply("react_outside", "PUT", {"emoji": "🔥"}, 400),
    on_reply("react_tone", "PUT", {"emoji": "👍🏿"}, 200),
    *turn(
        2,
        "周末一起去看展好不好？",
        2,
        "❤️ 🎉",
        {CHOSEN: 1, FELL_BACK: 1, "你回了 ❤️": 1, "对方回了 👍🏿": 1},
    ),
    on_reply("react_then_not", "PUT", {"emoji": "❤️"}, 200),
    on_reply("react_not", "DELETE", None, 204),
    *turn(
        3,
        "那就说定了，周六下午见",
        3,
        "❤️ 🎉 -",
        {CHOSEN: 1, FELL_BACK: 0, "你回了 🎉": 1, "对方回了": 0},
    ),
    Within("turns_in_time", since="turns_start", seconds=60),
    Http("turns_history", "GET", "/comp/chat/{session}/history", user="reacted"),
]

STEPS = [
    Sql("genome", "SELECT id FROM engine.persona_genomes WHERE name = 'Aria'", save="genome"),
    *ROUTES,
    *TURNS,
]
