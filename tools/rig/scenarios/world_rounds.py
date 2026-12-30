# SPDX-License-Identifier: MIT
"""The world director and the stories over three passes: a first round under a new worldview, which
clears what the old world left, a pass whose answers cannot be read, and the round that goes on
from the first."""

import datetime

from answers import says
from steps import Calls, Restart, Settle, Sql
from world_sections import DIRECTOR, ENVIRONMENT, SECTIONS, STORIES

ZONE = "UTC"

ARIA = "0a0b0000-0000-4000-8000-0000000000a1"
RIN = "0a0b0000-0000-4000-8000-0000000000a2"
GONE = "0a0b0000-0000-4000-8000-0000000000a3"
STRANGER = "0a0b0000-0000-4000-8000-0000000000ff"
SESSION = "0a0b0000-0000-4000-8000-0000000000d1"

VECTOR = "array_fill(0.5::real, ARRAY[512])::vector"

# Aria's world is on her card, Rin's is not. Only Aria has a chat, so only she has a story.
SEED = f"""
INSERT INTO engine.persona_genomes (id, name, system_prompt, tip_personality, art_metadata) VALUES
  ('0a0b0000-0000-4000-8000-0000000000b1', 'Aria', 'p', '温柔',
   '{{"setting": ["steampunk", "?"], "backstory": "钟表匠的\\n\\"女儿\\"", "height": 1.70}}'),
  ('0a0b0000-0000-4000-8000-0000000000b2', 'Rin', 'p', NULL, '{{}}'),
  ('0a0b0000-0000-4000-8000-0000000000b3', 'Mio', 'p', NULL, '{{}}');
INSERT INTO engine.persona_instances (id, genome_id, owner_uid, status, created_at) VALUES
  ('{ARIA}', '0a0b0000-0000-4000-8000-0000000000b1', '{{user:world}}', 'active',
   '2026-10-01T12:00:00Z'),
  ('{RIN}', '0a0b0000-0000-4000-8000-0000000000b2', '{{user:world}}', 'active',
   '2026-10-02T12:00:00Z'),
  ('{GONE}', '0a0b0000-0000-4000-8000-0000000000b3', '{{user:world}}', 'archived',
   '2026-10-03T12:00:00Z');
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel)
VALUES ('{SESSION}', '{{user:world}}', '{ARIA}', 'text');
INSERT INTO engine.world_enrollments (owner_uid, town_enabled, stories_enabled)
VALUES ('{{user:world}}', true, true);
INSERT INTO engine.world_worldviews (owner_uid, content, updated_at)
VALUES ('{{user:world}}', E' \\n蒸汽都市，没有手机。\\n', '2026-11-20T12:00:00Z');

-- What the old world left. The town's round is not due.
INSERT INTO engine.world_states
  (owner_uid, seed, digests, last_run_at, worldview_hash, last_comment_round_at)
VALUES ('{{user:world}}', '{{"arc": "旧"}}', '{{"{ARIA}": "旧"}}', '2026-11-10T12:00:00Z', 'old',
        now());
INSERT INTO engine.world_memories (owner_uid, instance_id, content, embedding, script_date)
VALUES ('{{user:world}}', '{ARIA}', '旧世界的一天', {VECTOR}, '2026-11-10');
INSERT INTO engine.world_posts (owner_uid, instance_id, content, scheduled_at)
VALUES ('{{user:world}}', '{ARIA}', '旧世界的贴子', '2100-01-01T12:00:00Z');
INSERT INTO engine.persona_story_insights (instance_id, owner_uid, city, last_run_at)
VALUES ('{ARIA}', '{{user:world}}', '旧城', '2026-11-10T12:00:00Z');

INSERT INTO engine.companion_memories
  (id, session_id, user_id, instance_id, content, embedding, category, created_at)
SELECT id::uuid, '{SESSION}', '{{user:world}}', instance::uuid, content, {VECTOR}, category,
       at::timestamptz
FROM (VALUES
  ('0a0b0000-0000-4000-8000-0000000000c1', NULL, '用户怕黑', 'fact', '2026-11-21T12:00:00Z'),
  ('0a0b0000-0000-4000-8000-0000000000c2', NULL, '用户收集 "怀表"', 'fact',
   '2026-11-22T12:00:00Z'),
  ('0a0b0000-0000-4000-8000-0000000000c3', NULL, '没有分类', NULL, '2026-11-23T12:00:00Z'),
  ('0a0b0000-0000-4000-8000-0000000000c4', '{ARIA}', '她自己的记忆', 'fact',
   '2026-11-24T12:00:00Z')
) memories (id, instance, content, category, at)
"""

# Between the passes everybody is due again, and Aria has lived through a few things.
LIFE = f"""
UPDATE engine.world_states SET last_run_at = '2026-11-25T12:00:00Z';
UPDATE engine.persona_story_insights SET last_run_at = '2026-11-25T12:00:00Z'
WHERE last_run_at IS NOT NULL;
UPDATE engine.persona_story_insights SET last_run_at = now() WHERE instance_id = '{RIN}';
INSERT INTO engine.world_memories (owner_uid, instance_id, content, embedding, script_date)
VALUES ('{{user:world}}', '{RIN}', '早已过期', {VECTOR}, '2026-01-01');
INSERT INTO engine.persona_story_events
  (owner_uid, instance_id, category, content, story_date, created_at) VALUES
  ('{{user:world}}', '{ARIA}', 'work', '太早了', '2026-11-20', '2026-11-20T12:00:00Z'),
  ('{{user:world}}', '{ARIA}', 'work', '接了一座塔钟的活', '2026-11-26', '2026-11-26T12:00:00Z'),
  ('{{user:world}}', '{ARIA}', 'family', '父亲来信', '2026-11-27', '2026-11-27T12:00:00Z');

INSERT INTO engine.chat_messages
  (id, session_id, role, content, sent_at, assistant_action_type, metadata) VALUES
  ('0a0b0000-0000-4000-8000-0000000000e1', '{SESSION}', 'user', '在吗',
   '2026-11-28T12:00:00Z', NULL, NULL),
  ('0a0b0000-0000-4000-8000-0000000000e2', '{SESSION}', 'assistant', '在的，刚收工',
   '2026-11-28T12:00:10Z', 'reply', NULL),
  ('0a0b0000-0000-4000-8000-0000000000e3', '{SESSION}', 'assistant', '我要去外地修钟了',
   '2026-11-29T12:00:00Z', 'proactive', '{{"proactive": "event"}}'),
  ('0a0b0000-0000-4000-8000-0000000000e4', '{SESSION}', 'assistant', '我喜欢你',
   '2026-11-30T12:00:00Z', 'proactive', '{{"proactive": "life_choice"}}'),
  ('0a0b0000-0000-4000-8000-0000000000e5', '{SESSION}', 'user', '还没人回的一句',
   '2026-12-01T12:00:00Z', NULL, NULL);
INSERT INTO engine.companion_affinity
  (session_id, user_id, instance_id, warmth, trust, intrigue, intimacy, patience, tension,
   relationship_status, cold_war_since)
VALUES ('{SESSION}', '{{user:world}}', '{ARIA}', 0.5, 0.4, 0.3, 0.25, 0.75, 0.1,
        'dating', '2026-12-01T12:00:00Z');
INSERT INTO engine.persona_events
  (id, instance_id, session_id, event_key, kind, started_at, ends_at, message_id) VALUES
  ('0a0b0000-0000-4000-8000-0000000000f1', '{ARIA}', '{SESSION}', 'day:1', 'sick',
   '2026-11-26T12:00:00Z', '2026-11-26T18:00:00Z', NULL),
  ('0a0b0000-0000-4000-8000-0000000000f2', '{ARIA}', '{SESSION}', 'day:2', 'business_trip',
   '2026-11-29T12:00:00Z', '2100-01-01T12:00:00Z', '0a0b0000-0000-4000-8000-0000000000e3');
INSERT INTO engine.life_choices
  (session_id, kind, status, tier_gap, asked_at, resolved_at, message_id)
VALUES ('{SESSION}', 'confess', 'declined', NULL, '2026-11-30T12:00:00Z', '2026-11-30T12:00:00Z',
        '0a0b0000-0000-4000-8000-0000000000e4');

-- An owner without a persona is due as well, and costs no call.
INSERT INTO engine.world_enrollments (owner_uid, town_enabled, stories_enabled)
VALUES ('{{user:empty}}', true, true);
INSERT INTO engine.world_worldviews (owner_uid, content, updated_at)
VALUES ('{{user:empty}}', '空城', '2026-11-20T12:00:00Z')
"""

_soon = datetime.datetime.now(datetime.UTC) + datetime.timedelta(hours=6)
# Within the day a post may wait, on another offset; the same for both servers.
SOON = _soon.astimezone(datetime.timezone(datetime.timedelta(hours=8))).isoformat(
    timespec="seconds"
)

FIRST = f"""好的，这是第一轮：
```json
{{"seed": {{"arc": "序幕", "pairs": [{{"a": "Aria", "b": "Rin", "n": 1.50}}], "0": null}},
 "personas": [
  {{"instance_id": "{ARIA}", "digest": " 在修一座塔钟 ", "script_fragments":
   ["一", " 二 ", "", "三", "四", "五", "六", "七"], "extra": true}},
  {{"instance_id": "{STRANGER}", "digest": "谁？", "script_fragments": ["陌生人"]}},
  {{"instance_id": "{RIN}", "digest": "  ", "script_fragments": []}}],
 "posts": [
  {{"instance_id": "{ARIA}", "content": " 塔钟今天响了\\n三次 ",
    "publish_at": "2026-01-01T00:00:00Z"}},
  {{"instance_id": "{RIN}", "content": "晚点见", "publish_at": "{SOON}"}},
  {{"instance_id": "{STRANGER}", "content": "谁？",
    "publish_at": "2026-01-01T00:00:00Z"}},
  {{"instance_id": "{RIN}", "content": " ", "publish_at": "2026-01-01T00:00:00Z"}},
  {{"instance_id": "{RIN}", "content": "明天？", "publish_at": "明天"}},
  {{"instance_id": "{RIN}", "content": "缺一项"}}, 7]}}
```"""

RULES = [
    says(DIRECTOR, FIRST),
    says(
        STORIES,
        {
            "insight": {
                "city": "雾港",
                "occupation": "钟表匠",
                "age_min": 24,
                "interests": ["怀表", "雨天"],
                "deal_breakers": [],
                "favourite_colour": "铜",
                "family": None,
            },
            "digest": " 在雾港开了一间钟表铺 ",
            "events": [
                {"category": " work ", "content": " 铺子开张 "},
                {"category": "work", "content": "  "},
            ],
        },
    ),
    says(DIRECTOR, "抱歉，我不能写这个剧本。"),
    says(STORIES, {"insight": {"city": "雾港"}, "events": []}),
    says(
        DIRECTOR,
        {
            "seed": {"arc": "塔钟停了"},
            "personas": [
                {"instance_id": RIN, "digest": "去帮忙", "script_fragments": ["Rin 送来了零件"]}
            ],
        },
    ),
    says(
        STORIES,
        {
            "insight": {"city": "雾港", "occupation": "塔钟匠人", "work_history": "开过钟表铺"},
            "digest": "接下了塔钟",
        },
    ),
]

# Without the town, whose tick would publish the first round's post.
LATER = ENVIRONMENT | {"WORLD_TOWN_DISABLED": "1"}

IDLE = (
    "SELECT bool_and(claimed_at IS NULL) FROM engine.world_states",
    "SELECT bool_and(claimed_at IS NULL) FROM engine.persona_story_insights",
)
STORY = f"FROM engine.persona_story_insights WHERE instance_id = '{ARIA}'"

STEPS = [
    Sql("seed", SEED),
    Restart("first", ENVIRONMENT | {"WORLD_TOWN_DISABLED": "0"}, SECTIONS),
    Settle("first_round", until=(*IDLE, f"SELECT city = '雾港' {STORY}")),
    Calls(
        "first_calls",
        {
            f'"model":"{DIRECTOR}"': 1,
            f'"model":"{STORIES}"': 1,
            "初始化这个世界": 1,
            "初始化这个角色的人生": 1,
            "/v1/embeddings": 2,
            "": 4,
        },
    ),
    Sql(
        "first_rows",
        "SELECT concat_ws(' ', (SELECT count(*) FROM engine.world_memories), "
        "(SELECT count(*) FROM engine.world_posts), "
        "(SELECT count(*) FROM engine.persona_story_events))",
        want="6 2 1",
    ),
    Sql("life", LIFE),
    Restart("second", LATER, SECTIONS),
    Settle(
        "unreadable",
        until=(
            *IDLE,
            "SELECT last_run_at IS NOT NULL FROM engine.world_states "
            "WHERE owner_uid = '{user:empty}'",
            "SELECT count(*) = 4 FROM engine.llm_generations WHERE task LIKE 'world%'",
        ),
    ),
    Calls("unreadable_calls", {"延续这个世界": 1, "延续这个角色的人生": 1, "": 2}),
    Restart("third", LATER, SECTIONS),
    Settle("next_round", until=(*IDLE, f"SELECT occupation = '塔钟匠人' {STORY}")),
    Calls(
        "next_calls",
        {
            "接了一座塔钟的活": 2,
            "太早了": 1,
            "还没人回的一句": 0,
            "用户拒绝了告白": 1,
            "/v1/embeddings": 1,
            "": 3,
        },
    ),
    Restart("plain"),
    # Nobody is left for the sweepers of the next scenarios.
    Sql("leaves", "DELETE FROM engine.world_enrollments"),
]
