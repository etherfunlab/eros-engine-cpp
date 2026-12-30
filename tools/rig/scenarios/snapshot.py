# SPDX-License-Identifier: MIT
"""The snapshot sweeper: every profile there is, copied when the schedule fires. It fires every
five seconds here, so that the server settles in between. How often it has fired is a matter of
time, so only the last copies stay to be compared."""

from steps import Calls, Restart, Settle, Sql

ZONE = "UTC"

SEED = """
INSERT INTO engine.human_insights (user_id, occupation, interests, education_level, updated_at)
VALUES ('{user:copied}', 'a "quoted" editor', ARRAY['爬山', 'tea'], 'bachelor',
        '2026-12-01T00:00:00.5Z');
INSERT INTO engine.human_insights (user_id, updated_at)
VALUES ('{user:unknown}', '2026-12-01T00:00:00Z')
"""

LAST = "captured_at = (SELECT max(captured_at) FROM engine.human_insights_snapshot)"

STEPS = [
    Sql("seed", SEED),
    Restart("sweeper", {"SNAPSHOT_DISABLED": "0", "SNAPSHOT_CRON": "*/5 * * * * *"}),
    Settle("fired", until=("SELECT count(*) > 0 FROM engine.human_insights_snapshot",)),
    Calls("no_calls", {"": 0}),
    Restart("plain"),
    Sql(
        "last_copies",
        f"DELETE FROM engine.human_insights_snapshot WHERE NOT ({LAST}); "
        "SELECT count(*) = (SELECT count(*) FROM engine.human_insights) AND bool_and("
        "snapshot = to_jsonb(i)) FROM engine.human_insights_snapshot s "
        "JOIN engine.human_insights i USING (user_id)",
        want="t",
    ),
]
