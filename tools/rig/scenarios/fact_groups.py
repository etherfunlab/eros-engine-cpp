# SPDX-License-Identifier: MIT
"""The fact-group sweeper on six facts without a vector, read in two batches: a paraphrase joins
the group of the fact it repeats, and a fact near none, one said in roleplay and one of another
user stay alone."""

from answers import embeds
from steps import Calls, Restart, Settle, Sql

ZONE = "UTC"

FACTS = """
INSERT INTO engine.human_facts
  (id, user_id, content, category, domain, evidence_type, temporality, persistence, confidence,
   first_seen_at, last_seen_at)
SELECT ('0fac0000-0000-4000-8000-00000000000' || n)::uuid, u::uuid, content, 'preference', 'hobby',
       evidence, 'current', 'stable', 'high', at, at
FROM (VALUES
  (1, '{user:grouped}', '喜欢周末去爬山', 'explicit_statement'),
  (2, '{user:grouped}', 'collects "old" maps', 'explicit_statement'),
  (3, '{user:grouped}', '周末常去爬山', 'observed_behavior'),
  (4, '{user:grouped}', '扮演登山向导', 'roleplay_expression'),
  (5, '{user:grouped}', '每个周末都要爬山', 'explicit_statement'),
  (6, '{user:lone}', '喜欢爬山', 'explicit_statement')
) facts (n, u, content, evidence),
LATERAL (SELECT timestamptz '2026-11-01T08:00:00Z' + make_interval(hours => n)) seen (at)
"""

RULES = [
    embeds("喜欢周末去爬山", [[1.0], [0.0, 1.0], [1.0], [1.0]]),
    embeds("每个周末都要爬山", [[0.96, 0.28], [1.0]]),
]

STEPS = [
    Sql("seed", FACTS),
    Restart(
        "sweeper",
        {
            "FACT_GROUPING_DISABLED": "0",
            "FACT_GROUPING_TICK_SECS": "1",
            "FACT_GROUPING_BATCH": "4",
            "FACT_GROUPING_THRESHOLD": "0.95",
        },
    ),
    Settle(
        "placed", until=("SELECT bool_and(embedding IS NOT NULL) FROM engine.human_facts",)
    ),
    Calls("placed_calls", {"/v1/embeddings": 2, "": 2}),
    Sql(
        "groups",
        "SELECT string_agg(array_to_string(ids, ' '), ', ' ORDER BY ids) FROM (SELECT "
        "array_agg(right(id::text, 1) ORDER BY id) FROM engine.human_facts WHERE user_id IN "
        "('{user:grouped}', '{user:lone}') GROUP BY group_id) g (ids)",
        want="1 3 5, 2, 4, 6",
    ),
]
