# SPDX-License-Identifier: MIT
"""Messages she starts after a turn: the life choice a warm streak calls for, said with the choice
that waits for its answer; the next turn, which answers it in words and is held back by the streak
it ended; and the cold war that a third impatient turn starts, which is a message and no choice.

Each user has a session of their own, whose earlier turns are seeded: two judged ones, a third short
of what she needs. The turn itself is the third. Nothing here sweeps: she speaks first only on an
affinity turn and on the session routes.
"""

import json

from answers import says
from steps import Calls, Http, Settle, Sql, Within

ZONE = "America/Chicago"  # Aria's clock, which the prompt's `[now]` line reads.

MODEL = "deepseek/deepseek-v4-flash-0731"  # Of rig.toml, for her words and for the judge's.
FRAMES = ("meta", "delta", "done", "final")
AHEAD = "2126-12-01T10:00:00Z"  # Until the turn writes the row nothing has decayed.

# What only the call for her words holds.
TRAVEL_CUE = "你决定主动开口，提议一起去旅行"
COLD_WAR_CUE = "你决定不再给对方好脸色"

CLOSE, CLOSER, HARSH = "这周一起过得很开心", "我想想去哪里好", "随便你怎么想吧"
TRIP, SILENCE = "要不要一起去旅行？就我们两个。", "我现在不想好好说话。"


def judged(message: str, level: int, reason: str) -> dict:
    """The judge's verdict on `message`: how warm and how patient, and no movement."""
    still = {"grade": 0, "direction": "up"}
    axes = dict.fromkeys(("trust", "intrigue", "intimacy", "tension"), still)
    verdict = {"warmth": level, **axes, "patience": level, "reason": reason}
    return says(MODEL, verdict, f"对方：{message}")


RULES = [
    judged(CLOSE, 3, "和他待着很舒服。"),
    judged(CLOSER, 3, "他在认真想这件事。"),
    judged(HARSH, 1, "他根本没在听。"),
    says(MODEL, TRIP, TRAVEL_CUE),
    says(MODEL, SILENCE, COLD_WAR_CUE),
]


def seeded(user: str, score: float, status: str, level: int, endpoint: float) -> list:
    """A session whose pair stands at `score` on every axis, after two turns judged `level`."""
    earlier = json.dumps({"warmth": endpoint, "patience": endpoint, "patience_grade": level})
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
        Sql(
            f"{user}_earlier",
            f"""
INSERT INTO engine.companion_affinity (session_id, user_id, instance_id, trust, intrigue, intimacy,
  tension, warmth_grade, patience_grade, relationship_status, updated_at)
VALUES ('{{session}}', '{{user:{user}}}', '{{instance}}', {score}, {score}, {score}, {score},
        {level}, {level}, '{status}', '{AHEAD}')
ON CONFLICT (session_id) DO UPDATE SET trust = EXCLUDED.trust, intrigue = EXCLUDED.intrigue,
  intimacy = EXCLUDED.intimacy, tension = EXCLUDED.tension, warmth_grade = EXCLUDED.warmth_grade,
  patience_grade = EXCLUDED.patience_grade, relationship_status = EXCLUDED.relationship_status,
  updated_at = EXCLUDED.updated_at;
INSERT INTO engine.llm_generations (generation_id, task)
SELECT 'rig-proactive-{user}-' || n, 'affinity_evaluation' FROM generate_series(1, 2) n;
INSERT INTO engine.companion_affinity_events
  (affinity_id, event_type, generation_id, state_after, created_at)
SELECT a.id, 'message', 'rig-proactive-{user}-' || n, '{earlier}',
       '2026-12-01T10:00:00Z'::timestamptz + n * interval '1 minute'
FROM engine.companion_affinity a, generate_series(1, 2) n WHERE a.session_id = '{{session}}';
""",
        ),
    ]


def turn(user: str, number: int, message: str, started: int, calls: dict[str, int]) -> list:
    """The turn `number` of the user's session, after which she has started `started` messages."""
    name = f"{user}_{number}"
    return [
        Http(
            f"{name}_send",
            "POST",
            "/comp/chat/{session}/message/stream",
            {"content": message, "client_msg_id": f"rig-proactive-{name:->16}", "tier": "plus"},
            user=user,
            status=200,
            frames=FRAMES,
        ),
        Settle(
            f"{name}_settled",
            until=(
                f"SELECT count(*) = {number} FROM engine.chat_turn_queue "
                "WHERE session_id = '{session}' AND status = 'done'",
                f"SELECT count(*) = {2 * number} FROM engine.companion_memories "
                "WHERE session_id = '{session}'",
                f"SELECT count(*) = {2 + number} FROM engine.companion_affinity_events e "
                "JOIN engine.companion_affinity a ON a.id = e.affinity_id "
                "WHERE a.session_id = '{session}' AND e.event_type = 'message'",
                f"SELECT count(*) = {started} FROM engine.chat_messages "
                "WHERE session_id = '{session}' AND assistant_action_type = 'proactive'",
            ),
        ),
        Calls(f"{name}_calls", {f"对方：{message}": 1} | calls),
    ]


def spoken(name: str, want: str) -> Sql:
    """What she started, why, and the choice beside it."""
    return Sql(
        name,
        "SELECT string_agg(concat_ws('|', m.metadata->>'proactive', m.metadata->>'tier', "
        "m.content, c.kind, c.status), ' ') FROM engine.chat_messages m LEFT JOIN engine.life_choices c "
        "ON c.message_id = m.id WHERE m.session_id = '{session}' "
        "AND m.assistant_action_type = 'proactive'",
        want=want,
    )


def in_time(user: str) -> Within:
    return Within(f"{user}_in_time", since=f"{user}_start", seconds=60)


STEPS = [
    Sql("genome", "SELECT id FROM engine.persona_genomes WHERE name = 'Aria'", save="genome"),
    *seeded("traveller", 0.55, "partner", 3, 0.75),
    *turn("traveller", 1, CLOSE, 1, {TRAVEL_CUE: 1}),
    spoken("traveller_asked", f"life_choice|plus|{TRIP}|travel_together|pending"),
    *turn("traveller", 2, CLOSER, 1, {TRAVEL_CUE: 0}),
    spoken("traveller_held_back", f"life_choice|plus|{TRIP}|travel_together|ignored"),
    in_time("traveller"),
    *seeded("quarreller", 0.1, "none", 1, 0.0),
    *turn("quarreller", 1, HARSH, 1, {COLD_WAR_CUE: 1}),
    spoken("quarreller_told", f"cold_war|plus|{SILENCE}"),
    Sql(
        "quarreller_at_war",
        "SELECT cold_war_since IS NOT NULL FROM engine.companion_affinity "
        "WHERE session_id = '{session}'",
        want="t",
    ),
    in_time("quarreller"),
]
