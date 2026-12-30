# SPDX-License-Identifier: MIT
"""The town over two ticks: a post falls due, a comment round answers some threads and the author
answers the user on another; then a round that cannot be read and a reply that is empty."""

from answers import says
from steps import Calls, Restart, Settle, Sql
from world_sections import COMMENT, ENVIRONMENT, REPLY, SECTIONS

ZONE = "UTC"

MIRA = "0a0c0000-0000-4000-8000-0000000000a1"
RIN = "0a0c0000-0000-4000-8000-0000000000a2"
ASKED = "0a0c0000-0000-4000-8000-0000000000e1"
RINS = "0a0c0000-0000-4000-8000-0000000000e2"
DUE = "0a0c0000-0000-4000-8000-0000000000e3"
LATER = "0a0c0000-0000-4000-8000-0000000000e4"
OLD = "0a0c0000-0000-4000-8000-0000000000e5"

# The director has nothing to do: it ran just now, and there is no worldview.
SEED = f"""
INSERT INTO engine.persona_genomes (id, name, system_prompt, tip_personality, art_metadata) VALUES
  ('0a0c0000-0000-4000-8000-0000000000b1', 'Mira', 'p', '话 "不多"', '{{"setting": "medieval"}}'),
  ('0a0c0000-0000-4000-8000-0000000000b2', 'Rin', 'p', NULL, '{{}}');
INSERT INTO engine.persona_instances (id, genome_id, owner_uid, created_at) VALUES
  ('{MIRA}', '0a0c0000-0000-4000-8000-0000000000b1', '{{user:town}}', '2026-10-01T12:00:00Z'),
  ('{RIN}', '0a0c0000-0000-4000-8000-0000000000b2', '{{user:town}}', '2026-10-02T12:00:00Z');
INSERT INTO engine.world_enrollments (owner_uid, town_enabled) VALUES ('{{user:town}}', true);
INSERT INTO engine.world_states
  (owner_uid, seed, digests, last_run_at, worldview_hash, worldview_set_at)
VALUES ('{{user:town}}', '{{"arc": "市集", "days": 3}}', '{{}}', now(),
        encode(sha256(''), 'hex'), '2026-11-01T12:00:00Z');
INSERT INTO engine.world_posts
  (id, owner_uid, instance_id, content, scheduled_at, published_at, last_user_comment_at,
   created_at) VALUES
  ('{ASKED}', '{{user:town}}', '{MIRA}', '面包 "出炉" 了\n🥖', '2026-12-01T12:00:00Z',
   '2026-12-01T12:00:00.25Z', '2026-12-03T12:00:00Z', '2026-12-01T06:00:00Z'),
  ('{RINS}', '{{user:town}}', '{RIN}', '有人要去赶集吗', '2026-12-02T12:00:00Z',
   '2026-12-02T12:00:00Z', NULL, '2026-12-02T06:00:00Z'),
  ('{DUE}', '{{user:town}}', '{RIN}', '集市开了', '2026-12-04T12:00:00Z', NULL, NULL,
   '2026-12-04T06:00:00Z'),
  ('{LATER}', '{{user:town}}', '{RIN}', '还没到时候', '2100-01-01T12:00:00Z', NULL, NULL,
   '2026-12-05T06:00:00Z'),
  ('{OLD}', '{{user:town}}', '{RIN}', '旧世界的贴子', '2026-10-20T12:00:00Z',
   '2026-10-20T12:00:00Z', NULL, '2026-10-20T06:00:00Z');
INSERT INTO engine.world_post_comments
  (post_id, author_instance_id, source, content, created_at) VALUES
  ('{ASKED}', '{RIN}', 'round', '我来一个', '2026-12-02T12:00:00Z'),
  ('{ASKED}', NULL, NULL, '还有热的吗？', '2026-12-03T12:00:00Z')
"""


def comment(post: str, author: str, content: str) -> dict:
    return {"post_id": post, "author_instance_id": author, "content": content}


RULES = [
    says(
        COMMENT,
        {
            "comments": [
                comment(RINS, MIRA, " 我去，等我收摊 "),
                comment(DUE, MIRA, "这就来"),
                comment(DUE, RIN, "自己夸自己"),
                comment(OLD, MIRA, "太久以前了"),
                comment(LATER, MIRA, "还没看到"),
                comment(RINS, MIRA, "  "),
                {"post_id": RINS, "content": "谁说的"},
                "不是评论",
            ]
        },
    ),
    says(REPLY, " 有的，给你留了\n一个 "),
    says(COMMENT, "今天没有人说话。"),
    says(REPLY, " \n "),
]

# The town is due again, and the user has asked on another post.
AGAIN = f"""
UPDATE engine.world_states SET last_comment_round_at = '2026-12-05T12:00:00Z';
DELETE FROM engine.world_post_comments WHERE post_id = '{RINS}';
INSERT INTO engine.world_post_comments (post_id, content, created_at)
VALUES ('{RINS}', '带上我', '2026-12-06T12:00:00Z');
UPDATE engine.world_posts SET last_user_comment_at = '2026-12-06T12:00:00Z' WHERE id = '{RINS}'
"""

TOWN = ENVIRONMENT | {"WORLD_TOWN_DISABLED": "0", "WORLD_STORIES_DISABLED": "1"}

STEPS = [
    Sql("seed", SEED),
    Restart("first", TOWN, SECTIONS),
    Settle(
        "first_tick",
        until=(
            "SELECT count(*) = 1 FROM engine.world_post_comments WHERE source = 'reply'",
            "SELECT count(*) = 2 FROM engine.llm_generations WHERE task IN "
            "('world_comment', 'world_reply')",
        ),
    ),
    Calls(
        "first_calls",
        {
            f'"model":"{COMMENT}"': 1,
            f'"model":"{REPLY}"': 1,
            "集市开了": 1,
            "还没到时候": 0,
            "旧世界的贴子": 0,
            "": 2,
        },
    ),
    Sql(
        "said",
        "SELECT string_agg(concat_ws(' ', right(post_id::text, 2), source, content), '; ' "
        "ORDER BY created_at) FROM engine.world_post_comments WHERE source IS NOT NULL",
        want="e1 round 我来一个; e2 round 我去，等我收摊; e3 round 这就来; "
        "e1 reply 有的，给你留了\n一个",
    ),
    Sql("again", AGAIN),
    Restart("second", TOWN, SECTIONS),
    Settle(
        "second_tick",
        until=(
            f"SELECT last_reply_at IS NOT NULL FROM engine.world_posts WHERE id = '{RINS}'",
            "SELECT count(*) = 4 FROM engine.llm_generations WHERE task IN "
            "('world_comment', 'world_reply')",
        ),
    ),
    Calls("second_calls", {"带上我": 2, "": 2}),
    Sql("nothing_new", "SELECT count(*) FROM engine.world_post_comments", want="5"),
    Restart("plain"),
    # Nobody is left for the sweepers of the next scenarios.
    Sql("leaves", "DELETE FROM engine.world_enrollments"),
]
