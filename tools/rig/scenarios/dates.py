# SPDX-License-Identifier: MIT
"""Settling dates: ended by the user before and after the clock, by the next message to her, and
one nobody answered; and what is at work on her while a date runs and afterwards.

The dates are seeded with fixed ids and times. Each has a user of its own.
"""

import json

from answers import says
from steps import Calls, Http, Restart, Settle, Sql, Within

ZONE = "America/Chicago"  # Aria's clock, which the prompt's `[now]` line reads.

JUDGE = "rig/date-judge"
SECTIONS = f"""
[tasks.activity_judge]
model = "{JUDGE}"
temperature = 0.3
max_tokens = 1200
"""
JUDGED = f'"model":"{JUDGE}"'


def uid(kind: str, number: int) -> str:
    """A fixed id: `kind` is four hex digits."""
    return f"00000000-0000-4000-{kind}-{number:012d}"


def grade(value: int, direction: str = "up") -> dict:
    return {"grade": value, "direction": direction}


VERDICT = {
    "warmth": 3,
    "trust": grade(2),
    "intrigue": grade(1),
    "intimacy": grade(2),
    "tension": grade(1, "down"),
    "patience": 3,
    "reason": "他今天很用心",
    "episode": "  用户和AI去海边散步，\n聊到了小时候。 ",
    "moments": [
        {"kind": "promise", "summary": "用户答应下次带AI去看日出", "due_on": "2026-12-20"},
        {"kind": " confession ", "summary": "用户说\n喜欢AI", "due_on": "2026-12-20"},
        {"kind": "shared_plan", "summary": "一起学冲浪", "due_on": "下周末"},
        {"kind": "gift", "summary": "用户送了AI一束花"},
        {"kind": "first_meet", "summary": "两人第一次见面"},
        {"kind": "promise", "summary": " "},
        "not a moment",
    ],
}
# The grades do not parse, so nothing moves; the episode and the moment stand.
UNGRADED = {
    "warmth": 2,
    "trust": grade(9),
    "patience": 2,
    "reason": "嗯",
    "episode": "两人看了一场电影。",
    "moments": [{"kind": "conflict", "summary": "两人为选片拌了嘴"}],
}

DATES = ("walker", "leaver", "silent", "sender", "prose")

RULES = [
    says(JUDGE, VERDICT, "风好大，walker"),
    says(JUDGE, f"好的\n```json\n{json.dumps(UNGRADED)}\n```", "风好大，leaver"),
    says(JUDGE, VERDICT | {"moments": [], "tension": grade(0)}, "风好大，sender"),
    says(JUDGE, "我说不好。", "风好大，prose"),
]


def seed(user: str, ends: str, answered: bool = True) -> str:
    """The invitation, her answer and the date they opened, with two turns in its session. The
    invitation of `sender` is gone, and `leaver` has no affinity yet."""
    n = 1 + DATES.index(user)
    row = 100 * n
    sub, date, event = uid("8e10", n), uid("8e20", n), uid("8e30", n)
    invite = uid("8e40", row)
    place = f"海边{user}"
    turns = "".join(
        f"""
INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at, user_message_id) VALUES
  ('{uid("8e40", row + 10 * turn)}', '{sub}', 'user', '{said}', '2026-12-01T18:1{turn}:00Z', NULL),
  ('{uid("8e40", row + 10 * turn + 1)}', '{sub}', 'assistant', '{reply}',
   '2026-12-01T18:1{turn}:20Z', '{uid("8e40", row + 10 * turn)}');"""
        for turn, said, reply in ((1, f"风好大，{user}", "你靠近一点"), (2, "冷吗", "现在\n不冷了"))
        if answered
    )
    gone = f"DELETE FROM engine.chat_messages WHERE id = '{invite}';" if user == "sender" else ""
    affinity = (
        "INSERT INTO engine.companion_affinity (session_id, user_id, instance_id) "
        f"VALUES ('{{session}}', '{{user:{user}}}', '{{instance}}');"
    )
    return f"""
{"" if user == "leaver" else affinity}
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel)
VALUES ('{sub}', '{{user:{user}}}', '{{instance}}', 'activity');
INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at, user_message_id, metadata)
VALUES
  ('{invite}', '{{session}}', 'user', '去走走吧', '2026-12-01T18:00:00Z', NULL,
   '{{"action": {{"type": "date", "duration": "short", "place": "{place}", "content": "散步",
     "response": "accept"}}}}'),
  ('{uid("8e40", row + 1)}', '{{session}}', 'assistant', '好呀', '2026-12-01T18:00:05Z',
   '{invite}', NULL),
  ('{uid("8e40", row + 2)}', '{{session}}', 'assistant', '等我换件衣服', '2026-12-01T18:00:09Z',
   '{invite}', NULL);
INSERT INTO engine.persona_events
  (id, instance_id, session_id, message_id, event_key, kind, started_at, ends_at)
VALUES ('{event}', '{{instance}}', '{{session}}', '{invite}', 'rig:date', 'on_a_date',
        '2026-12-01T18:00:10Z', '{ends}');
INSERT INTO engine.activities
  (id, session_id, sub_session_id, message_id, event_id, duration, place, content, created_at)
VALUES ('{date}', '{{session}}', '{sub}', '{invite}', '{event}', 'short', '{place}', '散步',
        '2026-12-01T18:00:10Z');{turns}
{gone}
"""


OVER, RUNNING = "2026-12-01T19:00:10Z", "2126-12-01T19:00:10Z"


def scene(user: str, ends: str, answered: bool = True) -> list:
    return [
        Http(
            f"{user}_start",
            "POST",
            "/comp/chat/start",
            {"genome_id": "{genome}"},
            user=user,
            save={"session": "session_id", "instance": "instance_id"},
            status=200,
        ),
        Sql(f"{user}_seed", seed(user, ends, answered)),
    ]


def effects(name: str, user: str, status: int = 200, session: str = "{session}") -> Http:
    return Http(name, "GET", f"/v2/comp/session/{session}/effects", user=user, status=status)


def end(
    name: str,
    user: str | None,
    status: int = 200,
    date: str | None = None,
    session: str = "{session}",
) -> Http:
    date = date or uid("8e20", 1 + DATES.index(user))
    path = f"/v2/comp/session/{session}/activities/{date}/end"
    return Http(name, "POST", path, user=user, status=status)


def send(
    name: str, user: str, message: str, status: int = 200, session: str = "{session}"
) -> Http:
    return Http(
        name,
        "POST",
        f"/comp/chat/{session}/message/stream",
        {"content": message, "client_msg_id": f"rig-dates-{name:->18}"},
        user=user,
        status=status,
        frames=("meta", "delta", "done", "final") if status == 200 else None,
    )


def left(user: str, want: str) -> Sql:
    """Its events of affinity, episodes, and journal rows but those of a tier first reached."""
    return Sql(
        f"{user}_left",
        "SELECT concat_ws('|', (SELECT count(*) FROM engine.companion_affinity_events e "
        "JOIN engine.companion_affinity a ON a.id = e.affinity_id "
        "WHERE a.session_id = '{session}' AND e.event_type = 'activity'), "
        "(SELECT string_agg(summary, ',') FROM engine.relationship_episodes "
        "WHERE instance_id = '{instance}'), "
        "(SELECT string_agg(kind, ',' ORDER BY kind) FROM engine.relationship_journal "
        "WHERE instance_id = '{instance}' AND kind NOT IN ('tier_reached', 'first_meet')), "
        "(SELECT count(settled_at) FROM engine.activities WHERE session_id = '{session}'))",
        want=want,
    )


STEPS = [
    Sql("genome", "SELECT id FROM engine.persona_genomes WHERE name = 'Aria'", save="genome"),
    Restart("judge", sections=SECTIONS),
    # The clock ended it; the user says so, twice.
    *scene("walker", OVER),
    effects("walker_effects", "walker"),
    send("walker_in_it", "walker", "还在吗", 409, session=uid("8e10", 1)),
    end("walker_end", "walker"),
    end("walker_end_again", "walker"),
    effects("walker_effects_after", "walker"),
    Settle("walker_settled"),
    Within("walker_in_time", since="walker_start", seconds=60),
    Calls("walker_calls", {JUDGED: 1, "": 1}),
    left("walker", "1|用户和AI去海边散步， 聊到了小时候。|confession,date,promise,shared_plan|1"),
    end("walker_another_user", "leaver", 403, date=uid("8e20", 1)),
    end("walker_unknown", "walker", 404, date=uid("8e20", 99)),
    end("walker_not_a_uuid", "walker", 400, date="x"),
    end("walker_in_its_own_session", "walker", 409, session=uid("8e10", 1)),
    end("walker_nobody", None, 401, date=uid("8e20", 1)),
    effects("walker_effects_nobody", None, 401),
    effects("walker_effects_another_user", "leaver", 403),
    effects("walker_effects_unknown", "walker", 404, session=uid("8e10", 99)),
    effects("walker_effects_not_a_uuid", "walker", 400, session="x"),
    # The user leaves while it runs.
    *scene("leaver", RUNNING),
    effects("leaver_effects", "leaver"),
    send("leaver_beside_it", "leaver", "你在哪", 409),
    end("leaver_walkers_date", "leaver", 404, date=uid("8e20", 1)),
    end("leaver_end", "leaver"),
    effects("leaver_effects_after", "leaver"),
    Settle("leaver_settled"),
    Calls("leaver_calls", {JUDGED: 1, "": 1}),
    left("leaver", "0|两人看了一场电影。|conflict,date|1"),
    # Nobody said a word.
    *scene("silent", OVER, answered=False),
    end("silent_end", "silent"),
    end("silent_end_again", "silent"),
    Settle("silent_settled"),
    Calls("silent_calls", {"": 0}),
    left("silent", "0|1"),
    # The judge answers without a verdict.
    *scene("prose", OVER),
    end("prose_end", "prose"),
    Settle("prose_settled"),
    Calls("prose_calls", {JUDGED: 1, "": 1}),
    left("prose", "1|date|1"),
    # The next message to her settles it before the turn begins.
    *scene("sender", OVER),
    send("sender_send", "sender", "昨天的海风还在我头发里"),
    Settle(
        "sender_settled",
        until=(
            "SELECT count(*) = 1 FROM engine.chat_turn_queue "
            "WHERE session_id = '{session}' AND status = 'done'",
            "SELECT count(*) = 2 FROM engine.companion_memories WHERE session_id = '{session}'",
            "SELECT count(*) = 2 FROM engine.companion_affinity_events e "
            "JOIN engine.companion_affinity a ON a.id = e.affinity_id "
            "WHERE a.session_id = '{session}'",
        ),
    ),
    Within("sender_in_time", since="sender_start", seconds=60),
    Calls("sender_calls", {JUDGED: 1, '"stream":true': 1}),
    left("sender", "1|用户和AI去海边散步， 聊到了小时候。|date|1"),
]
