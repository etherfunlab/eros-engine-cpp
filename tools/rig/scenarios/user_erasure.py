# SPDX-License-Identifier: MIT
"""The erasure of a user with a row in every table it covers, twice, beside another user with the
same rows, whom it leaves as they are."""

from steps import SECRETS, Calls, Http, Settle, Sql

ZONE = "UTC"

ERASE = {"x-user-erase-secret": SECRETS["USER_ERASE_SECRET"]}

VECTOR = "array_fill(0::real, ARRAY[512])::vector(512)"

# `:u`, `:i`, `:s` and `:m` are the user, an instance, its session and a message in it.
FOOTPRINT = """
INSERT INTO engine.persona_instances (id, genome_id, owner_uid)
SELECT :i, id, :u FROM engine.persona_genomes WHERE name = 'Aria';
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel) VALUES (:s, :u, :i, 'text');
INSERT INTO engine.chat_messages (id, session_id, role, content) VALUES (:m, :s, 'user', 'hi');
INSERT INTO engine.human_profile_state (user_id, pending_facts, last_fact_at)
VALUES (:u, 1, now());
INSERT INTO engine.human_facts
  (user_id, content, category, domain, evidence_type, temporality, persistence, confidence,
   first_seen_at, last_seen_at)
VALUES (:u, 'tea', 'preference', 'hobby', 'explicit_statement', 'current', 'stable', 'high',
        now(), now());
INSERT INTO engine.human_insights (user_id, interests) VALUES (:u, ARRAY['tea']);
INSERT INTO engine.human_insights_snapshot (user_id, snapshot, captured_at)
VALUES (:u, '{"interests": ["tea"]}', now());
INSERT INTO engine.companion_insights_snapshot (user_id, insights, training_level, captured_at)
VALUES (:u, '{"interests": ["tea"]}', 0.5, now());
INSERT INTO engine.companion_memories (user_id, session_id, instance_id, content, embedding)
VALUES (:u, :s, NULL, 'profile', :v), (:u, :s, :i, 'relationship', :v);
INSERT INTO engine.world_enrollments (owner_uid) VALUES (:u);
INSERT INTO engine.world_states (owner_uid, seed, digests) VALUES (:u, '{"a": 1}', '{"b": 2}');
INSERT INTO engine.world_memories (owner_uid, instance_id, content, embedding, script_date)
VALUES (:u, :i, 'script', :v, '2026-12-01');
INSERT INTO engine.world_posts (owner_uid, instance_id, content, scheduled_at)
VALUES (:u, :i, 'post', now());
INSERT INTO engine.world_post_comments (post_id, content)
SELECT id, 'comment' FROM engine.world_posts WHERE owner_uid = :u;
INSERT INTO engine.persona_story_insights (instance_id, owner_uid, city) VALUES (:i, :u, 'Galway');
INSERT INTO engine.persona_story_events (owner_uid, instance_id, category, content, story_date)
VALUES (:u, :i, 'work', 'story', '2026-12-01');
INSERT INTO engine.persona_story_memories
  (owner_uid, instance_id, event_id, content, embedding, story_date)
SELECT :u, :i, id, 'story', :v, '2026-12-01' FROM engine.persona_story_events WHERE owner_uid = :u;
INSERT INTO engine.user_insights (instance_id, location) VALUES (:i, 'Galway');
INSERT INTO engine.user_insights_snapshot (instance_id, snapshot, captured_at)
VALUES (:i, '{"location": "Galway"}', now());
INSERT INTO engine.character_insights (instance_id, location) VALUES (:i, 'Cork');
INSERT INTO engine.character_insights_snapshot (instance_id, snapshot, captured_at)
VALUES (:i, '{"location": "Cork"}', now());
INSERT INTO engine.chat_scene_state (instance_id, place, place_at, place_turn_at)
VALUES (:i, 'at home', now(), now());
INSERT INTO engine.relationship_scan_state (instance_id, scanned_through_at, live_from_at)
VALUES (:i, now(), now());
INSERT INTO engine.relationship_episodes (instance_id, summary, started_at, ended_at)
VALUES (:i, 'a week', '2026-12-01T00:00:00Z', '2026-12-02T00:00:00Z');
INSERT INTO engine.relationship_arcs (instance_id, opening, arc, folded_through)
VALUES (:i, 'met', 'grew', '2026-12-02T00:00:00Z');
INSERT INTO engine.relationship_journal
  (instance_id, occurred_on, kind, realm, summary, source, recurrence)
VALUES (:i, '2026-12-01', 'first_date', 'real', 'dinner', 'llm', 'none');

INSERT INTO engine.human_insights_events (run_id, user_id, stage, status, payload)
VALUES (gen_random_uuid(), :u, 'facts', 'ok', '{"facts": ["tea"]}'),
       (gen_random_uuid(), :u, 'facts', 'parse_error', NULL);
INSERT INTO engine.companion_decision_events (run_id, user_id, status, payload)
VALUES (gen_random_uuid(), :u, 'ok', '{"action": "reply"}');
INSERT INTO engine.chat_images_events
  (source, user_id, session_id, status, inputs, subject, caption, composed_prompt, last_failure,
   attempts)
VALUES ('compose_endpoint', :u, :s, 'ok', '{"a": 1}', 's', 'c', 'p', 'f', 1);
INSERT INTO engine.chat_video_events
  (message_id, status, inputs, prompt, last_failure, finished_at)
VALUES (:m, 'ok', '{"a": 1}', 'p', 'f', now());
INSERT INTO engine.chat_vision_events
  (user_id, session_id, message_id, status, image_url, vision, last_failure, attempts)
VALUES (:u, :s, :m, 'ok', 'https://example.test/a.png', '{"a": 1}', 'f', 1);
INSERT INTO engine.user_insights_events (run_id, instance_id, stage, status, payload)
VALUES (gen_random_uuid(), :i, 'extraction', 'ok', '{"raw": "x"}');
INSERT INTO engine.character_insights_events (run_id, instance_id, stage, status, payload)
VALUES (gen_random_uuid(), :i, 'extraction', 'ok', '{"raw": "x"}');
INSERT INTO engine.chat_scene_events (instance_id, role, status, scene, payload)
VALUES (:i, 'secretary', 'ok', 'at home', '{"user": "x"}');
INSERT INTO engine.companion_affinity
  (session_id, user_id, instance_id, feeling_clause, feeling_clause_at)
VALUES (:s, :u, :i, 'warm', now());
INSERT INTO engine.companion_affinity_events (affinity_id, event_type, context)
SELECT id, 'message', '{"said": "x"}' FROM engine.companion_affinity WHERE user_id = :u;
INSERT INTO engine.relationship_scan_events (instance_id, kind, status) VALUES (:i, 'scan', 'ok');
"""


def seed(user: str, n: int) -> Sql:
    sql = FOOTPRINT.replace(":u", f"'{{user:{user}}}'").replace(":v", VECTOR)
    for name in "ism":
        sql = sql.replace(f":{name}", f"'0e7a5e00-0000-4000-8000-0000000{ord(name):03}0{n}'")
    return Sql(f"{user}_seed", sql)


def erase(name: str, who: str) -> Http:
    return Http(name, "POST", f"/svc/v1/users/{who}/erase", headers=ERASE, status=200)


def rows(user: str, want: str) -> Sql:
    """Memories, facts and insights of the user, whose messages stay in any case."""
    return Sql(
        f"{user}_rows",
        "SELECT concat_ws(' ', "
        f"(SELECT count(*) FROM engine.companion_memories WHERE user_id = '{{user:{user}}}'), "
        f"(SELECT count(*) FROM engine.human_facts WHERE user_id = '{{user:{user}}}'), "
        f"(SELECT count(*) FROM engine.human_insights WHERE user_id = '{{user:{user}}}'), "
        "(SELECT count(*) FROM engine.chat_messages m JOIN engine.chat_sessions s "
        f"ON s.id = m.session_id WHERE s.user_id = '{{user:{user}}}'))",
        want=want,
    )


def deletions(name: str, feed: str, header: str, secret: str) -> Http:
    # The tombstones of this run: those of the feeds' own scenario lie well before and after.
    path = f"/svc/v1/{feed}/deletions?since=2020-01-01T00:00:00Z&limit=2"
    return Http(name, "GET", path, headers={header: SECRETS[secret]}, status=200)


STEPS = [
    seed("erased", 1),
    seed("kept", 2),
    erase("erase", "{user:erased}"),
    rows("erased", "0 0 0 1"),
    rows("kept", "2 1 1 1"),
    # Finds nothing more, and moves the tombstone.
    erase("erase_again", "{user:erased}"),
    erase("erase_a_stranger", "{user:never_seen}"),
    deletions(
        "insights_deletions", "insights", "x-insights-export-secret", "INSIGHTS_EXPORT_SECRET"
    ),
    deletions("facts_deletions", "facts", "x-facts-export-secret", "FACTS_EXPORT_SECRET"),
    *(
        Http(f"path_{name}", "POST", f"/svc/v1/users/{user}/erase", headers=ERASE, status=400)
        for name, user in {
            "word": "abc",
            "short": "0e7a5e00-0000-4000-8000",
            "not_utf8": "%ff",
            "escaped": "%61%20b",
        }.items()
    ),
    Settle("erased"),
    Calls("no_calls", {"": 0}),
]
