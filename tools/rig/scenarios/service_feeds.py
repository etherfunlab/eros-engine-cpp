# SPDX-License-Identifier: MIT
"""The service routes of `/svc/v1`: which secret opens which, and the six feeds walked by their
keyset, with the query strings they take and refuse.

The feeds show the rows of every scenario, so the rows here lie before and after all others: two
of each kind in 1980, and seven in 2100 at three instants.
"""

from steps import SECRETS, Calls, Http, Settle, Sql

ZONE = "UTC"

INSIGHTS = "x-insights-export-secret"
FACTS = "x-facts-export-secret"
ERASE = "x-user-erase-secret"
GENOME = "x-genome-write-secret"
BYOC = "x-byoc-caller-secret"
OWN = {
    INSIGHTS: SECRETS["INSIGHTS_EXPORT_SECRET"],
    FACTS: SECRETS["FACTS_EXPORT_SECRET"],
    ERASE: SECRETS["USER_ERASE_SECRET"],
    GENOME: SECRETS["GENOME_WRITE_SECRET"],
    BYOC: SECRETS["BYOC_CALLER_SECRET"],
}

# Name, path, secret's header, the parameter of the second half of the keyset.
FEEDS = [
    ("insights_changes", "/svc/v1/insights/changes", INSIGHTS, "after_user"),
    ("memories_changes", "/svc/v1/memories/changes", INSIGHTS, "after_id"),
    ("insights_deletions", "/svc/v1/insights/deletions", INSIGHTS, "after_user"),
    ("facts_changes", "/svc/v1/facts/changes", FACTS, "after_id"),
    ("facts_deletions", "/svc/v1/facts/deletions", FACTS, "after_user"),
    ("rows_deletions", "/svc/v1/rows/deletions", FACTS, "after_id"),
    ("rows_deletions_by_insights", "/svc/v1/rows/deletions", INSIGHTS, "after_id"),
]


# ─── Secrets ────────────────────────────────────────────────────────────────────────────────────


def admissions(name: str, method: str, path: str, header: str, body=None, user=None) -> list[Http]:
    """The route with no secret, with each secret there is, and with its own in another header.
    Whoever is admitted is refused for the request that follows, so that nothing is written."""
    other = FACTS if header == INSIGHTS else INSIGHTS
    own = OWN[header]
    sent = {
        "none": {},
        "empty": {header: ""},
        "wrong": {header: own[:-1] + "x"},
        "own": {header: own},
        "super": {header: SECRETS["SUPER_SECRET"]},
        "admin": {header: SECRETS["ADMIN_SECRET"]},
        "other": {header: OWN[other]},
        "in_another_header": {other: own},
    }
    admitted = {"own", "super"} | ({"admin"} if header != ERASE else set())
    return [
        Http(
            f"{name}_{key}",
            method,
            path,
            body,
            user=user,
            headers=headers,
            status=400 if key in admitted else 403,
        )
        for key, headers in sent.items()
    ]


ADMISSIONS = [
    step
    for name, path, header, _ in FEEDS
    for step in admissions(name, "GET", f"{path}?limit=x", header)
] + [
    *admissions("erase", "POST", "/svc/v1/users/nobody/erase", ERASE),
    *admissions("create_genome", "POST", "/svc/v1/genomes", GENOME, "{"),
    *admissions("update_genome", "PUT", "/svc/v1/genomes/nobody", GENOME, "{"),
    *admissions(
        "create_byoc",
        "POST",
        "/v2/comp/byoc/create",
        BYOC,
        {"key": "!", "ticket": "!"},
        user="service",
    ),
]


# ─── Feeds ──────────────────────────────────────────────────────────────────────────────────────

SEED = """
CREATE TEMP TABLE feed AS
SELECT ('0fee0000-0000-4000-8000-00000000000' || n)::uuid AS id,
       timestamptz '2100-01-01T00:00:00.000001Z' + make_interval(hours => (7 - n) / 3) AS at
FROM generate_series(1, 7) n
UNION ALL
SELECT ('0fee0000-0000-4000-8000-00000000001' || n)::uuid,
       timestamptz '1980-01-01T00:00:00Z' + make_interval(secs => n * 0.5)
FROM generate_series(1, 2) n;

INSERT INTO engine.human_insights
  (user_id, occupation, mbti_guess, love_values, emotional_needs, life_rhythm, interests,
   personality_traits, deal_breakers, education, education_level, education_status, family,
   relationship_history, social_pattern, future_plans, finance_status, kinks, ideology,
   mental_health, updated_at)
SELECT id, '老师', 'INFP', 'lo"ve', 'needs', 'late', ARRAY['tea', '爵士乐'], ARRAY['calm'],
       ARRAY['smoking'], 'ed', 'bachelor', 'enrolled', 'fa', 're', 'so', 'fu', 'fi',
       ARRAY['kept back'], 'kept back', 'kept back', at
FROM feed WHERE right(id::text, 1) = '1';
INSERT INTO engine.human_insights (user_id, updated_at)
SELECT id, at FROM feed WHERE right(id::text, 1) <> '1';

INSERT INTO engine.persona_instances (id, genome_id, owner_uid)
SELECT '0fee0000-0000-4000-8000-0000000000b1', id, '{user:service}'
FROM engine.persona_genomes WHERE name = 'Aria';
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel)
VALUES ('0fee0000-0000-4000-8000-0000000000d1', '{user:service}',
        '0fee0000-0000-4000-8000-0000000000b1', 'text');
INSERT INTO engine.companion_memories
  (id, session_id, user_id, content, embedding, category, metadata, created_at)
SELECT id, '0fee0000-0000-4000-8000-0000000000d1', '{user:service}', 'memory ' || right(id::text, 1),
       array_fill(0::real, ARRAY[512])::vector,
       CASE right(id::text, 1) WHEN '1' THEN 'preference' ELSE 'fact' END,
       CASE right(id::text, 1) WHEN '1' THEN '{"b": 1.50, "a": [null, "值"]}'::jsonb END, at
FROM feed;

INSERT INTO engine.human_facts
  (id, user_id, content, category, domain, evidence_type, temporality, persistence, confidence,
   occurrences, session_count, first_seen_at, last_seen_at)
SELECT id, '{user:service}', 'fact ' || right(id::text, 2), 'preference', 'hobby',
       'explicit_statement', 'current', 'stable', 'high', o, s, at - interval '1 day', at
FROM feed, LATERAL (VALUES (right(id::text, 1)::int)) v (n),
     LATERAL (VALUES (CASE n WHEN 1 THEN 1 ELSE 3 END, CASE n WHEN 3 THEN 3 ELSE 1 END)) c (o, s);

INSERT INTO engine.user_erasures (user_id, erased_at) SELECT id, at FROM feed;
INSERT INTO engine.row_deletions (kind, id, deleted_at)
SELECT CASE right(id::text, 1) WHEN '1' THEN 'memory' ELSE 'fact' END, id, at FROM feed;
"""

BEFORE = "2099-12-31T00:00:00Z"


def cursor(hour: int, n: int) -> tuple[str, str]:
    """The place after row `n`, at that hour of the seven rows' day."""
    return f"2100-01-01T0{hour}:00:00.000001Z", f"0fee0000-0000-4000-8000-00000000000{n}"


def walk(name: str, path: str, header: str, after: str) -> list[Http]:
    """Every page of the seven rows, by 2 and by 7. The last page by 7 is empty, since a full page
    cannot tell that it is the last."""
    pages = {
        "by_2_from_start": f"limit=2&since={BEFORE}",
        "by_7_from_start": f"limit=7&since={BEFORE}",
        "first_two": "limit=2",
    }
    for limit, hour, n in ((2, 0, 6), (2, 1, 2), (2, 1, 4), (7, 2, 1)):
        since, row = cursor(hour, n)
        pages[f"by_{limit}_after_{n}"] = f"limit={limit}&since={since}&{after}={row}"
    return [
        Http(f"{name}_{page}", "GET", f"{path}?{query}", headers={header: OWN[header]}, status=200)
        for page, query in pages.items()
    ]


# ─── Query strings ──────────────────────────────────────────────────────────────────────────────

UUID = "0fee0000-0000-4000-8000-000000000005"
TAKEN = {
    "limit_zero": f"limit=0&since={BEFORE}",
    "limit_negative": f"limit=-5&since={BEFORE}",
    "limit_large": f"limit=9223372036854775807&since={BEFORE}",
    "limit_encoded_plus": "limit=%2B1",
    "name_encoded": "%6Cimit=1",
    "unknown_name": "limit=1&wait=x",
    "empty_pairs": "&&limit=1&&",
    "no_name": "=x&limit=1",
    "since_with_offset": "limit=1&since=2100-01-01T02:00:00%2B02:00",
    "since_with_space": "limit=1&since=2099-12-31%2000:00:00Z",
    "since_lower_case": "limit=1&since=2099-12-31t00:00:00z",
    "since_leap_second": "limit=1&since=2099-12-31T23:59:60Z",
    "since_nanoseconds": "limit=1&since=2100-01-01T00:00:00.000000999Z",
    "since_before_the_epoch": "limit=1&since=0001-01-01T00:00:00Z",
    "after_upper_case": f"limit=1&since=2100-01-01T00:00:00.000001Z&after_user={UUID.upper()}",
    "after_simple": f"limit=1&since={BEFORE}&after_user={UUID.replace('-', '')}",
    "after_urn": f"limit=1&since={BEFORE}&after_user=urn:uuid:{UUID}",
    "after_braced": f"limit=1&since={BEFORE}&after_user=%7B{UUID}%7D",
    "after_of_another_feed": "limit=1&after_id=x",
}
REFUSED = {
    "limit_empty": "limit=",
    "limit_without_value": "limit",
    "limit_twice": "limit=1&limit=2",
    "limit_plus": "limit=+1",
    "limit_word": "limit=ten",
    "limit_float": "limit=1.0",
    "limit_overflow": "limit=9223372036854775808",
    "limit_not_utf8": "limit=%ff",
    "since_empty": "since=",
    "since_word": "since=yesterday",
    "since_date": "since=2100-01-01",
    "since_without_zone": "since=2100-01-01T00:00:00",
    "since_plus_unencoded": "since=2100-01-01T00:00:00+00:00",
    "since_month_13": "since=2100-13-01T00:00:00Z",
    "since_trailing": "since=2100-01-01T00:00:00Zx",
    "after_empty": "after_user=",
    "after_short": "after_user=0fee0000",
    "after_bad_character": f"after_user={UUID[:-1]}g",
    "after_not_utf8": "after_user=%ff",
    "two_faults": "limit=x&since=x",
    "two_faults_in_the_other_order": "since=x&limit=x",
}

STEPS = [
    *ADMISSIONS,
    Sql("seed", SEED),
    *(step for feed in FEEDS for step in walk(*feed)),
    *(
        Http(
            f"query_{name}",
            "GET",
            f"/svc/v1/insights/changes?{query}",
            headers={INSIGHTS: OWN[INSIGHTS]},
            status=status,
        )
        for queries, status in ((TAKEN, 200), (REFUSED, 400))
        for name, query in queries.items()
    ),
    Settle("read"),
    Calls("no_calls", {"": 0}),
]
