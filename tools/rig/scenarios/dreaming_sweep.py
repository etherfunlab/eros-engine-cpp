# SPDX-License-Identifier: MIT
"""The relationship sweeper, one relationship after another: a scan whose answer holds something of
every kind the engine keeps or drops, with the arc it completes; one that asks three times and
gives the stretch up; one with nothing to read; one whose arc is refused for the third time; and
one the model finds nothing in."""

from answers import says
from steps import Calls, Restart, Settle, Sql

ZONE = "UTC"

SCAN = "rig/scan-sweep"
ARC = "rig/arc-sweep"

SECTIONS = f"""
[tasks.dreaming_scan]
model = "{SCAN}"
temperature = 0.2
max_tokens = 1500
filter_prompt = "Read the stretch below."

[tasks.arc_rewrite]
model = "{ARC}"
temperature = 0.4
max_tokens = 1200
"""


def relationship(name: str) -> str:
    """The id of the relationship of the user `name`."""
    return f"0dea0000-0000-4000-8000-00000000000{NAMES.index(name) + 1}"


NAMES = ("remembered", "unreadable", "silent", "rejected", "quiet")

# Nobody is due: a relationship whose last turn is unknown never is.
RELATIONSHIPS = f"""
CREATE TEMP TABLE pairs AS SELECT * FROM (VALUES
  ({"), (".join(f"{n}, '{relationship(name)}'::uuid, '{{user:{name}}}'::uuid"
                for n, name in enumerate(NAMES, 1))})
) pairs (n, id, owner);

INSERT INTO engine.persona_instances (id, genome_id, owner_uid)
SELECT pairs.id, g.id, owner FROM pairs, engine.persona_genomes g WHERE g.name = 'Aria';

INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel)
SELECT ('0dea0000-0000-4000-8000-0000000001' || n || c)::uuid, owner, id, channel
FROM pairs, (VALUES (1, 'text'), (2, 'voice')) channels (c, channel);

INSERT INTO engine.relationship_scan_state
  (instance_id, scanned_through_at, live_from_at, pending_turns, user_timezone, episodes_since_arc,
   arc_failures)
SELECT id, '2026-11-01T00:00:00Z', '2026-11-01T00:00:00Z', pending, zone, waiting, failures
FROM pairs JOIN (VALUES
  (1, 4, 'Asia/Taipei', 3, 0),
  (2, 3, 'Mars/Olympus', 0, 0),
  (3, 3, NULL, 0, 0),
  (4, 3, NULL, 3, 2),
  (5, 3, NULL, 0, 0)
) states (n, pending, zone, waiting, failures) USING (n);

INSERT INTO engine.chat_messages (id, session_id, role, content, channel, sent_at, metadata)
SELECT ('0dea0000-0000-4000-8000-0000000002' || lpad(m.n::text, 2, '0'))::uuid,
       ('0dea0000-0000-4000-8000-0000000001' || s)::uuid, role, content, channel,
       timestamptz '2026-11-01T16:00:00Z' + make_interval(mins => m.n), metadata::jsonb
FROM (VALUES
  (1, 11, 'assistant', '最近怎么样？', NULL, '{{}}'),
  (2, 11, 'user', '其实我一直喜欢你', NULL, '{{}}'),
  (3, 12, 'user', '我 [laughs] 说真的', 'voice', '{{}}'),
  (4, 12, 'assistant', '[giggles] 我知道 [sighs]  呀', 'voice', '{{}}'),
  (5, 11, 'assistant', '积分可以在设置里查看。', 'product_qa', '{{}}'),
  (6, 11, 'user', '', NULL, '{{"action":{{"type":"kiss","response":"accept"}}}}'),
  (7, 11, 'user', E'下个月我要搬去大阪，\\n圣诞一起去看海', NULL, '{{}}'),
  (21, 21, 'user', 'unreadable one', NULL, '{{}}'),
  (22, 21, 'user', 'unreadable two', NULL, '{{}}'),
  (23, 21, 'user', 'unreadable three', NULL, '{{}}'),
  (31, 32, 'assistant', '[laughs]', 'voice', '{{}}'),
  (32, 32, 'assistant', '[sighs] [giggles]', 'voice', '{{}}'),
  (41, 41, 'user', 'rejected one', NULL, '{{}}'),
  (42, 41, 'user', 'rejected two', NULL, '{{}}'),
  (43, 41, 'user', 'rejected three', NULL, '{{}}'),
  (51, 51, 'user', 'quiet one', NULL, '{{}}'),
  (52, 51, 'user', 'quiet two', NULL, '{{}}'),
  (53, 51, 'user', 'quiet three', NULL, '{{}}')
) m (n, s, role, content, channel, metadata);

INSERT INTO engine.relationship_episodes (id, instance_id, summary, started_at, ended_at)
SELECT ('0dea0000-0000-4000-8000-0000000003' || pairs.n || e)::uuid, id, summary,
       timestamptz '2026-10-01T10:00:00Z' + make_interval(days => e),
       timestamptz '2026-10-01T20:00:00Z' + make_interval(days => e)
FROM pairs, (VALUES (1, '第一次聊天，聊了电影。'), (2, '用户说工作压力大。'), (3, '两人去了海边。'))
  episodes (e, summary)
WHERE pairs.n IN (1, 4);

INSERT INTO engine.relationship_arcs (instance_id, opening, arc, folded_through, updated_at)
VALUES ('{relationship("rejected")}', '用户问路时认识了 Aria。', repeat('旧', 400),
        '2026-10-01T00:00:00Z', '2026-10-01T00:00:00Z');

INSERT INTO engine.relationship_journal
  (id, instance_id, occurred_on, kind, realm, summary, source, dedup_key, recurrence, created_at)
VALUES ('0dea0000-0000-4000-8000-000000000401', '{relationship("remembered")}', '2026-10-02',
        'first_meet', 'real', '你们第一次聊天', 'engine', 'first_meet', 'monthly_then_yearly',
        '2026-10-02T00:00:00Z')
"""

RULES = [
    says(
        SCAN,
        "好的：\n```json\n"
        '{"memories":[{"content":" 下个月搬去大阪 ","category":"Event","persistence":"ongoing",'
        '"weight":1.50},{"content":"  ","category":"fact"},{"content":"喜欢猫","category":"pets"},'
        '{"content":3,"category":"fact"}],'
        '"episode":{"summary":" 用户表白，\\nAria 接受了。 "},'
        '"journal":[{"kind":"confession","realm":"real","occurred_at":"2026-11-02",'
        '"summary":"用户表白了，\\r\\n  Aria 接受了","source":"#2"},'
        '{"kind":"promise","realm":null,"occurred_at":"2026-11-2","summary":"圣诞一起去看海",'
        '"source":"#9","due":"2026-12-25"},'
        '{"kind":"first_intimacy","realm":"dream","occurred_at":"2026-11-02",'
        '"summary":"第一次接吻","source":"#5"},'
        '["gift","real","2026-11-02","一束花","#3"],'
        '{"kind":"birthday","occurred_at":"2026-11-02","summary":"生日"},'
        '{"kind":"conflict","occurred_at":"2026-11-01","summary":"前一天的事"},'
        '{"kind":"conflict","occurred_at":"2026-11-02"}]}\n```',
        "其实我一直喜欢你",
    ),
    says(ARC, '{"opening":" 聊电影时认识。 ","arc":"从电影聊到海边，\\n后来在一起了。","n":1}', "用户表白"),
    says(SCAN, "抱歉，我不能读这段对话。", "unreadable"),
    says(SCAN, '{"episode":"聊', "unreadable"),
    says(SCAN, "[1, 2]", "unreadable"),
    says(SCAN, '{"episode":"又聊了一次。","memories":null,"journal":{}}', "rejected one"),
    says(ARC, {"arc": "太短的一版。"}, "又聊了一次"),
    says(SCAN, "{}", "quiet one"),
]


def swept(name: str, until: str, **calls: int) -> list:
    """Lets the relationship of `name` become due and waits for `until` of its state `s`."""
    where = f"WHERE s.instance_id = '{relationship(name)}'"
    want = {
        f'"model":"{SCAN}"': calls.get("scans", 0),
        f'"model":"{ARC}"': calls.get("arcs", 0),
        "/v1/embeddings": calls.get("embeds", 0),
        "": sum(calls.values()),
    }
    return [
        Sql(
            f"{name}_due",
            "UPDATE engine.relationship_scan_state s SET last_turn_at = '2026-11-02T00:00:00Z' "
            + where,
        ),
        Settle(
            f"{name}_swept",
            until=(
                "SELECT claimed_at IS NULL AND last_scanned_at IS NOT NULL AND "
                f"{until} FROM engine.relationship_scan_state s {where}",
            ),
        ),
        Calls(f"{name}_calls", want),
        Sql(
            f"{name}_events",
            "SELECT string_agg(concat_ws(':', kind, status, memories_written, episode_written, "
            f"journal_written), ' ' ORDER BY id) FROM engine.relationship_scan_events s {where}",
            want=EVENTS[name],
        ),
    ]


EVENTS = {
    "remembered": "scan:ok:2:t:4 arc:ok:0:f:0",
    "unreadable": " ".join(["scan:parse_error:0:f:0"] * 3),
    "silent": "",
    "rejected": "scan:ok:0:t:0 arc:rejected:0:f:0",
    "quiet": "scan:empty:0:f:0",
}

STEPS = [
    Sql("seed", RELATIONSHIPS),
    Restart(
        "sweeper",
        {"DREAMING_DISABLED": "0", "DREAMING_TICK_SECS": "1", "DREAMING_IDLE_SECS": "0"},
        SECTIONS,
    ),
    # The first meeting, and what the scan yields.
    *swept("remembered", "pending_turns = 0", scans=1, arcs=1, embeds=2),
    *swept("unreadable", "pending_turns = 0 AND scan_failures = 0", scans=3),
    *swept("silent", "pending_turns = 0"),
    *swept("rejected", "pending_turns = 0", scans=1, arcs=1),
    *swept("quiet", "pending_turns = 0", scans=1),
    Sql(
        "unfolded",
        "SELECT count(*) FROM engine.relationship_episodes WHERE NOT folded",
        want="0",
    ),
]
