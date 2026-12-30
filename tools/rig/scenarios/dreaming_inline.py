# SPDX-License-Identifier: MIT
"""The turn that brings twenty pending scans its relationship itself, up to its own last row. The
deployment has no model for the arc, so the four episodes that wait stay as they are."""

from answers import says
from steps import Calls, Http, Restart, Settle, Sql, Within

ZONE = "America/Chicago"  # Aria's clock, and the time zone the turn is sent from.

SCAN = "rig/scan-inline"

SEED = f"""
INSERT INTO engine.chat_messages (session_id, role, content, sent_at) VALUES
  ('{{session}}', 'user', '我考上了研究生', '2026-11-03T04:00:00Z'),
  ('{{session}}', 'assistant', '太好了', '2026-11-03T04:00:30Z'),
  ('{{session}}', 'user', '晚安', '2026-11-03T07:00:00Z');
INSERT INTO engine.relationship_scan_state
  (instance_id, scanned_through_at, live_from_at, pending_turns, last_turn_at,
   episodes_since_arc)
VALUES ('{{instance}}', '2026-11-01T00:00:00Z', '2026-11-01T00:00:00Z', 19,
        '2026-11-03T07:00:00Z', 3)
"""

RULES = [
    says(
        SCAN,
        {
            "memories": [],
            "episode": "用户考上了研究生。",
            "journal": [
                {
                    "kind": "user_shared_milestone",
                    "realm": "real",
                    "occurred_at": "2026-11-02",
                    "summary": "用户考上了研究生",
                    "source": "#1",
                }
            ],
        },
        "我考上了研究生",
    ),
]

STEPS = [
    Sql("genome", "SELECT id FROM engine.persona_genomes WHERE name = 'Aria'", save="genome"),
    # The sweeper runs, but no relationship goes idle.
    Restart(
        "inline",
        {"DREAMING_DISABLED": "0", "DREAMING_TICK_SECS": "3600", "DREAMING_IDLE_SECS": "864000000"},
        f"""
[tasks.dreaming_scan]
model = "{SCAN}"
temperature = 0.2
max_tokens = 1500
filter_prompt = "Read the stretch below."
""",
    ),
    Http(
        "start",
        "POST",
        "/comp/chat/start",
        {"genome_id": "{genome}"},
        user="twentieth",
        save={"session": "session_id", "instance": "instance_id"},
        status=200,
    ),
    Sql("seed", SEED),
    Http(
        "send",
        "POST",
        "/comp/chat/{session}/message/stream",
        {
            "content": "你还记得我考上了吗？",
            "client_msg_id": "rig-dreaming-inline-000001",
            "user_timezone": ZONE,
        },
        user="twentieth",
        status=200,
        frames=("meta", "delta", "done", "final"),
    ),
    Settle(
        "settled",
        until=(
            "SELECT count(*) = 1 FROM engine.chat_turn_queue "
            "WHERE session_id = '{session}' AND status = 'done'",
            "SELECT count(*) = 1 FROM engine.companion_affinity_events e "
            "JOIN engine.companion_affinity a ON a.id = e.affinity_id "
            "WHERE a.session_id = '{session}'",
            "SELECT count(*) = 1 FROM engine.relationship_scan_events "
            "WHERE instance_id = '{instance}'",
        ),
    ),
    Within("in_time", since="start", seconds=60),
    Calls("calls", {f'"model":"{SCAN}"': 1}),
    Sql(
        "event",
        "SELECT concat_ws(':', kind, status, rows_covered, episode_written, journal_written) "
        "FROM engine.relationship_scan_events WHERE instance_id = '{instance}'",
        want="scan:ok:5:t:1",
    ),
    Sql(
        "state",
        "SELECT concat_ws(':', user_timezone, pending_turns, episodes_since_arc, "
        "claimed_at IS NULL, "
        "scanned_through_at = (SELECT max(sent_at) FROM engine.chat_messages "
        "WHERE session_id = '{session}')) FROM engine.relationship_scan_state "
        "WHERE instance_id = '{instance}'",
        want=f"{ZONE}:17:4:t:t",
    ),
]
