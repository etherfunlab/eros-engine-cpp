# SPDX-License-Identifier: MIT
"""A first text message to Aria and its replay, once with the default memory scope and once with
none.

Each run has a user of its own and stays under a minute, because affinity decays by the whole
minute.
"""

import dataclasses

from steps import Calls, Http, Settle, Sql, Within

ZONE = "America/Chicago"  # Aria's clock, which the prompt's `[now]` line reads.

# What tells the provider calls of a turn apart.
REPLY = '"stream":true'
EVALUATION = "你就是对话里的这个角色。刚跟对方聊完一轮"
SUMMARY = "你就是对话里的这个角色。静下来回味一下"
EMBEDDING = "/v1/embeddings"
FRAMES = ("meta", "delta", "done", "final")


def post_processed(moves: bool) -> tuple[str, ...]:
    """What a turn's background work leaves behind, as the conditions of a `Settle`."""
    return (
        "SELECT count(*) = 1 FROM engine.chat_turn_queue "
        "WHERE session_id = '{session}' AND status = 'done'",
        "SELECT count(*) = 2 FROM engine.companion_memories WHERE session_id = '{session}'",
        "SELECT count(*) = 1 FROM engine.companion_affinity_events e "
        "JOIN engine.companion_affinity a ON a.id = e.affinity_id "
        "WHERE a.session_id = '{session}'",
        f"SELECT count(feeling_clause) = {int(moves)} FROM engine.companion_affinity "
        "WHERE session_id = '{session}'",
    )


def run(user: str, message: str, recalls: bool, moves: bool, **options) -> list:
    """One run. `moves` says whether the fake provider's verdict on this message moves affinity;
    only then is the feeling clause written."""
    send = Http(
        f"{user}_send",
        "POST",
        "/comp/chat/{session}/message/stream",
        {"content": message, "client_msg_id": f"rig-text-reply-{user:->13}", **options},
        user=user,
        status=200,
        frames=FRAMES,
    )
    embeddings = 2 + recalls  # The two memories, and the query when the scope recalls.
    messages = "FROM engine.chat_messages WHERE session_id = '{session}'"
    journal = "FROM engine.relationship_journal WHERE instance_id = '{instance}'"
    return [
        Http(
            f"{user}_start",
            "POST",
            "/comp/chat/start",
            {"genome_id": "{genome}"},
            user=user,
            save={"session": "session_id", "instance": "instance_id"},
        ),
        send,
        Settle(f"{user}_settled", until=post_processed(moves)),
        Within(f"{user}_in_time", since=f"{user}_start", seconds=60),
        Calls(
            f"{user}_calls",
            {
                REPLY: 1,
                EVALUATION: 1,
                SUMMARY: int(moves),
                EMBEDDING: embeddings,
                "": 2 + int(moves) + embeddings,
            },
        ),
        Sql(
            f"{user}_roles",
            f"SELECT string_agg(role, ',' ORDER BY role) {messages}",
            want="assistant,user",
        ),
        Sql(f"{user}_replied", f"SELECT bool_and(content <> '') {messages}", want="t"),
        Sql(f"{user}_met", f"SELECT count(*) {journal} AND kind = 'first_meet'", want="1"),
        Sql(
            f"{user}_generations",
            "SELECT count(*) FROM engine.llm_generations WHERE session_id = '{session}'",
            want=str(2 + moves),
        ),
        # The same message again: the stored turn is replayed, and nothing else happens.
        dataclasses.replace(send, name=f"{user}_replay"),
        Settle(f"{user}_replayed"),
        Calls(f"{user}_replay_calls", {"": 0}),
        Sql(f"{user}_messages_after_replay", f"SELECT count(*) {messages}", want="2"),
    ]


STEPS = [
    Sql("genome", "SELECT id FROM engine.persona_genomes WHERE name = 'Aria'", save="genome"),
    *run("recalling", "路过一家旧书店，想到了你 📚", recalls=True, moves=True),
    *run(
        "forgetting",
        'Is "curious" a compliment, in your library?\nAsking for a friend.',
        recalls=False,
        moves=False,
        memory_scope="none",
    ),
]
