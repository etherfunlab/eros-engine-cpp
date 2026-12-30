# SPDX-License-Identifier: MIT
"""The profile sweeper, one user a tick, over the ledgers that decide what a rebuild does."""

from answers import says
from steps import Calls, Restart, Settle, Sql

ZONE = "UTC"

MODEL = "rig/profile"

# Every user has an old profile, which the rebuild replaces, clears or leaves.
SEED = """
CREATE TEMP TABLE ledgers AS SELECT * FROM (VALUES
  ('{user:settled}'::uuid, 1, 0, false),
  ('{user:passing}', 2, 0, false),
  ('{user:returning}', 3, 0, false),
  ('{user:playing}', 4, 0, false),
  ('{user:blank}', 5, 0, false),
  ('{user:garbled}', 6, 0, false),
  ('{user:owed}', 7, 2, true)
) ledgers (id, n, failures, due);

INSERT INTO engine.human_insights (user_id, occupation, interests, updated_at)
SELECT id, '图书管理员', ARRAY['集邮'], '2026-11-01T00:00:00Z' FROM ledgers;

INSERT INTO engine.human_profile_state
  (user_id, pending_facts, last_fact_at, rebuild_failures, rebuild_due)
SELECT id, 1, timestamptz '2026-12-01T00:00:00Z' + make_interval(hours => n), failures, due
FROM ledgers;

INSERT INTO engine.human_facts
  (id, user_id, content, category, domain, evidence_type, temporality, persistence, confidence,
   occurrences, session_count, first_seen_at, last_seen_at)
SELECT ('0fac0000-0000-4000-8000-0000000001' || lpad(f.n::text, 2, '0'))::uuid, u::uuid, content,
       'fact', domain, evidence, 'current', persistence, 'high', o, s,
       timestamptz '2026-11-01T00:00:00Z' + make_interval(days => f.n),
       timestamptz '2026-11-02T00:00:00Z' + make_interval(days => f.n)
FROM (VALUES
  (1, '{user:settled}', '在支付公司写后端', 'career', 'explicit_statement', 'ongoing', 1, 1),
  (2, '{user:settled}', '周末常去爬山', 'hobby', 'observed_behavior', 'stable', 5, 3),
  (3, '{user:settled}', '喜欢雨天的 "smell"', 'hobby', 'explicit_statement', 'unknown', 2, 1),
  (4, '{user:settled}', '最近睡得不好', 'health', 'explicit_statement', 'transient', 1, 1),
  (5, '{user:passing}', '正在煮面', 'lifestyle', 'observed_behavior', 'transient', 4, 1),
  (6, '{user:returning}', '又在加班', 'career', 'observed_behavior', 'transient', 4, 2),
  (7, '{user:playing}', '喜欢扮演医生', 'kink', 'roleplay_expression', 'stable', 1, 1),
  (8, '{user:blank}', '说过一次晚安', 'other', 'unknown', 'one_off', 1, 1),
  (9, '{user:garbled}', '养了一只猫', 'lifestyle', 'explicit_statement', 'stable', 1, 1),
  (10, '{user:owed}', '住在海边', 'basic_profile', 'explicit_statement', 'stable', 1, 1)
) f (n, u, content, domain, evidence, persistence, o, s)
"""

RULES = [
    says(
        MODEL,
        {
            "occupation": "支付公司的后端工程师",
            "mbti_guess": "<MBTI：自报的类型原样填>",
            "interests": ["周末去爬山", "周末去爬山", "", 3, "喜欢雨天的气味"],
            "education_level": {"level": "bachelor", "status": "unknown"},
            "family": None,
            "mental_health": "自述最近睡得不好",
            "made_up": 1.50,
        },
        "在支付公司写后端",
    ),
    says(MODEL, '```json\n{"life_rhythm":"工作日常加班到深夜","mental_health":"焦虑"}\n```', "又在加班"),
    says(MODEL, {"occupation": "医生", "kinks": ["角色扮演中扮演医生"]}, "喜欢扮演医生"),
    says(MODEL, "{}", "说过一次晚安"),
    says(MODEL, '{"occupation":', "养了一只猫"),
    says(MODEL, '[{"occupation":"兽医"}]', "养了一只猫"),
    says(MODEL, "抱歉，我不能整理这个人的资料。", "养了一只猫"),
    says(MODEL, "null", "住在海边"),
]


def profile(user: str, want: str) -> Sql:
    return Sql(
        f"{user}_profile",
        "SELECT concat_ws('|', coalesce(occupation, '-'), interests, kinks) "
        f"FROM engine.human_insights WHERE user_id = '{{user:{user}}}'",
        want=want,
    )


STEPS = [
    Sql("seed", SEED),
    Restart(
        "sweeper",
        {
            "PROFILE_REBUILD_DISABLED": "0",
            "PROFILE_REBUILD_TICK_SECS": "1",
            "PROFILE_REBUILD_IDLE_SECS": "0",
            "PROFILE_REBUILD_BATCH": "1",
        },
        f"""
[tasks.profile_rebuild]
model = "{MODEL}"
temperature = 0.2
max_tokens = 1200
""",
    ),
    Settle(
        "rebuilt",
        until=(
            "SELECT count(*) = 0 FROM engine.human_profile_state WHERE pending_facts > 0",
            "SELECT bool_and(claimed_at IS NULL) FROM engine.human_profile_state",
        ),
    ),
    Calls("rebuilt_calls", {f'"model":"{MODEL}"': 8, "养了一只猫": 3, "正在煮面": 0, "": 8}),
    Sql(
        "statuses",
        "SELECT string_agg(status, ' ' ORDER BY created_at) FROM engine.human_insights_events "
        "WHERE stage = 'profile'",
        want="parse_error ok ok ok empty parse_error parse_error parse_error",
    ),
    profile("settled", "支付公司的后端工程师|{周末去爬山,喜欢雨天的气味}|{}"),
    profile("passing", "-|{}|{}"),
    profile("returning", "-|{}|{}"),
    profile("playing", "-|{}|{角色扮演中扮演医生}"),
    profile("blank", "-|{}|{}"),
    profile("garbled", "图书管理员|{集邮}|{}"),
    profile("owed", "-|{}|{}"),
]
