# SPDX-License-Identifier: MIT
"""`backfill-dreaming` beside a running server: the flags it refuses, a deployment without a model
for it, the plan, a run that fails half way, the one that goes on from there, one with nothing left
to do, and a relationship a live scan holds."""

from answers import says
from steps import Calls, Command, Settle, Sql

ZONE = "UTC"

SCAN = "rig/scan-backfill"
SECTIONS = f"""
[tasks.dreaming_scan]
model = "{SCAN}"
temperature = 0.2
max_tokens = 1500
filter_prompt = "Read the stretch below."
"""

LONG = "0bac0000-0000-4000-8000-000000000001"
HELD = "0bac0000-0000-4000-8000-000000000002"
NOBODY = "0bac0000-0000-4000-8000-0000000000ff"

# Seventy rows in two sessions, the first of which the retired memory sweeper has extracted; and a
# relationship of three rows whose scan is under way.
SEED = f"""
INSERT INTO engine.persona_instances (id, genome_id, owner_uid)
SELECT p.id::uuid, g.id, owner::uuid
FROM (VALUES ('{LONG}', '{{user:long}}'), ('{HELD}', '{{user:held}}')) p (id, owner),
     engine.persona_genomes g
WHERE g.name = 'Aria';

INSERT INTO engine.chat_sessions (id, user_id, instance_id, classified_at) VALUES
  ('0bac0000-0000-4000-8000-000000000011', '{{user:long}}', '{LONG}', '2026-11-02T00:00:00Z'),
  ('0bac0000-0000-4000-8000-000000000012', '{{user:long}}', '{LONG}', NULL),
  ('0bac0000-0000-4000-8000-000000000021', '{{user:held}}', '{HELD}', NULL);

INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at)
SELECT ('0bac0000-0000-4000-8000-0000000001' || lpad(n::text, 2, '0'))::uuid,
       CASE WHEN n < 60 THEN '0bac0000-0000-4000-8000-000000000011'::uuid
            ELSE '0bac0000-0000-4000-8000-000000000012' END,
       CASE WHEN n % 2 = 0 THEN 'user' ELSE 'assistant' END, 'long ' || n,
       timestamptz '2026-11-01T10:00:00Z' + make_interval(mins => n)
FROM generate_series(0, 69) n;
INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at)
SELECT ('0bac0000-0000-4000-8000-00000000020' || n)::uuid,
       '0bac0000-0000-4000-8000-000000000021', 'user', 'held ' || n,
       timestamptz '2026-11-01T10:00:00Z' + make_interval(mins => n)
FROM generate_series(0, 2) n;

INSERT INTO engine.relationship_scan_state
  (instance_id, scanned_through_at, live_from_at, claimed_at)
VALUES ('{HELD}', '2026-11-01T10:02:00Z', '2026-11-01T10:02:00Z', now())
"""

FOUND = {
    "memories": [{"content": "喜欢猫", "category": "preference", "confidence": "high"}],
    "episode": "两人聊了很久。",
}
RULES = [
    says(SCAN, FOUND, "long 0"),
    says(SCAN, "抱歉，我不能读这段对话。", "long 60"),
    says(SCAN, FOUND, "long 60"),
]


def backfill(name: str, *flags: str, status: int = 0, sections: str = SECTIONS) -> Command:
    return Command(name, ("backfill-dreaming", *flags), sections, status)


STEPS = [
    Sql("seed", SEED),
    backfill("unknown_flag", "--dry-run", "--force", status=2),
    backfill("flag_with_equals", "--limit=1", status=2),
    backfill("no_value", "--limit", status=2),
    backfill("no_count", "--min-rows", "-1", status=2),
    backfill("no_uuid", "--instance", "aria", status=2),
    backfill("no_model", sections="", status=2),
    # The flag is refused before the configuration is read.
    backfill("no_model_and_a_bad_flag", "--instance", status=2, sections=""),
    # No other scenario leaves a relationship of so many rows.
    backfill("planned", "--dry-run", "--min-rows", "61"),
    backfill("planned_nobody", "--dry-run", "--instance", NOBODY),
    Settle("planned_settled"),
    Calls("planned_calls", {"": 0}),
    Sql(
        "planned_state",
        f"SELECT count(*) FROM engine.relationship_scan_state WHERE instance_id = '{LONG}'",
        want="0",
    ),
    backfill("ran", "--min-rows", "61", "--limit", "1"),
    Settle("ran_settled"),
    # The first segment's memory is in the profile already, so there is nothing to embed.
    Calls("ran_calls", {f'"model":"{SCAN}"': 2, "": 2}),
    backfill("resumed", "--instance", LONG),
    Settle("resumed_settled"),
    Calls("resumed_calls", {f'"model":"{SCAN}"': 1, "/v1/embeddings": 1, "": 2}),
    backfill("nothing_left", "--instance", LONG),
    backfill("held", "--instance", HELD),
    Settle("held_settled"),
    Calls("held_calls", {"": 0}),
    Sql(
        "events",
        "SELECT string_agg(concat_ws(':', kind, status, rows_covered, memories_written, "
        "episode_written), ' ' ORDER BY id) FROM engine.relationship_scan_events "
        f"WHERE instance_id IN ('{LONG}', '{HELD}')",
        want="backfill:ok:60:0:t backfill:parse_error:10:0:f backfill:ok:10:1:t",
    ),
    Sql(
        "marks",
        "SELECT concat_ws(' ', scanned_through_at = '2026-11-01T11:09:00Z', "
        "backfilled_through_at = '2026-11-01T11:09:00Z', claimed_at IS NULL) "
        f"FROM engine.relationship_scan_state WHERE instance_id = '{LONG}'",
        want="t t t",
    ),
]
